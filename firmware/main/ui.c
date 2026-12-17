#include <stdint.h>
#include "ui.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "lvgl.h"
#include "board.h"
#include "display.h"
#include "net.h"
#include "power.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "ota.h"

volatile bool g_sleep_req, g_pihole_pause_req, g_ota_req, g_dismiss_req;
volatile int g_qstart_id;

/* example.com / example.com dark tokens (--bg, --surface, --line, --text, --muted, --faint, --accent) */
/* The panel is RGB565: only greys whose 8-bit value is a multiple of 8 are neutral (others tint green or
 * magenta) and LVGL does not dither, so surfaces are flat neutral greys; depth comes from layering,
 * hairline borders, a top-edge sheen and coloured glows rather than gradients. */
#define C_BG      lv_color_hex(0x000000)
#define C_CARD    lv_color_hex(0x101010)
#define C_RAISED  lv_color_hex(0x181818)
#define C_LINE    lv_color_hex(0x282828)
#define C_TEXT    lv_color_hex(0xEEEEEE)
#define C_MUTED   lv_color_hex(0x9A9A9A)
#define C_FAINT   lv_color_hex(0x555555)
#define C_ACCENT  lv_color_hex(0xFF5555)
#define C_DATA    lv_color_hex(0xC8C8C8)   /* bars, sparklines: plain data, not state */
#define C_GREEN   lv_color_hex(0x3ECF6E)
#define C_AMBER   lv_color_hex(0xF0A020)
#define C_RED     lv_color_hex(0xFF5555)
#define C_BLUE    lv_color_hex(0x5AA9F0)
#define C_PURPLE  lv_color_hex(0xB07CE0)
/* Data hues. Each one means one thing everywhere:
 *   green/amber/red  gauge state (headroom / getting close / problem)
 *   blue             something in flight (download, playback, print) and water/network data
 *   warm/cool        temperatures (forecast highs warm, lows cool)
 *   coral            Claude spend, as that chart's own series colour */
#define C_WARM    lv_color_hex(0xF58A4C)
#define C_COOL    lv_color_hex(0x7CC0F8)
#define C_CORAL   lv_color_hex(0xD97757)
/* Page identity: each page has its own hue for its nav tab, card tint, card border and card labels,
 * so you know where you are at a glance. It never colours data. */
static const uint32_t PAGE_HUE[] = {0x4FB3FF, 0x2EC4B6, 0x9B7CFF, 0xE45FD0, 0xFF8A3D, 0xFF8A3D, 0x7A86FF, 0xE07A5F};
static lv_color_t s_hue;          /* hue of the page being built */
static bool s_hue_on;
#define C_WHITE   lv_color_hex(0xFFFFFF)
#define C_BLACK   lv_color_hex(0x000000)

extern const lv_font_t inter_12, inter_14, inter_16, inter_20, inter_28, inter_44, inter_96;
extern const lv_image_dsc_t img_a1;
#define F_KICK (&inter_12)
#define F_SMALL (&inter_14)
#define F_BODY (&inter_16)
#define F_H3 (&inter_20)
#define F_H2 (&inter_28)
#define F_H1 (&inter_44)

#define TOPBAR_H 40
#define NAV_H 56
#define PAGE_H (LCD_V_RES - TOPBAR_H - NAV_H) /* 384 */
#define M 14                                  /* page margin + gutter */
#define PAD 14                                /* card padding */
#define NPAGES 8

/* ---------- helpers ---------- */
static void set_txt(lv_obj_t *l, const char *s)
{
    const char *cur = lv_label_get_text(l);
    if (!cur || strcmp(cur, s)) lv_label_set_text(l, s);
}
static void set_col(lv_obj_t *o, lv_color_t c)
{
    if (!lv_color_eq(lv_obj_get_style_text_color(o, 0), c)) lv_obj_set_style_text_color(o, c, 0);
}
static void set_bg(lv_obj_t *o, lv_color_t c)
{
    if (!lv_color_eq(lv_obj_get_style_bg_color(o, 0), c)) lv_obj_set_style_bg_color(o, c, 0);
}
static void show(lv_obj_t *o, bool v)
{
    bool hidden = lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN);
    if (v && hidden) lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
    else if (!v && !hidden) lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
}
static lv_obj_t *box(lv_obj_t *p, int x, int y, int w, int h)
{
    lv_obj_t *o = lv_obj_create(p);
    lv_obj_remove_style_all(o);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
    return o;
}
static lv_obj_t *rect(lv_obj_t *p, int x, int y, int w, int h, lv_color_t c, int r)
{
    lv_obj_t *o = box(p, x, y, w, h);
    lv_obj_set_style_bg_color(o, c, 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(o, r, 0);
    return o;
}
static lv_obj_t *lbl(lv_obj_t *p, const lv_font_t *f, lv_color_t c, int x, int y, const char *txt)
{
    lv_obj_t *l = lv_label_create(p);
    lv_obj_set_style_text_font(l, f, 0);
    lv_obj_set_style_text_color(l, c, 0);
    lv_obj_set_pos(l, x, y);
    lv_label_set_text(l, txt);
    return l;
}
static lv_obj_t *lbl_w(lv_obj_t *p, const lv_font_t *f, lv_color_t c, int x, int y, int w, const char *txt)
{
    lv_obj_t *l = lbl(p, f, c, x, y, txt);
    lv_obj_set_size(l, w, lv_font_get_line_height(f));
    lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
    return l;
}
/* Small uppercase section label with tracking, like the sites' eyebrow text. */
static lv_obj_t *kicker(lv_obj_t *p, int x, int y, const char *txt)
{
    return lbl(p, F_SMALL, s_hue_on ? lv_color_mix(s_hue, C_TEXT, 215) : C_MUTED, x, y, txt);
}
/* Raised card: top-lit gradient, hairline border, soft drop shadow and a 1 px sheen on the top edge. */
static lv_obj_t *card(lv_obj_t *p, int x, int y, int w, int h)
{
    lv_obj_t *o = box(p, x, y, w, h);
    lv_obj_set_style_bg_color(o, s_hue_on ? lv_color_mix(s_hue, C_CARD, 26) : C_CARD, 0);   /* ~10% tint */
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(o, 14, 0);
    lv_obj_set_style_border_color(o, s_hue_on ? lv_color_mix(s_hue, C_LINE, 100) : C_LINE, 0);
    lv_obj_set_style_border_width(o, 1, 0);
    lv_obj_set_style_shadow_color(o, C_BLACK, 0);
    lv_obj_set_style_shadow_width(o, 22, 0);
    lv_obj_set_style_shadow_offset_y(o, 8, 0);
    lv_obj_set_style_shadow_opa(o, LV_OPA_80, 0);
    lv_obj_set_style_pad_all(o, PAD, 0);
    lv_obj_t *sheen = rect(o, 16 - PAD, 1 - PAD, w - 32, 1, s_hue_on ? s_hue : C_WHITE, 0);
    lv_obj_set_style_bg_opa(sheen, s_hue_on ? 90 : 34, 0);
    lv_obj_add_flag(sheen, LV_OBJ_FLAG_IGNORE_LAYOUT);
    return o;
}
static void glow(lv_obj_t *o, lv_color_t c, int w, lv_opa_t opa)
{
    lv_obj_set_style_shadow_color(o, c, 0);
    lv_obj_set_style_shadow_width(o, w, 0);
    lv_obj_set_style_shadow_opa(o, opa, 0);
    lv_obj_set_style_shadow_offset_y(o, 0, 0);
}
/* Status pill: tinted fill + border in the status colour, coloured dot and text. */
typedef struct { lv_obj_t *o, *dot, *l; } pill_t;
static pill_t pill(lv_obj_t *p, int x, int y, const lv_font_t *f, const char *txt)
{
    pill_t r;
    r.o = box(p, x, y, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_radius(r.o, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(r.o, 36, 0);
    lv_obj_set_style_border_width(r.o, 1, 0);
    lv_obj_set_style_border_opa(r.o, 110, 0);
    lv_obj_set_style_pad_hor(r.o, 10, 0);
    lv_obj_set_style_pad_ver(r.o, 3, 0);
    lv_obj_set_style_pad_column(r.o, 6, 0);
    lv_obj_set_flex_flow(r.o, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r.o, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    r.dot = rect(r.o, 0, 0, 7, 7, C_MUTED, LV_RADIUS_CIRCLE);
    r.l = lv_label_create(r.o);
    lv_obj_set_style_text_font(r.l, f, 0);
    lv_label_set_text(r.l, txt);
    return r;
}
static void pill_set(pill_t *p, const char *txt, lv_color_t c)
{
    set_txt(p->l, txt);
    set_col(p->l, c);
    set_bg(p->o, c);
    set_bg(p->dot, c);
    if (!lv_color_eq(lv_obj_get_style_border_color(p->o, 0), c)) lv_obj_set_style_border_color(p->o, c, 0);
}
static lv_obj_t *hbar(lv_obj_t *p, int x, int y, int w, int h)
{
    lv_obj_t *b = lv_bar_create(p);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_size(b, w, h);
    lv_bar_set_range(b, 0, 100);
    lv_obj_set_style_bg_color(b, C_LINE, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(b, h / 2, 0);
    lv_obj_set_style_radius(b, h / 2, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(b, C_ACCENT, LV_PART_INDICATOR);
    lv_obj_set_style_anim_duration(b, 0, 0);
    return b;
}
static void bar_set(lv_obj_t *b, int v, lv_color_t c)
{
    if (v < 0) v = 0;
    if (v > 100) v = 100;
    if (lv_bar_get_value(b) != v) lv_bar_set_value(b, v, LV_ANIM_OFF);
    if (!lv_color_eq(lv_obj_get_style_bg_color(b, LV_PART_INDICATOR), c)) lv_obj_set_style_bg_color(b, c, LV_PART_INDICATOR);
}

static double jnum(const cJSON *o, const char *k, double def)
{
    const cJSON *v = cJSON_GetObjectItem(o, k);
    return cJSON_IsNumber(v) ? v->valuedouble : def;
}
static bool jhas(const cJSON *o, const char *k) { return cJSON_IsNumber(cJSON_GetObjectItem(o, k)); }
static const char *jstr(const cJSON *o, const char *k, const char *def)
{
    const cJSON *v = cJSON_GetObjectItem(o, k);
    return cJSON_IsString(v) ? v->valuestring : def;
}
static bool jbool(const cJSON *o, const char *k, bool def)
{
    const cJSON *v = cJSON_GetObjectItem(o, k);
    return cJSON_IsBool(v) ? cJSON_IsTrue(v) : def;
}
static uint32_t jhash(const cJSON *o)
{
    if (!o) return 0;
    char *s = cJSON_PrintUnformatted(o);
    uint32_t h = 2166136261u;
    for (char *p = s; p && *p; p++) { h ^= (uint8_t)*p; h *= 16777619u; }
    cJSON_free(s);
    return h;
}
static void hhmm(time_t t, char *out, size_t n)
{
    struct tm tm;
    localtime_r(&t, &tm);
    strftime(out, n, "%H:%M", &tm);
}
/* Fresh = present, ok, and younger than max_age. Otherwise writes "stale since HH:MM" / "no data". */
static bool fresh(const cJSON *sec, int max_age, char *why, size_t n)
{
    if (!sec) { snprintf(why, n, "no data"); return false; }
    double ts = jnum(sec, "ts", 0);
    bool ok = jbool(sec, "ok", false);
    time_t now = time(NULL);
    bool too_old = power_time_valid() && ts > 0 && now - (time_t)ts > max_age;
    if (ok && !too_old) { why[0] = 0; return true; }
    if (ts <= 0) { snprintf(why, n, "no data"); return false; }
    char t[8];
    hhmm((time_t)ts, t, sizeof(t));
    snprintf(why, n, "stale since %s", t);
    return false;
}
static void fmt_rs(double v, bool decimals, char *out, size_t n)
{
    long whole = (long)fabs(decimals ? v : round(v));
    int paise = (int)lround(fabs(v) * 100) % 100;
    char w[24];
    if (whole >= 1000) snprintf(w, sizeof(w), "%ld,%03ld", whole / 1000, whole % 1000);
    else snprintf(w, sizeof(w), "%ld", whole);
    if (decimals) snprintf(out, n, "%s₹%s.%02d", v < 0 ? "-" : "", w, paise);
    else snprintf(out, n, "%s₹%s", v < 0 ? "-" : "", w);
}
static void fmt_int(long v, char *out, size_t n)
{
    if (v >= 1000000) snprintf(out, n, "%ld,%03ld,%03ld", v / 1000000, (v / 1000) % 1000, v % 1000);
    else if (v >= 1000) snprintf(out, n, "%ld,%03ld", v / 1000, v % 1000);
    else snprintf(out, n, "%ld", v);
}
static lv_color_t temp_color(double t) { return t < 16 ? C_COOL : (t >= 28 ? C_WARM : C_TEXT); }
static lv_color_t bal_color(double b) { return b <= 0 ? C_RED : (b <= 100 ? C_AMBER : C_TEXT); }
static lv_color_t aqi_color(int a)
{
    if (a <= 50) return C_GREEN;
    if (a <= 100) return lv_color_hex(0xE0C800);
    if (a <= 150) return C_AMBER;
    if (a <= 200) return C_RED;
    return C_PURPLE;
}
static const char *aqi_text(int a)
{
    if (a <= 50) return "Good";
    if (a <= 100) return "Moderate";
    if (a <= 150) return "Unhealthy for some";
    if (a <= 200) return "Unhealthy";
    if (a <= 300) return "Very unhealthy";
    return "Hazardous";
}
static const char *wmo_text(int c, bool brief)
{
    if (c == 0) return "Clear";
    if (c <= 2) return brief ? "Fair" : "Partly cloudy";
    if (c == 3) return brief ? "Cloudy" : "Overcast";
    if (c == 45 || c == 48) return "Fog";
    if (c >= 51 && c <= 57) return "Drizzle";
    if (c >= 61 && c <= 67) return "Rain";
    if (c >= 71 && c <= 77) return "Snow";
    if (c >= 80 && c <= 82) return "Showers";
    if (c >= 95) return brief ? "Storm" : "Thunderstorm";
    return "-";
}
static void fmt_dur(int s, char *out, size_t n)
{
    if (s < 0) s = 0;
    if (s >= 3600) snprintf(out, n, "%dh %02dm", s / 3600, (s % 3600) / 60);
    else snprintf(out, n, "%dm", s / 60);
}
static lv_color_t health_color(const char *h)
{
    if (!strcmp(h, "healthy") || !strcmp(h, "running")) return C_GREEN;
    if (!strcmp(h, "starting") || !strcmp(h, "nohc")) return C_AMBER;
    if (!strcmp(h, "unhealthy") || !strcmp(h, "exited") || !strcmp(h, "restarting") || !strcmp(h, "dead") ||
        !strcmp(h, "paused") || !strcmp(h, "bad"))
        return C_RED;
    return C_AMBER;
}
static lv_color_t level_color(double v, double warn, double crit)
{
    return v >= crit ? C_RED : (v >= warn ? C_AMBER : C_GREEN);   /* gauge: healthy / close / problem */
}

/* ---------- weather glyphs (drawn: the fonts have no weather icons) ---------- */
static lv_obj_t *circ(lv_obj_t *p, int cx, int cy, int d, lv_color_t c)
{
    return rect(p, cx - d / 2, cy - d / 2, d, d, c, LV_RADIUS_CIRCLE);
}
static void cloud(lv_obj_t *p, int s, int ox, int oy, lv_color_t c)
{
    circ(p, ox + s * 34 / 100, oy + s * 58 / 100, s * 36 / 100, c);
    circ(p, ox + s * 58 / 100, oy + s * 48 / 100, s * 48 / 100, c);
    rect(p, ox + s * 14 / 100, oy + s * 58 / 100, s * 74 / 100, s * 22 / 100, c, s * 11 / 100);
}
static void wx_icon(lv_obj_t *p, int s, int code, bool night)
{
    lv_obj_clean(p);
    lv_color_t sunc = lv_color_hex(0xF5B83D), moonc = lv_color_hex(0xDADCE8);
    lv_color_t cl = lv_color_hex(0xC9CCD2), dark = lv_color_hex(0x8C9098);
    bool clear = code == 0, partly = code == 1 || code == 2, overcast = code == 3;
    bool fog = code == 45 || code == 48, snow = code >= 71 && code <= 77, storm = code >= 95;
    bool wet = (code >= 51 && code <= 67) || (code >= 80 && code <= 82) || storm;
    if (clear || partly) {
        int d = clear ? s * 56 / 100 : s * 44 / 100;
        int cx = clear ? s / 2 : s * 38 / 100, cy = clear ? s / 2 : s * 34 / 100;
        circ(p, cx, cy, d, night ? moonc : sunc);
        if (night) {
            lv_obj_t *cut = circ(p, cx + d / 3, cy - d / 4, d * 80 / 100, C_CARD);
            (void)cut;
        }
    }
    if (fog) {
        for (int i = 0; i < 3; i++) rect(p, s * (10 + 6 * (i % 2)) / 100, s * (32 + 16 * i) / 100, s * 74 / 100, s * 8 / 100, dark, s / 20);
        return;
    }
    if (!clear) cloud(p, s, 0, partly ? s / 10 : -s / 12, (overcast || wet || storm) ? (storm ? dark : cl) : cl);
    if (wet && !snow)
        for (int i = 0; i < 3; i++) rect(p, s * (30 + 18 * i) / 100, s * 80 / 100, LV_MAX(2, s / 18), s * 16 / 100, C_BLUE, 2);
    if (snow)
        for (int i = 0; i < 3; i++) circ(p, s * (32 + 18 * i) / 100, s * 88 / 100, LV_MAX(3, s / 10), C_WHITE);
    if (storm) rect(p, s * 46 / 100, s * 72 / 100, LV_MAX(3, s / 12), s * 24 / 100, sunc, 1);
}

/* ---------- widgets ---------- */
static lv_obj_t *s_tiles[NPAGES];
static int s_page = -1;
static const char *s_page_names[NPAGES] = {"ambient", "services", "storage", "media", "printer", "queue", "power", "claude"};
static lv_obj_t *s_nav[NPAGES], *s_nav_hl[NPAGES], *s_nav_l[NPAGES], *s_nav_ico[NPAGES][4];
static lv_point_precise_t s_spark_pts[3][2];   /* lv_line keeps a pointer to its points */
static int s_nav_ico_n[NPAGES];
static lv_obj_t *s_tb_time, *s_tb_wifi, *s_tb_alert, *s_tb_status, *s_tb_alert_n, *s_tb_alert_dot, *s_tb_ota, *s_tb_ota_l;
/* today */
static lv_obj_t *a_clock, *a_day, *a_date, *a_sun, *a_temp, *a_cond, *a_hilo, *a_lo, *a_hum, *a_wx_icon, *a_wx_stale;
static pill_t a_aqi;
static lv_obj_t *a_hr_col[5], *a_hr_t[5], *a_hr_v[5], *a_hr_r[5], *a_hr_ico[5];
static lv_obj_t *a_jf_list, *a_jf_more, *a_jf_none;
static uint32_t a_jf_hash, a_hr_hash;
static int a_wx_code = -99, a_wx_night = -1;
/* services */
static pill_t h_ph_pill, h_wan_pill;
static lv_obj_t *h_ph_q, *h_ph_b, *h_ph_cl, *h_ph_chart, *h_wan_ms, *h_svc_stale, *h_ok_box, *h_ok_sub, *h_bad, *h_health_sum;
static uint32_t h_health_hash;
static lv_chart_series_t *h_ph_ser;
/* storage */
static lv_obj_t *h_vit_v[4], *h_vit_s[4], *h_vit_bar[3], *h_drives, *h_arrays, *h_host_stale, *h_space;
static uint32_t h_space_hash;
static uint32_t h_drv_hash, h_arr_hash;
/* printer */
static lv_obj_t *p_name, *p_model, *p_hms, *p_hms_l, *p_state, *p_job, *p_bar, *p_pct, *p_layer, *p_rem, *p_noz, *p_noz_t,
    *p_bed, *p_bed_t, *p_stale, *p_ams, *p_ams_leg, *p_ams_none;
static uint32_t p_fil_hash;
/* queue */
static lv_obj_t *q_list, *q_none, *q_more, *q_sum, *s_confirm_t, *s_confirm_s;
static uint32_t q_hash;
static int s_confirm_id;
static char s_printer_name[40] = "the printer";
static pill_t p_pill;
/* power */
static lv_obj_t *w_watts, *w_today, *w_today_rs, *w_month, *w_month_rs, *w_stale;
static pill_t w_pill;
static lv_obj_t *m_label[2], *m_bal[2], *m_days[2], *m_yday[2], *m_upd[2], *m_bar[2];
/* overlays */
static lv_obj_t *s_diag, *s_diag_l, *s_toast, *s_scrim, *s_about, *s_about_up, *s_about_net, *s_about_sys;
static lv_obj_t *s_alerts, *s_alerts_list, *s_alerts_btn;
static uint32_t s_alert_hash;
static int s_alert_count;
static int64_t s_toast_until;

static void bar_long_press(lv_event_t *e) { g_sleep_req = true; }
static lv_obj_t *s_confirm;
static void overlays_close(void)
{
    show(s_about, false);
    show(s_confirm, false);
    show(s_alerts, false);
    show(s_diag, false);
    show(s_scrim, false);
}
static void scrim_clicked(lv_event_t *e) { overlays_close(); }
static void alerts_open(lv_event_t *e)
{
    if (!s_alert_count) return;
    show(s_scrim, true);
    show(s_alerts, true);
}
static void alerts_dismiss(lv_event_t *e)
{
    lv_event_stop_bubbling(e);
    g_dismiss_req = true;
    overlays_close();
    ui_toast("Alerts dismissed");
}
static void about_refresh(void);
static void about_clicked(lv_event_t *e)
{
    about_refresh();
    show(s_scrim, true);
    show(s_about, true);
}
static void ota_clicked(lv_event_t *e)
{
    g_ota_req = true;
    ui_toast("Checking for a firmware update...");
}
static void confirm_close(lv_event_t *e)
{
    lv_event_stop_bubbling(e);
    s_confirm_id = 0;
    overlays_close();
}
static void confirm_start(lv_event_t *e)
{
    lv_event_stop_bubbling(e);
    if (s_confirm_id) g_qstart_id = s_confirm_id;
    s_confirm_id = 0;
    overlays_close();
    ui_toast("Sending the job to the printer...");
}
static void queue_start_clicked(lv_event_t *e)
{
    lv_obj_t *row = lv_event_get_user_data(e);
    s_confirm_id = (int)(intptr_t)lv_obj_get_user_data(row);
    lv_obj_t *name = lv_obj_get_child(row, 1);
    char b[200];
    snprintf(b, sizeof(b), "Start \"%s\"?", lv_label_get_text(name));
    set_txt(s_confirm_t, b);
    snprintf(b, sizeof(b), "It prints on %s right away. Check the build plate is clear and the right plate is fitted.", s_printer_name);
    set_txt(s_confirm_s, b);
    show(s_scrim, true);
    show(s_confirm, true);
}
static void show_page(int idx)
{
    if (idx == s_page) return;
    s_page = idx;
    for (int i = 0; i < NPAGES; i++) {
        bool on = i == idx;
        show(s_tiles[i], on);
        show(s_nav_hl[i], on);
        lv_color_t hue = lv_color_hex(PAGE_HUE[i]);
        lv_color_t c = on ? hue : C_MUTED;
        if (on) {
            lv_obj_set_style_bg_color(s_nav_hl[i], hue, 0);
            lv_obj_set_style_border_color(s_nav_hl[i], hue, 0);
        }
        set_col(s_nav_l[i], on ? C_TEXT : C_MUTED);
        for (int k = 0; k < s_nav_ico_n[i]; k++) {
            if (lv_obj_check_type(s_nav_ico[i][k], &lv_label_class)) set_col(s_nav_ico[i][k], c);
            else if (lv_obj_check_type(s_nav_ico[i][k], &lv_line_class)) lv_obj_set_style_line_color(s_nav_ico[i][k], c, 0);
            else set_bg(s_nav_ico[i][k], c);
        }
    }
    show(s_tb_time, idx != 0);   /* Today already shows a big clock */
}
static void nav_pressed(lv_event_t *e) { show_page((int)(intptr_t)lv_event_get_user_data(e)); }

static void build_topbar(lv_obj_t *scr)
{
    lv_obj_t *bar = box(scr, 0, 0, LCD_H_RES, TOPBAR_H);
    lv_obj_add_flag(bar, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(bar, bar_long_press, LV_EVENT_LONG_PRESSED, NULL);
    /* hairline: accent fading into the line colour, like the sites' section rule */
    rect(bar, 0, TOPBAR_H - 1, LCD_H_RES, 1, C_LINE, 0);
    s_tb_time = lbl(bar, F_H3, C_TEXT, M + 2, 8, "--:--");
    s_tb_status = lbl(bar, F_SMALL, C_AMBER, 96, 12, "");
    s_tb_wifi = lbl_w(bar, F_SMALL, C_MUTED, 404, 12, 136, LV_SYMBOL_WIFI " --");
    lv_obj_t *info = box(bar, 550, 6, 36, 28);              /* About */
    lv_obj_add_flag(info, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(info, 6);
    lv_obj_add_event_cb(info, about_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_set_style_radius(info, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(info, C_FAINT, 0);
    lv_obj_set_style_bg_opa(info, 30, 0);
    lv_obj_set_style_border_color(info, C_LINE, 0);
    lv_obj_set_style_border_width(info, 1, 0);
    lv_obj_set_style_bg_color(info, C_ACCENT, LV_STATE_PRESSED);
    lv_obj_center(lbl(info, F_BODY, C_MUTED, 0, 0, "i"));
    lv_obj_set_style_text_align(s_tb_wifi, LV_TEXT_ALIGN_RIGHT, 0);
    /* firmware update: tap to check now; turns accent when a newer version is published */
    s_tb_ota = box(bar, 594, 6, 36, 28);
    lv_obj_add_flag(s_tb_ota, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(s_tb_ota, 6);
    lv_obj_add_event_cb(s_tb_ota, ota_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_set_style_radius(s_tb_ota, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_tb_ota, C_FAINT, 0);
    lv_obj_set_style_bg_opa(s_tb_ota, 30, 0);
    lv_obj_set_style_border_color(s_tb_ota, C_LINE, 0);
    lv_obj_set_style_border_width(s_tb_ota, 1, 0);
    lv_obj_set_style_bg_color(s_tb_ota, C_ACCENT, LV_STATE_PRESSED);
    s_tb_ota_l = lbl(s_tb_ota, &lv_font_montserrat_16, C_MUTED, 0, 0, LV_SYMBOL_DOWNLOAD);
    lv_obj_center(s_tb_ota_l);
    s_tb_alert = box(bar, 640, 6, 112, 28);              /* tappable: dot + "N alerts" */
    lv_obj_add_flag(s_tb_alert, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(s_tb_alert, 8);
    lv_obj_add_event_cb(s_tb_alert, alerts_open, LV_EVENT_CLICKED, NULL);
    lv_obj_set_style_radius(s_tb_alert, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_tb_alert, C_RED, 0);
    lv_obj_set_style_bg_opa(s_tb_alert, 40, 0);
    lv_obj_set_style_border_color(s_tb_alert, C_RED, 0);
    lv_obj_set_style_border_opa(s_tb_alert, 120, 0);
    lv_obj_set_style_border_width(s_tb_alert, 1, 0);
    s_tb_alert_dot = rect(s_tb_alert, 12, 10, 8, 8, C_RED, LV_RADIUS_CIRCLE);
    glow(s_tb_alert_dot, C_RED, 10, LV_OPA_70);
    s_tb_alert_n = lbl(s_tb_alert, F_SMALL, C_TEXT, 28, 5, "");
    show(s_tb_alert, false);
    /* No battery indicator: the board does not expose battery voltage (PROJECT.md 7a). */
    lbl(bar, &lv_font_montserrat_16, C_FAINT, 766, 11, LV_SYMBOL_POWER);
}

/* ---- Today: clock, weather, Jellyfin ---- */
static void build_ambient(lv_obj_t *t)
{
    a_day = kicker(t, M + 4, 16, "");
    a_clock = lbl(t, &inter_96, C_TEXT, M - 2, 36, "--:--");
    lv_obj_set_style_text_letter_space(a_clock, -2, 0);
    a_date = lbl(t, F_H3, C_MUTED, M + 4, 154, "");
    a_sun = lbl(t, F_SMALL, C_FAINT, M + 4, 186, "");

    lv_obj_t *wx = card(t, 400, M, 386, 200);
    kicker(wx, 0, 0, "Guwahati");
    a_wx_stale = lbl(wx, F_KICK, C_RED, 200, 0, "");
    a_wx_icon = box(wx, 0, 28, 84, 84);
    a_temp = lbl(wx, F_H1, C_TEXT, 100, 30, "--");
    a_cond = lbl_w(wx, F_BODY, C_TEXT, 100, 84, 254, "");
    a_hilo = lbl(wx, F_SMALL, C_WARM, 230, 46, "");
    a_lo = lbl(wx, F_SMALL, C_COOL, 290, 46, "");
    a_hum = lbl(wx, F_SMALL, C_MUTED, 0, 122, "");
    a_aqi = pill(wx, 0, 144, F_SMALL, "AQI --");

    /* hourly outlook */
    lv_obj_t *hr = card(t, M, 226, 372, 144);
    kicker(hr, 0, 0, "Next hours");
    for (int i = 0; i < 5; i++) {
        a_hr_col[i] = box(hr, i * 69, 22, 66, 94);
        a_hr_t[i] = lbl_w(a_hr_col[i], F_KICK, C_MUTED, 0, 0, 66, "");
        lv_obj_set_style_text_align(a_hr_t[i], LV_TEXT_ALIGN_CENTER, 0);
        a_hr_ico[i] = box(a_hr_col[i], 17, 18, 32, 32);
        a_hr_v[i] = lbl_w(a_hr_col[i], F_H3, C_TEXT, 0, 52, 66, "");
        lv_obj_set_style_text_align(a_hr_v[i], LV_TEXT_ALIGN_CENTER, 0);
        a_hr_r[i] = lbl_w(a_hr_col[i], F_KICK, C_BLUE, 0, 78, 66, "");
        lv_obj_set_style_text_align(a_hr_r[i], LV_TEXT_ALIGN_CENTER, 0);
    }

    /* now playing */
    lv_obj_t *jf = card(t, 400, 226, 386, 144);
    kicker(jf, 0, 0, "Now playing");
    a_jf_more = lbl(jf, F_KICK, C_MUTED, 300, 0, "");
    a_jf_none = lbl(jf, F_BODY, C_FAINT, 0, 48, "Nothing playing right now");
    a_jf_list = box(jf, 0, 24, 358, 92);
    lv_obj_set_flex_flow(a_jf_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(a_jf_list, 10, 0);
}

static const lv_color_t s_avatar[] = {LV_COLOR_MAKE(0xFF, 0x55, 0x55), LV_COLOR_MAKE(0x5A, 0xA9, 0xF0),
                                      LV_COLOR_MAKE(0x3E, 0xCF, 0x6E), LV_COLOR_MAKE(0xB0, 0x7C, 0xE0),
                                      LV_COLOR_MAKE(0xF0, 0xA0, 0x20)};
static void jf_row(lv_obj_t *list, const cJSON *s)
{
    lv_obj_t *r = box(list, 0, 0, 358, 41);
    const char *user = jstr(s, "user", "?");
    uint32_t h = 0;
    for (const char *p = user; *p; p++) h = h * 31 + (uint8_t)*p;
    lv_color_t c = s_avatar[h % 5];
    lv_obj_t *av = rect(r, 0, 2, 34, 34, c, LV_RADIUS_CIRCLE);
    lv_obj_set_style_bg_opa(av, 60, 0);
    lv_obj_set_style_border_color(av, c, 0);
    lv_obj_set_style_border_width(av, 1, 0);
    char ini[2] = {(char)((user[0] >= 'a' && user[0] <= 'z') ? user[0] - 32 : user[0]), 0};
    lv_obj_t *il = lbl(av, F_BODY, c, 0, 0, ini);
    lv_obj_center(il);
    bool paused = jbool(s, "paused", false);
    char b[96];
    lbl_w(r, F_BODY, C_TEXT, 46, 0, 230, jstr(s, "title", "?"));
    snprintf(b, sizeof(b), "%s  ·  %s", user, jstr(s, "sub", ""));
    lbl_w(r, F_KICK, C_MUTED, 46, 21, 230, b);
    snprintf(b, sizeof(b), "%s%d%%", paused ? "paused  " : "", (int)jnum(s, "pct", 0));
    lv_obj_t *pl = lbl_w(r, F_KICK, paused ? C_AMBER : C_MUTED, 280, 3, 78, b);
    lv_obj_set_style_text_align(pl, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_t *pb = hbar(r, 288, 24, 70, 4);
    bar_set(pb, (int)jnum(s, "pct", 0), paused ? C_AMBER : C_BLUE);
}

/* ---- Services: tortuga vitals, health (only what is broken), Pi-hole + internet ---- */
static void build_services(lv_obj_t *t)
{
    static const char *vk[4] = {"Tortuga CPU", "Memory", "CPU temperature", "Uptime"};
    for (int i = 0; i < 4; i++) {
        lv_obj_t *c = card(t, M + i * 196, M, 184, 84);
        kicker(c, 0, 0, vk[i]);
        h_vit_v[i] = lbl(c, F_H2, C_TEXT, 0, 18, "--");
        h_vit_s[i] = lbl(c, F_KICK, C_MUTED, 96, 30, "");
        if (i < 3) h_vit_bar[i] = hbar(c, 0, 52, 156, 4);
        if (i == 0) h_host_stale = lbl(c, F_KICK, C_RED, 120, 0, "");
    }

    lv_obj_t *c = card(t, M, 110, 466, 260);
    kicker(c, 0, 0, "Health");
    h_health_sum = lbl(c, F_KICK, C_MUTED, 0, 0, "");
    lv_obj_align(h_health_sum, LV_ALIGN_TOP_RIGHT, 0, 0);
    h_svc_stale = lbl(c, F_KICK, C_RED, 70, 0, "");
    h_ok_box = box(c, 0, 24, 438, 204);                 /* all clear */
    lv_obj_t *ring = rect(h_ok_box, 0, 46, 72, 72, C_GREEN, LV_RADIUS_CIRCLE);
    lv_obj_set_style_bg_opa(ring, 30, 0);
    lv_obj_set_style_border_color(ring, C_GREEN, 0);
    lv_obj_set_style_border_width(ring, 2, 0);
    lv_obj_center(lbl(ring, &lv_font_montserrat_28, C_GREEN, 0, 0, LV_SYMBOL_OK));
    lbl(h_ok_box, F_H2, C_TEXT, 92, 50, "Everything is running");
    h_ok_sub = lbl_w(h_ok_box, F_SMALL, C_MUTED, 92, 90, 340, "");
    lv_obj_set_height(h_ok_sub, 44);
    lv_label_set_long_mode(h_ok_sub, LV_LABEL_LONG_WRAP);
    h_bad = box(c, 0, 24, 438, 204);                    /* problem list */
    lv_obj_set_flex_flow(h_bad, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(h_bad, 6, 0);

    c = card(t, 494, 110, 292, 260);
    kicker(c, 0, 0, "Pi-hole");
    h_ph_pill = pill(c, 0, 0, F_KICK, "--");
    lv_obj_align(h_ph_pill.o, LV_ALIGN_TOP_RIGHT, 0, -4);
    h_ph_q = lbl(c, F_H2, C_TEXT, 0, 24, "--");
    kicker(c, 0, 58, "queries today");
    h_ph_b = lbl(c, F_H2, C_TEXT, 150, 24, "--");
    kicker(c, 150, 58, "blocked");
    h_ph_chart = lv_chart_create(c);
    lv_obj_set_pos(h_ph_chart, 0, 82);
    lv_obj_set_size(h_ph_chart, 264, 50);
    lv_chart_set_type(h_ph_chart, LV_CHART_TYPE_LINE);
    lv_chart_set_point_count(h_ph_chart, 24);
    lv_chart_set_div_line_count(h_ph_chart, 0, 0);
    lv_obj_set_style_size(h_ph_chart, 0, 0, LV_PART_INDICATOR);
    lv_obj_set_style_pad_all(h_ph_chart, 0, 0);
    lv_obj_set_style_bg_opa(h_ph_chart, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(h_ph_chart, 0, 0);
    lv_obj_set_style_line_width(h_ph_chart, 2, LV_PART_ITEMS);
    h_ph_ser = lv_chart_add_series(h_ph_chart, C_BLUE, LV_CHART_AXIS_PRIMARY_Y);
    lbl(c, F_KICK, C_FAINT, 0, 136, "last 24 h");
    h_ph_cl = lbl(c, F_KICK, C_MUTED, 0, 136, "");
    lv_obj_align(h_ph_cl, LV_ALIGN_TOP_RIGHT, 0, 136);
    rect(c, 0, 160, 264, 1, C_LINE, 0);
    kicker(c, 0, 172, "Internet");
    h_wan_pill = pill(c, 0, 0, F_KICK, "--");
    lv_obj_align(h_wan_pill.o, LV_ALIGN_TOP_RIGHT, 0, 168);
    h_wan_ms = lbl(c, F_H3, C_TEXT, 0, 192, "");
}
/* ---- Storage: drives, arrays, space ---- */
static void build_storage(lv_obj_t *t)
{
    lv_obj_t *c = card(t, M, M, 466, 356);
    kicker(c, 0, 0, "Drives");
    h_drives = box(c, 0, 24, 438, 304);
    lv_obj_set_flex_flow(h_drives, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(h_drives, 0, 0);
    c = card(t, 494, M, 292, 196);
    kicker(c, 0, 0, "Arrays");
    h_arrays = box(c, 0, 22, 264, 150);
    lv_obj_set_flex_flow(h_arrays, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(h_arrays, 10, 0);
    c = card(t, 494, 222, 292, 148);
    kicker(c, 0, 0, "Space used");
    h_space = box(c, 0, 22, 264, 100);
    lv_obj_set_flex_flow(h_space, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(h_space, 4, 0);
}

/* ---- Media: downloads, Jellyfin library, coming up (Sonarr/Radarr) ---- */
static lv_obj_t *m_down, *m_up, *m_dl_n, *m_dl, *m_dl_none, *m_lib[3], *m_queued, *m_next, *m_stale;
static uint32_t m_dl_hash, m_next_hash;

static void fmt_rate(double bps, char *o, size_t n)
{
    if (bps >= 1e6) snprintf(o, n, "%.1f MB/s", bps / 1e6);
    else if (bps >= 1e3) snprintf(o, n, "%.0f KB/s", bps / 1e3);
    else snprintf(o, n, "%.0f B/s", bps);
}
static void fmt_eta(long s, char *o, size_t n)
{
    if (s < 0) snprintf(o, n, "--");
    else if (s >= 86400) snprintf(o, n, "%ldd %ldh", s / 86400, (s % 86400) / 3600);
    else if (s >= 3600) snprintf(o, n, "%ldh %ldm", s / 3600, (s % 3600) / 60);
    else snprintf(o, n, "%ldm", (s + 59) / 60);
}

static void build_media(lv_obj_t *t)
{
    lv_obj_t *c = card(t, M, M, 466, 196);
    kicker(c, 0, 0, "Downloads");
    m_stale = lbl(c, F_KICK, C_RED, 100, 0, "");
    m_dl_n = lbl(c, F_KICK, C_MUTED, 0, 0, "");
    lv_obj_align(m_dl_n, LV_ALIGN_TOP_RIGHT, 0, 0);
    m_down = lbl(c, F_H2, C_TEXT, 0, 20, "--");
    m_up = lbl(c, F_SMALL, C_MUTED, 0, 34, "");
    lv_obj_align(m_up, LV_ALIGN_TOP_RIGHT, 0, 32);
    rect(c, 0, 62, 438, 1, C_LINE, 0);
    m_dl = box(c, 0, 72, 438, 96);
    lv_obj_set_flex_flow(m_dl, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(m_dl, 4, 0);
    m_dl_none = lbl(c, F_BODY, C_FAINT, 0, 100, "Nothing downloading right now");

    c = card(t, M, 222, 466, 148);
    kicker(c, 0, 0, "Library");
    static const char *lk[3] = {"movies", "series", "episodes"};
    for (int i = 0; i < 3; i++) {
        m_lib[i] = lbl(c, F_H2, C_TEXT, i * 150, 22, "--");
        kicker(c, i * 150, 58, lk[i]);
    }
    rect(c, 0, 84, 438, 1, C_LINE, 0);
    m_queued = lbl_w(c, F_SMALL, C_MUTED, 0, 94, 438, "");

    c = card(t, 494, M, 292, 356);
    kicker(c, 0, 0, "Coming up");
    m_next = box(c, 0, 22, 264, 310);
    lv_obj_set_flex_flow(m_next, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(m_next, 6, 0);
}

static void next_row(lv_obj_t *p, long t, const char *title, const char *sub, bool have)
{
    char d[48], b[96];
    struct tm tm;
    time_t tt = (time_t)t;
    localtime_r(&tt, &tm);
    strftime(d, sizeof(d), "%a %d %b", &tm);
    lv_obj_t *r = box(p, 0, 0, 264, 42);
    snprintf(b, sizeof(b), "%s  ·  %s", d, sub);
    lbl_w(r, F_KICK, C_MUTED, 0, 0, 264, b);
    lbl_w(r, F_BODY, C_TEXT, 0, 16, have ? 236 : 264, title);
    if (have) lbl(r, &lv_font_montserrat_16, C_GREEN, 248, 18, LV_SYMBOL_OK);
}

static void upd_media(const cJSON *m)
{
    char b[96], why[40], e[24];
    fresh(m, 600, why, sizeof(why));
    set_txt(m_stale, why);
    if (!m) return;
    const cJSON *dl = cJSON_GetObjectItem(m, "dl"), *it;
    if (dl) {
        fmt_rate(jnum(dl, "down", 0), b, sizeof(b));
        set_txt(m_down, jnum(dl, "down", 0) > 0 ? b : "Idle");
        set_col(m_down, jnum(dl, "down", 0) > 0 ? C_TEXT : C_MUTED);
        fmt_rate(jnum(dl, "up", 0), e, sizeof(e));
        snprintf(b, sizeof(b), LV_SYMBOL_UPLOAD "  %s seeding", e);
        set_txt(m_up, b);
        int n = (int)jnum(dl, "n", 0);
        snprintf(b, sizeof(b), "%d active", n);
        set_txt(m_dl_n, b);
        const cJSON *items = cJSON_GetObjectItem(dl, "items");
        uint32_t hh = jhash(items);
        if (hh != m_dl_hash) {
            m_dl_hash = hh;
            lv_obj_clean(m_dl);
            cJSON_ArrayForEach(it, items) {
                lv_obj_t *r = box(m_dl, 0, 0, 438, 28);
                lbl_w(r, F_SMALL, C_TEXT, 0, 0, 300, jstr(it, "n", "?"));
                fmt_eta((long)jnum(it, "eta", -1), e, sizeof(e));
                snprintf(b, sizeof(b), "%d%%  ·  %s", (int)jnum(it, "p", 0), e);
                lv_obj_t *v = lbl_w(r, F_KICK, C_MUTED, 300, 2, 138, b);
                lv_obj_set_style_text_align(v, LV_TEXT_ALIGN_RIGHT, 0);
                lv_obj_t *bar = hbar(r, 0, 21, 438, 4);
                bar_set(bar, (int)jnum(it, "p", 0), C_BLUE);
            }
            show(m_dl_none, cJSON_GetArraySize(items) == 0);
        }
    }
    const cJSON *lib = cJSON_GetObjectItem(m, "lib");
    if (lib && jbool(lib, "ok", false)) {
        static const char *k[3] = {"mv", "sr", "ep"};
        for (int i = 0; i < 3; i++) { fmt_int((long)jnum(lib, k[i], 0), b, sizeof(b)); set_txt(m_lib[i], b); }
    }
    const cJSON *tv = cJSON_GetObjectItem(m, "tv"), *mv = cJSON_GetObjectItem(m, "mv");
    snprintf(b, sizeof(b), "Waiting to download:  %d episodes  ·  %d movies", (int)jnum(tv, "q", 0), (int)jnum(mv, "q", 0));
    set_txt(m_queued, b);
    uint32_t hh = jhash(tv) ^ (jhash(mv) * 31u);
    if (hh == m_next_hash) return;
    m_next_hash = hh;
    lv_obj_clean(m_next);
    int shown = 0;
    if (tv && cJSON_GetArraySize(cJSON_GetObjectItem(tv, "next")) > 0) {
        kicker(m_next, 0, 0, "TV");
        cJSON_ArrayForEach(it, cJSON_GetObjectItem(tv, "next")) {
            if (shown >= 3) break;
            next_row(m_next, (long)jnum(it, "t", 0), jstr(it, "s", "?"), jstr(it, "e", ""), jbool(it, "f", false));
            shown++;
        }
    }
    int sm = 0;
    if (mv && cJSON_GetArraySize(cJSON_GetObjectItem(mv, "next")) > 0) {
        kicker(m_next, 0, 0, "Movies");
        cJSON_ArrayForEach(it, cJSON_GetObjectItem(mv, "next")) {
            if (sm >= 2) break;
            const char *k = jstr(it, "k", "");
            next_row(m_next, (long)jnum(it, "t", 0), jstr(it, "n", "?"),
                     !strcmp(k, "digital") ? "digital" : (!strcmp(k, "disc") ? "on disc" : "in cinemas"), jbool(it, "f", false));
            sm++;
        }
    }
    if (!shown && !sm) lbl(m_next, F_BODY, C_FAINT, 0, 0, "Nothing scheduled");
}

/* ---- Printer: product shot + job ---- */
/* AMS drawn in the style of Bambuddy's AMS icon: light body, four spool windows. Each window shows the
 * colour the *job* was sliced with for that slot (not what is loaded); unused slots stay dark. */
#define AMS_W 196
#define AMS_H 96
static void build_ams(lv_obj_t *p)
{
    p_ams = box(p, 0, 26, AMS_W, AMS_H + 22);
    lv_obj_t *body = rect(p_ams, 0, 0, AMS_W, AMS_H, lv_color_hex(0xB8B8B8), 12);
    rect(body, 0, 0, AMS_W, 30, lv_color_hex(0xE0E0E0), 12);
    rect(body, 0, 18, AMS_W, 12, lv_color_hex(0xE0E0E0), 0);
    rect(body, 0, 30, AMS_W, 2, lv_color_hex(0x989898), 0);
    for (int i = 0; i < 4; i++) {
        lv_obj_t *w = rect(body, 14 + i * 45, 10, 33, 74, lv_color_hex(0x484848), 16);
        lv_obj_set_style_border_color(w, lv_color_hex(0x303030), 0);
        lv_obj_set_style_border_width(w, 2, 0);
        lv_obj_t *l = lbl_w(p_ams, F_KICK, C_MUTED, 14 + i * 45, AMS_H + 4, 33, "");
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
        static const char *n[4] = {"A1", "A2", "A3", "A4"};
        lv_label_set_text(l, n[i]);
    }
}
static void ams_window(int slot, lv_color_t c, bool used)
{
    lv_obj_t *body = lv_obj_get_child(p_ams, 0);
    lv_obj_t *w = lv_obj_get_child(body, 3 + slot);   /* 0-2: lid, lid fill, seam */
    lv_obj_t *l = lv_obj_get_child(p_ams, 1 + slot);
    set_bg(w, used ? c : lv_color_hex(0x484848));
    lv_obj_set_style_border_color(w, used ? lv_color_hex(0x202020) : lv_color_hex(0x303030), 0);
    lv_obj_set_style_border_width(w, used ? 3 : 2, 0);
    set_col(l, used ? C_TEXT : C_FAINT);
}

static void build_printer(lv_obj_t *t)
{
    lv_obj_t *c = card(t, M, M, 232, 356);
    lv_obj_t *img = lv_image_create(c);
    lv_image_set_src(img, &img_a1);
    lv_obj_set_pos(img, (204 - img_a1.header.w) / 2, 16);
    p_name = lbl_w(c, F_H3, C_TEXT, 0, 204, 204, "");
    lv_obj_set_style_text_align(p_name, LV_TEXT_ALIGN_CENTER, 0);
    p_model = lbl_w(c, F_SMALL, C_MUTED, 0, 232, 204, "Bambu Lab");
    lv_obj_set_style_text_align(p_model, LV_TEXT_ALIGN_CENTER, 0);
    p_pill = pill(c, 0, 0, F_KICK, "--");
    lv_obj_align(p_pill.o, LV_ALIGN_BOTTOM_MID, 0, -6);

    p_state = lbl(t, F_H1, C_TEXT, 264, 8, "--");
    p_job = lbl_w(t, F_H3, C_MUTED, 266, 64, 516, "");
    p_bar = hbar(t, 266, 100, 420, 14);
    p_pct = lbl(t, F_H2, C_TEXT, 702, 88, "");
    p_layer = lbl(t, F_BODY, C_MUTED, 266, 128, "");
    p_rem = lbl(t, F_H3, C_TEXT, 266, 154, "");
    p_stale = lbl(t, F_SMALL, C_RED, 266, 188, "");

    /* this job's filaments on the AMS */
    c = card(t, 264, 214, 340, 156);
    kicker(c, 0, 0, "Filament for this print");
    build_ams(c);
    p_ams_leg = box(c, 210, 24, 102, 104);
    lv_obj_set_flex_flow(p_ams_leg, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(p_ams_leg, 6, 0);
    p_ams_none = lbl_w(c, F_SMALL, C_FAINT, 210, 30, 102, "no job");

    c = card(t, 616, 214, 170, 156);
    kicker(c, 0, 0, "Nozzle");
    p_noz = lbl(c, F_H3, C_TEXT, 0, 18, "--");
    p_noz_t = lbl(c, F_KICK, C_MUTED, 0, 44, "");
    rect(c, 0, 64, 142, 1, C_LINE, 0);
    kicker(c, 0, 72, "Bed");
    p_bed = lbl(c, F_H3, C_TEXT, 0, 90, "--");
    p_bed_t = lbl(c, F_KICK, C_MUTED, 0, 116, "");

    p_hms = box(t, 264, M, 522, 58);
    lv_obj_set_style_radius(p_hms, 12, 0);
    lv_obj_set_style_bg_color(p_hms, lv_color_hex(0x381010), 0);
    lv_obj_set_style_bg_opa(p_hms, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(p_hms, C_RED, 0);
    lv_obj_set_style_border_width(p_hms, 1, 0);
    glow(p_hms, C_RED, 24, LV_OPA_40);
    p_hms_l = lbl(p_hms, F_SMALL, C_TEXT, 14, 10, "");
    lv_obj_set_size(p_hms_l, 494, 2 * lv_font_get_line_height(F_SMALL));
    lv_label_set_long_mode(p_hms_l, LV_LABEL_LONG_DOT);   /* wraps to two lines, then dots */
    show(p_hms, false);
}

/* ---- Queue: pending Bambuddy jobs ---- */
static void build_queue(lv_obj_t *t)
{
    lv_obj_t *c = card(t, M, M, 772, 356);
    kicker(c, 0, 0, "Queue");
    q_sum = lbl(c, F_KICK, C_MUTED, 0, 0, "");
    lv_obj_align(q_sum, LV_ALIGN_TOP_RIGHT, 0, 0);
    q_none = lbl(c, F_H3, C_FAINT, 0, 130, "The queue is empty");
    lv_obj_set_width(q_none, 744);
    lv_obj_set_style_text_align(q_none, LV_TEXT_ALIGN_CENTER, 0);
    q_list = box(c, 0, 26, 744, 288);
    lv_obj_set_flex_flow(q_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(q_list, 6, 0);
    q_more = lbl(c, F_KICK, C_MUTED, 0, 312, "");
}
static lv_color_t hex6(const char *h, lv_color_t def)
{
    if (!h || strlen(h) < 6) return def;
    return lv_color_hex((uint32_t)strtoul(h, NULL, 16) & 0xFFFFFF);
}
static void queue_row(const cJSON *it, int idx, bool can_start, bool printer_free)
{
    lv_obj_t *r = box(q_list, 0, 0, 744, 52);
    lv_obj_set_user_data(r, (void *)(intptr_t)(int)jnum(it, "id", 0));
    lv_obj_set_style_border_side(r, LV_BORDER_SIDE_BOTTOM, 0);   /* a rule between rows, not a card per row */
    lv_obj_set_style_border_color(r, C_LINE, 0);
    lv_obj_set_style_border_width(r, 1, 0);
    lv_color_t fc = hex6(jstr(it, "c", ""), C_FAINT);
    /* child 0: filament colour as a strip on the left edge (a round swatch read as a checkbox) */
    lv_obj_t *sw = rect(r, 8, 8, 8, 36, fc, 4);
    lv_obj_set_style_border_color(sw, lv_color_hex(0x707070), 0);
    lv_obj_set_style_border_width(sw, 1, 0);
    lv_obj_set_style_border_opa(sw, 120, 0);
    lbl_w(r, F_BODY, C_TEXT, 28, 7, 546, jstr(it, "n", "?"));        /* child 1: name (confirm dialog reads it) */
    char b[160], d[24] = "";
    int secs = (int)jnum(it, "t", 0);
    if (secs > 0) fmt_dur(secs, d, sizeof(d));
    const char *why = jstr(it, "w", "");
    snprintf(b, sizeof(b), "%d.  %s%s%s%s%.0f g%s%s", idx + 1, jstr(it, "f", ""), *jstr(it, "f", "") ? "  ·  " : "",
             d, d[0] ? "  ·  " : "", jnum(it, "g", 0), *jstr(it, "p", "") ? "  ·  " : "", jstr(it, "p", ""));
    lbl_w(r, F_KICK, C_MUTED, 28, 29, 546, b);
    bool manual = jbool(it, "m", false);
    if (manual && can_start && printer_free) {
        lv_obj_t *btn = lv_button_create(r);
        lv_obj_set_size(btn, 110, 36);
        lv_obj_align(btn, LV_ALIGN_RIGHT_MID, -8, 0);
        lv_obj_set_style_bg_color(btn, C_ACCENT, 0);
        lv_obj_set_style_radius(btn, 10, 0);
        lv_obj_add_event_cb(btn, queue_start_clicked, LV_EVENT_CLICKED, r);
        lv_obj_t *bl = lbl(btn, F_BODY, lv_color_hex(0x140606), 0, 0, LV_SYMBOL_PLAY "  Start");
        lv_obj_center(bl);
    } else {
        const char *t = manual ? "Needs a manual start" : (why[0] ? why : "Starts automatically");
        lv_obj_t *l = lbl_w(r, F_SMALL, why[0] && !manual ? C_AMBER : C_MUTED, 560, 16, 176, t);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_RIGHT, 0);
    }
}
static void upd_queue(const cJSON *p)
{
    char b[96];
    const cJSON *q = p ? cJSON_GetObjectItem(p, "queue") : NULL;
    const char *st = p ? jstr(p, "st", "") : "";
    bool free_ = !strcmp(st, "idle") || !strcmp(st, "finished") || !strcmp(st, "failed");
    bool can = p && jbool(p, "qstart", false);
    /* rebuild when the queue, the printer's busy state or the start permission changes */
    uint32_t h = jhash(q) ^ (free_ ? 0x9e3779b9u : 0) ^ (can ? 0x85ebca6bu : 0);
    if (h == q_hash) return;
    q_hash = h;
    lv_obj_clean(q_list);
    int n = cJSON_GetArraySize(q), total = p ? (int)jnum(p, "qn", n) : n;
    for (int i = 0; i < n && i < 5; i++) queue_row(cJSON_GetArrayItem(q, i), i, can, free_);
    show(q_none, n == 0);
    snprintf(b, sizeof(b), "%d job%s", total, total == 1 ? "" : "s");
    set_txt(q_sum, total ? b : "");
    snprintf(b, sizeof(b), "+ %d more in Bambuddy", total - n);
    set_txt(q_more, total > n ? b : "");
}

/* ---- Power: P110 + prepaid meters ---- */
static void build_power(lv_obj_t *t)
{
    lv_obj_t *c = card(t, M, M, 772, 150);
    kicker(c, 0, 0, "Printer plug");
    w_pill = pill(c, 0, 0, F_KICK, "--");
    lv_obj_align(w_pill.o, LV_ALIGN_TOP_RIGHT, 0, -4);
    w_stale = lbl(c, F_KICK, C_RED, 260, 0, "");
    w_watts = lbl(c, F_H1, C_TEXT, 0, 34, "--");
    kicker(c, 0, 92, "now");
    rect(c, 250, 30, 1, 84, C_LINE, 0);
    kicker(c, 276, 30, "Today");
    w_today = lbl(c, F_H2, C_TEXT, 276, 50, "");
    w_today_rs = lbl(c, F_SMALL, C_MUTED, 276, 88, "");
    rect(c, 500, 30, 1, 84, C_LINE, 0);
    kicker(c, 526, 30, "This month");
    w_month = lbl(c, F_H2, C_TEXT, 526, 50, "");
    w_month_rs = lbl(c, F_SMALL, C_MUTED, 526, 88, "");
    for (int i = 0; i < 2; i++) {
        c = card(t, M + i * 393, 176, 379, 194);
        m_label[i] = kicker(c, 0, 0, i ? "Office" : "Home");
        m_upd[i] = lbl(c, F_KICK, C_MUTED, 0, 0, "");
        lv_obj_align(m_upd[i], LV_ALIGN_TOP_RIGHT, 0, 0);
        m_bal[i] = lbl(c, F_H1, C_TEXT, 0, 24, "--");
        kicker(c, 0, 80, "prepaid balance");
        m_bar[i] = hbar(c, 0, 106, 351, 6);
        m_days[i] = lbl(c, F_BODY, C_TEXT, 0, 120, "");
        m_yday[i] = lbl(c, F_SMALL, C_MUTED, 0, 144, "");
    }
}

/* ---- Claude: plan limits + Claude Code usage on tortuga ---- */
static lv_obj_t *cl_arc[2], *cl_pct[2], *cl_rst[2], *cl_lim_upd, *cl_lim_none, *cl_stale;
static lv_obj_t *cl_usd, *cl_tok, *cl_mdl, *cl_mo, *cl_bar[7], *cl_val[7], *cl_day[7];
#define CL_ARC 164
#define CL_BAR_H 84

static void build_claude(lv_obj_t *t)
{
    lv_obj_t *c = card(t, M, M, 379, 356);
    kicker(c, 0, 0, "Plan limits");
    static const char *names[2] = {"5-hour", "Weekly"};
    for (int i = 0; i < 2; i++) {
        int x = i * (CL_ARC + 13) + 2;
        lv_obj_t *a = lv_arc_create(c);
        lv_obj_set_pos(a, x, 52);
        lv_obj_set_size(a, CL_ARC, CL_ARC);
        lv_arc_set_rotation(a, 135);
        lv_arc_set_bg_angles(a, 0, 270);
        lv_arc_set_range(a, 0, 100);
        lv_arc_set_value(a, 0);
        lv_obj_remove_flag(a, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_opa(a, LV_OPA_TRANSP, LV_PART_KNOB);
        lv_obj_set_style_pad_all(a, 0, LV_PART_KNOB);
        lv_obj_set_style_arc_width(a, 12, 0);
        lv_obj_set_style_arc_width(a, 12, LV_PART_INDICATOR);
        lv_obj_set_style_arc_color(a, C_LINE, 0);
        lv_obj_set_style_arc_color(a, C_DATA, LV_PART_INDICATOR);
        lv_obj_set_style_arc_rounded(a, true, 0);
        lv_obj_set_style_arc_rounded(a, true, LV_PART_INDICATOR);
        cl_arc[i] = a;
        cl_pct[i] = lbl(a, F_H1, C_TEXT, 0, 0, "--");
        lv_obj_align(cl_pct[i], LV_ALIGN_CENTER, 0, -8);
        lv_obj_t *n = lbl(a, F_SMALL, C_MUTED, 0, 0, names[i]);
        lv_obj_align(n, LV_ALIGN_CENTER, 0, 30);
        cl_rst[i] = lbl_w(c, F_SMALL, C_MUTED, x - 6, 52 + CL_ARC + 4, CL_ARC + 12, "");
        lv_obj_set_style_text_align(cl_rst[i], LV_TEXT_ALIGN_CENTER, 0);
    }
    cl_lim_none = lbl_w(c, F_BODY, C_MUTED, 0, 120, 349, "Plan limits aren't being fetched yet");
    lv_obj_set_style_text_align(cl_lim_none, LV_TEXT_ALIGN_CENTER, 0);
    cl_lim_upd = lbl(c, F_KICK, C_MUTED, 0, 0, "");
    lv_obj_align(cl_lim_upd, LV_ALIGN_BOTTOM_LEFT, 0, 0);

    c = card(t, M + 393, M, 379, 170);
    kicker(c, 0, 0, "Today");
    cl_stale = lbl(c, F_KICK, C_RED, 0, 0, "");
    lv_obj_align(cl_stale, LV_ALIGN_TOP_RIGHT, 0, 0);
    cl_usd = lbl(c, F_H1, C_CORAL, 0, 22, "--");
    kicker(c, 0, 76, "API equivalent");
    rect(c, 186, 30, 1, 64, C_LINE, 0);
    cl_tok = lbl(c, F_H2, C_TEXT, 206, 34, "--");
    kicker(c, 206, 76, "tokens");
    rect(c, 0, 106, 349, 1, C_LINE, 0);
    kicker(c, 0, 118, "Model");
    cl_mdl = lbl(c, F_BODY, C_TEXT, 70, 116, "--");

    c = card(t, M + 393, M + 184, 379, 172);
    kicker(c, 0, 0, "Last 7 days");
    cl_mo = lbl(c, F_KICK, C_MUTED, 0, 0, "");
    lv_obj_align(cl_mo, LV_ALIGN_TOP_RIGHT, 0, 0);
    for (int i = 0; i < 7; i++) {
        int x = i * 50;
        cl_val[i] = lbl_w(c, F_KICK, C_MUTED, x, 0, 49, "");
        lv_obj_set_style_text_align(cl_val[i], LV_TEXT_ALIGN_CENTER, 0);
        cl_bar[i] = rect(c, x + 11, 28 + CL_BAR_H - 2, 28, 2, C_CORAL, 3);
        cl_day[i] = lbl_w(c, F_KICK, C_MUTED, x, 28 + CL_BAR_H + 6, 49, "");
        lv_obj_set_style_text_align(cl_day[i], LV_TEXT_ALIGN_CENTER, 0);
    }
}

/* Claude cost: rupees at the day's reference rate when the collector has one, else dollars */
static bool s_cl_inr;
static void fmt_cost(double v, char *o, size_t n)
{
    if (s_cl_inr) { fmt_rs(v, false, o, n); return; }
    if (v >= 10) snprintf(o, n, "$%.0f", v);
    else snprintf(o, n, "$%.2f", v);
}

static void fmt_tok(double v, char *o, size_t n)
{
    if (v >= 1e9) snprintf(o, n, "%.2fB", v / 1e9);
    else if (v >= 1e6) snprintf(o, n, "%.1fM", v / 1e6);
    else if (v >= 1e3) snprintf(o, n, "%.0fK", v / 1e3);
    else snprintf(o, n, "%.0f", v);
}

static void fmt_in(long s, char *o, size_t n)
{
    if (s < 60) snprintf(o, n, "resets now");
    else if (s < 3600) snprintf(o, n, "resets in %ldm", s / 60);
    else if (s < 86400) snprintf(o, n, "resets in %ldh %02ldm", s / 3600, (s % 3600) / 60);
    else snprintf(o, n, "resets in %ldd %ldh", s / 86400, (s % 86400) / 3600);
}

static void upd_claude(const cJSON *cl)
{
    char b[48], why[40];
    bool ok = fresh(cl, 900, why, sizeof(why));
    set_txt(cl_stale, cl && !ok ? why : "");
    if (!cl) return;
    time_t now = time(NULL);
    bool tv = power_time_valid();

    s_cl_inr = jhas(cl, "inr") && cJSON_IsArray(cJSON_GetObjectItem(cl, "inr7"));
    fmt_cost(jnum(cl, s_cl_inr ? "inr" : "usd", 0), b, sizeof(b));
    set_txt(cl_usd, b);
    fmt_tok(jnum(cl, "tok", 0), b, sizeof(b));
    set_txt(cl_tok, b);
    const char *m = jstr(cl, "mdl", "");
    set_txt(cl_mdl, m[0] ? m : "--");
    char v[16];
    fmt_cost(jnum(cl, s_cl_inr ? "inr_mo" : "usd_mo", 0), v, sizeof(v));
    snprintf(b, sizeof(b), "This month %s", v);
    set_txt(cl_mo, b);

    const cJSON *d7 = cJSON_GetObjectItem(cl, s_cl_inr ? "inr7" : "usd7");
    int n = cJSON_GetArraySize(d7);
    double mx = 0;
    for (int i = 0; i < n; i++) mx = fmax(mx, cJSON_GetArrayItem(d7, i)->valuedouble);
    for (int i = 0; i < 7; i++) {
        int k = i - (7 - n);    /* right-align: the last value is today */
        double x = k >= 0 ? cJSON_GetArrayItem(d7, k)->valuedouble : 0;
        int h = mx > 0 ? (int)(x * (CL_BAR_H - 12) / mx) : 0;   /* headroom for the value label under the header */
        if (h < 2) h = 2;
        lv_obj_set_y(cl_bar[i], 28 + CL_BAR_H - h);
        lv_obj_set_height(cl_bar[i], h);
        set_bg(cl_bar[i], C_CORAL);
        lv_obj_set_style_bg_opa(cl_bar[i], i == 6 ? LV_OPA_COVER : 150, 0);   /* today solid, earlier days lighter */
        if (x >= (s_cl_inr ? 0.5 : 0.005)) fmt_cost(x, v, sizeof(v));
        else v[0] = 0;
        set_txt(cl_val[i], v);
        lv_obj_set_y(cl_val[i], 28 + CL_BAR_H - h - 18);
        if (tv) {
            time_t d = now - (time_t)(6 - i) * 86400;
            struct tm tm;
            localtime_r(&d, &tm);
            strftime(v, sizeof(v), "%a", &tm);
            set_txt(cl_day[i], i == 6 ? "Today" : v);
        }
    }

    const cJSON *lim = cJSON_GetObjectItem(cl, "lim");
    bool has = lim && jhas(lim, "h5");
    show(cl_lim_none, !has);
    for (int i = 0; i < 2; i++) show(cl_arc[i], has), show(cl_rst[i], has);
    if (!has) { set_txt(cl_lim_upd, ""); return; }
    static const char *pk[2] = {"h5", "wk"}, *rk[2] = {"h5r", "wkr"};
    for (int i = 0; i < 2; i++) {
        int p = (int)jnum(lim, pk[i], 0);
        if (p < 0) p = 0;
        if (lv_arc_get_value(cl_arc[i]) != (p > 100 ? 100 : p)) lv_arc_set_value(cl_arc[i], p > 100 ? 100 : p);
        lv_obj_set_style_arc_color(cl_arc[i], level_color(p, 80, 95), LV_PART_INDICATOR);
        snprintf(b, sizeof(b), "%d%%", p);
        set_txt(cl_pct[i], b);
        set_col(cl_pct[i], p >= 95 ? C_RED : C_TEXT);
        time_t r = (time_t)jnum(lim, rk[i], 0);
        if (!tv || r <= 0) { set_txt(cl_rst[i], ""); continue; }
        if (i == 0 || r - now < 86400) fmt_in((long)(r - now), b, sizeof(b));
        else {
            struct tm tm;
            localtime_r(&r, &tm);
            strftime(v, sizeof(v), "%a %H:%M", &tm);
            snprintf(b, sizeof(b), "resets %s", v);
        }
        set_txt(cl_rst[i], b);
    }
    long age = tv ? (long)(now - (time_t)jnum(lim, "ts", now)) : 0;
    if (age < 120) snprintf(b, sizeof(b), "updated just now");
    else if (age < 3600) snprintf(b, sizeof(b), "updated %ldm ago", age / 60);
    else snprintf(b, sizeof(b), "updated %ldh ago", age / 3600);
    set_txt(cl_lim_upd, tv ? b : "");
    set_col(cl_lim_upd, jbool(lim, "old", false) ? C_AMBER : C_MUTED);
}

static void build_nav(lv_obj_t *scr)
{
    static const char *names[NPAGES] = {"Today", "Services", "Storage", "Media", "Printer", "Queue", "Power", "Claude"};
    static const char *syms[NPAGES] = {LV_SYMBOL_HOME, LV_SYMBOL_LIST, LV_SYMBOL_DRIVE, LV_SYMBOL_VIDEO, NULL, LV_SYMBOL_BARS, LV_SYMBOL_CHARGE, NULL};
    lv_obj_t *bar = box(scr, 0, LCD_V_RES - NAV_H, LCD_H_RES, NAV_H);
    lv_obj_set_style_bg_color(bar, lv_color_hex(0x080808), 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    lv_obj_set_style_border_side(bar, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_border_color(bar, C_LINE, 0);
    lv_obj_set_style_border_width(bar, 1, 0);
    int w = LCD_H_RES / NPAGES;
    for (int i = 0; i < NPAGES; i++) {
        lv_obj_t *b = box(bar, i * w, 0, w, NAV_H);
        lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(b, nav_pressed, LV_EVENT_PRESSED, (void *)(intptr_t)i); /* on touch-down: no wait */
        s_nav[i] = b;
        int lw = lv_text_get_width(names[i], strlen(names[i]), F_SMALL, 0);
        int icw = syms[i] ? lv_text_get_width(syms[i], strlen(syms[i]), &lv_font_montserrat_20, 0) : 22;
        int cw = icw + 6 + lw;                       /* icon + gap + label */
        int ix = (w - cw) / 2, iy = 18;
        /* active tab: tinted pill hugging the icon and label, with even padding (at most 2 px from the tab edge) */
        int pad = (w - 4 - cw) / 2;
        if (pad > 10) pad = 10;
        s_nav_hl[i] = rect(b, ix - pad, 7, cw + 2 * pad, NAV_H - 14, C_ACCENT, 12);
        lv_obj_set_style_bg_opa(s_nav_hl[i], 30, 0);
        lv_obj_set_style_border_color(s_nav_hl[i], C_ACCENT, 0);
        lv_obj_set_style_border_opa(s_nav_hl[i], 90, 0);
        lv_obj_set_style_border_width(s_nav_hl[i], 1, 0);
        show(s_nav_hl[i], false);
        if (syms[i]) {
            s_nav_ico[i][0] = lbl(b, &lv_font_montserrat_20, C_MUTED, ix, iy - 2, syms[i]);
            s_nav_ico_n[i] = 1;
        } else if (i == NPAGES - 1) { /* asterisk: three strokes through one centre */
            static const int d[3][4] = {{10, 0, 10, 20}, {1, 5, 19, 15}, {1, 15, 19, 5}};
            for (int k = 0; k < 3; k++) {
                s_spark_pts[k][0] = (lv_point_precise_t){d[k][0], d[k][1]};
                s_spark_pts[k][1] = (lv_point_precise_t){d[k][2], d[k][3]};
                lv_obj_t *ln = lv_line_create(b);
                lv_line_set_points(ln, s_spark_pts[k], 2);
                lv_obj_set_pos(ln, ix, iy);
                lv_obj_set_style_line_width(ln, 3, 0);
                lv_obj_set_style_line_rounded(ln, true, 0);
                lv_obj_set_style_line_color(ln, C_MUTED, 0);
                s_nav_ico[i][k] = ln;
            }
            s_nav_ico_n[i] = 3;
        } else { /* tiny printer: frame + bed */
            s_nav_ico[i][0] = rect(b, ix, iy, 22, 3, C_MUTED, 1);
            s_nav_ico[i][1] = rect(b, ix, iy, 3, 20, C_MUTED, 1);
            s_nav_ico[i][2] = rect(b, ix + 19, iy, 3, 20, C_MUTED, 1);
            s_nav_ico[i][3] = rect(b, ix + 6, iy + 15, 10, 3, C_MUTED, 1);
            s_nav_ico_n[i] = 4;
        }
        s_nav_l[i] = lbl(b, F_SMALL, C_MUTED, ix + icw + 6, iy + 1, names[i]);
    }
}

static lv_obj_t *modal(int w, int h)
{
    lv_obj_t *o = card(lv_layer_top(), 0, 0, w, h);
    lv_obj_center(o);
    lv_obj_set_style_border_color(o, lv_color_hex(0x383838), 0);
    lv_obj_set_style_bg_color(o, C_RAISED, 0);
    lv_obj_set_style_shadow_width(o, 60, 0);
    lv_obj_set_style_shadow_offset_y(o, 20, 0);
    lv_obj_set_style_pad_all(o, 22, 0);
    lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(o, scrim_clicked, LV_EVENT_CLICKED, NULL);
    show(o, false);
    return o;
}

void ui_create(void)
{
    lv_display_t *disp = lv_display_get_default();
    lv_theme_t *th = lv_theme_default_init(disp, C_ACCENT, C_MUTED, true, F_BODY);
    lv_display_set_theme(disp, th);
    lv_obj_t *scr = lv_screen_active();
    /* page backdrop: a faint warm lift at the top, falling to the site's #050505 */
    lv_obj_set_style_bg_color(scr, C_BG, 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(scr, C_TEXT, 0);
    lv_obj_set_style_text_font(scr, F_BODY, 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    for (int i = 0; i < NPAGES; i++) /* shown/hidden by the nav bar: no swipe, no animation */
        s_tiles[i] = box(scr, 0, TOPBAR_H, LCD_H_RES, PAGE_H);
    void (*const builders[NPAGES])(lv_obj_t *) = {build_ambient, build_services, build_storage, build_media,
                                                  build_printer, build_queue, build_power, build_claude};
    s_hue_on = true;
    for (int i = 0; i < NPAGES; i++) {
        s_hue = lv_color_hex(PAGE_HUE[i]);
        builders[i](s_tiles[i]);
    }
    s_hue_on = false;
    build_nav(scr);
    build_topbar(scr);
    show_page(0);

    s_scrim = box(lv_layer_top(), 0, 0, LCD_H_RES, LCD_V_RES);
    lv_obj_set_style_bg_color(s_scrim, C_BLACK, 0);
    lv_obj_set_style_bg_opa(s_scrim, 170, 0);
    lv_obj_add_flag(s_scrim, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_scrim, scrim_clicked, LV_EVENT_CLICKED, NULL);
    show(s_scrim, false);

    s_toast = lv_label_create(lv_layer_top());
    lv_obj_set_style_text_font(s_toast, F_BODY, 0);
    lv_obj_set_style_bg_color(s_toast, C_RAISED, 0);
    lv_obj_set_style_bg_opa(s_toast, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(s_toast, lv_color_hex(0x383838), 0);
    lv_obj_set_style_border_width(s_toast, 1, 0);
    lv_obj_set_style_text_color(s_toast, C_TEXT, 0);
    lv_obj_set_style_pad_hor(s_toast, 18, 0);
    lv_obj_set_style_pad_ver(s_toast, 10, 0);
    lv_obj_set_style_radius(s_toast, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_shadow_width(s_toast, 30, 0);
    lv_obj_set_style_shadow_opa(s_toast, LV_OPA_COVER, 0);
    lv_obj_set_style_shadow_color(s_toast, C_BLACK, 0);
    lv_obj_align(s_toast, LV_ALIGN_BOTTOM_MID, 0, -(NAV_H + 14));
    show(s_toast, false);

    s_diag = modal(620, 360);
    s_diag_l = lbl(s_diag, F_SMALL, C_TEXT, 0, 0, "");

    s_alerts = modal(680, 360);
    kicker(s_alerts, 0, 0, "Alerts");
    lbl(s_alerts, F_KICK, C_FAINT, 0, 0, "tap anywhere to close");
    lv_obj_align(lv_obj_get_child(s_alerts, -1), LV_ALIGN_TOP_RIGHT, 0, 0);
    s_alerts_list = box(s_alerts, 0, 28, 636, 224);
    lv_obj_set_flex_flow(s_alerts_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(s_alerts_list, 8, 0);
    lbl_w(s_alerts, F_KICK, C_FAINT, 0, 276, 440, "Dismissed alerts stay listed in grey until the problem clears.");
    s_alerts_btn = lv_button_create(s_alerts);
    lv_obj_set_size(s_alerts_btn, 164, 46);
    lv_obj_align(s_alerts_btn, LV_ALIGN_BOTTOM_RIGHT, 0, 0);
    lv_obj_set_style_bg_color(s_alerts_btn, C_ACCENT, 0);
    lv_obj_set_style_radius(s_alerts_btn, 12, 0);
    lv_obj_add_event_cb(s_alerts_btn, alerts_dismiss, LV_EVENT_CLICKED, NULL);
    lv_obj_t *bl = lbl(s_alerts_btn, F_BODY, lv_color_hex(0x140606), 0, 0, "Dismiss all");
    lv_obj_center(bl);

    s_about = modal(640, 392);
    kicker(s_about, 0, 0, "About");
    lbl(s_about, F_KICK, C_FAINT, 0, 0, "tap anywhere to close");
    lv_obj_align(lv_obj_get_child(s_about, -1), LV_ALIGN_TOP_RIGHT, 0, 0);
    lbl(s_about, F_H2, C_TEXT, 0, 22, "Office Dashboard");
    lv_obj_t *by = lbl(s_about, F_BODY, C_ACCENT, 0, 60, "Made by Rishabh");
    (void)by;
    s_about_sys = lbl(s_about, F_SMALL, C_MUTED, 0, 92, "");
    lv_obj_set_width(s_about_sys, 596);
    lv_obj_set_style_text_line_space(s_about_sys, 4, 0);
    rect(s_about, 0, 196, 596, 1, C_LINE, 0);
    kicker(s_about, 0, 206, "Uptime");
    s_about_up = lbl(s_about, F_SMALL, C_TEXT, 0, 224, "");
    lv_obj_set_size(s_about_up, 290, 92);
    lv_label_set_long_mode(s_about_up, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_line_space(s_about_up, 4, 0);
    kicker(s_about, 310, 206, "Network");
    s_about_net = lbl(s_about, F_SMALL, C_TEXT, 310, 224, "");
    lv_obj_set_size(s_about_net, 286, 92);
    lv_label_set_long_mode(s_about_net, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_line_space(s_about_net, 4, 0);

    s_confirm = modal(560, 240);
    lv_obj_remove_event_cb(s_confirm, scrim_clicked);   /* explicit buttons only */
    kicker(s_confirm, 0, 0, "Start print");
    s_confirm_t = lbl_w(s_confirm, F_H3, C_TEXT, 0, 24, 516, "");
    s_confirm_s = lbl(s_confirm, F_SMALL, C_MUTED, 0, 60, "");
    lv_obj_set_width(s_confirm_s, 516);
    lv_label_set_long_mode(s_confirm_s, LV_LABEL_LONG_WRAP);
    lv_obj_t *cb = lv_button_create(s_confirm);
    lv_obj_set_size(cb, 140, 46);
    lv_obj_align(cb, LV_ALIGN_BOTTOM_LEFT, 0, 0);
    lv_obj_set_style_bg_color(cb, C_LINE, 0);
    lv_obj_set_style_radius(cb, 12, 0);
    lv_obj_set_style_shadow_width(cb, 0, 0);
    lv_obj_add_event_cb(cb, confirm_close, LV_EVENT_CLICKED, NULL);
    lv_obj_center(lbl(cb, F_BODY, C_TEXT, 0, 0, "Cancel"));
    lv_obj_t *sb = lv_button_create(s_confirm);
    lv_obj_set_size(sb, 180, 46);
    lv_obj_align(sb, LV_ALIGN_BOTTOM_RIGHT, 0, 0);
    lv_obj_set_style_bg_color(sb, C_ACCENT, 0);
    lv_obj_set_style_radius(sb, 12, 0);
    lv_obj_add_event_cb(sb, confirm_start, LV_EVENT_CLICKED, NULL);
    lv_obj_center(lbl(sb, F_BODY, lv_color_hex(0x140606), 0, 0, LV_SYMBOL_PLAY "  Start print"));
}

void ui_show_alerts(void)
{
    if (!s_alert_count) return;
    show(s_scrim, true);
    show(s_alerts, true);
}

static void upd_alerts(const cJSON *alerts)
{
    int n = cJSON_GetArraySize(alerts), active = 0;
    const cJSON *a;
    cJSON_ArrayForEach(a, alerts) if (!jbool(a, "dis", false)) active++;
    s_alert_count = n;
    show(s_tb_alert, n > 0);
    if (!n && !lv_obj_has_flag(s_alerts, LV_OBJ_FLAG_HIDDEN)) overlays_close();
    uint32_t h = jhash(alerts);
    if (h == s_alert_hash) return;
    s_alert_hash = h;
    char b[160];
    if (active) snprintf(b, sizeof(b), "%d alert%s", active, active == 1 ? "" : "s");
    else snprintf(b, sizeof(b), "%d seen", n);
    set_txt(s_tb_alert_n, b);
    lv_color_t tc = active ? C_RED : C_FAINT;
    set_col(s_tb_alert_n, active ? C_TEXT : C_MUTED);
    set_bg(s_tb_alert_dot, tc);
    set_bg(s_tb_alert, tc);
    lv_obj_set_style_border_color(s_tb_alert, tc, 0);
    lv_obj_set_style_shadow_opa(s_tb_alert_dot, active ? LV_OPA_70 : 0, 0);
    show(s_alerts_btn, active > 0);
    lv_obj_clean(s_alerts_list);
    int shown = 0;
    const cJSON *it;
    cJSON_ArrayForEach(it, alerts) {
        if (shown == 5) {
            snprintf(b, sizeof(b), "... and %d more", n - shown);
            lbl(s_alerts_list, F_SMALL, C_MUTED, 0, 0, b);
            break;
        }
        const char *sev = jstr(it, "sev", "info");
        bool dis = jbool(it, "dis", false);
        lv_color_t c = dis ? C_FAINT : (!strcmp(sev, "crit") ? C_RED : (!strcmp(sev, "warn") ? C_AMBER : C_BLUE));
        lv_obj_t *row = box(s_alerts_list, 0, 0, 636, 38);
        lv_obj_set_style_radius(row, 10, 0);
        lv_obj_set_style_bg_color(row, c, 0);
        lv_obj_set_style_bg_opa(row, dis ? 12 : 30, 0);
        lv_obj_set_style_border_color(row, c, 0);
        lv_obj_set_style_border_opa(row, dis ? 40 : 110, 0);
        lv_obj_set_style_border_width(row, 1, 0);
        rect(row, 0, 6, 3, 26, c, 2);
        snprintf(b, sizeof(b), "%s%s", jstr(it, "msg", "?"), dis ? "   (dismissed)" : "");
        lbl_w(row, F_BODY, dis ? C_MUTED : C_TEXT, 16, 9, 610, b);
        shown++;
    }
}

void ui_set_page(const char *page)
{
    if (!page) return;
    if (!strcmp(page, "homelab")) page = "services"; /* older aggregator */
    if (!strcmp(page, "today")) page = "ambient";
    for (int i = 0; i < NPAGES; i++)
        if (!strcmp(page, s_page_names[i])) { show_page(i); return; }
}

/* ---------- updates ---------- */
static int hm_min(const char *s) { return (s && strlen(s) >= 5) ? ((s[0] - '0') * 10 + (s[1] - '0')) * 60 + (s[3] - '0') * 10 + (s[4] - '0') : -1; }

static void upd_ambient(const cJSON *a)
{
    char b[160], why[40];
    bool ok = fresh(a, 3 * 3600, why, sizeof(why));
    set_txt(a_wx_stale, why);
    if (!a) return;
    const cJSON *sun = cJSON_GetObjectItem(a, "sun");
    int rise = -1, set = -1;
    if (cJSON_GetArraySize(sun) == 2) {
        const char *r = cJSON_GetArrayItem(sun, 0)->valuestring, *s = cJSON_GetArrayItem(sun, 1)->valuestring;
        rise = hm_min(r);
        set = hm_min(s);
        snprintf(b, sizeof(b), "Sunrise %s    Sunset %s", r ? r : "-", s ? s : "-");
        set_txt(a_sun, b);
    }
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    int nowm = tm.tm_hour * 60 + tm.tm_min;
    if (jhas(a, "temp")) {
        snprintf(b, sizeof(b), "%.0f°", jnum(a, "temp", 0));
        set_txt(a_temp, b);
        set_col(a_temp, ok ? C_TEXT : C_MUTED);
        int code = (int)jnum(a, "code", -1);
        set_txt(a_cond, wmo_text(code, false));
        int night = (rise >= 0 && power_time_valid()) ? (nowm < rise || nowm >= set) : 0;
        if (code != a_wx_code || night != a_wx_night) {
            a_wx_code = code;
            a_wx_night = night;
            wx_icon(a_wx_icon, 84, code, night);
        }
        snprintf(b, sizeof(b), "↑ %.0f°", jnum(a, "hi", 0));
        set_txt(a_hilo, b);
        snprintf(b, sizeof(b), "↓ %.0f°", jnum(a, "lo", 0));
        set_txt(a_lo, b);
        snprintf(b, sizeof(b), "Humidity %.0f%%   ·   Rain %.0f%%", jnum(a, "hum", 0), jnum(a, "rain", 0));
        set_txt(a_hum, b);
        int aqi = (int)jnum(a, "aqi", -1);
        if (aqi >= 0) {
            snprintf(b, sizeof(b), "AQI %d  ·  %s  ·  PM2.5 %.0f", aqi, aqi_text(aqi), jnum(a, "pm25", 0));
            pill_set(&a_aqi, b, aqi_color(aqi));
        }
        show(a_aqi.o, aqi >= 0);
    }
    const cJSON *hrs = cJSON_GetObjectItem(a, "hrs");
    uint32_t hh = jhash(hrs);
    if (hh != a_hr_hash) {
        a_hr_hash = hh;
        for (int i = 0; i < 5; i++) {
            const cJSON *e = cJSON_GetArrayItem(hrs, i);
            show(a_hr_col[i], e && cJSON_GetArraySize(e) == 4);
            if (!e || cJSON_GetArraySize(e) != 4) continue;
            int hr = cJSON_GetArrayItem(e, 0)->valueint, rain = cJSON_GetArrayItem(e, 3)->valueint;
            snprintf(b, sizeof(b), "%02d:00", hr);
            set_txt(a_hr_t[i], b);
            snprintf(b, sizeof(b), "%d°", cJSON_GetArrayItem(e, 1)->valueint);
            set_txt(a_hr_v[i], b);
            set_col(a_hr_v[i], temp_color(cJSON_GetArrayItem(e, 1)->valueint));
            snprintf(b, sizeof(b), "%d%%", rain);
            set_txt(a_hr_r[i], rain >= 20 ? b : "");
            bool night = rise >= 0 && (hr * 60 < rise || hr * 60 >= set);
            wx_icon(a_hr_ico[i], 32, cJSON_GetArrayItem(e, 2)->valueint, night);
        }
    }
    const cJSON *jf = cJSON_GetObjectItem(a, "jf");
    hh = jhash(jf);
    if (hh != a_jf_hash) {
        a_jf_hash = hh;
        lv_obj_clean(a_jf_list);
        int n = cJSON_GetArraySize(jf);
        for (int i = 0; i < n && i < 2; i++) jf_row(a_jf_list, cJSON_GetArrayItem(jf, i));
        snprintf(b, sizeof(b), "+%d MORE", n - 2);
        set_txt(a_jf_more, n > 2 ? b : "");
        show(a_jf_none, n == 0);
    }
}

static void problem_row(lv_obj_t *p, lv_color_t c, const char *name, const char *what)
{
    lv_obj_t *r = box(p, 0, 0, 438, 30);
    lv_obj_set_style_border_side(r, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_color(r, C_LINE, 0);
    lv_obj_set_style_border_width(r, 1, 0);
    rect(r, 0, 11, 8, 8, c, LV_RADIUS_CIRCLE);
    lbl_w(r, F_BODY, C_TEXT, 18, 5, 250, name);
    lv_obj_t *w = lbl_w(r, F_SMALL, c, 270, 7, 158, what);
    lv_obj_set_style_text_align(w, LV_TEXT_ALIGN_RIGHT, 0);
}

static void upd_services(const cJSON *h)
{
    char b[200], why[40];
    const cJSON *host = h ? cJSON_GetObjectItem(h, "host") : NULL, *it;
    bool hok = fresh(host, 900, why, sizeof(why));
    set_txt(h_host_stale, why);
    fresh(h, 600, why, sizeof(why));
    set_txt(h_svc_stale, why);
    if (!h) return;
    if (host) {
        double cpu = jnum(host, "cpu", 0), ram = jnum(host, "ram", 0), temp = jnum(host, "temp", 0);
        snprintf(b, sizeof(b), "%.0f%%", cpu);
        set_txt(h_vit_v[0], b);
        snprintf(b, sizeof(b), "load %.2f", jnum(host, "load", 0));
        set_txt(h_vit_s[0], b);
        bar_set(h_vit_bar[0], (int)cpu, level_color(cpu, 70, 90));
        snprintf(b, sizeof(b), "%.0f%%", ram);
        set_txt(h_vit_v[1], b);
        bar_set(h_vit_bar[1], (int)ram, level_color(ram, 80, 92));
        snprintf(b, sizeof(b), "%.0f°C", temp);
        set_txt(h_vit_v[2], b);
        set_txt(h_vit_s[2], temp >= 85 ? "hot" : (temp >= 70 ? "warm" : ""));
        bar_set(h_vit_bar[2], (int)temp, level_color(temp, 70, 85));
        long up = (long)jnum(host, "up", 0);
        snprintf(b, sizeof(b), "%ldd %ldh", up / 86400, (up % 86400) / 3600);
        set_txt(h_vit_v[3], b);
        set_txt(h_vit_s[3], "");
        for (int i = 0; i < 4; i++) set_col(h_vit_v[i], hok ? C_TEXT : C_MUTED);
    }
    const cJSON *ph = cJSON_GetObjectItem(h, "pihole");
    if (ph) {
        bool on = jbool(ph, "on", true);
        pill_set(&h_ph_pill, "PAUSED", C_AMBER);
        show(h_ph_pill.o, !on);
        fmt_int((long)jnum(ph, "q", 0), b, sizeof(b));
        set_txt(h_ph_q, b);
        snprintf(b, sizeof(b), "%.1f%%", jnum(ph, "pct", 0));
        set_txt(h_ph_b, b);
        snprintf(b, sizeof(b), "%d clients", (int)jnum(ph, "cl", 0));
        set_txt(h_ph_cl, b);
        uint32_t sh = jhash(cJSON_GetObjectItem(ph, "spark"));
        static uint32_t s_spark_hash;
        if (sh != s_spark_hash) {
            s_spark_hash = sh;
            int mx = 1, i = 0;
            cJSON_ArrayForEach(it, cJSON_GetObjectItem(ph, "spark")) if (it->valueint > mx) mx = it->valueint;
            lv_chart_set_range(h_ph_chart, LV_CHART_AXIS_PRIMARY_Y, 0, mx + mx / 10);
            cJSON_ArrayForEach(it, cJSON_GetObjectItem(ph, "spark")) if (i < 24) lv_chart_set_value_by_id(h_ph_chart, h_ph_ser, i++, it->valueint);
            lv_chart_refresh(h_ph_chart);
        }
    }
    const cJSON *wan = cJSON_GetObjectItem(h, "wan");
    bool wan_up = !wan || jbool(wan, "up", false);
    if (wan) {
        pill_set(&h_wan_pill, "DOWN", C_RED);
        show(h_wan_pill.o, !wan_up);
        snprintf(b, sizeof(b), "%.0f ms to 1.1.1.1", jnum(wan, "ms", 0));
        set_txt(h_wan_ms, wan_up ? b : "No internet");
        set_col(h_wan_ms, wan_up ? C_TEXT : C_RED);
    }

    /* Health: list only what is wrong; one calm line when nothing is. */
    const cJSON *lxc = cJSON_GetObjectItem(h, "lxc"), *ctr = cJSON_GetObjectItem(h, "ctr");
    bool ph_paused = ph && !jbool(ph, "on", true);
    uint32_t hh = jhash(lxc) ^ (jhash(ctr) * 31u) ^ (wan_up ? 0 : 0x5a5a) ^ (ph_paused ? 0xa5a5 : 0) ^
                  ((uint32_t)jnum(h, "lxc_n", 0) << 8) ^ ((uint32_t)jnum(h, "ctr_n", 0) << 16);
    if (hh == h_health_hash) return;
    h_health_hash = hh;
    lv_obj_clean(h_bad);
    int nl = 0, rl = 0, nc = 0, gc = 0, shown = 0, bad = 0;
    char more[48];
    if (!wan_up) { problem_row(h_bad, C_RED, "Internet", "down"); shown++; bad++; }
    if (ph_paused) { problem_row(h_bad, C_AMBER, "Pi-hole", "blocking paused"); shown++; bad++; }
    cJSON_ArrayForEach(it, lxc) {
        const char *st = jstr(it, "st", "");
        bool r = !strcmp(st, "running");
        nl++; rl += r;
        if (!r) {
            bad++;
            if (shown < 6) {
                snprintf(b, sizeof(b), "LXC %d %s", (int)jnum(it, "id", 0), jstr(it, "name", "?"));
                problem_row(h_bad, C_RED, b, st[0] ? st : "not running");
                shown++;
            }
        }
    }
    cJSON_ArrayForEach(it, ctr) {
        const char *hs = jstr(it, "h", "");
        lv_color_t c = health_color(hs);
        nc++;
        if (lv_color_eq(c, C_GREEN)) { gc++; continue; }
        bad++;
        if (shown < 6) {
            snprintf(b, sizeof(b), "%s  ·  %s", jstr(it, "name", "?"), jstr(it, "lxc", ""));
            problem_row(h_bad, c, b, hs[0] ? hs : "unknown");
            shown++;
        }
    }
    if (bad > shown) {
        snprintf(more, sizeof(more), "+ %d more", bad - shown);
        lbl(h_bad, F_SMALL, C_MUTED, 0, 0, more);
    }
    show(h_ok_box, bad == 0);
    show(h_bad, bad > 0);
    if (jhas(h, "lxc_n")) { int t = (int)jnum(h, "lxc_n", nl); rl += t - nl; nl = t; }   /* server sends only broken */
    if (jhas(h, "ctr_n")) { int t = (int)jnum(h, "ctr_n", nc); gc += t - nc; nc = t; }
    snprintf(b, sizeof(b), "%d/%d LXC  ·  %d/%d containers", rl, nl, gc, nc);
    set_txt(h_health_sum, b);
    set_col(h_health_sum, bad ? C_RED : C_MUTED);
    snprintf(b, sizeof(b), "%d LXCs and %d containers", nl, nc);
    set_txt(h_ok_sub, b);
}

static void upd_storage(const cJSON *h)
{
    char b[160];
    const cJSON *it;
    if (!h) return;
    const cJSON *drv = cJSON_GetObjectItem(h, "drives");
    uint32_t hh = jhash(drv);
    if (hh != h_drv_hash) {
        h_drv_hash = hh;
        lv_obj_clean(h_drives);
        int n = cJSON_GetArraySize(drv), rh = n > 7 ? 38 : 46;
        cJSON_ArrayForEach(it, drv) {
            lv_obj_t *r = box(h_drives, 0, 0, 438, rh);
            const char *smart = jstr(it, "smart", "?"), *state = jstr(it, "state", "?");
            bool standby = !strcmp(state, "standby");
            const char *fault = jstr(it, "fault", "");
            lv_color_t sc = !strcmp(smart, "ok") ? C_GREEN : (!strcmp(smart, "WARN") ? C_AMBER : C_RED);
            if (fault[0]) sc = C_RED;
            if (standby) sc = C_FAINT;
            if (!standby && !lv_color_eq(sc, C_GREEN)) rect(r, 0, rh / 2 - 4, 8, 8, sc, LV_RADIUS_CIRCLE);
            lbl_w(r, F_BODY, standby ? C_MUTED : C_TEXT, 18, rh / 2 - 10, 150, jstr(it, "name", "?"));
            lbl(r, F_KICK, C_FAINT, 170, rh / 2 - 7, jstr(it, "dev", ""));
            if (standby) {
                if (jhas(it, "temp")) {
                    snprintf(b, sizeof(b), "%.0f°C", jnum(it, "temp", 0));
                    lbl(r, F_BODY, C_FAINT, 214, rh / 2 - 10, b);
                }
                char when[24] = "";
                time_t seen = (time_t)jnum(it, "seen", 0);
                if (seen > 0) { struct tm tm; localtime_r(&seen, &tm); strftime(when, sizeof(when), " · %d %b", &tm); }
                snprintf(b, sizeof(b), "asleep%s", when);
                lbl(r, F_SMALL, C_FAINT, 284, rh / 2 - 9, b);
                if (jhas(it, "poh")) {
                    fmt_int((long)jnum(it, "poh", 0), b, sizeof(b));
                    strlcat(b, " h", sizeof(b));
                    lv_obj_t *ph = lbl_w(r, F_SMALL, C_FAINT, 350, rh / 2 - 9, 88, b);
                    lv_obj_set_style_text_align(ph, LV_TEXT_ALIGN_RIGHT, 0);
                }
            } else {
                double t = jnum(it, "temp", 0);
                snprintf(b, sizeof(b), "%.0f°C", t);
                lbl(r, F_BODY, t >= 55 ? C_RED : (t >= 46 ? C_AMBER : C_TEXT), 214, rh / 2 - 10, b);
                lbl(r, F_SMALL, lv_color_eq(sc, C_GREEN) ? C_MUTED : sc, 284, rh / 2 - 9, fault[0] ? "Failed" : (!strcmp(smart, "ok") ? "OK" : smart));
                fmt_int((long)jnum(it, "poh", 0), b, sizeof(b));
                strlcat(b, " h", sizeof(b));
                lv_obj_t *ph = lbl_w(r, F_SMALL, C_MUTED, 350, rh / 2 - 9, 88, b);
                lv_obj_set_style_text_align(ph, LV_TEXT_ALIGN_RIGHT, 0);
            }
            if (lv_obj_get_index(r) < n - 1) rect(r, 18, rh - 1, 420, 1, lv_color_hex(0x202020), 0);
        }
    }
    const cJSON *arr = cJSON_GetObjectItem(h, "arrays");
    hh = jhash(arr);
    if (hh != h_arr_hash) {
        h_arr_hash = hh;
        lv_obj_clean(h_arrays);
        cJSON_ArrayForEach(it, arr) {
            bool aok = jbool(it, "ok", false);
            lv_obj_t *r = box(h_arrays, 0, 0, 264, 62);
            if (lv_obj_get_index(r) > 0) rect(r, 0, 0, 264, 1, C_LINE, 0);
            lbl(r, F_H3, C_TEXT, 0, 8, jstr(it, "name", "?"));
            if (!aok) {
                lv_obj_t *d = lbl(r, F_SMALL, C_RED, 0, 12, "Degraded");
                lv_obj_align(d, LV_ALIGN_TOP_RIGHT, 0, 12);
            }
            if (aok) snprintf(b, sizeof(b), "%s  ·  scrubbed %s", jstr(it, "type", ""), jstr(it, "scrub", "-"));
            else snprintf(b, sizeof(b), "%s", jstr(it, "note", "problem"));
            lbl_w(r, F_SMALL, aok ? C_MUTED : C_RED, 0, 38, 264, b);
        }
    }
    const cJSON *sp = cJSON_GetObjectItem(h, "space");
    hh = jhash(sp);
    if (hh != h_space_hash) {
        h_space_hash = hh;
        lv_obj_clean(h_space);
        cJSON_ArrayForEach(it, sp) {
            double u = jnum(it, "u", 0), t = jnum(it, "s", 1);
            int pct = t > 0 ? (int)(100 * u / t + 0.5) : 0;
            lv_obj_t *r = box(h_space, 0, 0, 264, 22);
            lbl_w(r, F_SMALL, C_TEXT, 0, 0, 84, jstr(it, "n", "?"));
            lv_obj_t *bar = hbar(r, 84, 8, 70, 6);
            bar_set(bar, pct, level_color(pct, 80, 92));
            char us[16], ts[16];
            if (u >= 1000) snprintf(us, sizeof(us), "%.1f TB", u / 1000.0); else snprintf(us, sizeof(us), "%.0f GB", u);
            if (t >= 1000) snprintf(ts, sizeof(ts), "%.0f TB", t / 1000.0); else snprintf(ts, sizeof(ts), "%.0f GB", t);
            snprintf(b, sizeof(b), "%s / %s", us, ts);
            lv_obj_t *v = lbl_w(r, F_KICK, C_MUTED, 160, 3, 104, b);
            lv_obj_set_style_text_align(v, LV_TEXT_ALIGN_RIGHT, 0);
        }
    }
}

static void upd_printer(const cJSON *p)
{
    char b[160], why[40];
    bool ok = fresh(p, 300, why, sizeof(why));
    set_txt(p_stale, why);
    if (!p) return;
    const char *st = jstr(p, "st", "unknown");
    char cap[32];
    strlcpy(cap, st, sizeof(cap));
    if (cap[0] >= 'a' && cap[0] <= 'z') cap[0] -= 32;
    set_txt(p_state, cap);
    lv_color_t sc = C_TEXT;
    if (!strcmp(st, "failed") || !strcmp(st, "offline")) sc = C_RED;
    else if (!strcmp(st, "finished")) sc = C_GREEN;
    else if (!strcmp(st, "paused")) sc = C_AMBER;
    set_col(p_state, ok ? sc : C_MUTED);
    bool active = !strcmp(st, "printing") || !strcmp(st, "paused");
    pill_set(&p_pill, "OFFLINE", C_RED);
    show(p_pill.o, !strcmp(st, "offline"));
    set_txt(p_job, jstr(p, "job", ""));
    int pct = (int)jnum(p, "pct", 0);
    bool show_prog = active || !strcmp(st, "finished") || !strcmp(st, "failed");
    show(p_bar, show_prog);
    show(p_pct, show_prog);
    bar_set(p_bar, pct, !strcmp(st, "paused") ? C_AMBER : (!strcmp(st, "failed") ? C_RED : (!strcmp(st, "finished") ? C_GREEN : C_BLUE)));
    snprintf(b, sizeof(b), "%d%%", pct);
    set_txt(p_pct, b);
    set_txt(p_name, jstr(p, "name", "Printer"));
    strlcpy(s_printer_name, jstr(p, "name", "the printer"), sizeof(s_printer_name));
    snprintf(b, sizeof(b), "Bambu Lab %s", jstr(p, "model", ""));
    set_txt(p_model, b);
    const cJSON *layer = cJSON_GetObjectItem(p, "layer");
    if (cJSON_GetArraySize(layer) == 2 && show_prog) {
        snprintf(b, sizeof(b), "Layer %d of %d", cJSON_GetArrayItem(layer, 0)->valueint, cJSON_GetArrayItem(layer, 1)->valueint);
        set_txt(p_layer, b);
    } else set_txt(p_layer, "");
    if (active && jhas(p, "rem")) {
        int rem = (int)jnum(p, "rem", 0);
        char d[24], eta[8] = "--:--";
        fmt_dur(rem, d, sizeof(d));
        if (power_time_valid()) hhmm(time(NULL) + rem, eta, sizeof(eta));
        if (!strcmp(st, "paused")) snprintf(b, sizeof(b), "%s left  ·  waiting", d);
        else snprintf(b, sizeof(b), "%s left  ·  done at %s", d, eta);
        set_txt(p_rem, b);
    } else set_txt(p_rem, "");
    const cJSON *noz = cJSON_GetObjectItem(p, "noz"), *bed = cJSON_GetObjectItem(p, "bed");
    if (cJSON_GetArraySize(noz) == 2) {
        snprintf(b, sizeof(b), "%.0f°C", cJSON_GetArrayItem(noz, 0)->valuedouble);
        set_txt(p_noz, b);
        snprintf(b, sizeof(b), "target %.0f°C", cJSON_GetArrayItem(noz, 1)->valuedouble);
        set_txt(p_noz_t, b);
    }
    if (cJSON_GetArraySize(bed) == 2) {
        snprintf(b, sizeof(b), "%.0f°C", cJSON_GetArrayItem(bed, 0)->valuedouble);
        set_txt(p_bed, b);
        snprintf(b, sizeof(b), "target %.0f°C", cJSON_GetArrayItem(bed, 1)->valuedouble);
        set_txt(p_bed_t, b);
    }
    /* AMS: this job's sliced colours per slot */
    const cJSON *fil = cJSON_GetObjectItem(p, "fil");
    uint32_t fh = jhash(fil);
    if (fh != p_fil_hash) {
        p_fil_hash = fh;
        bool used[4] = {0};
        lv_color_t col[4];
        lv_obj_clean(p_ams_leg);
        const cJSON *f;
        int nf = 0;
        cJSON_ArrayForEach(f, fil) {
            const char *s = jstr(f, "s", "");
            lv_color_t c = hex6(jstr(f, "c", ""), C_FAINT);
            if (s[0] == 'A' && s[1] >= '1' && s[1] <= '4') { used[s[1] - '1'] = true; col[s[1] - '1'] = c; }
            if (nf++ >= 4) continue;
            lv_obj_t *row = box(p_ams_leg, 0, 0, 102, 20);
            lv_obj_t *d = rect(row, 0, 2, 6, 16, c, 3);   /* filament strip, as in the queue */
            lv_obj_set_style_border_color(d, lv_color_hex(0x585858), 0);
            lv_obj_set_style_border_width(d, 1, 0);
            snprintf(b, sizeof(b), "%s %s %.0fg", s[0] ? s : "-", jstr(f, "t", ""), jnum(f, "g", 0));
            lbl_w(row, F_KICK, C_TEXT, 18, 3, 84, b);
        }
        for (int i = 0; i < 4; i++) ams_window(i, used[i] ? col[i] : C_FAINT, used[i]);
        show(p_ams_none, nf == 0);
    }
    const cJSON *hms = cJSON_GetObjectItem(p, "hms");
    int nh = cJSON_GetArraySize(hms);
    if (nh > 0) {
        const cJSON *h0 = cJSON_GetArrayItem(hms, 0);
        snprintf(b, sizeof(b), LV_SYMBOL_WARNING "  %s%s", cJSON_IsString(h0) ? h0->valuestring : jstr(h0, "msg", "HMS error"),
                 nh > 1 ? "  (+more)" : "");
        set_txt(p_hms_l, b);
    }
    show(p_hms, nh > 0);
    show(p_state, nh == 0);
    upd_queue(p);
}

static void upd_power(const cJSON *pw)
{
    char b[96], c[32], why[40];
    const cJSON *p = pw ? cJSON_GetObjectItem(pw, "p110") : NULL;
    bool ok = fresh(p, 300, why, sizeof(why));
    set_txt(w_stale, why);
    if (p && jhas(p, "w")) {
        snprintf(b, sizeof(b), "%.0f W", jnum(p, "w", 0));
        set_txt(w_watts, ok ? b : "--");
        bool on = jbool(p, "on", true);
        pill_set(&w_pill, "SWITCHED OFF", C_FAINT);
        show(w_pill.o, !on);
        snprintf(b, sizeof(b), "%.2f kWh", jnum(p, "today", 0));
        set_txt(w_today, b);
        fmt_rs(jnum(p, "cost_today", 0), true, c, sizeof(c));
        set_txt(w_today_rs, c);
        snprintf(b, sizeof(b), "%.1f kWh", jnum(p, "month", 0));
        set_txt(w_month, b);
        fmt_rs(jnum(p, "cost_month", 0), true, c, sizeof(c));
        set_txt(w_month_rs, c);
    }
    const cJSON *ap = pw ? cJSON_GetObjectItem(pw, "apdcl") : NULL;
    for (int i = 0; i < 2; i++) {
        const cJSON *m = cJSON_GetArrayItem(ap, i);
        if (!m) continue;
        const char *lab = jstr(m, "label", i ? "Office" : "Home");
        set_txt(m_label[i], lab);
        bool mok = fresh(m, 2 * 86400, why, sizeof(why));
        if (mok && jhas(m, "bal")) {
            double bal = jnum(m, "bal", 0);
            fmt_rs(bal, true, b, sizeof(b));
            set_txt(m_bal[i], b);
            set_col(m_bal[i], bal_color(bal));
            double days = jnum(m, "days", -1);
            if (days >= 0) {
                snprintf(b, sizeof(b), "About %.0f days left", days);
                set_txt(m_days[i], b);
                bar_set(m_bar[i], (int)(days * 100 / 60), days < 7 ? C_RED : (days < 15 ? C_AMBER : C_GREEN));
            }
            if (jhas(m, "y_units")) {
                fmt_rs(jnum(m, "y_rs", 0), true, c, sizeof(c));
                snprintf(b, sizeof(b), "Yesterday  %.2f units  ·  %s", jnum(m, "y_units", 0), c);
                set_txt(m_yday[i], b);
            }
            char t[8];
            hhmm((time_t)jnum(m, "ts", 0), t, sizeof(t));
            snprintf(b, sizeof(b), "updated %s", t);
            set_txt(m_upd[i], power_time_valid() ? b : "");
            set_col(m_upd[i], C_MUTED);
        } else {
            set_txt(m_bal[i], "--");
            set_col(m_bal[i], C_MUTED);
            set_txt(m_upd[i], why);
            set_col(m_upd[i], C_RED);
        }
    }
}

void ui_update(const cJSON *root)
{
    if (!root) return;
    const cJSON *hl = cJSON_GetObjectItem(root, "homelab");
    upd_ambient(cJSON_GetObjectItem(root, "ambient"));
    upd_media(cJSON_GetObjectItem(root, "media"));
    upd_services(hl);
    upd_storage(hl);
    upd_printer(cJSON_GetObjectItem(root, "printer"));
    upd_power(cJSON_GetObjectItem(root, "power"));
    upd_claude(cJSON_GetObjectItem(root, "claude"));
    upd_alerts(cJSON_GetObjectItem(root, "alerts"));
    bool newer = ota_is_newer(jstr(root, "fw", ""));
    set_col(s_tb_ota_l, newer ? C_ACCENT : C_MUTED);
    lv_obj_set_style_border_color(s_tb_ota, newer ? C_ACCENT : C_LINE, 0);
    lv_obj_set_style_shadow_opa(s_tb_ota, newer ? LV_OPA_50 : 0, 0);
}

void ui_tick(void)
{
    static int last_min = -1;
    static int64_t last_bar;
    time_t now = time(NULL);
    struct tm t;
    localtime_r(&now, &t);
    if (t.tm_min != last_min && power_time_valid()) {
        last_min = t.tm_min;
        char b[48];
        strftime(b, sizeof(b), "%H:%M", &t);
        set_txt(s_tb_time, b);
        set_txt(a_clock, b);
        strftime(b, sizeof(b), "%d %B %Y", &t);
        set_txt(a_date, b[0] == '0' ? b + 1 : b);
        strftime(b, sizeof(b), "%A", &t);
        set_txt(a_day, b);
    }
    int64_t ms = esp_timer_get_time() / 1000;
    if (ms - last_bar > 5000) {
        last_bar = ms;
        char b[48];
        if (net_up()) snprintf(b, sizeof(b), LV_SYMBOL_WIFI "  %d dBm", net_rssi());
        else snprintf(b, sizeof(b), LV_SYMBOL_WIFI "  off");
        set_txt(s_tb_wifi, b);
        set_col(s_tb_wifi, net_up() && net_rssi() > -72 ? C_MUTED : C_AMBER);
        if (g_last_fetch_failed && g_last_fetch_ok) {
            char hm[8];
            hhmm(g_last_fetch_ok, hm, sizeof(hm));
            snprintf(b, sizeof(b), "offline  ·  data from %s", hm);
            set_txt(s_tb_status, b);
        } else if (g_last_fetch_failed) set_txt(s_tb_status, "offline");
        else set_txt(s_tb_status, "");
        lv_obj_set_x(s_tb_status, s_page == 0 ? M + 2 : 96);
    }
    static int64_t last_about;
    if (!lv_obj_has_flag(s_about, LV_OBJ_FLAG_HIDDEN) && ms - last_about > 1000) { last_about = ms; about_refresh(); }
    if (s_toast_until && ms > s_toast_until) {
        s_toast_until = 0;
        show(s_toast, false);
    }
}

void ui_toast(const char *msg)
{
    lv_label_set_text(s_toast, msg);
    show(s_toast, true);
    s_toast_until = esp_timer_get_time() / 1000 + 3000;
}

static void fmt_span(long s, char *out, size_t n)
{
    if (s < 0) s = 0;
    if (s >= 86400) snprintf(out, n, "%ldd %ldh %ldm", s / 86400, (s % 86400) / 3600, (s % 3600) / 60);
    else if (s >= 3600) snprintf(out, n, "%ldh %ldm", s / 3600, (s % 3600) / 60);
    else snprintf(out, n, "%ldm %lds", s / 60, s % 60);
}
static void about_refresh(void)
{
    char b[400], hw[160], a[40], c[40], since[32] = "-";
    const esp_app_desc_t *d = esp_app_get_description();
    board_describe(hw, sizeof(hw));
    snprintf(b, sizeof(b), "Waveshare ESP32-S3-Touch-LCD-4.3  \u00B7  800\u00D7480\n%s\n"
             "Firmware %s  \u00B7  built %s %s  \u00B7  ESP-IDF %s", hw, d->version, d->date, d->time, d->idf_ver);
    set_txt(s_about_sys, b);
    time_t pon = power_on_since();
    fmt_span(pon ? (long)(time(NULL) - pon) : 0, a, sizeof(a));
    fmt_span((long)(esp_timer_get_time() / 1000000), c, sizeof(c));
    if (pon) {
        struct tm tm;
        localtime_r(&pon, &tm);
        strftime(since, sizeof(since), "%d %b, %H:%M", &tm);
    }
    snprintf(b, sizeof(b), "Running %s\nsince %s\nAwake now %s\nWoke by %s", pon ? a : "-", since, c, g_wake_name);
    set_txt(s_about_up, b);
    snprintf(b, sizeof(b), "%s  \u00B7  %d dBm\nIP %s\nRAM free %u KB\nPSRAM free %u KB", net_ssid(), net_rssi(), net_ip(),
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
    set_txt(s_about_net, b);
}

void ui_about_open(void) { about_clicked(NULL); }

void ui_queue_started(int id)
{
    /* drop the row at once (the server hides it too) and show the printer */
    for (int i = (int)lv_obj_get_child_count(q_list) - 1; i >= 0; i--) {
        lv_obj_t *r = lv_obj_get_child(q_list, i);
        if ((int)(intptr_t)lv_obj_get_user_data(r) == id) lv_obj_delete(r);
    }
    q_hash = 0;
    ui_set_page("printer");
}

bool ui_diag_visible(void) { return !lv_obj_has_flag(s_diag, LV_OBJ_FLAG_HIDDEN); }
void ui_toggle_diag(void)
{
    bool v = !ui_diag_visible();
    show(s_diag, v);
    show(s_scrim, v);
    if (v) ui_diag_refresh();
}

void ui_diag_refresh(void)
{
    char b[640], lf[16] = "never";
    const esp_app_desc_t *d = esp_app_get_description();
    if (g_last_fetch_ok) hhmm(g_last_fetch_ok, lf, sizeof(lf));
    int64_t up = esp_timer_get_time() / 1000000;
    snprintf(b, sizeof(b),
             "DIAGNOSTICS  (tap to close)\n\n"
             "Firmware   %s (%s %s)\n"
             "Wi-Fi      %s  %s  RSSI %d dBm\n"
             "Last fetch %s%s  (%lu ms)\n"
             "Battery    not measurable on this board\n"
             "Heap       %u KB internal free, %u KB PSRAM free\n"
             "Die temp   %.1f °C\n"
             "Wake       %s, up %llds\n"
             "Flush      %lu ms (last)",
             d->version, d->date, d->time, net_ssid(), net_ip(), net_rssi(), lf, g_last_fetch_failed ? " (last attempt failed)" : "", (unsigned long)net_last_request_ms(),
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024), (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024),
             board_die_temp(), g_wake_name, up, (unsigned long)display_last_flush_ms());
    set_txt(s_diag_l, b);
}
