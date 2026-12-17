#include "net.h"
#include <string.h>
#include <stdlib.h>
#include <time.h>
#include "config.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_event.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_log.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "esp_sntp.h"
#include "esp_timer.h"
#include "freertos/semphr.h"

static const char *TAG = "net";
static EventGroupHandle_t s_ev;
#define BIT_UP BIT0
#define BIT_FAIL BIT1
static bool s_init, s_up;
static char s_ip[16] = "-";
static esp_netif_t *s_netif;
static int s_cur = -1;

/* Survives deep sleep: last good AP for a fast CHECK connect. */
char g_dev_info[200];
RTC_DATA_ATTR static struct { uint32_t magic; int8_t idx; uint8_t bssid[6]; uint8_t channel; } s_rtc;
#define RTC_MAGIC 0xDA5B0001

static void on_event(void *a, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        s_up = false;
        xEventGroupSetBits(s_ev, BIT_FAIL);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = data;
        snprintf(s_ip, sizeof(s_ip), IPSTR, IP2STR(&e->ip_info.ip));
        s_up = true;
        xEventGroupSetBits(s_ev, BIT_UP);
    }
}

static void wifi_init_once(void)
{
    if (s_init) return;
    s_ev = xEventGroupCreate();
    esp_netif_init();
    esp_event_loop_create_default();
    s_netif = esp_netif_create_default_wifi_sta();
    wifi_init_config_t c = WIFI_INIT_CONFIG_DEFAULT();
    esp_wifi_init(&c);
    esp_wifi_set_storage(WIFI_STORAGE_RAM);
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL);
    esp_wifi_set_mode(WIFI_MODE_STA);
    esp_wifi_start();
    esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
    s_init = true;
}

/* A candidate network seen in a scan: configured slot + the exact SSID bytes, BSSID and channel heard. */
typedef struct { int idx; char ssid[33]; uint8_t bssid[6]; uint8_t ch; int rssi; } cand_t;

/* SSID match that ignores the curly vs straight apostrophe phones like to use ("Rishabh's" / "Rishabh\u2019s"). */
static bool ssid_eq(const char *a, const char *b)
{
    while (*a && *b) {
        bool qa = (uint8_t)a[0] == 0xE2 && (uint8_t)a[1] == 0x80 && (uint8_t)a[2] == 0x99;
        bool qb = (uint8_t)b[0] == 0xE2 && (uint8_t)b[1] == 0x80 && (uint8_t)b[2] == 0x99;
        char ca = qa ? '\'' : *a, cb = qb ? '\'' : *b;
        if (ca != cb) return false;
        a += qa ? 3 : 1;
        b += qb ? 3 : 1;
    }
    return !*a && !*b;
}

/* Scan and return configured networks in view, strongest first (best AP per slot). */
static int scan_candidates(cand_t *out, int max)
{
    wifi_scan_config_t sc = {.show_hidden = false};
    if (esp_wifi_scan_start(&sc, true) != ESP_OK) return 0;
    uint16_t n = 32;
    wifi_ap_record_t *recs = calloc(n, sizeof(*recs));
    if (!recs) { esp_wifi_clear_ap_list(); return 0; }
    esp_wifi_scan_get_ap_records(&n, recs);
    int k = 0;
    for (int i = 0; i < n; i++)
        for (int s = 0; s < CFG_MAX_WIFI; s++) {
            if (!g_cfg.ssid[s][0] || !ssid_eq((char *)recs[i].ssid, g_cfg.ssid[s])) continue;
            int j = 0;
            while (j < k && out[j].idx != s) j++;
            if (j == k && k < max) k++;
            else if (j == k || out[j].rssi >= recs[i].rssi) break;
            out[j].idx = s;
            strlcpy(out[j].ssid, (char *)recs[i].ssid, sizeof(out[j].ssid));
            memcpy(out[j].bssid, recs[i].bssid, 6);
            out[j].ch = recs[i].primary;
            out[j].rssi = recs[i].rssi;
            break;
        }
    free(recs);
    for (int a = 1; a < k; a++)            /* insertion sort, strongest first */
        for (int b = a; b > 0 && out[b].rssi > out[b - 1].rssi; b--) {
            cand_t t = out[b]; out[b] = out[b - 1]; out[b - 1] = t;
        }
    for (int i = 0; i < k; i++) ESP_LOGI(TAG, "in view: %s %d dBm ch%d", out[i].ssid, out[i].rssi, out[i].ch);
    return k;
}

static bool try_ap_ex(int idx, const cand_t *c, bool use_cache, int timeout_ms);
static bool try_ap(int idx, bool use_cache, int timeout_ms) { return try_ap_ex(idx, NULL, use_cache, timeout_ms); }

static bool try_ap_ex(int idx, const cand_t *c, bool use_cache, int timeout_ms)
{
    wifi_config_t wc = {0};
    strlcpy((char *)wc.sta.ssid, c ? c->ssid : g_cfg.ssid[idx], sizeof(wc.sta.ssid));
    strlcpy((char *)wc.sta.password, g_cfg.pass[idx], sizeof(wc.sta.password));
    wc.sta.threshold.authmode = g_cfg.pass[idx][0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    wc.sta.scan_method = WIFI_FAST_SCAN;
    if (use_cache) {
        memcpy(wc.sta.bssid, s_rtc.bssid, 6);
        wc.sta.bssid_set = true;
        wc.sta.channel = s_rtc.channel;
    } else if (c) {                       /* the strongest AP the scan heard for this network */
        memcpy(wc.sta.bssid, c->bssid, 6);
        wc.sta.bssid_set = true;
        wc.sta.channel = c->ch;
    }
    esp_wifi_disconnect();
    xEventGroupClearBits(s_ev, BIT_UP | BIT_FAIL);
    esp_wifi_set_config(WIFI_IF_STA, &wc);
    esp_wifi_connect();
    EventBits_t b = xEventGroupWaitBits(s_ev, BIT_UP | BIT_FAIL, pdTRUE, pdFALSE, pdMS_TO_TICKS(timeout_ms));
    if (!(b & BIT_UP)) return false;
    wifi_ap_record_t ap;
    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        s_rtc.magic = RTC_MAGIC; s_rtc.idx = idx; s_rtc.channel = ap.primary;
        memcpy(s_rtc.bssid, ap.bssid, 6);
    }
    s_cur = idx;
    ESP_LOGI(TAG, "connected to %s ip %s", (char *)wc.sta.ssid, s_ip);
    return true;
}

esp_err_t net_connect(int timeout_ms)
{
    if (!cfg_has_wifi()) return ESP_ERR_INVALID_STATE;
    wifi_init_once();
    if (s_up) return ESP_OK;
    int64_t deadline = esp_log_timestamp() + timeout_ms;
    if (s_rtc.magic == RTC_MAGIC && s_rtc.idx >= 0 && s_rtc.idx < CFG_MAX_WIFI && g_cfg.ssid[s_rtc.idx][0]) {
        if (try_ap(s_rtc.idx, true, timeout_ms > 4000 ? 4000 : timeout_ms)) return ESP_OK;
    }
    /* last AP gone: scan and take the strongest configured network in view */
    cand_t cs[CFG_MAX_WIFI];
    int k = scan_candidates(cs, CFG_MAX_WIFI);
    for (int i = 0; i < k; i++) {
        int left = (int)(deadline - esp_log_timestamp());
        if (left <= 500) return ESP_ERR_TIMEOUT;
        if (try_ap_ex(cs[i].idx, &cs[i], false, left > 8000 ? 8000 : left)) return ESP_OK;
    }
    if (k) return ESP_ERR_TIMEOUT;
    for (int i = 0; i < CFG_MAX_WIFI; i++) {   /* nothing heard (hidden SSID?): try each in turn */
        int left = (int)(deadline - esp_log_timestamp());
        if (left <= 500) break;
        if (g_cfg.ssid[i][0] && try_ap(i, false, left > 8000 ? 8000 : left)) return ESP_OK;
    }
    return ESP_ERR_TIMEOUT;
}

void net_roam_check(void)
{
    if (!s_up) return;
    int cur = net_rssi();
    if (cur > -67) return;                    /* good enough: don't disturb traffic with a scan */
    cand_t cs[CFG_MAX_WIFI];
    int k = scan_candidates(cs, CFG_MAX_WIFI);
    wifi_ap_record_t ap;
    if (!k || esp_wifi_sta_get_ap_info(&ap) != ESP_OK) return;
    if (!memcmp(cs[0].bssid, ap.bssid, 6) || cs[0].rssi < cur + 8) return;
    ESP_LOGI(TAG, "roaming: %s %d dBm -> %s %d dBm", (char *)ap.ssid, cur, cs[0].ssid, cs[0].rssi);
    int old = s_cur;
    if (!try_ap_ex(cs[0].idx, &cs[0], false, 8000)) {
        ESP_LOGW(TAG, "roam failed; back to %s", g_cfg.ssid[old]);
        if (!try_ap(old, true, 8000)) net_connect(15000);
    }
}

void net_stop(void)
{
    if (!s_init) return;
    esp_wifi_disconnect();
    esp_wifi_stop();
    s_up = false;
}

bool net_up(void) { return s_up; }
const char *net_ip(void) { return s_up ? s_ip : "-"; }
const char *net_ssid(void) { return (s_up && s_cur >= 0) ? g_cfg.ssid[s_cur] : "-"; }
int net_rssi(void)
{
    int r = 0;
    if (s_up && esp_wifi_sta_get_rssi(&r) == ESP_OK) return r;
    return 0;
}

typedef struct { char *buf; int len, cap; } acc_t;
static esp_err_t http_ev(esp_http_client_event_t *e)
{
    acc_t *a = e->user_data;
    if (e->event_id == HTTP_EVENT_ON_DATA && a) {
        if (a->len + e->data_len + 1 > a->cap) {
            int nc = (a->len + e->data_len + 1) * 2;
            if (nc > 64 * 1024) return ESP_FAIL;
            char *nb = heap_caps_realloc(a->buf, nc, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);   /* response body: PSRAM */
            if (!nb) nb = realloc(a->buf, nc);
            if (!nb) return ESP_FAIL;
            a->buf = nb; a->cap = nc;
        }
        memcpy(a->buf + a->len, e->data, e->data_len);
        a->len += e->data_len;
        a->buf[a->len] = 0;
    }
    return ESP_OK;
}

/* Pinned trust: ISRG Root X1 + X2 only (Let's Encrypt; Gen-Y roots are served cross-signed by these). */
extern const char isrg_roots_pem_start[] asm("_binary_isrg_roots_pem_start");
static char *s_ccert, *s_ckey;
static bool s_pem_loaded;

static void load_client_cert(void)
{
    if (s_pem_loaded) return;
    s_pem_loaded = true;
    s_ccert = cfg_pem_load("ccert");
    s_ckey = cfg_pem_load("ckey");
    ESP_LOGI(TAG, "client cert: %s", s_ccert && s_ckey ? "loaded" : "none");
    if (!(s_ccert && s_ckey)) { free(s_ccert); free(s_ckey); s_ccert = s_ckey = NULL; }
}

/* One persistent client: with nginx keep-alive (75 s) and 15 s polls the TLS + client-cert
 * handshake happens once per wake instead of on every poll (less time, heat and failures). */
static esp_http_client_handle_t s_h;
static SemaphoreHandle_t s_http_mx;
static acc_t s_acc;
static uint32_t s_last_ms;

uint32_t net_last_request_ms(void) { return s_last_ms; }

void net_http_config(esp_http_client_config_t *c, const char *path, char *url, size_t n, int timeout_ms)
{
    snprintf(url, n, "%s%s", g_cfg.url, path);
    memset(c, 0, sizeof(*c));
    c->url = url;
    c->timeout_ms = timeout_ms;
    c->keep_alive_enable = true;
    c->buffer_size = 4096;
    if (strncmp(url, "https", 5) == 0) {
        load_client_cert();
        c->cert_pem = isrg_roots_pem_start;
        c->client_cert_pem = s_ccert;
        c->client_key_pem = s_ckey;
    }
}

esp_err_t net_http_auth(esp_http_client_handle_t h)
{
    if (!g_cfg.token[0]) return ESP_OK;
    char auth[160];
    snprintf(auth, sizeof(auth), "Bearer %s", g_cfg.token);
    return esp_http_client_set_header(h, "Authorization", auth);
}

static void http_drop(void)
{
    if (s_h) { esp_http_client_cleanup(s_h); s_h = NULL; }
}

static esp_err_t http_once(esp_http_client_method_t m, const char *url, const char *body, int timeout_ms, int *status)
{
    if (!s_h) {
        esp_http_client_config_t c = {
            .url = url, .timeout_ms = timeout_ms, .event_handler = http_ev, .user_data = &s_acc,
            .keep_alive_enable = true,
        };
        if (strncmp(url, "https", 5) == 0) {
            load_client_cert();
            c.cert_pem = isrg_roots_pem_start;
            c.client_cert_pem = s_ccert;
            c.client_key_pem = s_ckey;
        }
        s_h = esp_http_client_init(&c);
        if (!s_h) return ESP_ERR_NO_MEM;
        if (g_cfg.token[0]) {
            char auth[160];
            snprintf(auth, sizeof(auth), "Bearer %s", g_cfg.token);
            esp_http_client_set_header(s_h, "Authorization", auth);
        }
    } else {
        esp_http_client_set_url(s_h, url);
        esp_http_client_set_timeout_ms(s_h, timeout_ms);
    }
    esp_http_client_set_method(s_h, m);
    if (g_dev_info[0]) esp_http_client_set_header(s_h, "X-Dash-Info", g_dev_info);
    if (body) {
        esp_http_client_set_header(s_h, "Content-Type", "application/json");
        esp_http_client_set_post_field(s_h, body, strlen(body));
    } else {
        esp_http_client_delete_header(s_h, "Content-Type");
        esp_http_client_set_post_field(s_h, NULL, 0);
    }
    free(s_acc.buf);
    memset(&s_acc, 0, sizeof(s_acc));
    esp_err_t err = esp_http_client_perform(s_h);
    *status = esp_http_client_get_status_code(s_h);
    return err;
}

static esp_err_t request(esp_http_client_method_t m, const char *path, const char *body, char **out, int timeout_ms)
{
    if (!s_up) return ESP_ERR_INVALID_STATE;
    if (!s_http_mx) s_http_mx = xSemaphoreCreateMutex();
    xSemaphoreTake(s_http_mx, portMAX_DELAY);
    char url[256];
    snprintf(url, sizeof(url), "%s%s", g_cfg.url, path);
    int64_t t0 = esp_timer_get_time();
    int status = 0;
    bool reused = s_h != NULL;
    esp_err_t err = http_once(m, url, body, timeout_ms, &status);
    if (err != ESP_OK && reused) {          /* server closed the idle connection: retry fresh */
        http_drop();
        err = http_once(m, url, body, timeout_ms, &status);
    }
    s_last_ms = (uint32_t)((esp_timer_get_time() - t0) / 1000);
    if (err != ESP_OK) http_drop();
    if (err == ESP_OK && status != 200) {
        ESP_LOGW(TAG, "%s -> HTTP %d", path, status);
        err = ESP_FAIL;
    }
    /* POST callers also get the body of an HTTP error ({"error": "..."}) to show the reason */
    if (out && (err == ESP_OK || (status && m == HTTP_METHOD_POST))) {
        *out = s_acc.buf ? s_acc.buf : strdup("");
        s_acc.buf = NULL;
    } else {
        free(s_acc.buf);
    }
    memset(&s_acc, 0, sizeof(s_acc));
    xSemaphoreGive(s_http_mx);
    return err;
}

esp_err_t net_get(const char *path, char **out, int timeout_ms) { return request(HTTP_METHOD_GET, path, NULL, out, timeout_ms); }
esp_err_t net_post(const char *path, const char *json, char **out, int timeout_ms) { return request(HTTP_METHOD_POST, path, json, out, timeout_ms); }

void net_sntp(int wait_ms)
{
    static bool started;
    if (!s_up) return;
    if (!started) {
        esp_sntp_config_t c = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
        esp_netif_sntp_init(&c);
        started = true;
    }
    else if (wait_ms == 0) esp_sntp_restart();   /* periodic retry from net_task */
    if (wait_ms && esp_netif_sntp_sync_wait(pdMS_TO_TICKS(wait_ms)) == ESP_OK) ESP_LOGI(TAG, "time synced");
}

void net_scan_print(void)
{
    wifi_init_once();
    wifi_scan_config_t sc = {.show_hidden = false};
    if (esp_wifi_scan_start(&sc, true) != ESP_OK) { printf("scan failed\n"); return; }
    uint16_t n = 30;
    wifi_ap_record_t *recs = calloc(n, sizeof(*recs));
    if (!recs) return;
    esp_wifi_scan_get_ap_records(&n, recs);
    for (int i = 0; i < n; i++)
        printf("  %-32s ch%-2d %4d dBm auth %d\n", (char *)recs[i].ssid, recs[i].primary, recs[i].rssi, recs[i].authmode);
    printf("%d networks\n", n);
    free(recs);
}
