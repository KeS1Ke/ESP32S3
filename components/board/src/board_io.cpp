#include "board_i2c_guard.hpp"
#include "board_internal.h"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "s3media_board";

static i2c_master_bus_handle_t bus;
static i2c_master_dev_handle_t aw;
static i2c_master_dev_handle_t touch;
static i2c_master_dev_handle_t accel;
static SemaphoreHandle_t i2c_mutex;

void board_i2c_lock(void)
{
    configASSERT(i2c_mutex != nullptr);
    xSemaphoreTake(i2c_mutex, portMAX_DELAY);
}

void board_i2c_unlock(void)
{
    configASSERT(i2c_mutex != nullptr);
    xSemaphoreGive(i2c_mutex);
}

/* Keep separate transmit + receive framing (STOP + START) for AW9523 reads;
   do not switch to repeated-START without on-board verification. */
static esp_err_t aw_read_unlocked(uint8_t reg, uint8_t *value)
{
    esp_err_t err = i2c_master_transmit(aw, &reg, 1, 100);
    if (err != ESP_OK) return err;
    return i2c_master_receive(aw, value, 1, 100);
}

static esp_err_t aw_write_unlocked(uint8_t reg, uint8_t value)
{
    const uint8_t packet[2] = {reg, value};
    return i2c_master_transmit(aw, packet, sizeof(packet), 100);
}

esp_err_t board_aw9523_read(uint8_t reg, uint8_t *value)
{
    if (!value) return ESP_ERR_INVALID_ARG;
    if (!aw) return ESP_ERR_INVALID_STATE;
    BoardI2cGuard lock;
    return aw_read_unlocked(reg, value);
}

static esp_err_t aw_rmw_locked(uint8_t reg, uint8_t set_bits, uint8_t clear_bits, bool log_change)
{
    if (!aw) return ESP_ERR_INVALID_STATE;
    BoardI2cGuard lock;
    uint8_t current = 0;
    esp_err_t err = aw_read_unlocked(reg, &current);
    if (err != ESP_OK) return err;
    const uint8_t updated = static_cast<uint8_t>((current | set_bits) & ~clear_bits);
    err = aw_write_unlocked(reg, updated);
    if (err == ESP_OK && log_change) {
        ESP_LOGI(TAG, "AW9523 reg 0x%02x: 0x%02x -> 0x%02x", reg, current, updated);
    }
    return err;
}

esp_err_t board_aw9523_rmw(uint8_t reg, uint8_t set_bits, uint8_t clear_bits)
{
    return aw_rmw_locked(reg, set_bits, clear_bits, false);
}

/* Cold-boot I2C glitches can NAK the first AW9523 access. Retry each read-modify-write
   with a bus clear in between; if it still fails, stop the boot: without the expander
   there is no backlight, no touch reset and no codec power, so a reset loop is the
   documented trade-off (see docs/板级.md). */
static void aw_update_mask_retry(uint8_t reg, uint8_t set_bits, uint8_t clear_bits)
{
    esp_err_t err = aw_rmw_locked(reg, set_bits, clear_bits, true);
    for (int attempt = 2; err != ESP_OK && attempt <= 4; ++attempt) {
        ESP_LOGW(TAG, "AW9523 reg 0x%02x attempt %d/4 failed (%s)", reg, attempt - 1, esp_err_to_name(err));
        const esp_err_t reset = i2c_master_bus_reset(bus);
        if (reset != ESP_OK) ESP_LOGW(TAG, "I2C0 reset failed (%s)", esp_err_to_name(reset));
        vTaskDelay(pdMS_TO_TICKS(20));
        err = aw_rmw_locked(reg, set_bits, clear_bits, true);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "AW9523 reg 0x%02x read-modify-write failed 4 times (%s): touch reset, "
                      "backlight and codec power left unconfigured", reg, esp_err_to_name(err));
        ESP_ERROR_CHECK(err);
    }
}

/* One-line-per-port register dump for bring-up diagnosis. The expander keeps its
   registers across MCU resets (only VDD_3V3 or RSTN clears them), so the values a
   fresh boot reads tell whether the state is factory-fresh or was left behind.
   Reads have no side effects; the ID register doubles as a bus sanity check. */
static void aw_dump_state(void)
{
    static const uint8_t regs[] = {
        BOARD_AW9523_REG_IN_P0, BOARD_AW9523_REG_OUT_P0, BOARD_AW9523_REG_CFG_P0, BOARD_AW9523_REG_INT_P0,
        BOARD_AW9523_REG_IN_P1, BOARD_AW9523_REG_OUT_P1, BOARD_AW9523_REG_CFG_P1, BOARD_AW9523_REG_INT_P1,
        BOARD_AW9523_REG_GCR,   BOARD_AW9523_REG_LED_P0, BOARD_AW9523_REG_LED_P1, BOARD_AW9523_REG_ID,
    };
    uint8_t v[sizeof(regs)];
    {
        BoardI2cGuard lock;
        for (size_t i = 0; i < sizeof(regs); ++i) {
            const esp_err_t err = aw_read_unlocked(regs[i], &v[i]);
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "AW9523 state dump incomplete at reg 0x%02x (%s)",
                         regs[i], esp_err_to_name(err));
                return;
            }
        }
    }
    ESP_LOGI(TAG, "AW9523 P0 in=%02x out=%02x cfg=%02x int=%02x", v[0], v[1], v[2], v[3]);
    ESP_LOGI(TAG, "AW9523 P1 in=%02x out=%02x cfg=%02x int=%02x", v[4], v[5], v[6], v[7]);
    ESP_LOGI(TAG, "AW9523 misc id=%02x ctl=%02x led0=%02x led1=%02x", v[11], v[8], v[9], v[10]);
}

static esp_err_t add_i2c_device(uint16_t address, i2c_master_dev_handle_t *out)
{
    const i2c_device_config_t config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = address,
        .scl_speed_hz = 400000,
        .scl_wait_us = 0,
        .flags = {},
    };
    return i2c_master_bus_add_device(bus, &config, out);
}

i2c_master_bus_handle_t board_i2c_bus(void) { return bus; }
i2c_master_dev_handle_t board_aw9523(void) { return aw; }
i2c_master_dev_handle_t board_touch_device(void) { return touch; }
i2c_master_dev_handle_t board_accel_device(void) { return accel; }

void board_io_init(void)
{
    /* Run once at boot before clients of the shared bus start. */
    i2c_mutex = xSemaphoreCreateMutex();
    ESP_ERROR_CHECK(i2c_mutex ? ESP_OK : ESP_ERR_NO_MEM);

    const i2c_master_bus_config_t bus_config = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = BOARD_I2C_SDA,
        .scl_io_num = BOARD_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .intr_priority = 0,
        .trans_queue_depth = 0,
        .flags = {.enable_internal_pullup = true, .allow_pd = false},
    };
    ESP_ERROR_CHECK(i2c_new_master_bus(&bus_config, &bus));
    ESP_ERROR_CHECK(add_i2c_device(BOARD_AW9523_ADDR, &aw));
    ESP_ERROR_CHECK(add_i2c_device(BOARD_TOUCH_ADDR, &touch));
    const esp_err_t accel_error = add_i2c_device(BOARD_ACCEL_ADDR, &accel);
    if (accel_error != ESP_OK) {
        accel = nullptr;
        ESP_LOGW(TAG, "SC7A20H attach failed (%s)", esp_err_to_name(accel_error));
    }

    /* P1_7 touch reset, P1_0 backlight (active-low), P1_5/P1_4 codec power. P0_5 amp is separate.
       P1_6 (VDD_2V8_EN) powers the GC0308 camera (RT9193-28). It is driven high here
       and never driven low: whether dropping 2.8 V lets the sensor clamp SDA/SCL is
       untested, so the rail stays on for the whole session.
       Never drive P1_5 (VDDA_3V3_EN) low during normal operation: without that rail the
       codec and mic ADC clamp SDA/SCL through their ESD diodes and the bus goes down. */
    const uint8_t p1_high_rails = BOARD_AW9523_P1_TOUCH_RST_BIT | BOARD_AW9523_P1_VDD_2V8_BIT |
                                  BOARD_AW9523_P1_VDDA_3V3_BIT | BOARD_AW9523_P1_VBAT_EN_BIT;
    const uint8_t p1_all_pins = p1_high_rails | BOARD_AW9523_P1_LCD_BL_BIT;
    aw_update_mask_retry(BOARD_AW9523_REG_LED_P1, p1_all_pins, 0);        /* GPIO mode */
    aw_update_mask_retry(BOARD_AW9523_REG_CFG_P1, 0, p1_all_pins);        /* output (0) */
    aw_update_mask_retry(BOARD_AW9523_REG_OUT_P1, p1_high_rails, BOARD_AW9523_P1_LCD_BL_BIT);
    aw_dump_state();
    vTaskDelay(pdMS_TO_TICKS(10));
    ESP_LOGI(TAG, "AW9523 configured; CHSC5432 reset released and LCD backlight enabled");
    board_io_accel_boot();
}
