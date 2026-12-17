#include "display.h"
#include <stdio.h>
#include <string.h>
#include "board.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_rgb.h"
#include "esp_lcd_touch_gt911.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mbedtls/base64.h"

static const char *TAG = "disp";
static esp_lcd_panel_handle_t s_panel;
static esp_lcd_touch_handle_t s_tp;
static lv_display_t *s_disp;
static SemaphoreHandle_t s_lock;
static TaskHandle_t s_task;
static volatile bool s_run;
static uint32_t s_last_flush_ms;
volatile bool g_two_finger_hold;

/* 20 lines = 32 KB of internal RAM (was 40 = 64 KB); full-screen redraws take 24 flushes instead of 12,
 * which is not visible on this mostly static UI. */
#define DRAW_BUF_LINES 20

static void flush_cb(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{
    int64_t t0 = esp_timer_get_time();
    /* The RGB driver copies into the PSRAM frame buffer synchronously, so the draw buffer is free again
     * on return. (No ISR callback: the lv_display_t now lives in PSRAM, which an IRAM-safe ISR must not touch.) */
    esp_lcd_panel_draw_bitmap(s_panel, a->x1, a->y1, a->x2 + 1, a->y2 + 1, px);
    s_last_flush_ms = (uint32_t)((esp_timer_get_time() - t0) / 1000);
    lv_display_flush_ready(d);
}

static uint32_t tick_cb(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

static void touch_read_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    static int64_t two_since;
    uint16_t x[5], y[5], s[5];
    uint8_t n = 0;
    esp_lcd_touch_read_data(s_tp);
    bool pressed = esp_lcd_touch_get_coordinates(s_tp, x, y, s, &n, 5);
    if (pressed && n > 0) {
        data->point.x = x[0];
        data->point.y = y[0];
        data->state = LV_INDEV_STATE_PRESSED;
    } else {
        data->state = LV_INDEV_STATE_RELEASED;
    }
    int64_t now = esp_timer_get_time();
    if (pressed && n >= 2) {
        if (!two_since) two_since = now;
        else if (two_since > 0 && now - two_since > 3000000) { g_two_finger_hold = true; two_since = -1; }
    } else {
        two_since = 0;
    }
}

static void lvgl_task(void *arg)
{
    while (s_run) {
        uint32_t wait = 33;
        if (xSemaphoreTakeRecursive(s_lock, portMAX_DELAY) == pdTRUE) {
            wait = lv_timer_handler();
            xSemaphoreGiveRecursive(s_lock);
        }
        if (wait < 5) wait = 5;
        if (wait > 100) wait = 100;
        vTaskDelay(pdMS_TO_TICKS(wait));
    }
    s_task = NULL;
    vTaskDelete(NULL);
}

bool display_lock(int timeout_ms)
{
    return s_lock && xSemaphoreTakeRecursive(s_lock, timeout_ms < 0 ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
}
void display_unlock(void) { xSemaphoreGiveRecursive(s_lock); }
unsigned display_stack_free(void) { return s_task ? (unsigned)uxTaskGetStackHighWaterMark(s_task) : 0; }

uint32_t display_last_flush_ms(void) { return s_last_flush_ms; }

esp_err_t display_start(void)
{
    ESP_ERROR_CHECK(board_i2c_init());
    board_touch_reset();

    esp_lcd_rgb_panel_config_t pc = {
        .clk_src = LCD_CLK_SRC_DEFAULT,
        .data_width = 16,
        .bits_per_pixel = 16,
        .num_fbs = 1,
        .bounce_buffer_size_px = LCD_H_RES * 10,
        .dma_burst_size = 64,
        .hsync_gpio_num = 46, .vsync_gpio_num = 3, .de_gpio_num = 5, .pclk_gpio_num = 7, .disp_gpio_num = -1,
        .data_gpio_nums = {14, 38, 18, 17, 10, 39, 0, 45, 48, 47, 21, 1, 2, 42, 41, 40},
        .timings = {
            .pclk_hz = 13 * 1000 * 1000,
            .h_res = LCD_H_RES, .v_res = LCD_V_RES,
            .hsync_pulse_width = 4, .hsync_back_porch = 8, .hsync_front_porch = 8,
            .vsync_pulse_width = 4, .vsync_back_porch = 8, .vsync_front_porch = 8,
            .flags.pclk_active_neg = 1,
        },
        .flags.fb_in_psram = 1,
    };
    ESP_ERROR_CHECK(esp_lcd_new_rgb_panel(&pc, &s_panel));
    ESP_ERROR_CHECK(esp_lcd_panel_reset(s_panel));
    ESP_ERROR_CHECK(esp_lcd_panel_init(s_panel));

    /* Touch */
    esp_lcd_panel_io_handle_t tio;
    esp_lcd_panel_io_i2c_config_t tcfg = ESP_LCD_TOUCH_IO_I2C_GT911_CONFIG();
    tcfg.scl_speed_hz = 400000;
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_i2c(board_i2c_bus(), &tcfg, &tio));
    esp_lcd_touch_config_t tc = {
        .x_max = LCD_H_RES, .y_max = LCD_V_RES,
        .rst_gpio_num = -1, .int_gpio_num = -1, /* reset is via CH422G; INT polled */
    };
    if (esp_lcd_touch_new_i2c_gt911(tio, &tc, &s_tp) != ESP_OK) {
        ESP_LOGE(TAG, "GT911 init failed; continuing without touch");
        s_tp = NULL;
    }

    /* LVGL */
    lv_init();
    lv_tick_set_cb(tick_cb);
    s_disp = lv_display_create(LCD_H_RES, LCD_V_RES);
    lv_display_set_color_format(s_disp, LV_COLOR_FORMAT_RGB565);
    size_t sz = LCD_H_RES * DRAW_BUF_LINES * 2;
    void *buf = heap_caps_malloc(sz, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    assert(buf);
    lv_display_set_buffers(s_disp, buf, NULL, sz, LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(s_disp, flush_cb);

    if (s_tp) {
        lv_indev_t *in = lv_indev_create();
        lv_indev_set_type(in, LV_INDEV_TYPE_POINTER);
        lv_indev_set_read_cb(in, touch_read_cb);
        lv_indev_set_display(in, s_disp);
    }

    s_lock = xSemaphoreCreateRecursiveMutex();
    s_run = true;
    xTaskCreatePinnedToCore(lvgl_task, "lvgl", 8192, NULL, 2, &s_task, 1);
    ESP_LOGI(TAG, "display up (pclk 13 MHz, bounce 10 lines, touch %s)", s_tp ? "ok" : "none");
    return ESP_OK;
}

void display_stop(void)
{
    if (!s_panel) return;
    s_run = false;
    for (int i = 0; i < 50 && s_task; i++) vTaskDelay(pdMS_TO_TICKS(10));
    esp_lcd_panel_del(s_panel); /* stops the RGB DMA */
    s_panel = NULL;
}

/* Frame buffer dump: records of (u16 run, u16 rgb565), little endian, base64 in 76-char lines. */
static void b64_out(const uint8_t *src, size_t n)
{
    unsigned char out[1100];
    size_t olen = 0;
    mbedtls_base64_encode(out, sizeof(out), &olen, src, n);
    for (size_t i = 0; i < olen; i += 76) {
        size_t l = olen - i < 76 ? olen - i : 76;
        fwrite(out + i, 1, l, stdout);
        fputc('\n', stdout);
    }
}

void display_shot(void)
{
    void *fb = NULL;
    if (!s_panel || esp_lcd_rgb_panel_get_frame_buffer(s_panel, 1, &fb) != ESP_OK) { printf("no panel\n"); return; }
    const uint16_t *p = fb;
    const size_t total = LCD_H_RES * LCD_V_RES;
    uint8_t chunk[768]; /* multiple of 3 and of 4 */
    size_t cl = 0;
    printf("-----SHOT BEGIN %d %d-----\n", LCD_H_RES, LCD_V_RES);
    size_t i = 0;
    while (i < total) {
        uint16_t px = p[i];
        uint16_t run = 1;
        while (i + run < total && p[i + run] == px && run < 0xFFFF) run++;
        chunk[cl++] = run & 0xFF; chunk[cl++] = run >> 8;
        chunk[cl++] = px & 0xFF;  chunk[cl++] = px >> 8;
        i += run;
        if (cl == sizeof(chunk)) { b64_out(chunk, cl); cl = 0; }
    }
    if (cl) b64_out(chunk, cl);
    printf("-----SHOT END-----\n");
    fflush(stdout);
}
