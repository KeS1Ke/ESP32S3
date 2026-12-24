#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "driver/i2c_master.h"
#include "esp_err.h"
#include "lvgl.h"
#include "board_keys.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BOARD_LCD_WIDTH 320
#define BOARD_LCD_HEIGHT 240
#define BOARD_LCD_NATIVE_WIDTH 240
#define BOARD_LCD_NATIVE_HEIGHT 320
#define BOARD_LCD_DRAW_LINES 32

typedef enum {
    BOARD_ORIENT_LANDSCAPE = 0,
    BOARD_ORIENT_PORTRAIT,
    BOARD_ORIENT_LANDSCAPE_INV,
    BOARD_ORIENT_PORTRAIT_INV,
} board_orient_t;

/* I2C bus, AW9523 rails, ST7789, touch and accelerometer. */
void board_init(bool storage_enabled);

/* Boot mounts before LCD traffic; afterwards only the media task may retry.
   Reuses a successful mount. Does not format the card or scan its contents. */
esp_err_t board_sd_mount(void);

i2c_master_bus_handle_t board_i2c_bus(void);
i2c_master_dev_handle_t board_aw9523(void);

/* I2C0 is shared by the touch panel (CHSC5432), accelerometer (SC7A20H),
   expander (AW9523), speaker codec (ES8311), mic ADC (ES7210) and camera SCCB
   (GC0308). Because board_i2c_lock() is an application-level cooperative mutex
   (not the IDF driver's internal bus lock), EVERY I2C0 transfer — including a
   single i2c_master_transmit_receive() — must hold it; otherwise an unlocked
   transfer can interleave into a locked multi-step sequence (touch command +
   read, AW9523 read-modify-write) or into codec_power_cycle(). Do not hold this
   across sleeps (sole documented exception: audio_out.c codec_power_cycle(),
   which cold-resets VDDA_3V3_EN while keeping all other I2C0 clients off the
   bus), and always pair with board_i2c_unlock(). */
void board_i2c_lock(void);
void board_i2c_unlock(void);

/* Wait for in-flight LCD transfers, reconfigure ST7789 orientation/mirror, and
   update touch coordinate mapping. Returns false if the panel stays busy or a
   register write fails (caller keeps the previous orientation and retries). */
bool board_lcd_set_orientation(board_orient_t orientation);

void board_lcd_bind(lv_display_t *display);
void board_lcd_flush(lv_display_t *display, const lv_area_t *area, uint8_t *pixels);
/* Best effort: gives up after about 50 ms and returns false. At
   CONFIG_FREERTOS_HZ=1000 each wait slice is pdMS_TO_TICKS(10), so the
   worst-case wait is about 60 ms. Used before reconfiguring the panel, where a
   missed reconfiguration is recoverable. */
bool board_lcd_wait_idle(void);
/* Unbounded, and meant for lv_display_set_flush_wait_cb: LVGL calls that callback once
   and then clears disp->flushing unconditionally, so the callback itself has to wait.
   Never use this where a caller needs to carry on regardless.
   A transfer that never retires freezes more than the picture: the whole LVGL task stops
   here, so touch, rotation and page rebuilds stall with it. That is deliberate: a
   timeout would let LVGL swap a buffer DMA may still be reading. */
void board_lcd_flush_wait(void);
void *board_lcd_alloc(size_t size);

void board_touch_set_orientation(board_orient_t orientation);
void board_touch_read(lv_indev_t *indev, lv_indev_data_t *data);
bool board_touch_pressed(void);

bool board_accel_ready(void);
/* One candidate from the latest filtered sample. No debounce here: the caller keeps a
   candidate stable for ~400 ms (ui_shell) before switching. False means no usable
   candidate; keep the current screen orientation. */
bool board_accel_poll(board_orient_t *candidate);
bool board_accel_recover(void);
typedef void (*board_accel_changed_cb)(void);
void board_accel_on_changed(board_accel_changed_cb callback);

#ifdef __cplusplus
}
#endif
