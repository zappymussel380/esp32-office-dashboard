#include "config.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nvs.h"
#include "esp_log.h"

static const char *TAG = "cfg";
dash_cfg_t g_cfg;

typedef enum { T_STR, T_U16, T_U8 } ftype_t;
typedef struct { const char *key; ftype_t t; void *p; size_t sz; bool secret; const char *def; } field_t;

static field_t s_fields[] = {
    {"ssid0", T_STR, g_cfg.ssid[0], 33, false, ""},
    {"pass0", T_STR, g_cfg.pass[0], 65, true, ""},
    {"ssid1", T_STR, g_cfg.ssid[1], 33, false, ""},
    {"pass1", T_STR, g_cfg.pass[1], 65, true, ""},
    {"ssid2", T_STR, g_cfg.ssid[2], 33, false, ""},
    {"pass2", T_STR, g_cfg.pass[2], 65, true, ""},
    {"ssid3", T_STR, g_cfg.ssid[3], 33, false, ""},
    {"pass3", T_STR, g_cfg.pass[3], 65, true, ""},
    {"ssid4", T_STR, g_cfg.ssid[4], 33, false, ""},
    {"pass4", T_STR, g_cfg.pass[4], 65, true, ""},
    {"url", T_STR, g_cfg.url, 128, false, "mock"},
    {"token", T_STR, g_cfg.token, 128, true, ""},
    {"idle_s", T_U16, &g_cfg.idle_s, 0, false, "1800"},   /* 30 min (was 60 s before cfgv 2) */
    {"check_s", T_U16, &g_cfg.check_s, 0, false, "600"},
    {"quiet_start", T_U8, &g_cfg.quiet_start, 0, false, "21"},
    {"quiet_end", T_U8, &g_cfg.quiet_end, 0, false, "9"},
    {"poll_s", T_U16, &g_cfg.poll_s, 0, false, "15"},
    {"touch_wake", T_U8, &g_cfg.touch_wake, 0, false, "0"},
};
#define NFIELDS (sizeof(s_fields) / sizeof(s_fields[0]))

static void apply(field_t *f, const char *v)
{
    switch (f->t) {
    case T_STR: strlcpy((char *)f->p, v, f->sz); break;
    case T_U16: *(uint16_t *)f->p = (uint16_t)strtoul(v, NULL, 10); break;
    case T_U8: *(uint8_t *)f->p = (uint8_t)strtoul(v, NULL, 10); break;
    }
}

void cfg_load(void)
{
    nvs_handle_t h;
    bool open = nvs_open("dash", NVS_READONLY, &h) == ESP_OK;
    for (size_t i = 0; i < NFIELDS; i++) {
        char buf[160];
        size_t len = sizeof(buf);
        /* NVS keys max 15 chars: all keys above fit */
        if (open && nvs_get_str(h, s_fields[i].key, buf, &len) == ESP_OK) apply(&s_fields[i], buf);
        else apply(&s_fields[i], s_fields[i].def);
    }
    /* settings migrations, run once per version */
    char ver[8] = "1";
    size_t vl = sizeof(ver);
    if (open) nvs_get_str(h, "cfgv", ver, &vl);
    if (open) nvs_close(h);
    if (atoi(ver) < 2) {
        if (g_cfg.idle_s == 60) {          /* the old default: screen now stays on 30 min (Rishabh, 2026-12-09) */
            g_cfg.idle_s = 1800;
            cfg_set("idle_s", "1800");
        }
        nvs_handle_t w;                    /* not a user setting: write the marker directly */
        if (nvs_open("dash", NVS_READWRITE, &w) == ESP_OK) {
            nvs_set_str(w, "cfgv", "2");
            nvs_commit(w);
            nvs_close(w);
        }
    }
    if (g_cfg.idle_s < 10) g_cfg.idle_s = 10;
    if (g_cfg.check_s < 60) g_cfg.check_s = 60;
    if (g_cfg.poll_s < 5) g_cfg.poll_s = 5;
}

esp_err_t cfg_set(const char *key, const char *val)
{
    for (size_t i = 0; i < NFIELDS; i++) {
        if (strcmp(s_fields[i].key, key)) continue;
        nvs_handle_t h;
        esp_err_t err = nvs_open("dash", NVS_READWRITE, &h);
        if (err != ESP_OK) return err;
        err = nvs_set_str(h, key, val);
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
        if (err == ESP_OK) apply(&s_fields[i], val);
        ESP_LOGI(TAG, "set %s -> %s", key, s_fields[i].secret ? "<hidden>" : val);
        return err;
    }
    return ESP_ERR_NOT_FOUND;
}

void cfg_print(void)
{
    for (size_t i = 0; i < NFIELDS; i++) {
        field_t *f = &s_fields[i];
        char v[160];
        switch (f->t) {
        case T_STR: snprintf(v, sizeof(v), "%s", f->secret ? (((char *)f->p)[0] ? "<set>" : "<empty>") : (char *)f->p); break;
        case T_U16: snprintf(v, sizeof(v), "%u", *(uint16_t *)f->p); break;
        case T_U8: snprintf(v, sizeof(v), "%u", *(uint8_t *)f->p); break;
        }
        printf("  %-12s %s\n", f->key, v);
    }
}

bool cfg_has_wifi(void)
{
    for (int i = 0; i < CFG_MAX_WIFI; i++) if (g_cfg.ssid[i][0]) return true;
    return false;
}

bool cfg_is_mock(void) { return g_cfg.url[0] == 0 || strcmp(g_cfg.url, "mock") == 0; }


/* Client certificate / key for mTLS (keys "ccert", "ckey"). Never logged. */
char *cfg_pem_load(const char *key)
{
    nvs_handle_t h;
    if (nvs_open("dash", NVS_READONLY, &h) != ESP_OK) return NULL;
    size_t len = 0;
    char *p = NULL;
    if (nvs_get_str(h, key, NULL, &len) == ESP_OK && len > 1) {
        p = malloc(len);
        if (p && nvs_get_str(h, key, p, &len) != ESP_OK) { free(p); p = NULL; }
    }
    nvs_close(h);
    return p;
}

esp_err_t cfg_pem_save(const char *key, const char *pem)
{
    nvs_handle_t h;
    esp_err_t e = nvs_open("dash", NVS_READWRITE, &h);
    if (e != ESP_OK) return e;
    e = pem ? nvs_set_str(h, key, pem) : nvs_erase_key(h, key);
    if (e == ESP_ERR_NVS_NOT_FOUND) e = ESP_OK;
    if (e == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    return e;
}
