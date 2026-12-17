#pragma once
#include <stdbool.h>
#include <time.h>
#include "cJSON.h"

void ui_create(void);
void ui_update(const cJSON *root);      /* apply a /dash document; only changed widgets redraw */
void ui_set_page(const char *page);     /* ambient | services | storage | printer | queue | power */
void ui_tick(void);                     /* call ~4x/s: clock, top bar, toast expiry */
void ui_toast(const char *msg);
void ui_about_open(void);
void ui_queue_started(int id);       /* a queued job was started: drop its row, go to Printer */           /* open the About panel */
void ui_show_alerts(void);          /* open the alerts overlay (after an alert wake) */
void ui_toggle_diag(void);
bool ui_diag_visible(void);
void ui_diag_refresh(void);

/* Requests from the UI, consumed by the app loop / net task */
extern volatile bool g_sleep_req;
extern volatile bool g_pihole_pause_req;
extern volatile bool g_ota_req;
extern volatile bool g_dismiss_req;
extern volatile int g_qstart_id;     /* queue job the user confirmed on screen (0 = none) */  /* 'Dismiss all' tapped in the alerts overlay */   /* console 'ota': check for an update now */
/* Status provided by the app */
extern volatile time_t g_last_fetch_ok;
extern volatile bool g_last_fetch_failed;
extern const char *g_wake_name;
