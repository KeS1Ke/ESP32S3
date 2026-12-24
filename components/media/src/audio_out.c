#include "media_internal.h"
#include "audio_input_internal.h"

#include <string.h>

#include "board.h"
#include "driver/i2c_master.h"
#include "driver/i2s_std.h"
#include "esp_heap_caps.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"

static const char *TAG = "s3media_audio";

#define ES8311_ADDR 0x18
#define I2S_BCLK GPIO_NUM_38
#define I2S_WS GPIO_NUM_39
#define I2S_DOUT GPIO_NUM_40
#define I2S_MCLK GPIO_NUM_21

/* AW9523B IO expander registers controlling speaker PA (P0_5) and VDDA_3V3_EN (P1_5). */
#define AW9523_REG_OUT_P0 0x02
#define AW9523_REG_OUT_P1 0x03
#define AW9523_REG_CFG_P0 0x04
#define AW9523_REG_LED_MODE_P0 0x12
#define PA_BIT (1U << 5)
#define VDDA_3V3_EN_BIT (1U << 5)

/* ES8311 register map (datasheet section 9). */
#define ES8311_REG_RESET 0x00
#define ES8311_REG_CLK_MANAGER1 0x01
#define ES8311_REG_CLK_MANAGER2 0x02
#define ES8311_REG_CLK_MANAGER3 0x03
#define ES8311_REG_CLK_MANAGER4 0x04
#define ES8311_REG_CLK_MANAGER5 0x05
#define ES8311_REG_CLK_MANAGER6 0x06
#define ES8311_REG_CLK_MANAGER7 0x07
#define ES8311_REG_CLK_MANAGER8 0x08
#define ES8311_REG_SDPIN 0x09
#define ES8311_REG_SDPOUT 0x0A
#define ES8311_REG_SYSTEM1 0x0B
#define ES8311_REG_SYSTEM2 0x0C
#define ES8311_REG_SYSTEM3 0x0D
#define ES8311_REG_SYSTEM4 0x0E
#define ES8311_REG_SYSTEM6 0x10
#define ES8311_REG_SYSTEM7 0x11
#define ES8311_REG_SYSTEM8 0x12
#define ES8311_REG_SYSTEM9 0x13
#define ES8311_REG_SYSTEM10 0x14
#define ES8311_REG_SYSTEM11 0x15
#define ES8311_REG_ADC1 0x16
#define ES8311_REG_ADC6 0x1B
#define ES8311_REG_ADC7 0x1C
#define ES8311_REG_DAC_CTRL 0x31
#define ES8311_REG_DAC_VOL 0x32
#define ES8311_REG_DAC_RAMPRATE 0x37
#define ES8311_REG_GPIO 0x44
#define ES8311_REG_GP 0x45
#define ES8311_REG_CHIP_ID1 0xFD
#define ES8311_REG_CHIP_ID2 0xFE
#define ES8311_DAC_SOFT_MUTE 0x20
/* TX and RX both allocate internal DMA RAM. Four descriptors per direction
   keep the full-duplex pair within the former TX-only memory budget. */
#define AUDIO_DMA_DESC_NUM 4
#define AUDIO_DMA_FRAME_NUM 512

static i2c_master_dev_handle_t codec;
static i2c_master_dev_handle_t expander;
static i2c_master_bus_handle_t i2c_bus;
static i2s_chan_handle_t tx;
static i2s_chan_handle_t rx;
static bool ready;
static int16_t last_l;
static int16_t last_r;
static float cursor;
static int stream_hz;
static bool stream_primed;
/* Last failing ES8311 register access, reported by the bring-up log. Lets a NAK
   on the bus be told apart from the codec not being there at all. */
static const char *es_fail_op = "none";
static uint8_t es_fail_reg;
static esp_err_t es_fail_err;

/* The codec shares I2C0 with the touch panel and accelerometer, which the lvgl
   task polls while the media task brings the codec up. The IDF driver serializes
   single transfers, but one can still fail -- a NACKed byte or a bus a slave
   still holds -- and letting that abort the whole bring-up made the 2 s retry
   hit the same window again. Retry a failed access up to ES_I2C_ATTEMPTS times
   and reset the bus first: the reset is what clears a held SDA/SCL or a stuck
   FSM, which a plain retry would keep tripping over. The success path adds
   nothing. */
#define ES_I2C_ATTEMPTS 6

/* --- Output buffering ------------------------------------------------------------
   The I2S DMA ring alone (dma_desc_num * dma_frame_num = 8 * 512 frames, ~93 ms at
   44.1 kHz) used to be the whole jitter buffer the audio path had, and the decoder
   fed it synchronously from the media task. That task also reads the SD card, opens
   the next track and repaints the title, so any of those taking longer than the ring
   drained it and the peripheral sent silence (auto_clear zeroes every retired buffer)
   -- heard as a short drop-out in the music. Measured on hardware: a track change
   blocks the producer for ~132 ms, already 39 ms past the ring.

   So the PCM goes through a ring buffer instead, and a dedicated task of its own
   does nothing but keep the DMA fed. The ring holds AUDIO_RING_MS of audio, which is
   what the media task can now be late by without anything being audible; its only
   other job is to keep that ring topped up, and i2s_channel_write's back-pressure
   (the task blocks once the ring is full) still paces it against the DAC.

   The ring lives in PSRAM: the I2S DMA cannot read PSRAM, so the output task copies
   from the ring into a PSRAM staging buffer (`EXT_RAM_BSS_ATTR`) before handing
   it to `i2s_channel_write` (which copies into its internal DMA ring).
   176 KB/s of memcpy at 44.1 kHz is nothing, and the 64 KB it costs would be a large
   slice of internal RAM. */
#define AUDIO_RING_BYTES (64 * 1024)
/* 2048 stereo frames, i.e. four DMA buffers per write: enough to amortise the
   driver's per-buffer bookkeeping, small enough to keep the loop responsive. */
#define AUDIO_STAGE_BYTES 8192
#define AUDIO_RING_MS ((AUDIO_RING_BYTES / 4) * 1000 / MEDIA_OUT_HZ)
/* Above the lvgl task (5) so a full-screen redraw cannot starve the DMA feed, and
   below the timer task: this one only ever blocks on the ring or on the driver. */
#define AUDIO_OUT_TASK_PRIO 6

static StreamBufferHandle_t pcm_ring;
static StaticStreamBuffer_t pcm_ring_struct;
static uint8_t *pcm_ring_storage;
static TaskHandle_t out_task;
static void audio_out_task(void *arg);
/* False while playback is paused or stopped: the output task stops consuming, the
   DMA ring drains (~46 ms) and the speaker goes quiet, while the PCM ring keeps its
   contents so resuming continues exactly where it left off. Accessed across Core 0
   (audio_out_task) and Core 1 (media_task) via __atomic_* load/store. */
static bool out_active;
/* Flush handshake: xStreamBufferReset() must never run concurrently with a task
   receiving from pcm_ring. Core 1 increments flush_req, wakes Core 0 via out_wake
   (a dedicated binary semaphore so it never collides with StreamBuffer's internal
   task notification index 0), and waits for Core 0 to reset pcm_ring and signal
   flush_done. */
static uint32_t flush_req;
static uint32_t flush_ack;
static SemaphoreHandle_t out_wake;
static StaticSemaphore_t out_wake_buf;
static SemaphoreHandle_t flush_done;
static StaticSemaphore_t flush_done_buf;

/* --- Starvation sentinel ----------------------------------------------------------
   The DMA ring (4 x 512 frames, ~46 ms) is the last buffer before the DAC and the only
   place a late feed is audible as such: auto_clear zeroes every buffer the driver
   retires while nothing has been written. Modelling that ring as a queue -- drained by
   wall time, refilled by what dma_feed actually wrote -- gives the one number that
   matters, the milliseconds of silence handed to the DAC, with no epoch to keep: a
   pause, a flush or a jump simply restarts the model. A healthy path never reaches the
   warning below; it means the output stage lost the margin the PCM ring bought it, and
   the numbers say how badly. */
#define DMA_RING_MS (AUDIO_DMA_DESC_NUM * AUDIO_DMA_FRAME_NUM * 1000 / MEDIA_OUT_HZ)
static portMUX_TYPE dma_mux = portMUX_INITIALIZER_UNLOCKED;
static int64_t dma_last_us; /* 0 while the model is not running */
static int32_t dma_queued_ms;

static void dma_model_restart(void)
{
    portENTER_CRITICAL(&dma_mux);
    dma_last_us = 0;
    dma_queued_ms = 0;
    portEXIT_CRITICAL(&dma_mux);
}

static void note_dma_feed(size_t frames, int64_t done_us)
{
    bool log_starved = false;
    int32_t starved = 0;
    int32_t worst = 0;
    int32_t count = 0;

    portENTER_CRITICAL(&dma_mux);
    if (dma_last_us) {
        dma_queued_ms -= (int32_t)((done_us - dma_last_us) / 1000);
        if (dma_queued_ms < 0) {
            static int64_t window_us;
            static int32_t worst_ms;
            static int32_t events;
            starved = -dma_queued_ms;
            if (starved > worst_ms) worst_ms = starved;
            ++events;
            /* One line per 5 s at most, carrying the worst of the window: a stall that
               keeps happening must stay visible without flooding the log. */
            if (!window_us || done_us - window_us >= 5000000) {
                window_us = done_us;
                worst = worst_ms;
                count = events;
                worst_ms = 0;
                events = 0;
                log_starved = true;
            }
            dma_queued_ms = 0;
        }
    }
    dma_last_us = done_us;
    dma_queued_ms += (int32_t)(frames * 1000 / MEDIA_OUT_HZ);
    if (dma_queued_ms > DMA_RING_MS) dma_queued_ms = DMA_RING_MS;
    portEXIT_CRITICAL(&dma_mux);

    if (log_starved) {
        ESP_LOGW(TAG, "output starved: %ld ms of silence fed to the DAC (worst %ld ms, %ld events)",
                 (long)starved, (long)worst, (long)count);
    }
}

static void es_note_failure(const char *device, const char *op, uint8_t reg, esp_err_t err, int64_t elapsed_us,
                            int attempt)
{
    es_fail_op = op;
    es_fail_reg = reg;
    es_fail_err = err;
    /* A dead bus would otherwise log every access x every attempt; the first few
       lines carry the diagnostic value, the final summary is printed by the
       caller either way. */
    static int logged;
    if (logged < 8) {
        ESP_LOGW(TAG, "%s %s reg 0x%02x: %s after %lld us (attempt %d/%d)", device, op, reg, esp_err_to_name(err),
                 (long long)elapsed_us, attempt, ES_I2C_ATTEMPTS);
    } else if (logged == 8) {
        ESP_LOGW(TAG, "further I2C failure logs suppressed");
    }
    ++logged;
}

/* A retry that succeeds tells a flaky bus apart from a missing device. Log the
   first few per boot only: one bring-up does dozens of accesses, and a bad
   session must not turn into a wall of repeated lines. */
static void es_note_recovery(uint8_t reg, int attempt)
{
    static int logged;
    if (logged >= 3) return;
    ++logged;
    ESP_LOGW(TAG, "I2C retry recovered (reg 0x%02x, attempt %d)", reg, attempt);
}

/* One transfer attempt. Callers own the shared-bus lock, the retry loop and the
   failure diagnostics. */
static esp_err_t es_write_raw(i2c_master_dev_handle_t dev, const uint8_t *packet, size_t length)
{
    return i2c_master_transmit(dev, packet, length, 100);
}

static esp_err_t es_read_raw(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t *value)
{
    return i2c_master_transmit_receive(dev, &reg, 1, value, 1, 100);
}

/* audio_hw_init() holds board_i2c_lock() across the whole codec bring-up so no
   other task's transfer can land between two codec register accesses (that is
   what turned single glitches into a failed bring-up). The per-access helpers
   must then not take the shared (non-recursive) mutex again; outside the
   bring-up the flag is false and every helper locks on its own. */
static bool es_lock_held;

static void es_lock(void)
{
    if (!es_lock_held) board_i2c_lock();
}

static void es_unlock(void)
{
    if (!es_lock_held) board_i2c_unlock();
}

/* Serialize bus clear with touch, accelerometer and other codec transfers. */
static void es_bus_recover(void)
{
    if (!i2c_bus) return;
    es_lock();
    const esp_err_t err = i2c_master_bus_reset(i2c_bus);
    es_unlock();
    if (err != ESP_OK) ESP_LOGW(TAG, "I2C bus reset failed (%s)", esp_err_to_name(err));
    vTaskDelay(pdMS_TO_TICKS(2));
}

static bool es_write(uint8_t reg, uint8_t value)
{
    uint8_t packet[2] = {reg, value};
    if (!codec) return false;
    for (int attempt = 1; attempt <= ES_I2C_ATTEMPTS; ++attempt) {
        const int64_t started = esp_timer_get_time();
        es_lock();
        const esp_err_t err = es_write_raw(codec, packet, sizeof(packet));
        es_unlock();
        if (err == ESP_OK) {
            if (attempt > 1) es_note_recovery(reg, attempt);
            return true;
        }
        es_note_failure("codec", "write", reg, err, esp_timer_get_time() - started, attempt);
        if (attempt < ES_I2C_ATTEMPTS) es_bus_recover();
    }
    return false;
}

static bool es_read(uint8_t reg, uint8_t *value)
{
    if (!codec) return false;
    for (int attempt = 1; attempt <= ES_I2C_ATTEMPTS; ++attempt) {
        const int64_t started = esp_timer_get_time();
        es_lock();
        const esp_err_t err = es_read_raw(codec, reg, value);
        es_unlock();
        if (err == ESP_OK) {
            if (attempt > 1) es_note_recovery(reg, attempt);
            return true;
        }
        es_note_failure("codec", "read", reg, err, esp_timer_get_time() - started, attempt);
        if (attempt < ES_I2C_ATTEMPTS) es_bus_recover();
    }
    return false;
}

static bool expander_rmw(uint8_t reg, uint8_t set_bits, uint8_t clear_bits)
{
    if (!expander) return false;
    /* Read and write are one sequence on the expander, so retry the whole pair
       rather than the halves separately: a NAK can hit either half, and a write
       that never latched must not be skipped by a retry that only redoes the
       read. One whole sequence runs under one lock hold. */
    for (int attempt = 1; attempt <= ES_I2C_ATTEMPTS; ++attempt) {
        uint8_t current = 0;
        const int64_t started = esp_timer_get_time();
        const char *op = "read";
        es_lock();
        esp_err_t err = es_read_raw(expander, reg, &current);
        if (err == ESP_OK) {
            op = "write";
            const uint8_t packet[2] = {reg, (uint8_t)((current | set_bits) & (uint8_t)~clear_bits)};
            // Callers need the write result: a swallowed NAK here used to look like a working PA.
            err = es_write_raw(expander, packet, sizeof(packet));
        }
        es_unlock();
        if (err == ESP_OK) {
            if (attempt > 1) es_note_recovery(reg, attempt);
            return true;
        }
        es_note_failure("expander", op, reg, err, esp_timer_get_time() - started, attempt);
        if (attempt < ES_I2C_ATTEMPTS) es_bus_recover();
    }
    return false;
}

static bool pa_set(bool on)
{
    /* Short-circuits, so a NAK on the first register stops us from hammering the bus. */
    if (!expander_rmw(AW9523_REG_LED_MODE_P0, PA_BIT, 0)) return false;
    if (!expander_rmw(AW9523_REG_CFG_P0, 0, PA_BIT)) return false;
    return on ? expander_rmw(AW9523_REG_OUT_P0, PA_BIT, 0) : expander_rmw(AW9523_REG_OUT_P0, 0, PA_BIT);
}

static bool es8311_init_44100(void)
{
    uint8_t id_hi = 0, id_lo = 0, regv = 0;
    if (!es_write(ES8311_REG_GP, 0x00) || !es_write(ES8311_REG_CLK_MANAGER1, 0x30) ||
        !es_write(ES8311_REG_CLK_MANAGER2, 0x00) || !es_write(ES8311_REG_CLK_MANAGER3, 0x10) ||
        !es_write(ES8311_REG_ADC1, 0x24) || !es_write(ES8311_REG_CLK_MANAGER4, 0x10) ||
        !es_write(ES8311_REG_CLK_MANAGER5, 0x00) || !es_write(ES8311_REG_SYSTEM1, 0x00) ||
        !es_write(ES8311_REG_SYSTEM2, 0x00) || !es_write(ES8311_REG_SYSTEM6, 0x1F) ||
        !es_write(ES8311_REG_SYSTEM7, 0x7F) || !es_write(ES8311_REG_RESET, 0x80)) {
        return false;
    }
    vTaskDelay(pdMS_TO_TICKS(80));
    if (!es_read(ES8311_REG_RESET, &regv)) return false;
    regv &= 0xBF;
    if (!es_write(ES8311_REG_RESET, regv) || !es_write(ES8311_REG_SYSTEM3, 0x01) ||
        !es_write(ES8311_REG_CLK_MANAGER1, 0x3F)) {
        return false;
    }
    if (!es_read(ES8311_REG_CLK_MANAGER1, &regv)) return false;
    regv |= 0x80;
    // Slave, clock taken from BCLK (CLK_MANAGER1 bit 7). 16-bit stereo BCLK is 32*fs.
    // CLK_MANAGER2 = 0x18 multiplies that by 8, restoring the 256*fs the DAC dividers expect.
    // The MCLK pin still runs, but this board's codec setup does not use it as the source.
    if (!es_write(ES8311_REG_CLK_MANAGER1, regv) || !es_write(ES8311_REG_CLK_MANAGER2, 0x18) ||
        !es_write(ES8311_REG_CLK_MANAGER5, 0x00) || !es_write(ES8311_REG_CLK_MANAGER3, 0x10) ||
        !es_write(ES8311_REG_CLK_MANAGER4, 0x10) || !es_write(ES8311_REG_CLK_MANAGER7, 0x00) ||
        !es_write(ES8311_REG_CLK_MANAGER8, 0xFF) || !es_write(ES8311_REG_CLK_MANAGER6, 0x03) ||
        !es_write(ES8311_REG_SDPIN, 0x0C) || !es_write(ES8311_REG_SDPOUT, 0x0C)) {
        return false;
    }
    if (!es_read(ES8311_REG_CLK_MANAGER1, &regv)) return false;
    regv &= (uint8_t)~0x40;
    if (!es_write(ES8311_REG_CLK_MANAGER1, regv) || !es_read(ES8311_REG_CLK_MANAGER6, &regv)) return false;
    regv &= (uint8_t)~0x20;
    if (!es_write(ES8311_REG_CLK_MANAGER6, regv) || !es_write(ES8311_REG_SYSTEM10, 0x1A)) return false;
    if (!es_read(ES8311_REG_SYSTEM10, &regv)) return false;
    regv &= (uint8_t)~0x40;
    if (!es_write(ES8311_REG_SYSTEM10, regv) || !es_write(ES8311_REG_SYSTEM8, 0x00) ||
        !es_write(ES8311_REG_SYSTEM9, 0x10) || !es_write(ES8311_REG_SYSTEM4, 0x02) ||
        !es_write(ES8311_REG_SYSTEM11, 0x40) || !es_write(ES8311_REG_ADC6, 0x0A) ||
        !es_write(ES8311_REG_ADC7, 0x6A) || !es_write(ES8311_REG_DAC_RAMPRATE, 0x48) ||
        !es_write(ES8311_REG_GPIO, 0x08)) {
        return false;
    }
    es_read(ES8311_REG_CHIP_ID1, &id_hi);
    es_read(ES8311_REG_CHIP_ID2, &id_lo);
    ESP_LOGI(TAG, "ES8311 online, id %02x %02x", id_hi, id_lo);
    return true;
}

static void i2s_release(void)
{
    if (rx) {
        /* RX has not been published yet on any bring-up failure. */
        i2s_channel_disable(rx);
        if (i2s_del_channel(rx) != ESP_OK) return;
        rx = NULL;
    }
    if (!tx) return;
    // i2s_del_channel() rejects a running channel, so stop it best-effort first.
    i2s_channel_disable(tx);
    if (i2s_del_channel(tx) != ESP_OK) {
        /* Keep the handle: media.c retries init, and dropping it here would leak
           the channel and make the retry try to create a second one. */
        ESP_LOGW(TAG, "I2S channel was not released");
        return;
    }
    tx = NULL;
}

static bool i2s_start(void)
{
    /* A previous attempt that failed to delete its channel keeps the handle, so
       try to drop it again first: i2s_new_channel() would overwrite the pointer
       and leak the old channel. If it still cannot be deleted, fail the retry
       instead of building a second channel. */
    if (tx || rx) {
        i2s_release();
        if (tx || rx) return false;
    }
    i2s_chan_config_t channel = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    channel.dma_desc_num = AUDIO_DMA_DESC_NUM;
    channel.dma_frame_num = AUDIO_DMA_FRAME_NUM;
    channel.auto_clear = true;
    if (i2s_new_channel(&channel, &tx, &rx) != ESP_OK) return false;
    i2s_std_config_t standard = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(MEDIA_OUT_HZ),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_MCLK,
            .bclk = I2S_BCLK,
            .ws = I2S_WS,
            .dout = I2S_DOUT,
            .din = GPIO_NUM_41,
            .invert_flags = {0},
        },
    };
    standard.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256;
    if (i2s_channel_init_std_mode(tx, &standard) != ESP_OK) {
        i2s_release();
        return false;
    }
    if (i2s_channel_init_std_mode(rx, &standard) != ESP_OK) {
        i2s_release();
        return false;
    }
    /* RX stays disabled until the user enables Voice control. */
    if (i2s_channel_enable(tx) != ESP_OK) {
        i2s_release();
        return false;
    }
    return true;
}

/* One-shot bus check for bring-up diagnostics: log which of the board's devices
   answer. A missing 0x18 points at the codec's power or wiring rather than the
   bus. Only the four known addresses are probed: the full 0x08-0x77 sweep took
   seconds when a wedged bus made every probe time out. */
static void es_i2c_scan(i2c_master_bus_handle_t bus)
{
    static bool scanned;
    if (scanned) return;
    scanned = true;
    const uint8_t known[] = {ES8311_ADDR, 0x19, 0x2e, 0x59};
    char found[sizeof(known) * 4 + 1] = {0};
    size_t used = 0;
    es_lock();
    for (size_t i = 0; i < sizeof(known); ++i) {
        if (i2c_master_probe(bus, known[i], 50) == ESP_OK) {
            used += (size_t)snprintf(found + used, sizeof(found) - used, " %02x", known[i]);
        }
    }
    es_unlock();
    ESP_LOGW(TAG, "I2C probe:%s", found[0] ? found : " (none)");
}

/* The AW9523 keeps its registers across MCU resets, and P1_5 gates VDDA_3V3 for
   the codec and the mic ADC (board_io.c sets it at bring-up). A codec left
   mid-frame by a bus glitch in an earlier session would survive every reboot;
   dropping the rail briefly gives the audio chips a real power-on reset before
   they are configured. */
static void codec_power_cycle(void)
{
    if (!expander_rmw(AW9523_REG_OUT_P1, 0, VDDA_3V3_EN_BIT)) {
        ESP_LOGW(TAG, "codec rail power-cycle: VDDA_3V3_EN could not be dropped");
        return;
    }
    vTaskDelay(pdMS_TO_TICKS(50));
    if (!expander_rmw(AW9523_REG_OUT_P1, VDDA_3V3_EN_BIT, 0)) {
        ESP_LOGW(TAG, "codec rail power-cycle: VDDA_3V3_EN could not be restored");
        return;
    }
    ESP_LOGI(TAG, "codec rail power-cycled (VDDA_3V3_EN low 50 ms)");
    /* Let the codec's power-on reset finish before the first register access. */
    vTaskDelay(pdMS_TO_TICKS(100));
}

bool audio_hw_init(i2c_master_bus_handle_t bus, i2c_master_dev_handle_t aw)
{
    expander = aw;
    i2c_bus = bus;
    /* Reentrant: media.c retries a failed bring-up, so the ring, the output task and
       the ES8311 device are only ever created once. Doing it again on every attempt
       would leak a handle (and a task). */
    if (!out_task) {
        /* A retry after a failed bring-up must not allocate a second ring: media.c
           retries this up to three times, and the 64 KB would leak. */
        if (!pcm_ring_storage) {
            pcm_ring_storage = heap_caps_malloc(AUDIO_RING_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (!pcm_ring_storage) {
                ESP_LOGE(TAG, "PCM ring buffer (%d bytes) was not allocated", AUDIO_RING_BYTES);
                return false;
            }
        }
        pcm_ring = xStreamBufferCreateStatic(AUDIO_RING_BYTES, 1, pcm_ring_storage, &pcm_ring_struct);
        if (!pcm_ring) {
            ESP_LOGE(TAG, "PCM ring buffer was not created");
            return false;
        }
        if (!out_wake) out_wake = xSemaphoreCreateBinaryStatic(&out_wake_buf);
        if (!flush_done) flush_done = xSemaphoreCreateBinaryStatic(&flush_done_buf);
        if (xTaskCreatePinnedToCore(audio_out_task, "audio_out", 3072, NULL, AUDIO_OUT_TASK_PRIO, &out_task, 0) != pdPASS) {
            out_task = NULL;
            ESP_LOGE(TAG, "audio output task was not started");
            return false;
        }
    }
    if (!codec) {
        const i2c_device_config_t config = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address = ES8311_ADDR,
            .scl_speed_hz = 400000,
        };
        if (i2c_master_bus_add_device(bus, &config, &codec) != ESP_OK) {
            ESP_LOGW(TAG, "ES8311 I2C device was not added");
            return false;
        }
    }
    vTaskDelay(pdMS_TO_TICKS(30));
    if (!i2s_start()) {
        ESP_LOGW(TAG, "I2S start failed");
        return false;
    }
    /* Every failure below owns a live I2S channel, so all of them release it:
       otherwise the retry could not create the channel again. The whole codec
       bring-up runs under one lock hold: another task's touch or accelerometer
       transfer landing between two register writes is what turned single glitches
       into a failed bring-up, and the per-access retry cannot see that. */
    board_i2c_lock();
    es_lock_held = true;
    codec_power_cycle();
    const bool codec_ok = es8311_init_44100();
    es_lock_held = false;
    board_i2c_unlock();
    if (!codec_ok) {
        ESP_LOGW(TAG, "Speaker codec init failed (%s reg 0x%02x: %s)", es_fail_op, es_fail_reg,
                 esp_err_to_name(es_fail_err));
        es_i2c_scan(bus);
        i2s_release();
        return false;
    }
    /* One I2C glitch should not cost the session: the expander sometimes needs a beat
       after bus bring-up. A second failure means there is no speaker, so say so once and
       let media.c report "Speaker offline" instead of pretending we are ready. */
    if (!pa_set(true)) {
        vTaskDelay(pdMS_TO_TICKS(20));
        if (!pa_set(true)) {
            ESP_LOGE(TAG, "PA enable failed, speaker unusable");
            i2s_release();
            return false;
        }
    }
    __atomic_store_n(&ready, true, __ATOMIC_RELEASE);
    audio_input_attach(rx);
    /* The sentinel starts counting with the first real feed of the session. */
    dma_model_restart();
    int16_t silence[128] = {0};
    audio_hw_write(silence, 64, 2, MEDIA_OUT_HZ);
    /* Priming the path is not playing: media.c turns the output on when a track
       actually starts, so nothing is fed until then. */
    audio_hw_set_active(false);
    ESP_LOGI(TAG, "Speaker ready at %d Hz (%d ms output buffer)", MEDIA_OUT_HZ, AUDIO_RING_MS);
    return true;
}

void audio_hw_set_volume(int percent)
{
    if (!__atomic_load_n(&ready, __ATOMIC_ACQUIRE)) return;
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    es_write(ES8311_REG_DAC_VOL, (uint8_t)((percent * 255) / 100));
    es_write(ES8311_REG_DAC_CTRL, percent == 0 ? ES8311_DAC_SOFT_MUTE : 0x00);
}

void audio_hw_reset_stream(void)
{
    cursor = 0;
    stream_hz = 0;
    stream_primed = false;
    last_l = last_r = 0;
}

/* Hand everything buffered for the speaker over to the bit bucket. Only for an
   explicit jump -- the user picked another track, or a video is taking the speaker
   -- where waiting out what is queued would be heard as the old stream playing on.
   A track that simply ends does NOT come through here: its tail is still the end of
   that track and must play, so the new file's PCM is appended behind it instead.
   Resetting pcm_ring is delegated exclusively to audio_out_task (Core 0) so it
   never races with an in-flight xStreamBufferReceive(). */
bool audio_hw_flush_output(void)
{
    if (!pcm_ring) return true;
    if (!out_task) return xStreamBufferReset(pcm_ring) == pdPASS;

    const uint32_t target = __atomic_add_fetch(&flush_req, 1U, __ATOMIC_RELEASE);
    xSemaphoreGive(out_wake);
    const TickType_t start = xTaskGetTickCount();
    while (__atomic_load_n(&flush_ack, __ATOMIC_ACQUIRE) != target) {
        const TickType_t elapsed = xTaskGetTickCount() - start;
        if (elapsed >= pdMS_TO_TICKS(250)) {
            ESP_LOGW(TAG, "audio output flush timed out waiting for output task");
            return false;
        }
        (void)xSemaphoreTake(flush_done, pdMS_TO_TICKS(250) - elapsed);
    }
    return true;
}

void audio_hw_set_active(bool on)
{
    __atomic_store_n(&out_active, on, __ATOMIC_RELEASE);
    if (on) {
        /* The PCM kept in the ring is still good, but the DMA ring drained while the
           output was off: restart the model instead of counting that gap as lost
           audio. */
        dma_model_restart();
        /* Wake the output task rather than let it find out up to one poll interval
           later: at a resume the DMA ring is already empty, so that delay would be
           audible as a few milliseconds of silence. */
        if (out_wake) xSemaphoreGive(out_wake);
    }
}

/* One write to the driver. Called only by the output task; returns false when
   nothing reached the DMA ring. */
static bool dma_feed(const int16_t *block, size_t bytes)
{
    size_t wrote = 0;
    const esp_err_t err = i2s_channel_write(tx, block, bytes, &wrote, 1000);
    /* Only what really reached the ring counts: a short write leaves the drain
       unaccounted for, so the next feed sees the whole gap. One stereo 16-bit frame
       is four bytes. */
    if (wrote) note_dma_feed(wrote / 4, esp_timer_get_time());
    if (wrote < bytes) {
        const size_t lost = bytes - wrote;
        TickType_t now = xTaskGetTickCount();
        static TickType_t last_short_write;
        // Wrap-safe elapsed check: stalling playback would otherwise log every few ms.
        if ((TickType_t)(now - last_short_write) >= pdMS_TO_TICKS(1000)) {
            last_short_write = now;
            ESP_LOGW(TAG, "I2S short write %u/%u bytes, ~%u ms audio dropped", (unsigned)wrote,
                     (unsigned)bytes, (unsigned)(lost * 1000 / ((uint32_t)MEDIA_OUT_HZ * 4)));
        }
    }
    if (err != ESP_OK && err != ESP_ERR_TIMEOUT) return false;
    // A timeout that moved nothing is a lost slice, not progress.
    if (wrote == 0 && err != ESP_OK) return false;
    return true;
}

/* Owns the I2S channel. Everything it does is pop from the ring and hand it to the
   driver, so a media task that is busy with the card, the fonts or a redraw cannot
   leave the DMA without data any more. */
static void audio_out_task(void *arg)
{
    (void)arg;
    /* i2s_channel_write copies this CPU staging area into its internal DMA ring. */
    static EXT_RAM_BSS_ATTR int16_t stage[AUDIO_STAGE_BYTES / sizeof(int16_t)];
    while (true) {
        const uint32_t req = __atomic_load_n(&flush_req, __ATOMIC_ACQUIRE);
        if (req != __atomic_load_n(&flush_ack, __ATOMIC_RELAXED)) {
            if (pcm_ring) (void)xStreamBufferReset(pcm_ring);
            dma_model_restart();
            __atomic_store_n(&flush_ack, req, __ATOMIC_RELEASE);
            if (flush_done) xSemaphoreGive(flush_done);
            continue;
        }
        if (!__atomic_load_n(&out_active, __ATOMIC_ACQUIRE) ||
            !__atomic_load_n(&ready, __ATOMIC_ACQUIRE) || !tx) {
            /* Idle wait on a dedicated binary semaphore (never collides with
               StreamBuffer's internal task notification index 0). */
            xSemaphoreTake(out_wake, portMAX_DELAY);
            continue;
        }
        const size_t got = xStreamBufferReceive(pcm_ring, stage, sizeof(stage), pdMS_TO_TICKS(10));
        /* If a flush arrived while we were receiving, drop this stale slice and
           handle the reset at the top of the loop instead of feeding the DAC. */
        if (__atomic_load_n(&flush_req, __ATOMIC_ACQUIRE) != __atomic_load_n(&flush_ack, __ATOMIC_RELAXED)) {
            continue;
        }
        /* Nothing buffered: stay quiet. The DMA ring drains into silence (auto_clear)
           and resumes the moment the producer catches up. */
        if (got < sizeof(int16_t) * 2) continue;
        const size_t framed = got & ~(size_t)(sizeof(int16_t) * 2 - 1);
        dma_feed(stage, framed);
    }
}

/* Producer side: append to the ring, blocking when it is full. That blocking is what
   keeps the media task from running arbitrarily far ahead of the DAC, and it is the
   only back-pressure the audio path needs now that the DMA feed is not in its way. */
static bool pcm_push(const int16_t *pcm, size_t bytes)
{
    if (!pcm_ring) return false;
    /* Any producer that hands over PCM means the speaker should be live: this is what
       turns the output on for the bring-up prime, which has no explicit activation of
       its own. Pausing goes through audio_hw_set_active(false) and the callers stop
       producing in the same step, so this cannot resurrect a paused ring. */
    const bool wake_output = !__atomic_load_n(&out_active, __ATOMIC_ACQUIRE);
    __atomic_store_n(&out_active, true, __ATOMIC_RELEASE);
    /* Priming can be the first producer, before set_active(true) is called.
       Wake the suspended consumer here as well as on explicit play/resume. */
    if (wake_output && out_wake) xSemaphoreGive(out_wake);
    const size_t sent = xStreamBufferSend(pcm_ring, pcm, bytes, pdMS_TO_TICKS(250));
    if (sent < bytes) {
        TickType_t now = xTaskGetTickCount();
        static TickType_t last_warn;
        if ((TickType_t)(now - last_warn) >= pdMS_TO_TICKS(1000)) {
            last_warn = now;
            ESP_LOGW(TAG, "PCM ring full, %u ms of audio dropped", (unsigned)((bytes - sent) * 1000 /
                                                                             ((uint32_t)MEDIA_OUT_HZ * 4)));
        }
        return false;
    }
    return true;
}

/* Buffered audio in milliseconds of playback: the ring's byte count at the output
   clock (16-bit stereo, MEDIA_OUT_HZ), the same convention the ring sizing and the
   drop warnings above use. video.c reads it as its clock -- see audio_out_fill_ms()
   in media_internal.h. */
uint32_t audio_out_fill_ms(void)
{
    if (!pcm_ring) return 0;
    return (uint32_t)((uint64_t)xStreamBufferBytesAvailable(pcm_ring) * 1000U /
                      ((uint64_t)MEDIA_OUT_HZ * 4U));
}

/* Called when nothing could be buffered for the output. The resampler state would
   otherwise stay mid-frame, so the next call indexes the block from a stale cursor
   and starts with a wrong last sample: reset it. Callers ignore the return value, so
   warn at most once a second to make a stalled output visible without flooding. */
static bool audio_write_lost(void)
{
    cursor = 0;
    stream_primed = false;
    static int64_t last_warn;
    int64_t now = esp_timer_get_time();
    if (now - last_warn > 1000000) {
        last_warn = now;
        ESP_LOGW(TAG, "I2S output stalled, resampler reset for the next call");
    }
    return false;
}

bool audio_hw_write(const int16_t *pcm, int frames, int channels, int sample_hz)
{
    if (!__atomic_load_n(&ready, __ATOMIC_ACQUIRE) || !pcm || frames <= 0 || channels < 1 ||
        !media_audio_rate_supported((uint32_t)sample_hz)) return false;
    if (stream_hz != sample_hz) {
        stream_hz = sample_hz;
        cursor = 0;
        stream_primed = false;
    }
    static EXT_RAM_BSS_ATTR int16_t block[2048];
    if (sample_hz == MEDIA_OUT_HZ) {
        /* Keep the same maximum write size/back-pressure as the resampler. */
        const int block_frames = sizeof(block) / (2 * sizeof(*block));
        while (frames > 0) {
            const int n = frames < block_frames ? frames : block_frames;
            const int16_t *stereo = pcm;
            if (channels != 2) {
                for (int i = 0; i < n; ++i) {
                    block[2 * i] = pcm[i * channels];
                    block[2 * i + 1] = channels > 1 ? pcm[i * channels + 1] : block[2 * i];
                }
                stereo = block;
            }
            if (!pcm_push(stereo, (size_t)n * 2 * sizeof(*pcm))) return audio_write_lost();
            pcm += n * channels;
            frames -= n;
        }
        return true;
    }
    const float step = (float)sample_hz / (float)MEDIA_OUT_HZ;
    int filled = 0;
    if (!stream_primed) {
        last_l = pcm[0];
        last_r = channels > 1 ? pcm[1] : pcm[0];
        stream_primed = true;
    }
    while (cursor < (float)frames) {
        int index = (int)cursor;
        float fraction = cursor - (float)index;
        int16_t l1 = pcm[index * channels];
        int16_t r1 = channels > 1 ? pcm[index * channels + 1] : l1;
        int16_t l0 = index == 0 ? last_l : pcm[(index - 1) * channels];
        int16_t r0 = index == 0 ? last_r : (channels > 1 ? pcm[(index - 1) * channels + 1] : l0);
        block[filled++] = (int16_t)(l0 + (int)((l1 - l0) * fraction));
        block[filled++] = (int16_t)(r0 + (int)((r1 - r0) * fraction));
        cursor += step;
        if (filled >= 2048) {
            bool ok = pcm_push(block, (size_t)filled * sizeof(int16_t));
            filled = 0;
            if (!ok) return audio_write_lost();
        }
    }
    last_l = pcm[(frames - 1) * channels];
    last_r = channels > 1 ? pcm[(frames - 1) * channels + 1] : last_l;
    cursor -= (float)frames;
    if (cursor < 0) cursor = 0;
    if (filled <= 0) return true;
    return pcm_push(block, (size_t)filled * sizeof(int16_t)) ? true : audio_write_lost();
}
