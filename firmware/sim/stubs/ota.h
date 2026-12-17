#pragma once
#include <stdbool.h>
#include <string.h>
static inline bool ota_is_newer(const char *v) { return v && *v && strcmp(v, "0.5.2") > 0; }
