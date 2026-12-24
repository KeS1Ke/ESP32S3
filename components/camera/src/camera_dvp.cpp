#include "camera.h"
#include "camera_internal.h"

#include <bit>
#include <cstring>
#include <memory>

#include "esp_camera.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

/*
 * DVP backend: onboard GC0308 on J8 via espressif/esp32-camera.
 *
 * - Pins from the schematic (docs/器件.md, rework doc §1.2). XCLK comes from the
 *   on-board 24 MHz crystal (Y2), so pin_xclk = -1; xclk_freq_hz is still passed
 *   for the driver's timing estimates. RESET is AW9523 P1_7 (shared with touch),
 *   PWDN is not routed: both -1.
 * - SCCB reuses the I2C0 master bus already created by components/board
 *   (pin_sccb_sda = -1 + sccb_i2c_port = 0, needs CONFIG_SCCB_HARDWARE_I2C_DRIVER_NEW).
 *   GC0308 answers at 0x21. SCCB transfers take board_i2c_lock() through camera_sccb.cpp
 *   linker wrappers, preserving other devices' multi-transfer sequences.
 * - The 2.8 V rail (AW9523 P1_6) is switched on by board_io_init() and never off.
 * - QVGA RGB565 DMA uses an internal bounce buffer, not PSRAM.
 *   CONFIG_CAMERA_DMA_BUFFER_SIZE_MAX=8192 makes that buffer 7680 bytes, which
 *   fits the DMA heap left after Wi-Fi and the two LCD draw buffers (COM11:
 *   leftover blocks about 10 KB). Direct PSRAM DMA drops bytes while Wi-Fi or
 *   the panel holds the bus; one slipped byte in RGB565 is the pink block
 *   flicker. The frame buffers themselves stay in PSRAM. GPIO45/46 strapping
 *   pull-downs are cleared by esp32-camera's pin setup.
 * - The sensor runs QVGA RGB565, which is exactly CAMERA_FRAME_W x H. esp32-camera
 *   delivers RGB565 big-endian; the worker byte-swaps into a little-endian double
 *   buffer, so grab()/release() never touch driver frame buffers.
 *
 * open() is non-blocking: esp_camera_init() runs in the worker task.
 */

static const char *TAG = "camera_dvp";

#define CAM_PIN_PWDN   (-1)
#define CAM_PIN_RESET  (-1)
#define CAM_PIN_XCLK   (-1)
#define CAM_PIN_D0     7
#define CAM_PIN_D1     8
#define CAM_PIN_D2     9
#define CAM_PIN_D3     10
#define CAM_PIN_D4     11
#define CAM_PIN_D5     12
#define CAM_PIN_D6     4
#define CAM_PIN_D7     5
#define CAM_PIN_VSYNC  6
#define CAM_PIN_HREF   46
#define CAM_PIN_PCLK   45
#define CAM_SCCB_PORT  0
#define CAM_XCLK_HZ    24000000

#define CAMERA_WORKER_STACK 4096
#define CAMERA_WORKER_PRIO  5
#define CAMERA_CLOSE_WAIT_MS 5000

typedef struct {
    uint16_t *pixels;
    uint32_t seq;
} cam_slot_t;

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static camera_state_t s_state = CAMERA_STATE_CLOSED;
static cam_slot_t s_slot[2];
static int s_ready = -1;   /* newest published slot, or -1 */
static int s_held = -1;    /* slot held by grab(), or -1 */
static uint32_t s_seq;

static SemaphoreHandle_t s_worker_done;
/* Only the media task owns the lifecycle and consumes the worker's completion. */
static bool s_worker_started;
/* Protected by s_lock alongside s_state / s_ready / s_held. */
static bool s_stop;
static bool s_worker_running;

namespace {
/* A borrowed slot is never overwritten. Unpublish the latest frame only when
   the other slot is borrowed, so grab cannot see a frame while it is written. */
[[nodiscard]] constexpr int begin_write(int held, int &ready)
{
    if (ready < 0) return held == 0 ? 1 : 0;
    const int other = 1 - ready;
    if (other != held) return other;
    const int reused = ready;
    ready = -1;
    return reused;
}

/* The board is little-endian. Copy and byte-swap two RGB565 pixels at a time;
   memcpy keeps these accesses legal for byte buffers and uint16_t arrays. */
void copy_rgb565(uint16_t *dst, const uint8_t *src)
{
    static_assert(std::endian::native == std::endian::little);
    static_assert(CAMERA_FB_PIXELS % 2 == 0);
    for (size_t i = 0; i < CAMERA_FB_PIXELS; i += 2) {
        uint32_t word;
        std::memcpy(&word, src + i * 2, sizeof(word));
        word = ((word & 0x00ff00ffu) << 8) | ((word & 0xff00ff00u) >> 8);
        std::memcpy(dst + i, &word, sizeof(word));
    }
}

class SlotLock {
public:
    SlotLock() { portENTER_CRITICAL(&s_lock); }
    ~SlotLock() { portEXIT_CRITICAL(&s_lock); }

    SlotLock(const SlotLock &) = delete;
    SlotLock &operator=(const SlotLock &) = delete;
};

struct CameraSession {
    CameraSession() = default;
    CameraSession(const CameraSession &) = delete;
    CameraSession &operator=(const CameraSession &) = delete;

    ~CameraSession()
    {
        const esp_err_t err = esp_camera_deinit();
        if (err != ESP_OK) ESP_LOGW(TAG, "esp_camera_deinit failed: %s", esp_err_to_name(err));
    }
};
}

static void set_state(camera_state_t st)
{
    SlotLock lock;
    s_state = st;
}

static void set_worker_state(camera_state_t st)
{
    SlotLock lock;
    if (!s_stop) s_state = st;
}

static bool should_stop(void)
{
    SlotLock lock;
    return s_stop;
}

static camera_state_t get_state(void)
{
    SlotLock lock;
    return s_state;
}

static void free_slots(void)
{
    for (int i = 0; i < 2; i++) {
        camera_free_frame(s_slot[i].pixels);
        s_slot[i].pixels = nullptr;
        s_slot[i].seq = 0;
    }
}

static esp_err_t alloc_slots(void)
{
    for (int i = 0; i < 2; i++) {
        s_slot[i].pixels = static_cast<uint16_t *>(camera_alloc_frame(CAMERA_FB_BYTES));
        if (!s_slot[i].pixels) {
            free_slots();
            return ESP_ERR_NO_MEM;
        }
        s_slot[i].seq = 0;
    }
    return ESP_OK;
}

static esp_err_t sensor_init(void)
{
    const camera_config_t cfg = {
        .pin_pwdn = CAM_PIN_PWDN,
        .pin_reset = CAM_PIN_RESET,
        .pin_xclk = CAM_PIN_XCLK,
        .pin_sccb_sda = -1, /* reuse the I2C0 bus owned by components/board */
        .pin_sccb_scl = -1,
        .pin_d7 = CAM_PIN_D7,
        .pin_d6 = CAM_PIN_D6,
        .pin_d5 = CAM_PIN_D5,
        .pin_d4 = CAM_PIN_D4,
        .pin_d3 = CAM_PIN_D3,
        .pin_d2 = CAM_PIN_D2,
        .pin_d1 = CAM_PIN_D1,
        .pin_d0 = CAM_PIN_D0,
        .pin_vsync = CAM_PIN_VSYNC,
        .pin_href = CAM_PIN_HREF,
        .pin_pclk = CAM_PIN_PCLK,
        .xclk_freq_hz = CAM_XCLK_HZ,
        .ledc_timer = LEDC_TIMER_0,     /* unused: pin_xclk < 0 */
        .ledc_channel = LEDC_CHANNEL_0,
        .pixel_format = PIXFORMAT_RGB565,
        .frame_size = FRAMESIZE_QVGA,
        .jpeg_quality = 12,
        .fb_count = 2,
        .fb_location = CAMERA_FB_IN_PSRAM,
        .grab_mode = CAMERA_GRAB_LATEST,
#if CONFIG_CAMERA_CONVERTER_ENABLED
        .conv_mode = CONV_DISABLE,
#endif
        .sccb_i2c_port = CAM_SCCB_PORT,
        .jpeg_buffer_size = 0,
    };
    /* Do not call esp_camera_set_psram_mode(true). That path DMAs RGB565
       straight into PSRAM and tears the picture into pink blocks. */
    return esp_camera_init(&cfg);
}

[[nodiscard]] static sensor_t *configure_sensor()
{
    sensor_t *sensor = esp_camera_sensor_get();
    if (!sensor || !sensor->set_pixformat || !sensor->get_reg ||
        sensor->set_pixformat(sensor, PIXFORMAT_RGB565) != 0) {
        ESP_LOGE(TAG, "GC0308 RGB565 setup failed");
        return nullptr;
    }
    /* set_pixformat leaves page 0 selected. Nibble 6 is RGB565; nibble 2 is
       YCbCr, which this preview would draw as pink and green blocks. */
    int fmt = sensor->get_reg(sensor, 0x24, 0x0f);
    if (fmt != 6) {
        ESP_LOGE(TAG, "GC0308 reg 0x24 format nibble %d, want 6 (RGB565)", fmt);
        return nullptr;
    }
    return sensor;
}

/* Bound failed capture retries, including drivers that return immediately.
   Saturate the counter and keep polling slowly in ERROR so a good frame recovers. */
static void frame_failed(int *bad)
{
    constexpr int threshold = 10;
    if (*bad < threshold) ++(*bad);
    const bool show_error = *bad >= threshold;
    if (show_error) set_worker_state(CAMERA_STATE_ERROR);
    TickType_t delay = pdMS_TO_TICKS(show_error ? 100 : 20);
    vTaskDelay(delay ? delay : 1);
}

static void capture_frames()
{
    esp_err_t err = sensor_init();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "esp_camera_init failed: %s", esp_err_to_name(err));
        bool missing = (err == ESP_ERR_NOT_FOUND || err == ESP_ERR_CAMERA_NOT_DETECTED ||
                        err == ESP_ERR_CAMERA_NOT_SUPPORTED);
        set_worker_state(missing ? CAMERA_STATE_NO_DEVICE : CAMERA_STATE_ERROR);
        return;
    }

    CameraSession session;
    sensor_t *sensor = configure_sensor();
    if (!sensor) {
        set_worker_state(CAMERA_STATE_ERROR);
        return;
    }
    ESP_LOGI(TAG, "sensor PID=0x%04x on SCCB 0x%02x", sensor->id.PID, sensor->slv_addr);

    int bad = 0;
    while (!should_stop()) {
        std::unique_ptr<camera_fb_t, decltype(&esp_camera_fb_return)> fb{
            esp_camera_fb_get(), esp_camera_fb_return};
        if (!fb) {
            frame_failed(&bad);
            continue;
        }
        if (fb->format != PIXFORMAT_RGB565 || fb->width != CAMERA_FRAME_W ||
            fb->height != CAMERA_FRAME_H || fb->len < CAMERA_FB_BYTES) {
            ESP_LOGW(TAG, "unexpected frame %ux%u fmt=%d len=%u", (unsigned)fb->width,
                     (unsigned)fb->height, (int)fb->format, (unsigned)fb->len);
            fb.reset();
            frame_failed(&bad);
            continue;
        }
        bad = 0;

        int dst;
        {
            SlotLock lock;
            if (s_stop) break;
            dst = begin_write(s_held, s_ready);
        }

        copy_rgb565(s_slot[dst].pixels, fb->buf);
        fb.reset();

        SlotLock lock;
        if (s_stop) break;
        s_slot[dst].seq = ++s_seq;
        s_ready = dst;
        if (s_state == CAMERA_STATE_OPENING || s_state == CAMERA_STATE_ERROR) {
            s_state = CAMERA_STATE_STREAMING;
        }
    }
}

static void worker_task(void *)
{
    {
        SlotLock lock;
        s_worker_running = true;
    }
    capture_frames();
    {
        SlotLock lock;
        s_worker_running = false;
    }
    xSemaphoreGive(s_worker_done);
    vTaskDelete(nullptr);
}

esp_err_t camera_open(void)
{
    if (get_state() != CAMERA_STATE_CLOSED) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!s_worker_done) {
        s_worker_done = xSemaphoreCreateBinary();
        if (!s_worker_done) {
            return ESP_ERR_NO_MEM;
        }
    }
    esp_err_t err = alloc_slots();
    if (err != ESP_OK) {
        set_state(CAMERA_STATE_ERROR);
        return err;
    }
    {
        SlotLock lock;
        s_ready = -1;
        s_held = -1;
        s_seq = 0;
        s_stop = false;
        s_state = CAMERA_STATE_OPENING;
    }

    if (xTaskCreatePinnedToCore(worker_task, "cam_dvp", CAMERA_WORKER_STACK, nullptr,
                                CAMERA_WORKER_PRIO, nullptr, 1) != pdPASS) {
        free_slots();
        set_state(CAMERA_STATE_ERROR);
        return ESP_ERR_NO_MEM;
    }
    s_worker_started = true;
    ESP_LOGI(TAG, "open: backend=dvp (GC0308, non-blocking)");
    return ESP_OK;
}

void camera_close(void)
{
    if (get_state() == CAMERA_STATE_CLOSED) {
        return;
    }
    {
        SlotLock lock;
        s_stop = true;
    }
    if (s_worker_started) {
        if (xSemaphoreTake(s_worker_done, pdMS_TO_TICKS(CAMERA_CLOSE_WAIT_MS)) != pdTRUE) {
            /* Leave allocations intact until the worker confirms it has stopped. */
            ESP_LOGE(TAG, "close: worker did not stop in %d ms", CAMERA_CLOSE_WAIT_MS);
            set_state(CAMERA_STATE_ERROR);
            return;
        }
        s_worker_started = false;
    }
    /* Prevent new grabs and wait for a current short pixel copy to release.
       A timeout keeps buffers alive, never frees a consumer-owned frame. */
    TickType_t start = xTaskGetTickCount();
    while (true) {
        bool held;
        {
            SlotLock lock;
            held = s_held >= 0;
        }
        if (!held) break;
        if (xTaskGetTickCount() - start >= pdMS_TO_TICKS(CAMERA_CLOSE_WAIT_MS)) {
            set_state(CAMERA_STATE_ERROR);
            return;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    {
        SlotLock lock;
        s_ready = -1;
    }
    free_slots();
    set_state(CAMERA_STATE_CLOSED);
    ESP_LOGI(TAG, "closed");
}

camera_state_t camera_state(void)
{
    return get_state();
}

bool camera_grab(camera_frame_t *out, uint32_t last_seq)
{
    if (!out) {
        ESP_LOGW(TAG, "camera_grab called with NULL out");
        return false;
    }
    SlotLock lock;
    const int idx = s_ready;
    if (s_stop || s_state != CAMERA_STATE_STREAMING ||
        s_held >= 0 || idx < 0 || s_slot[idx].seq <= last_seq) return false;
    s_held = idx;
    out->pixels = s_slot[idx].pixels;
    out->width = CAMERA_FRAME_W;
    out->height = CAMERA_FRAME_H;
    out->seq = s_slot[idx].seq;
    return true;
}

void camera_release(const camera_frame_t *frame)
{
    if (!frame) {
        ESP_LOGW(TAG, "camera_release called with NULL frame");
        return;
    }
    SlotLock lock;
    if (s_held >= 0 && frame->pixels == s_slot[s_held].pixels && frame->seq == s_slot[s_held].seq) {
        s_held = -1;
    }
}

static bool capture_unrecoverable(void)
{
    SlotLock lock;
    return s_stop || s_state == CAMERA_STATE_CLOSED || s_state == CAMERA_STATE_NO_DEVICE ||
           (s_state == CAMERA_STATE_ERROR && !s_worker_running);
}

/* No native JPEG on this path: the still is the newest preview frame, RGB565 LE
   320x240 (is_jpeg=false); capture/ encodes it. */
esp_err_t camera_capture_still(camera_still_t *out, int timeout_ms)
{
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = {};
    if (capture_unrecoverable()) {
        return ESP_ERR_INVALID_STATE;
    }

    TickType_t start = xTaskGetTickCount();
    camera_frame_t fr;
    while (!camera_grab(&fr, 0)) {
        if (capture_unrecoverable()) {
            return ESP_ERR_INVALID_STATE;
        }
        if (timeout_ms <= 0 ||
            (xTaskGetTickCount() - start) >= pdMS_TO_TICKS(timeout_ms)) {
            return ESP_ERR_TIMEOUT;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    const std::unique_ptr<const camera_frame_t, decltype(&camera_release)> borrowed{&fr, camera_release};
    uint8_t *copy = static_cast<uint8_t *>(camera_alloc_frame(CAMERA_FB_BYTES));
    if (!copy) return ESP_ERR_NO_MEM;
    std::memcpy(copy, borrowed->pixels, CAMERA_FB_BYTES);
    out->data = copy;
    out->len = CAMERA_FB_BYTES;
    out->width = CAMERA_FRAME_W;
    out->height = CAMERA_FRAME_H;
    out->is_jpeg = false;
    return ESP_OK;
}

void camera_still_free(camera_still_t *still)
{
    if (!still) {
        return;
    }
    camera_free_frame(still->data);
    still->data = nullptr;
    still->len = 0;
}
