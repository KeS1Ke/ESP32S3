#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/spi_master.h"
#include "esp_err.h"

#define BOARD_LCD_HOST SPI2_HOST
#define BOARD_LCD_SCLK GPIO_NUM_15
#define BOARD_LCD_MOSI GPIO_NUM_16
#define BOARD_LCD_MISO GPIO_NUM_17
#define BOARD_LCD_CS GPIO_NUM_47
#define BOARD_LCD_DC GPIO_NUM_48
#define BOARD_SD_CS GPIO_NUM_18
#define BOARD_I2C_SCL GPIO_NUM_2
#define BOARD_I2C_SDA GPIO_NUM_3
#define BOARD_AW9523_ADDR 0x59
#define BOARD_TOUCH_ADDR 0x2e
#define BOARD_ACCEL_ADDR 0x19

/* AW9523B register map */
#define BOARD_AW9523_REG_IN_P0  0x00
#define BOARD_AW9523_REG_IN_P1  0x01
#define BOARD_AW9523_REG_OUT_P0 0x02
#define BOARD_AW9523_REG_OUT_P1 0x03
#define BOARD_AW9523_REG_CFG_P0 0x04 /* 1 = input, 0 = output */
#define BOARD_AW9523_REG_CFG_P1 0x05 /* 1 = input, 0 = output */
#define BOARD_AW9523_REG_INT_P0 0x06 /* 1 = interrupt disabled */
#define BOARD_AW9523_REG_INT_P1 0x07 /* 1 = interrupt disabled */
#define BOARD_AW9523_REG_ID     0x10
#define BOARD_AW9523_REG_GCR    0x11
#define BOARD_AW9523_REG_LED_P0 0x12 /* 1 = GPIO mode, 0 = LED mode */
#define BOARD_AW9523_REG_LED_P1 0x13 /* 1 = GPIO mode, 0 = LED mode */

/* AW9523B Port 1 board power/control bits */
#define BOARD_AW9523_P1_LCD_BL_BIT    (1U << 0) /* active-low LCD backlight */
#define BOARD_AW9523_P1_VBAT_EN_BIT   (1U << 4)
#define BOARD_AW9523_P1_VDDA_3V3_BIT  (1U << 5) /* codec/mic analog rail; keep high */
#define BOARD_AW9523_P1_VDD_2V8_BIT   (1U << 6) /* GC0308 camera 2.8 V rail */
#define BOARD_AW9523_P1_TOUCH_RST_BIT (1U << 7) /* touch/camera reset release */

#ifdef __cplusplus
extern "C" {
#endif

void board_io_init(void);
void board_keys_init(void);
void board_lcd_init(bool storage_enabled);
void board_io_accel_boot(void);
i2c_master_dev_handle_t board_touch_device(void);
i2c_master_dev_handle_t board_accel_device(void);

/* Shared AW9523 register helpers (serialized with board_i2c_lock()).
   Preserves separate transmit + receive framing (STOP + START). */
esp_err_t board_aw9523_read(uint8_t reg, uint8_t *value);
esp_err_t board_aw9523_rmw(uint8_t reg, uint8_t set_bits, uint8_t clear_bits);

#ifdef __cplusplus
}
#endif
