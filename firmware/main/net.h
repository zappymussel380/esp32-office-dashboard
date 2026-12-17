#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"

esp_err_t net_connect(int timeout_ms);   /* tries the RTC-cached AP first, then each configured SSID */
void net_stop(void);
/* While awake: if the signal is weak, switch to a configured network at least 8 dB stronger. */
void net_roam_check(void);
bool net_up(void);
int net_rssi(void);
const char *net_ip(void);
const char *net_ssid(void);
/* GET/POST base_url + path with bearer token. *out is malloc'd and NUL-terminated (caller frees). */
esp_err_t net_get(const char *path, char **out, int timeout_ms);
esp_err_t net_post(const char *path, const char *json, char **out, int timeout_ms);
void net_sntp(int wait_ms);            /* 0 = just re-trigger a sync (no wait) */
uint32_t net_last_request_ms(void);
/* Short status line sent as X-Dash-Info with every request (boot timing, cache use); logged by the aggregator. */
extern char g_dev_info[200];
/* For esp_https_ota: same URL base, pinned roots and client cert as net_get; auth via net_http_auth. */
#include "esp_http_client.h"
void net_http_config(esp_http_client_config_t *c, const char *path, char *url, size_t n, int timeout_ms);
esp_err_t net_http_auth(esp_http_client_handle_t h);    /* duration of the last GET/POST incl. any handshake */
void net_scan_print(void);
