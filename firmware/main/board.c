#include "board.h"
#include "driver/gpio.h"
#include "driver/temperature_sensor.h"
#include "esp_log.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_psram.h"
#include "esp_mac.h"
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "board";
static i2c_master_bus_handle_t s_bus;
static i2c_master_dev_handle_t s_ch_mode, s_ch_out;
/* Default: touch + LCD out of reset, SD deselected, backlight OFF, USB_SEL=0 (USB mode). */
static uint8_t s_exio = EXIO_TP_RST | EXIO_LCD_RST | EXIO_SD_CS;
static temperature_sensor_handle_t s_tsens;

esp_err_t board_i2c_init(void)
{
    if (s_bus) return ESP_OK;
    i2c_master_bus_config_t cfg = {
        .i2c_port = 0,
        .sda_io_num = BOARD_I2C_SDA,
        .scl_io_num = BOARD_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = false, /* 4.7k on board */
    };
    esp_err_t err = i2c_new_master_bus(&cfg, &s_bus);
    if (err != ESP_OK) return err;
    /* CH422G uses the I2C address as the register: 0x24 = mode, 0x38 = output */
    i2c_device_config_t d = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .scl_speed_hz = 400000};
    d.device_address = 0x24;
    ESP_ERROR_CHECK(i2c_master_bus_add_device(s_bus, &d, &s_ch_mode));
    d.device_address = 0x38;
    ESP_ERROR_CHECK(i2c_master_bus_add_device(s_bus, &d, &s_ch_out));
    return ESP_OK;
}

i2c_master_bus_handle_t board_i2c_bus(void) { return s_bus; }

esp_err_t board_exio_write(uint8_t value)
{
    uint8_t mode = 0x01; /* push-pull outputs enabled */
    esp_err_t err = i2c_master_transmit(s_ch_mode, &mode, 1, 50);
    if (err == ESP_OK) err = i2c_master_transmit(s_ch_out, &value, 1, 50);
    if (err == ESP_OK) s_exio = value;
    else ESP_LOGE(TAG, "CH422G write 0x%02x failed: %s", value, esp_err_to_name(err));
    return err;
}

uint8_t board_exio_get(void) { return s_exio; }

esp_err_t board_backlight(bool on)
{
    uint8_t v = on ? (s_exio | EXIO_DISP) : (s_exio & ~EXIO_DISP);
    return board_exio_write(v);
}

esp_err_t board_touch_reset(void)
{
    /* GT911 address select: INT low during reset -> 0x5D. Then release INT so the
     * GT911 can drive it (needed if INT is used as a wake source). */
    gpio_config_t io = {.pin_bit_mask = 1ULL << BOARD_TOUCH_INT, .mode = GPIO_MODE_OUTPUT};
    gpio_config(&io);
    gpio_set_level(BOARD_TOUCH_INT, 0);
    board_exio_write(s_exio & ~EXIO_TP_RST);
    vTaskDelay(pdMS_TO_TICKS(20));
    board_exio_write(s_exio | EXIO_TP_RST | EXIO_LCD_RST);
    vTaskDelay(pdMS_TO_TICKS(60));
    io.mode = GPIO_MODE_INPUT;
    io.pull_up_en = GPIO_PULLUP_DISABLE;
    io.pull_down_en = GPIO_PULLDOWN_DISABLE;
    gpio_config(&io);
    vTaskDelay(pdMS_TO_TICKS(50));
    return ESP_OK;
}

/* GT911: clear the "buffer ready" flag (0x814E). While it is set the chip stops raising INT for new
 * touches, so a touch left unread before sleep would make tap-to-wake dead until a button press. */
esp_err_t board_touch_clear(void)
{
    if (!s_bus && board_i2c_init() != ESP_OK) return ESP_FAIL;
    i2c_device_config_t d = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = 0x5D, .scl_speed_hz = 100000};
    i2c_master_dev_handle_t h;
    if (i2c_master_bus_add_device(s_bus, &d, &h) != ESP_OK) return ESP_FAIL;
    const uint8_t w[3] = {0x81, 0x4E, 0x00};
    esp_err_t err = i2c_master_transmit(h, w, sizeof(w), 50);
    i2c_master_bus_rm_device(h);
    return err;
}

void board_prepare_sleep(bool keep_touch)
{
    if (!s_bus && board_i2c_init() != ESP_OK) return;
    uint8_t v = EXIO_SD_CS;          /* backlight off, LCD held in reset */
    if (keep_touch) v |= EXIO_TP_RST; /* GT911 keeps scanning */
    board_exio_write(v);
}

float board_die_temp(void)
{
    if (!s_tsens) {
        temperature_sensor_config_t c = TEMPERATURE_SENSOR_CONFIG_DEFAULT(-10, 80);
        if (temperature_sensor_install(&c, &s_tsens) != ESP_OK) return -99;
        temperature_sensor_enable(s_tsens);
    }
    float t = -99;
    temperature_sensor_get_celsius(s_tsens, &t);
    return t;
}

void board_describe(char *out, size_t n)
{
    esp_chip_info_t ci;
    esp_chip_info(&ci);
    uint32_t flash = 0;
    esp_flash_get_size(NULL, &flash);
    uint8_t m[6] = {0};
    esp_read_mac(m, ESP_MAC_WIFI_STA);
    snprintf(out, n, "ESP32-S3 rev %d.%d  \u00B7  %d cores  \u00B7  %lu MB flash  \u00B7  %u MB PSRAM\n"
             "MAC %02X:%02X:%02X:%02X:%02X:%02X",
             ci.revision / 100, ci.revision % 100, ci.cores, (unsigned long)(flash >> 20),
             (unsigned)(esp_psram_get_size() >> 20), m[0], m[1], m[2], m[3], m[4], m[5]);
}
