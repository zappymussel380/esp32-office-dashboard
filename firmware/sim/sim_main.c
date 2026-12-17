/* Render each page of the dashboard UI to raw RGB565 files from a /dash JSON document. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lvgl.h"
#include "ui.h"
#include "display.h"
#include "esp_timer.h"

volatile time_t g_last_fetch_ok;
volatile bool g_last_fetch_failed;
const char *g_wake_name = "power-on/reset";
static uint16_t s_fb[LCD_H_RES * LCD_V_RES];

static void flush(lv_display_t *d, const lv_area_t *a, uint8_t *px) { lv_display_flush_ready(d); }
static uint32_t tick(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

static void dump(const char *path)
{
    lv_refr_now(NULL);
    FILE *f = fopen(path, "wb");
    fwrite(s_fb, 2, LCD_H_RES * LCD_V_RES, f);
    fclose(f);
}

int main(int argc, char **argv)
{
    /* usage: sim dash.json outdir [overlay] */
    setenv("TZ", "IST-5:30", 1);
    tzset();
    lv_init();
    lv_tick_set_cb(tick);
    lv_display_t *d = lv_display_create(LCD_H_RES, LCD_V_RES);
    lv_display_set_buffers(d, s_fb, NULL, sizeof(s_fb), LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(d, flush);
    FILE *f = fopen(argv[1], "rb");
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = malloc(n + 1);
    fread(buf, 1, n, f);
    buf[n] = 0;
    fclose(f);
    cJSON *root = cJSON_Parse(buf);
    g_last_fetch_ok = time(NULL);
    lv_mem_monitor_t mon;
    lv_mem_monitor(&mon);
    size_t base = mon.total_size - mon.free_size;
    ui_create();
    ui_tick();
    lv_mem_monitor(&mon);
    printf("MEM after ui_create: %zu bytes\n", mon.total_size - mon.free_size - base);
    int64_t t0 = esp_timer_get_time();
    ui_update(root);
    lv_mem_monitor(&mon);
    printf("MEM after ui_update: %zu bytes (max %zu)\n", mon.total_size - mon.free_size - base, mon.max_used - base);
    printf("ui_update %lld us\n", (long long)(esp_timer_get_time() - t0));
    static const char *pages[] = {"ambient", "services", "storage", "media", "printer", "queue", "power", "claude"};
    char p[512];
    for (int i = 0; i < 8; i++) {
        ui_set_page(pages[i]);
        lv_obj_invalidate(lv_screen_active());
        t0 = esp_timer_get_time();
        snprintf(p, sizeof(p), "%s/%d_%s.rgb", argv[2], i, pages[i]);
        dump(p);
        printf("%s rendered in %lld us\n", pages[i], (long long)(esp_timer_get_time() - t0));
    }
    ui_set_page("ambient");
    ui_about_open();
    snprintf(p, sizeof(p), "%s/9_about.rgb", argv[2]);
    dump(p);
    ui_set_page("storage");
    ui_show_alerts();
    snprintf(p, sizeof(p), "%s/5_alerts.rgb", argv[2]);
    dump(p);
    return 0;
}
