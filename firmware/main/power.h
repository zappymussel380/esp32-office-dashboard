#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <time.h>
#include "cJSON.h"

typedef enum { WAKE_POWERON, WAKE_BUTTON, WAKE_TOUCH, WAKE_TIMER } wake_src_t;
wake_src_t power_wake_source(void);
const char *power_wake_name(wake_src_t w);
bool power_time_valid(void);
/* Wall-clock time of the last power-on/reset (kept across deep sleep); 0 until the clock is set. */
time_t power_on_since(void);
/* Telemetry: was touch wake armed at the last sleep (1/0, -1 unknown), and how often it was skipped. */
int power_touch_armed_last(void);
unsigned power_touch_skips(void);
bool power_quiet_now(void);
/* Seconds to the next CHECK: hint (or check_s), pushed past quiet hours. */
uint32_t power_next_check_s(uint32_t hint_s);
/* Turn everything off, arm BOOT (+touch) and timer wake, deep sleep. Never returns. */
void power_sleep(uint32_t check_in_s, bool display_running) __attribute__((noreturn));
/* Event-ID bookkeeping in RTC memory (survives deep sleep, not power loss). */
bool power_any_new(const cJSON *ids);
void power_ack(const cJSON *ids);          /* array of strings */
void power_ack_alerts(const cJSON *alerts); /* array of {id:...} */
void power_ack_clear(void);                  /* forget acknowledged ids (testing) */
