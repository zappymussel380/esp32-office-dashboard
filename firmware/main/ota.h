#pragma once
#include <stdbool.h>
#include "esp_err.h"

typedef void (*ota_progress_cb_t)(const char *version, int pct);

/* true if v is newer than the running firmware and has not failed (rolled back) before */
bool ota_is_newer(const char *v);
/* true while running a freshly installed image that has not been validated yet */
bool ota_pending_verify(void);
/* Ask /api/v1/fw/latest; if newer, download + verify into the other slot.
 * ESP_OK = ready, caller should esp_restart(); ESP_ERR_NOT_FOUND = nothing to do; ESP_ERR_INVALID_STATE = server unreachable. */
esp_err_t ota_check_and_update(ota_progress_cb_t cb, bool force);   /* force: also retry a version that failed before */
/* Call once at boot after nvs_flash_init: records a version that was installed but did not stay running. */
void ota_boot_check(void);
