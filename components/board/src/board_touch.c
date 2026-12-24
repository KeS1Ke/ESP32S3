#include "board.h"
#include "board_internal.h"

#include "esp_err.h"

static board_orient_t orientation = BOARD_ORIENT_LANDSCAPE;
static bool pressed;
static uint8_t read_misses;

void board_touch_set_orientation(board_orient_t next)
{
    orientation = next;
    read_misses = 0;
}
bool board_touch_pressed(void) { return pressed; }

void board_touch_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void)indev;
    /* CHSC5432 point-report read command (0x2000002c); returns 7-byte packet:
       [0]=0xff valid header, [1]=point count, [2]=X[7:0], [3]=Y[7:0],
       [5]=Y[11:8]<<4 | X[11:8], [6]>>4=event (0=down, 8=contact). */
    static const uint8_t command[4] = {0x20, 0x00, 0x00, 0x2c};
    static int32_t last_x, last_y;
    uint8_t packet[7] = {0};
    i2c_master_dev_handle_t device = board_touch_device();
    /* Command and read are one sequence for the controller: it keeps the bus
       busy after the command, so no other transfer may be interleaved. */
    board_i2c_lock();
    esp_err_t err = i2c_master_transmit(device, command, sizeof(command), 30);
    if (err == ESP_OK) err = i2c_master_receive(device, packet, sizeof(packet), 30);
    board_i2c_unlock();
    if (err != ESP_OK) {
        if (pressed && read_misses < 3) {
            read_misses++;
            data->point.x = last_x;
            data->point.y = last_y;
            data->state = LV_INDEV_STATE_PRESSED;
            return;
        }
        read_misses = 0;
        pressed = false;
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }
    read_misses = 0;
    const uint8_t event = packet[6] >> 4;
    if (packet[0] != 0xff || packet[1] == 0 || (event != 0 && event != 8)) {
        pressed = false;
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }
    uint16_t raw_x = (uint16_t)packet[2] | (uint16_t)(packet[5] & 0x0f) << 8;
    uint16_t raw_y = (uint16_t)packet[3] | (uint16_t)(packet[5] >> 4) << 8;
    if (raw_x >= BOARD_LCD_NATIVE_WIDTH) raw_x = BOARD_LCD_NATIVE_WIDTH - 1;
    if (raw_y >= BOARD_LCD_NATIVE_HEIGHT) raw_y = BOARD_LCD_NATIVE_HEIGHT - 1;
    switch (orientation) {
    case BOARD_ORIENT_LANDSCAPE:
        data->point.x = raw_y;
        data->point.y = BOARD_LCD_NATIVE_WIDTH - 1 - raw_x;
        break;
    case BOARD_ORIENT_PORTRAIT:
        data->point.x = raw_x;
        data->point.y = raw_y;
        break;
    case BOARD_ORIENT_LANDSCAPE_INV:
        data->point.x = BOARD_LCD_NATIVE_HEIGHT - 1 - raw_y;
        data->point.y = raw_x;
        break;
    case BOARD_ORIENT_PORTRAIT_INV:
        data->point.x = BOARD_LCD_NATIVE_WIDTH - 1 - raw_x;
        data->point.y = BOARD_LCD_NATIVE_HEIGHT - 1 - raw_y;
        break;
    }
    last_x = data->point.x;
    last_y = data->point.y;
    data->state = LV_INDEV_STATE_PRESSED;
    pressed = true;
}
