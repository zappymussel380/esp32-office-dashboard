#include "esp_attr.h"
#include "ota.h"
#include <sys/time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "board.h"
#include "config.h"
#include "display.h"
#include "net.h"
#include "power.h"
#include "ui.h"
#include "cJSON.h"
#include "nvs_flash.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_ota_ops.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "main";
extern const char mock_json_start[] asm("_binary_mock_dash_json_start");
void console_start(void);

volatile time_t g_last_fetch_ok;
volatile bool g_last_fetch_failed;
const char *g_wake_name = "?";
static volatile uint32_t s_inactive_ms;   /* ms since the last touch, from the UI loop */
#define IDLE_SLOW_MS 300000               /* after 5 min untouched: refresh once a minute (backlight cannot dim) */
static bool s_alert_wake;
static bool s_marked_valid;

static void mark_valid(void)
{
    if (s_marked_valid) return;
    s_marked_valid = true;
    esp_ota_mark_app_valid_cancel_rollback();
}

/* Mock data has ts:0 -> stamp with "now" so the stale logic treats it as fresh. */
static void stamp_ts(cJSON *o, double now)
{
    cJSON *it;
    cJSON_ArrayForEach(it, o) {
        if (it->string && !strcmp(it->string, "ts") && cJSON_IsNumber(it) && it->valuedouble == 0) cJSON_SetNumberValue(it, now);
        if (cJSON_IsObject(it) || cJSON_IsArray(it)) stamp_ts(it, now);
    }
}

#define DASH_CACHE_MAX 6000
#define DASH_CACHE_MAGIC 0xDA5C0DE2u
RTC_NOINIT_ATTR static char s_cache[DASH_CACHE_MAX];
RTC_NOINIT_ATTR static uint32_t s_cache_magic, s_cache_len;
RTC_NOINIT_ATTR static int64_t s_cache_at;

static void cache_store(const char *body)
{
    size_t n = strlen(body);
    s_cache_magic = 0;
    if (n == 0 || n >= DASH_CACHE_MAX) return;
    memcpy(s_cache, body, n + 1);
    s_cache_len = n;
    s_cache_at = time(NULL);
    s_cache_magic = DASH_CACHE_MAGIC;
}

static bool cache_valid(void)
{
    return s_cache_magic == DASH_CACHE_MAGIC && s_cache_len > 0 && s_cache_len < DASH_CACHE_MAX &&
           s_cache[s_cache_len] == 0;
}

static int64_t s_awake_ms, s_first_live_ms;
static int s_cache_age = -1;
static void dev_info(void)
{
    /* int_min: lowest internal free RAM since boot; stk: lowest free stack (bytes) of the lvgl / net tasks */
    snprintf(g_dev_info, sizeof(g_dev_info), "fw=%s wake=%s lit_ms=%lld cache=%s age=%ds first_live_ms=%lld rssi=%d int_free=%uKB int_min=%uKB stk=%u/%u tarm=%d tskip=%u",
             esp_app_get_description()->version, g_wake_name, (long long)s_awake_ms, s_cache_age >= 0 ? "hit" : "miss",
             s_cache_age, (long long)s_first_live_ms, net_rssi(),
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL) / 1024),
             display_stack_free(), (unsigned)uxTaskGetStackHighWaterMark(NULL), power_touch_armed_last(), power_touch_skips());
}
static void apply_dash_ex(const char *text, bool live);
static void apply_dash(const char *text) { apply_dash_ex(text, true); }

static void apply_dash_ex(const char *text, bool live)
{
    cJSON *root = cJSON_Parse(text);
    if (!root) { ESP_LOGW(TAG, "dash JSON parse failed"); g_last_fetch_failed = true; return; }
    if (cfg_is_mock()) stamp_ts(root, (double)time(NULL));
    else if (!power_time_valid()) {          /* SNTP not in yet: take the server clock (±1 s) */
        const cJSON *ts = cJSON_GetObjectItem(root, "ts");
        if (cJSON_IsNumber(ts) && ts->valuedouble > 1.7e9) {
            struct timeval tv = {.tv_sec = (time_t)ts->valuedouble};
            settimeofday(&tv, NULL);
            ESP_LOGI(TAG, "clock set from server ts");
        }
    }
    if (display_lock(1000)) {
        ui_update(root);
        if (s_alert_wake) { s_alert_wake = false; ui_show_alerts(); }
        display_unlock();
    }
    power_ack_alerts(cJSON_GetObjectItem(root, "alerts")); /* shown on screen = acknowledged */
    cJSON_Delete(root);
    g_last_fetch_ok = live ? time(NULL) : (time_t)s_cache_at;
    g_last_fetch_failed = false;
    if (!live) return;          /* cached data must not validate a new firmware image */
    mark_valid();
}

static void ota_progress(const char *ver, int pct)
{
    char b[64];
    if (pct >= 100) snprintf(b, sizeof(b), "Firmware %s installed, restarting...", ver);
    else snprintf(b, sizeof(b), "Updating firmware to %s... %d%%", ver, pct);
    if (display_lock(500)) { ui_toast(b); display_unlock(); }
}

static void try_ota(bool screen, bool manual)
{
    esp_err_t e = ota_check_and_update(screen ? ota_progress : NULL, manual);
    if (manual && display_lock(500)) {
        char b[64];
        if (e == ESP_ERR_NOT_FOUND) snprintf(b, sizeof(b), "Up to date (%s)", esp_app_get_description()->version);
        else if (e == ESP_ERR_INVALID_STATE) snprintf(b, sizeof(b), "Update server unreachable");
        else b[0] = 0;
        if (b[0]) ui_toast(b);
        display_unlock();
    }
    if (e == ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(screen ? 1500 : 10));
        esp_restart();
    }
    if (e == ESP_ERR_INVALID_STATE) ESP_LOGI(TAG, "OTA check skipped (server unreachable)");
    else if (e != ESP_ERR_NOT_FOUND) {
        ESP_LOGW(TAG, "OTA: %s", esp_err_to_name(e));
        if (screen && display_lock(500)) { ui_toast("Firmware update failed"); display_unlock(); }
    }
}

#ifdef DASH_BREAK_FETCH
#define DASH_PATH "/api/v1/dash-broken" /* rollback test build: never validates */
#else
#define DASH_PATH "/api/v1/dash"
#endif

static void net_task(void *arg)
{
    if (net_connect(15000) != ESP_OK) ESP_LOGW(TAG, "wifi connect failed; will retry");
    net_sntp(0);   /* start SNTP but don't wait: RTC time survives sleep, server ts covers a cold boot */
    int backoff = 0;
    int64_t next = 0, next_ota = -1;
    while (1) {
        int64_t now = esp_timer_get_time() / 1000;
        if (g_pihole_pause_req) {
            g_pihole_pause_req = false;
            char *resp = NULL;
            esp_err_t e = net_post("/api/v1/pihole/pause", "{\"seconds\":300}", &resp, 10000);
            free(resp);
            if (display_lock(500)) { ui_toast(e == ESP_OK ? "Pi-hole paused for 5 min" : "Pause failed"); display_unlock(); }
            next = 0; /* refresh right away */
        }
        if (g_qstart_id) {
            char req[48], *resp = NULL, msg[100] = "Could not reach the server";
            int qid = g_qstart_id;
            snprintf(req, sizeof(req), "{\"id\":%d}", qid);
            g_qstart_id = 0;
            net_post("/api/v1/printer/queue/start", req, &resp, 20000);
            cJSON *r = resp ? cJSON_Parse(resp) : NULL;   /* {"ok":..,"msg"|"error":..} also on 4xx/5xx */
            const cJSON *m = r ? cJSON_GetObjectItem(r, "msg") : NULL;
            if (!cJSON_IsString(m)) m = r ? cJSON_GetObjectItem(r, "error") : NULL;
            if (cJSON_IsString(m)) strlcpy(msg, m->valuestring, sizeof(msg));
            bool started = r && cJSON_IsTrue(cJSON_GetObjectItem(r, "ok"));
            cJSON_Delete(r);
            free(resp);
            if (display_lock(500)) {
                if (started) ui_queue_started(qid);
                ui_toast(msg);
                display_unlock();
            }
            next = 0;
        }
        if (g_dismiss_req) {
            g_dismiss_req = false;
            char *resp = NULL;
            if (net_post("/api/v1/alerts/dismiss", "{\"all\":true}", &resp, 10000) != ESP_OK && display_lock(500)) {
                ui_toast("Dismiss failed (offline?)");
                display_unlock();
            }
            free(resp);
            next = 0;
        }
        static bool slow;
        if (slow && s_inactive_ms < 3000) { slow = false; next = 0; }   /* touched again: fresh data now */
        if (now >= next) {
            if (!net_up()) net_connect(10000);
            char *body = NULL;
            esp_err_t e = net_up() ? net_get(DASH_PATH, &body, 10000) : ESP_ERR_INVALID_STATE;
            if (e == ESP_OK) {
                apply_dash(body);       /* first: on a cold boot this sets the clock from the server ts */
                cache_store(body);
                if (!s_first_live_ms) { s_first_live_ms = esp_timer_get_time() / 1000; dev_info(); }
                backoff = 0;
                if (next_ota < 0) next_ota = now + 20000;   /* first OTA check shortly after boot */
                slow = s_inactive_ms > IDLE_SLOW_MS;
                next = now + (slow && g_cfg.poll_s < 60 ? 60 : g_cfg.poll_s) * 1000;
            } else {
                g_last_fetch_failed = true; /* keep the last data, top bar shows offline */
                backoff = backoff ? (backoff * 2 > 300 ? 300 : backoff * 2) : 5;
                ESP_LOGW(TAG, "fetch failed (%s), retry in %ds", esp_err_to_name(e), backoff);
                next = now + backoff * 1000;
            }
            free(body);
        }
        if (g_ota_req || (next_ota > 0 && now >= next_ota && !ota_pending_verify())) {
            bool manual = g_ota_req;
            g_ota_req = false;
            next_ota = now + 6LL * 3600 * 1000;
            if (net_up()) try_ota(true, manual);
            else if (manual && display_lock(500)) { ui_toast("No Wi-Fi"); display_unlock(); }
        }
        static int64_t last_sntp;
        if (net_up() && !power_time_valid() && now - last_sntp > 30000) { last_sntp = now; net_sntp(0); }
        static int64_t last_roam;
        if (net_up() && now - last_roam > 180000) { last_roam = now; net_roam_check(); }
        vTaskDelay(pdMS_TO_TICKS(200));
    }
}

static char s_check_fw[32];

/* Silent CHECK: no panel, Wi-Fi briefly, ask /wake. Returns true if we should wake (page set). */
static bool do_check(char *page, size_t n, uint32_t *hint)
{
    int64_t t0 = esp_timer_get_time();
    *hint = 0;
    if (power_quiet_now()) { ESP_LOGI(TAG, "CHECK: quiet hours"); return false; }
    if (cfg_is_mock() || !cfg_has_wifi()) { ESP_LOGI(TAG, "CHECK: no server configured"); return false; }
    if (net_connect(6000) != ESP_OK) { ESP_LOGW(TAG, "CHECK: wifi failed"); return false; }
    char *body = NULL;
    bool wake = false;
    if (net_get("/api/v1/wake", &body, 8000) == ESP_OK) {
        cJSON *r = cJSON_Parse(body);
        if (r) {
            const cJSON *ids = cJSON_GetObjectItem(r, "ids");
            const cJSON *h = cJSON_GetObjectItem(r, "sleep_hint_s");
            const cJSON *fw = cJSON_GetObjectItem(r, "fw");
            strlcpy(s_check_fw, cJSON_IsString(fw) ? fw->valuestring : "", sizeof(s_check_fw));
            if (cJSON_IsNumber(h)) *hint = (uint32_t)h->valuedouble;
            if (cJSON_IsTrue(cJSON_GetObjectItem(r, "wake")) && power_any_new(ids)) {
                wake = true;
                const cJSON *p = cJSON_GetObjectItem(r, "page");
                strlcpy(page, cJSON_IsString(p) ? p->valuestring : "ambient", n);
                power_ack(ids);
            }
            cJSON_Delete(r);
        }
    }
    free(body);
    body = NULL;
    if (net_get("/api/v1/dash", &body, 8000) == ESP_OK) cache_store(body);   /* same TLS connection */
    free(body);
    ESP_LOGI(TAG, "CHECK done in %lld ms: wake=%d", (esp_timer_get_time() - t0) / 1000, wake);
    return wake;
}

/* cJSON builds hundreds of small nodes per /dash parse; they would all land in internal RAM (anything under
 * CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL does), so put them in PSRAM. Freed with plain free(). */
static void *psram_malloc(size_t n)
{
    void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : malloc(n);
}

void app_main(void)
{
    cJSON_Hooks hooks = {.malloc_fn = psram_malloc, .free_fn = free};
    cJSON_InitHooks(&hooks);
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }
    cfg_load();
    ota_boot_check();
    setenv("TZ", "IST-5:30", 1);
    tzset();
    wake_src_t w = power_wake_source();
    g_wake_name = power_wake_name(w);
    ESP_LOGI(TAG, "dash fw %s, wake: %s, url %s", esp_app_get_description()->version, g_wake_name,
             cfg_is_mock() ? "mock" : g_cfg.url);

    char page[16] = "ambient";
    if (w == WAKE_TIMER) {
        uint32_t hint;
        if (!do_check(page, sizeof(page), &hint)) {
            if (ota_is_newer(s_check_fw)) try_ota(false, false);   /* dark update; reboots into it on success */
            power_sleep(power_next_check_s(hint), false);
        }
        s_alert_wake = true; /* the first /dash applied opens the alerts overlay */
    }

    /* AWAKE */
    display_start();
    if (display_lock(-1)) {
        ui_create();
        ui_set_page(page);
        ui_tick();
        display_unlock();
    }
    if (cfg_is_mock()) apply_dash(mock_json_start);
    else if (cache_valid()) {
        apply_dash_ex(s_cache, false);
        s_cache_age = (int)(time(NULL) - s_cache_at);
        ESP_LOGI(TAG, "showing cached data from %d s ago", s_cache_age);
    } else ESP_LOGW(TAG, "no cached data (magic %08lx len %lu)", (unsigned long)s_cache_magic, (unsigned long)s_cache_len);
    if (display_lock(-1)) {                /* draw the whole first frame now, then light the panel */
        lv_refr_now(NULL);
        display_unlock();
    }
    vTaskDelay(pdMS_TO_TICKS(40));         /* one panel refresh from the frame buffer */
    board_backlight(true);
    s_awake_ms = esp_timer_get_time() / 1000;
    dev_info();
    ESP_LOGI(TAG, "AWAKE on '%s' after %lld ms, internal free %u KB", page, (long long)s_awake_ms,
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024));
    console_start();
    if (!cfg_is_mock() && cfg_has_wifi()) xTaskCreate(net_task, "net", 8192, NULL, 3, NULL);
    else if (cfg_has_wifi()) { net_connect(15000); net_sntp(5000); }

    int64_t last_diag = 0;
    bool pending = ota_pending_verify();
    if (pending) ESP_LOGW(TAG, "running a new firmware image: pending validation");
    while (1) {
        uint32_t inactive = 0;
        if (display_lock(200)) {
            ui_tick();
            if (g_two_finger_hold) { g_two_finger_hold = false; ui_toggle_diag(); }
            int64_t ms = esp_timer_get_time() / 1000;
            if (ui_diag_visible() && ms - last_diag > 1000) { last_diag = ms; ui_diag_refresh(); }
            inactive = lv_display_get_inactive_time(NULL);
            s_inactive_ms = inactive;
            display_unlock();
        }
        if (pending && !s_marked_valid && esp_timer_get_time() / 1000 > 180000) {
            ESP_LOGE(TAG, "new firmware never fetched data in 3 min: rolling back");
            esp_ota_mark_app_invalid_rollback_and_reboot();
        }
        if (pending && !s_marked_valid) g_sleep_req = false;   /* stay up until validated or rolled back */
        else if (g_sleep_req || inactive > (uint32_t)g_cfg.idle_s * 1000) {
            ESP_LOGI(TAG, "sleeping (%s)", g_sleep_req ? "requested" : "idle");
            power_sleep(power_next_check_s(0), true);
        }
        vTaskDelay(pdMS_TO_TICKS(250));
    }
}
