#include "audio_input.h"
#include "audio_input_internal.h"
#include "media_internal.h"
#include "board.h"
#include "es7210_adc.h"

#include <string.h>

#include "driver/i2c_master.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* Schematic p.5/p.7: GPIO41 ASDOUT, MK1 on MIC1.
   Use the maintained codec driver; I2C register transactions use the same lock
   as touch/camera. The shared VDDA rail is never toggled by this module. */
static const char *TAG = "s3media_audio_in";

static i2s_chan_handle_t rx;
static i2c_master_dev_handle_t adc_device;
static const audio_codec_if_t *adc;
static bool running;

/* Same bound and same recovery audio_out.c uses for the ES8311 on this bus: one
   NACK used to abort start/stop outright, and a plain retry would keep tripping
   over the bus state that caused it. The reset clears a held SDA/SCL or a stuck
   master FSM. Reset the bus under the shared lock between attempts. */
#define ES_I2C_ATTEMPTS 6
#define ES7210_I2C_ADDR 0x40
#define ES7210_I2C_SPEED_HZ 400000
#define ES7210_MCLK_DIV 256
#define ES7210_MIC_GAIN_DB 30.0f
#define AUDIO_IN_MAX_FRAMES 1024
#define AUDIO_IN_FRAME_BYTES (2U * sizeof(int16_t))

static void bus_recover(void)
{
    i2c_master_bus_handle_t bus = board_i2c_bus();
    if (!bus) return;
    board_i2c_lock();
    const esp_err_t err = i2c_master_bus_reset(bus);
    board_i2c_unlock();
    if (err != ESP_OK) ESP_LOGW(TAG, "I2C bus reset failed (%s)", esp_err_to_name(err));
    vTaskDelay(pdMS_TO_TICKS(2));
}

static int read_reg(const audio_codec_ctrl_if_t *ctrl, int reg, int reg_len,
                    void *data, int data_len)
{
    (void)ctrl;
    if (!adc_device || reg_len != 1 || data_len != 1) return ESP_CODEC_DEV_INVALID_ARG;
    uint8_t address = (uint8_t)reg;
    for (int attempt = 1; attempt <= ES_I2C_ATTEMPTS; ++attempt) {
        board_i2c_lock();
        const esp_err_t err = i2c_master_transmit_receive(adc_device, &address, 1, data, 1, 50);
        board_i2c_unlock();
        if (err == ESP_OK) return ESP_CODEC_DEV_OK;
        if (attempt < ES_I2C_ATTEMPTS) bus_recover();
    }
    return ESP_CODEC_DEV_READ_FAIL;
}

static int write_reg(const audio_codec_ctrl_if_t *ctrl, int reg, int reg_len,
                     void *data, int data_len)
{
    (void)ctrl;
    if (!adc_device || reg_len != 1 || data_len != 1) return ESP_CODEC_DEV_INVALID_ARG;
    uint8_t bytes[2] = {(uint8_t)reg, *(uint8_t *)data};
    for (int attempt = 1; attempt <= ES_I2C_ATTEMPTS; ++attempt) {
        board_i2c_lock();
        const esp_err_t err = i2c_master_transmit(adc_device, bytes, sizeof(bytes), 50);
        board_i2c_unlock();
        if (err == ESP_OK) return ESP_CODEC_DEV_OK;
        if (attempt < ES_I2C_ATTEMPTS) bus_recover();
    }
    return ESP_CODEC_DEV_WRITE_FAIL;
}

static bool ctrl_open(const audio_codec_ctrl_if_t *ctrl_if)
{
    (void)ctrl_if;
    return adc_device != NULL;
}
static const audio_codec_ctrl_if_t ctrl = {
    .is_open = ctrl_open, .read_reg = read_reg, .write_reg = write_reg
};

/* Fallback standby used when the codec handle was never created or its driver
   disable failed. Values match esp_codec_dev's es7210_stop (Apache-2.0): power
   down MIC1-4/analog bias (0x47-0x4c), analog control (0x40), clocks (0x01),
   and digital power (0x06). Keep the I2C handle on failure so shutdown can retry. */
static esp_err_t standby(void)
{
    static const uint8_t regs[][2] = {
        {0x47, 0xff}, {0x48, 0xff}, {0x49, 0xff}, {0x4a, 0xff},
        {0x4b, 0xff}, {0x4c, 0xff}, {0x40, 0xc0}, {0x01, 0x7f}, {0x06, 0x07}
    };
    esp_err_t err = ESP_OK;
    for (size_t i = 0; i < sizeof(regs) / sizeof(regs[0]); ++i) {
        uint8_t value = regs[i][1];
        if (write_reg(&ctrl, regs[i][0], 1, &value, 1) != ESP_CODEC_DEV_OK) err = ESP_FAIL;
    }
    return err;
}

void audio_input_attach(i2s_chan_handle_t channel)
{
    __atomic_store_n(&rx, channel, __ATOMIC_RELEASE);
}

esp_err_t audio_input_stop(void)
{
    esp_err_t result = ESP_OK;
    if (running) {
        result = i2s_channel_disable(rx);
        if (result == ESP_OK) running = false;
    }
    bool need_standby = (adc == NULL);
    if (adc) {
        if (adc->enable(adc, false) != ESP_CODEC_DEV_OK) {
            result = ESP_FAIL;
            need_standby = true;
        }
        if (audio_codec_delete_codec_if(adc) != ESP_CODEC_DEV_OK) result = ESP_FAIL;
        adc = NULL;
    }
    if (adc_device) {
        if (need_standby && standby() != ESP_OK) result = ESP_FAIL;
        else if (i2c_master_bus_rm_device(adc_device) != ESP_OK) result = ESP_FAIL;
        else adc_device = NULL;
    }
    return result;
}

esp_err_t audio_input_start(void)
{
    if (!__atomic_load_n(&rx, __ATOMIC_ACQUIRE)) return ESP_ERR_INVALID_STATE;
    if (running || adc_device) {
        esp_err_t stop = audio_input_stop();
        if (stop != ESP_OK) return stop;
    }
    const i2c_device_config_t device = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = ES7210_I2C_ADDR,
        .scl_speed_hz = ES7210_I2C_SPEED_HZ,
    };
    esp_err_t err = i2c_master_bus_add_device(board_i2c_bus(), &device, &adc_device);
    if (err != ESP_OK) return err;
    es7210_codec_cfg_t cfg = {
        .ctrl_if = &ctrl, .master_mode = false, .mic_selected = ES7210_SEL_MIC1,
        .mclk_div = ES7210_MCLK_DIV,
    };
    adc = es7210_codec_new(&cfg);
    if (!adc) { err = ESP_FAIL; goto fail; }
    esp_codec_dev_sample_info_t fs = {.sample_rate = MEDIA_OUT_HZ, .channel = 2, .bits_per_sample = 16};
    /* ES7210 enable reselects MIC1 and resets its PGA gain. Apply gain after
       enabling, as esp_codec_dev_open does when restoring codec settings. */
    if (adc->set_fs(adc, &fs) != ESP_CODEC_DEV_OK ||
        adc->enable(adc, true) != ESP_CODEC_DEV_OK ||
        adc->set_mic_gain(adc, ES7210_MIC_GAIN_DB) != ESP_CODEC_DEV_OK) {
        err = ESP_FAIL;
        goto fail;
    }
    err = i2s_channel_enable(rx);
    if (err != ESP_OK) goto fail;
    running = true;
    return ESP_OK;
fail:
    audio_input_stop();
    return err;
}

esp_err_t audio_input_read(int16_t *stereo, size_t frames, size_t *out_frames)
{
    if (!stereo || !out_frames || frames == 0 || frames > AUDIO_IN_MAX_FRAMES) return ESP_ERR_INVALID_ARG;
    *out_frames = 0;
    if (!running) return ESP_ERR_INVALID_STATE;
    size_t bytes = 0;
    esp_err_t err = i2s_channel_read(rx, stereo, frames * AUDIO_IN_FRAME_BYTES, &bytes, 100);
    if (bytes % AUDIO_IN_FRAME_BYTES) return ESP_FAIL;
    *out_frames = bytes / AUDIO_IN_FRAME_BYTES;
    return err;
}
