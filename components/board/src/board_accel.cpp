#include "board.h"
#include "board_i2c_guard.hpp"
#include "board_internal.h"

#include "esp_log.h"

static const char *TAG = "s3media_accel";

/* SC7A20H register map & configuration (12-bit high-resolution ±2g: ~1 mg/LSB, 1g ≈ 1024 LSB). */
static constexpr uint8_t SC7A20H_REG_WHO_AM_I = 0x0f;
static constexpr uint8_t SC7A20H_WHO_AM_I_VAL = 0x11;
static constexpr uint8_t SC7A20H_REG_CTRL1    = 0x20; /* 0x57 = 100 Hz ODR, X/Y/Z enabled */
static constexpr uint8_t SC7A20H_REG_CTRL4    = 0x23; /* 0x88 = BDU=1, high-resolution, ±2g */
static constexpr uint8_t SC7A20H_REG_OUT_X_L  = 0x28; /* | 0x80 enables auto-increment burst */
static constexpr uint8_t SC7A20H_AUTO_INC     = 0x80;

static bool ready;
static unsigned errors;
static float filtered_x, filtered_y, filtered_z;
static bool filter_ready;
static board_accel_changed_cb changed;

static esp_err_t configure(void)
{
    i2c_master_dev_handle_t device = board_accel_device();
    if (!device) return ESP_ERR_INVALID_STATE;
    uint8_t reg = SC7A20H_REG_WHO_AM_I, id = 0;
    /* WHO_AM_I and the two writes are one configuration sequence. */
    BoardI2cGuard lock;
    esp_err_t err = i2c_master_transmit_receive(device, &reg, 1, &id, 1, 100);
    if (err != ESP_OK) return err;
    if (id != SC7A20H_WHO_AM_I_VAL) return ESP_ERR_NOT_FOUND;
    const uint8_t ctrl1[] = {SC7A20H_REG_CTRL1, 0x57};
    const uint8_t ctrl4[] = {SC7A20H_REG_CTRL4, 0x88};
    err = i2c_master_transmit(device, ctrl1, sizeof(ctrl1), 100);
    if (err != ESP_OK) return err;
    return i2c_master_transmit(device, ctrl4, sizeof(ctrl4), 100);
}

void board_accel_on_changed(board_accel_changed_cb callback) { changed = callback; }
bool board_accel_ready(void) { return ready; }

static void set_ready(bool next)
{
    if (ready == next) return;
    ready = next;
    if (!ready) filter_ready = false;
    if (changed) changed();
}

void board_io_accel_boot(void)
{
    const esp_err_t err = configure();
    ready = (err == ESP_OK);
    if (ready) ESP_LOGI(TAG, "SC7A20H ready, WHO_AM_I=0x%02x", SC7A20H_WHO_AM_I_VAL);
    else ESP_LOGW(TAG, "SC7A20H unavailable (%s); automatic rotation paused", esp_err_to_name(err));
}

bool board_accel_recover(void)
{
    if (ready) return true;
    if (configure() != ESP_OK) return false;
    errors = 0;
    set_ready(true);
    ESP_LOGI(TAG, "SC7A20H recovered");
    return true;
}

bool board_accel_poll(board_orient_t *candidate)
{
    if (!ready) return false;
    uint8_t reg = SC7A20H_REG_OUT_X_L | SC7A20H_AUTO_INC, bytes[6];
    esp_err_t err;
    {
        BoardI2cGuard lock;
        err = i2c_master_transmit_receive(board_accel_device(), &reg, 1, bytes, sizeof(bytes), 50);
    }
    if (err != ESP_OK) {
        errors++;
        if (errors == 1 || errors == 20) {
            ESP_LOGW(TAG, "SC7A20H read failed (%s), count=%u", esp_err_to_name(err), errors);
        }
        if (errors == 20) {
            ESP_LOGW(TAG, "SC7A20H paused after read failures; will retry");
            set_ready(false);
        }
        return false;
    }
    errors = 0;
    /* 12-bit left-aligned signed samples (~1 mg/LSB); remap sensor axes onto screen axes. */
    int16_t sx = (int16_t)((uint16_t)bytes[1] << 8 | bytes[0]) >> 4;
    int16_t sy = (int16_t)((uint16_t)bytes[3] << 8 | bytes[2]) >> 4;
    int16_t sz = (int16_t)((uint16_t)bytes[5] << 8 | bytes[4]) >> 4;
    const float mx = (float)sy, my = (float)-sx, mz = (float)sz;
    if (!filter_ready) {
        filtered_x = mx;
        filtered_y = my;
        filtered_z = mz;
        filter_ready = true;
    } else {
        filtered_x += 0.25f * (mx - filtered_x);
        filtered_y += 0.25f * (my - filtered_y);
        filtered_z += 0.25f * (mz - filtered_z);
    }
    /* Polled every 100 ms, so ~one line per 10 s. Keeps the numeric trace that makes
       orientation bugs diagnosable without flooding the console forever. First sample
       still logs, as before. */
    static unsigned log_count;
    if ((log_count++ % 100) == 0) {
        ESP_LOGI(TAG, "SC7A20H raw=(%d,%d,%d) screen=(%.0f,%.0f,%.0f)", sx, sy, sz, filtered_x, filtered_y, filtered_z);
    }
    const float ax = filtered_x < 0 ? -filtered_x : filtered_x;
    const float ay = filtered_y < 0 ? -filtered_y : filtered_y;
    const float magnitude_squared = filtered_x * filtered_x + filtered_y * filtered_y + filtered_z * filtered_z;
    /* Reject shakes/free-fall outside ~0.63g..1.42g, flat-on-table (<0.54g tilt),
       and near-diagonal angles (1.25x dominance ratio). */
    if (magnitude_squared < 650.0f * 650.0f || magnitude_squared > 1450.0f * 1450.0f) return false;
    if (ax < 550 && ay < 550) return false;
    if (ay > ax * 1.25f) *candidate = filtered_y >= 0 ? BOARD_ORIENT_LANDSCAPE : BOARD_ORIENT_LANDSCAPE_INV;
    else if (ax > ay * 1.25f) *candidate = filtered_x >= 0 ? BOARD_ORIENT_PORTRAIT : BOARD_ORIENT_PORTRAIT_INV;
    else return false;
    return true;
}
