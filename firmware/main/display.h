#pragma once
#include <stdbool.h>
#include "esp_err.h"
#include "lvgl.h"

#define LCD_H_RES 800
#define LCD_V_RES 480

esp_err_t display_start(void);   /* panel + LVGL + touch + LVGL task; backlight stays off */
void display_stop(void);         /* stop LVGL task and the RGB panel DMA */
bool display_lock(int timeout_ms);
void display_unlock(void);
void display_shot(void);         /* dump the frame buffer as RLE+base64 on stdout */
uint32_t display_last_flush_ms(void);
unsigned display_stack_free(void);  /* LVGL task: lowest free stack so far, bytes */
/* Set by the touch driver when 2+ fingers are held for 3 s (diagnostics gesture). */
extern volatile bool g_two_finger_hold;
