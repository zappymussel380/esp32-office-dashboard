#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#define CFG_MAX_WIFI 5
typedef struct {
    char ssid[CFG_MAX_WIFI][33];
    char pass[CFG_MAX_WIFI][65];
    char url[128];        /* base URL, e.g. http://dash.lan:8080 ; "mock" = embedded JSON */
    char token[128];      /* bearer token */
    uint16_t idle_s;      /* AWAKE idle timeout */
    uint16_t check_s;     /* CHECK interval */
    uint8_t quiet_start;  /* hour, local */
    uint8_t quiet_end;
    uint16_t poll_s;      /* /dash poll while awake */
    uint8_t touch_wake;   /* 1 = GT911 INT as deep-sleep wake source (needs testing) */
} dash_cfg_t;

extern dash_cfg_t g_cfg;
void cfg_load(void);
esp_err_t cfg_set(const char *key, const char *val); /* persists to NVS */
void cfg_print(void);
bool cfg_has_wifi(void);
bool cfg_is_mock(void);
char *cfg_pem_load(const char *key);                 /* malloc'd PEM from NVS or NULL */
esp_err_t cfg_pem_save(const char *key, const char *pem); /* pem NULL = erase */
