#pragma once
typedef struct { const char *version, *date, *time, *idf_ver; } esp_app_desc_t;
static inline const esp_app_desc_t *esp_app_get_description(void) { static esp_app_desc_t d = {"0.5.6", "Dec  9 2026", "17:20:00", "v5.4.3"}; return &d; }
