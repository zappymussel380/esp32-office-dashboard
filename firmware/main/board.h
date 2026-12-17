#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"
#include "driver/i2c_master.h"

/* Waveshare ESP32-S3-Touch-LCD-4.3 (non-B). See PROJECT.md 7a. */
#define BOARD_I2C_SDA 8
#define BOARD_I2C_SCL 9
#define BOARD_TOUCH_INT 4   /* GT911 INT, RTC GPIO */
#define BOARD_BOOT_GPIO 0   /* BOOT key; also RGB data G3 while the panel runs */

/* CH422G output bits */
#define EXIO_TP_RST  (1u << 1)
#define EXIO_DISP    (1u << 2)   /* backlight boost enable */
#define EXIO_LCD_RST (1u << 3)
#define EXIO_SD_CS   (1u << 4)
#define EXIO_USB_SEL (1u << 5)

esp_err_t board_i2c_init(void);
i2c_master_bus_handle_t board_i2c_bus(void);
esp_err_t board_exio_write(uint8_t value);
uint8_t board_exio_get(void);
esp_err_t board_backlight(bool on);
esp_err_t board_touch_reset(void);
/* Leave the expander in its deep-sleep state: backlight off, LCD in reset,
 * touch kept alive only if it is a wake source. */
void board_prepare_sleep(bool keep_touch);
float board_die_temp(void);
/* Chip, memory and MAC, two lines, for the About panel. */
void board_describe(char *out, size_t n);
/* Clear a pending GT911 touch report so the next touch raises INT again. */
esp_err_t board_touch_clear(void);
