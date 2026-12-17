#pragma once
#include <stdbool.h>
#include <time.h>
static inline bool power_time_valid(void) { return true; }
static inline time_t power_on_since(void) { return time(NULL) - 93784; }
