#include "power.h"
#include "driver/rtc_io.h"
#include <string.h>
#include <time.h>
#include "board.h"
#include "config.h"
#include "display.h"
#include "net.h"
#include "driver/gpio.h"
#include "esp_sleep.h"
#include "esp_log.h"
#include "esp_attr.h"
#include "esp_timer.h"

static const char *TAG = "power";
#define ACK_N 32
RTC_DATA_ATTR static uint32_t s_ack[ACK_N];
RTC_DATA_ATTR static uint8_t s_ack_pos;

static uint32_t fnv(const char *s)
{
    uint32_t h = 2166136261u;
    while (*s) { h ^= (uint8_t)*s++; h *= 16777619u; }
    return h ? h : 1;
}
static bool acked(uint32_t h)
{
    for (int i = 0; i < ACK_N; i++) if (s_ack[i] == h) return true;
    return false;
}
static void ack_one(const char *id)
{
    uint32_t h = fnv(id);
    if (acked(h)) return;
    s_ack[s_ack_pos] = h;
    s_ack_pos = (s_ack_pos + 1) % ACK_N;
}

bool power_any_new(const cJSON *ids)
{
    const cJSON *it;
    cJSON_ArrayForEach(it, ids) if (cJSON_IsString(it) && !acked(fnv(it->valuestring))) return true;
    return false;
}
void power_ack_clear(void)
{
    memset(s_ack, 0, sizeof(s_ack));
    s_ack_pos = 0;
}

void power_ack(const cJSON *ids)
{
    const cJSON *it;
    cJSON_ArrayForEach(it, ids) if (cJSON_IsString(it)) ack_one(it->valuestring);
}
void power_ack_alerts(const cJSON *alerts)
{
    const cJSON *it;
    cJSON_ArrayForEach(it, alerts) {
        const cJSON *id = cJSON_GetObjectItem(it, "id");
        if (cJSON_IsString(id)) ack_one(id->valuestring);
    }
}

RTC_DATA_ATTR static time_t s_pon;   /* wall-clock time of the last power-on/reset */
static bool s_boot_pon;
RTC_DATA_ATTR static int8_t s_tarm = -1;   /* touch wake armed at the last sleep: 1 yes, 0 skipped */
RTC_DATA_ATTR static uint16_t s_tskip;     /* sleeps where touch wake could not be armed */
int power_touch_armed_last(void) { return s_tarm; }
unsigned power_touch_skips(void) { return s_tskip; }
time_t power_on_since(void)
{
    /* esp_timer restarts on every wake, so only this boot's timer counts if it began at power-on */
    if (!s_pon && power_time_valid() && s_boot_pon) s_pon = time(NULL) - (time_t)(esp_timer_get_time() / 1000000);
    return s_pon;
}

wake_src_t power_wake_source(void)
{
    switch (esp_sleep_get_wakeup_cause()) {
    case ESP_SLEEP_WAKEUP_TIMER: return WAKE_TIMER;
    case ESP_SLEEP_WAKEUP_EXT1: {
        uint64_t st = esp_sleep_get_ext1_wakeup_status();
        if (st & (1ULL << BOARD_BOOT_GPIO)) return WAKE_BUTTON;
        if (st & (1ULL << BOARD_TOUCH_INT)) return WAKE_TOUCH;
        return WAKE_BUTTON;
    }
    default:
        s_pon = 0;   /* power-on, reset or OTA restart: uptime starts again */
        s_boot_pon = true;
        return WAKE_POWERON;
    }
}
const char *power_wake_name(wake_src_t w)
{
    static const char *n[] = {"power-on/reset", "button", "touch", "timer"};
    return n[w];
}

bool power_time_valid(void) { return time(NULL) > 1735689600; /* 2025-01-01 */ }

static bool quiet_at(int h)
{
    int a = g_cfg.quiet_start, b = g_cfg.quiet_end;
    if (a == b) return false;
    return a > b ? (h >= a || h < b) : (h >= a && h < b);
}

bool power_quiet_now(void)
{
    if (!power_time_valid()) return false;
    time_t now = time(NULL);
    struct tm t;
    localtime_r(&now, &t);
    return quiet_at(t.tm_hour);
}

uint32_t power_next_check_s(uint32_t hint_s)
{
    uint32_t s = hint_s ? hint_s : g_cfg.check_s;
    if (s < 60) s = 60;
    if (s > 6 * 3600) s = 6 * 3600;
    if (!power_time_valid()) return s;
    time_t at = time(NULL) + s;
    struct tm t;
    localtime_r(&at, &t);
    if (!quiet_at(t.tm_hour)) return s;
    /* move to quiet_end:00 */
    t.tm_hour = g_cfg.quiet_end; t.tm_min = 0; t.tm_sec = 0;
    time_t end = mktime(&t);
    if (end < at) end += 86400; /* e.g. 22:00 -> tomorrow 09:00 */
    return (uint32_t)(end - time(NULL));
}

void power_sleep(uint32_t check_in_s, bool display_running)
{
    bool touch = g_cfg.touch_wake;
    if (display_running) {
        board_backlight(false);
        display_stop();
    }
    net_stop();
    if (display_running) board_prepare_sleep(touch);

    gpio_reset_pin(BOARD_BOOT_GPIO); /* release G3 from the LCD peripheral: input + pull-up (10k on board too) */
    uint64_t mask = 1ULL << BOARD_BOOT_GPIO;
    if (touch) {
        /* GT911 INT has no external pull-up: hold it high in the RTC domain or it drifts low in deep
         * sleep and wakes the board at once. Then wait for it to sit high (a finger still lifting). */
        if (board_touch_clear() != ESP_OK) ESP_LOGW(TAG, "GT911 clear failed");
        gpio_set_direction(BOARD_TOUCH_INT, GPIO_MODE_INPUT);
        rtc_gpio_pullup_en(BOARD_TOUCH_INT);
        rtc_gpio_pulldown_dis(BOARD_TOUCH_INT);
        int high_ms = 0;
        for (int i = 0; i < 100 && high_ms < 150; i++) {   /* up to 1 s */
            high_ms = gpio_get_level(BOARD_TOUCH_INT) ? high_ms + 10 : 0;
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        if (high_ms < 150 && board_touch_clear() == ESP_OK) {   /* still low: clear once more, re-check */
            vTaskDelay(pdMS_TO_TICKS(30));
            if (gpio_get_level(BOARD_TOUCH_INT)) high_ms = 150;
        }
        if (high_ms >= 150) { mask |= 1ULL << BOARD_TOUCH_INT; s_tarm = 1; }
        else { s_tarm = 0; s_tskip++; ESP_LOGW(TAG, "touch INT not idle-high; touch wake skipped this time"); }
    }
    esp_sleep_enable_ext1_wakeup_io(mask, ESP_EXT1_WAKEUP_ANY_LOW);
    esp_sleep_enable_timer_wakeup((uint64_t)check_in_s * 1000000ULL);
    ESP_LOGI(TAG, "deep sleep: next CHECK in %lus, wake mask 0x%llx, awake for %lld ms",
             (unsigned long)check_in_s, mask, esp_timer_get_time() / 1000);
    fflush(stdout);
    esp_deep_sleep_start();
}
