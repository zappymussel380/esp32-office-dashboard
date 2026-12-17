#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "lvgl.h"
#define LCD_H_RES 800
#define LCD_V_RES 480
static inline uint32_t display_last_flush_ms(void) { return 7; }
