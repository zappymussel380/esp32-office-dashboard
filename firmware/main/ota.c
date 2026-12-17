/* Phase 6: OTA from the aggregator (same mTLS + bearer path as /dash).
 *
 * GET /api/v1/fw/latest -> {"version":"0.2.1","sha256":"<hex>","size":N}
 * GET /api/v1/fw/image  -> the app image
 * Checks before switching: image header version == advertised version, esp_ota_end's own image
 * validation, and the image's appended SHA-256 == advertised sha256 (pins the published build).
 * A version that already failed (last invalid partition) is never downloaded again.
 */
#include "ota.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_https_ota.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_timer.h"
#include "nvs.h"
#include "net.h"

static const char *TAG = "ota";

static int vcmp(const char *a, const char *b)
{
    int x[3] = {0}, y[3] = {0};
    sscanf(a, "%d.%d.%d", &x[0], &x[1], &x[2]);
    sscanf(b, "%d.%d.%d", &y[0], &y[1], &y[2]);
    for (int i = 0; i < 3; i++)
        if (x[i] != y[i]) return x[i] < y[i] ? -1 : 1;
    return 0;
}

/* NVS "ota": "try" = version installed and about to boot, "bad" = last version that failed to boot or
 * validate. (The old check read the invalid slot's header, which a later download overwrote, so any
 * new version landing in that slot looked "known bad" too.) */
static void nv_get(const char *k, char *out, size_t n)
{
    nvs_handle_t h;
    out[0] = 0;
    if (nvs_open("ota", NVS_READONLY, &h) != ESP_OK) return;
    size_t len = n;
    if (nvs_get_str(h, k, out, &len) != ESP_OK) out[0] = 0;
    nvs_close(h);
}
static void nv_set(const char *k, const char *v)
{
    nvs_handle_t h;
    if (nvs_open("ota", NVS_READWRITE, &h) != ESP_OK) return;
    if (v) nvs_set_str(h, k, v);
    else nvs_erase_key(h, k);
    nvs_commit(h);
    nvs_close(h);
}
void ota_boot_check(void)
{
    char t[32];
    nv_get("try", t, sizeof(t));
    if (!t[0]) return;
    const char *run = esp_app_get_description()->version;
    if (strcmp(t, run)) {
        ESP_LOGW(TAG, "firmware %s was installed but %s is running: marking %s bad", t, run, t);
        nv_set("bad", t);
    }
    nv_set("try", NULL);
}
static bool known_bad(const char *v)
{
    char b[32];
    nv_get("bad", b, sizeof(b));
    return b[0] && !strcmp(b, v);
}

bool ota_is_newer(const char *v)
{
    if (!v || !*v) return false;
    if (vcmp(v, esp_app_get_description()->version) <= 0) return false;
    if (known_bad(v)) {
        ESP_LOGW(TAG, "%s failed before (rolled back); not retrying", v);
        return false;
    }
    return true;
}

bool ota_pending_verify(void)
{
    esp_ota_img_states_t st;
    return esp_ota_get_state_partition(esp_ota_get_running_partition(), &st) == ESP_OK &&
           st == ESP_OTA_IMG_PENDING_VERIFY;
}

static esp_err_t http_init_cb(esp_http_client_handle_t h) { return net_http_auth(h); }

esp_err_t ota_check_and_update(ota_progress_cb_t cb, bool force)
{
    char *body = NULL;
    esp_err_t e = net_get("/api/v1/fw/latest", &body, 10000);
    if (e != ESP_OK) return ESP_ERR_INVALID_STATE;   /* offline: not an update failure */
    char ver[32] = "", sha[65] = "";
    int size = 0;
    cJSON *j = cJSON_Parse(body);
    free(body);
    if (j) {
        const cJSON *v = cJSON_GetObjectItem(j, "version"), *s = cJSON_GetObjectItem(j, "sha256"),
                    *z = cJSON_GetObjectItem(j, "size");
        if (cJSON_IsString(v)) strlcpy(ver, v->valuestring, sizeof(ver));
        if (cJSON_IsString(s)) strlcpy(sha, s->valuestring, sizeof(sha));
        if (cJSON_IsNumber(z)) size = z->valueint;
        cJSON_Delete(j);
    }
    if (force ? (!ver[0] || !strcmp(ver, esp_app_get_description()->version)) : !ota_is_newer(ver)) return ESP_ERR_NOT_FOUND;
    if (strlen(sha) != 64) { ESP_LOGE(TAG, "latest.json has no sha256"); return ESP_ERR_INVALID_ARG; }
    ESP_LOGI(TAG, "updating %s -> %s (%d bytes)", esp_app_get_description()->version, ver, size);
    if (cb) cb(ver, 0);

    char url[256];
    esp_http_client_config_t hc = {0};
    net_http_config(&hc, "/api/v1/fw/image", url, sizeof(url), 20000);
    esp_https_ota_config_t oc = {.http_config = &hc, .http_client_init_cb = http_init_cb};
    esp_https_ota_handle_t h = NULL;
    e = esp_https_ota_begin(&oc, &h);
    if (e != ESP_OK) { ESP_LOGE(TAG, "begin: %s", esp_err_to_name(e)); return e; }

    esp_app_desc_t d;
    e = esp_https_ota_get_img_desc(h, &d);
    if (e == ESP_OK && strcmp(d.version, ver)) {
        ESP_LOGE(TAG, "image says %s, server advertised %s", d.version, ver);
        e = ESP_ERR_INVALID_VERSION;
    }
    /* esp_https_ota_perform keeps returning IN_PROGRESS on a stalled connection: bound it. */
    int last_pct = -1, last_len = 0;
    int64_t t0 = esp_timer_get_time() / 1000, t_prog = t0;
    while (e == ESP_OK) {
        e = esp_https_ota_perform(h);
        if (e != ESP_ERR_HTTPS_OTA_IN_PROGRESS) break;
        e = ESP_OK;
        int len = esp_https_ota_get_image_len_read(h);
        int64_t now = esp_timer_get_time() / 1000;
        if (len != last_len) { last_len = len; t_prog = now; }
        if (now - t_prog > 45000) { ESP_LOGE(TAG, "stalled at %d bytes", len); e = ESP_ERR_TIMEOUT; break; }
        if (now - t0 > 600000) { ESP_LOGE(TAG, "took > 10 min, giving up"); e = ESP_ERR_TIMEOUT; break; }
        int pct = size > 0 ? (int)(100LL * len / size) : 0;
        if (pct / 25 != last_pct / 25) ESP_LOGI(TAG, "%d%% (%d KB, %lld s)", pct, len / 1024, (now - t0) / 1000);
        if (cb && pct / 10 != last_pct / 10) cb(ver, pct);
        last_pct = pct;
    }
    if (e == ESP_OK && !esp_https_ota_is_complete_data_received(h)) e = ESP_ERR_INVALID_SIZE;
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "download failed: %s", esp_err_to_name(e));
        esp_https_ota_abort(h);
        return e;
    }
    e = esp_https_ota_finish(h); /* validates the image and sets it as the boot partition */
    if (e != ESP_OK) { ESP_LOGE(TAG, "finish: %s", esp_err_to_name(e)); return e; }

    uint8_t dig[32];
    char hex[65];
    const esp_partition_t *bp = esp_ota_get_boot_partition();
    e = esp_partition_get_sha256(bp, dig);
    for (int i = 0; i < 32; i++) sprintf(hex + i * 2, "%02x", dig[i]);
    if (e != ESP_OK || strcasecmp(hex, sha)) {
        ESP_LOGE(TAG, "sha256 mismatch (got %.12s..., want %.12s...): keeping current firmware", hex, sha);
        esp_ota_set_boot_partition(esp_ota_get_running_partition());
        return ESP_ERR_INVALID_CRC;
    }
    nv_set("try", ver);
    ESP_LOGI(TAG, "%s written and verified in %lld s; reboot to run it", ver, (esp_timer_get_time() / 1000 - t0) / 1000);
    if (cb) cb(ver, 100);
    return ESP_OK;
}
