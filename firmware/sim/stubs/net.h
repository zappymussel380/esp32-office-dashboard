#pragma once
#include <stdbool.h>
#include <stdint.h>
static inline bool net_up(void) { return true; }
static inline int net_rssi(void) { return -61; }
static inline const char *net_ssid(void) { return "sim"; }
static inline const char *net_ip(void) { return "10.0.0.10"; }
static inline uint32_t net_last_request_ms(void) { return 120; }
