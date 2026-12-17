#pragma once
#include <stdio.h>
static inline float board_die_temp(void) { return 41.5f; }
static inline void board_describe(char *o, size_t n) { snprintf(o, n, "ESP32-S3 rev 0.2  ·  2 cores  ·  16 MB flash  ·  8 MB PSRAM\nMAC 02:00:00:00:00:01"); }
