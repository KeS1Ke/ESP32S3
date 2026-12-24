#include "board.h"
#include "board_internal.h"

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_err.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "s3media_lcd";

static esp_lcd_panel_handle_t panel;
static esp_lcd_panel_io_handle_t panel_io;
static lv_display_t *bound_display;
static int pending_flushes;
/* Binary semaphore signalled when the last queued transfer retires (see color_done).
   Using a dedicated semaphore avoids occupying LVGL's direct-to-task notification slot. */
static SemaphoreHandle_t flush_done_sem;

static bool color_done(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *event, void *ctx)
{
    (void)io;
    (void)event;
    (void)ctx;
    /* Order matters. board_lcd_flush_wait() and board_lcd_wait_idle() treat the counter
       reaching 0 as proof that the previous transfer finished, and LVGL hands its draw
       buffer back as soon as those return. So the counter must reach 0 only *after*
       flush_ready has run, otherwise the wait can return while LVGL still has work left.
       The release below pairs with the acquire loads in both waiters. */
    if (bound_display) lv_display_flush_ready(bound_display);
    BaseType_t woken = pdFALSE;
    if (__atomic_sub_fetch(&pending_flushes, 1, __ATOMIC_RELEASE) == 0 && flush_done_sem) {
        /* Waking the waiter from ISR hands completed 32-line DMA chunks back to LVGL
           immediately instead of waiting for the next tick (1 ms at CONFIG_FREERTOS_HZ=1000). */
        xSemaphoreGiveFromISR(flush_done_sem, &woken);
    }
    return woken == pdTRUE;
}

void board_lcd_init(bool storage_enabled)
{
    flush_done_sem = xSemaphoreCreateBinary();
    ESP_ERROR_CHECK(flush_done_sem ? ESP_OK : ESP_ERR_NO_MEM);

    const spi_bus_config_t bus_config = {
        .sclk_io_num = BOARD_LCD_SCLK,
        .mosi_io_num = BOARD_LCD_MOSI,
        .miso_io_num = BOARD_LCD_MISO,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = 64 * 1024,
        /* The completion callback calls LVGL and needs the flash cache. */
        .intr_flags = 0,
    };
    ESP_ERROR_CHECK(spi_bus_initialize(BOARD_LCD_HOST, &bus_config, SPI_DMA_CH_AUTO));
    /* Pull-ups are a shared-bus reliability measure: report a failure, but booting on
       without them is preferable to aborting. */
    const esp_err_t miso_pull = gpio_set_pull_mode(BOARD_LCD_MISO, GPIO_PULLUP_ONLY);
    if (miso_pull != ESP_OK) ESP_LOGW(TAG, "LCD MISO pull-up not applied (%s)", esp_err_to_name(miso_pull));
    const esp_err_t sd_cs_pull = gpio_set_pull_mode(BOARD_SD_CS, GPIO_PULLUP_ONLY);
    if (sd_cs_pull != ESP_OK) ESP_LOGW(TAG, "SD CS pull-up not applied (%s)", esp_err_to_name(sd_cs_pull));
    ESP_ERROR_CHECK(gpio_set_level(BOARD_SD_CS, 1));
    ESP_ERROR_CHECK(gpio_set_direction(BOARD_SD_CS, GPIO_MODE_OUTPUT));

    const esp_lcd_panel_io_spi_config_t io_config = {
        .dc_gpio_num = BOARD_LCD_DC,
        .cs_gpio_num = BOARD_LCD_CS,
        .pclk_hz = 40 * 1000 * 1000,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .spi_mode = 0,
        .trans_queue_depth = 6,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)BOARD_LCD_HOST, &io_config, &panel_io));
    /* Adding the LCD device holds its CS high without sending commands.
       SD must enter SPI mode before the first LCD transfer on the shared bus. */
    if (storage_enabled) {
        esp_err_t err = board_sd_mount();
        if (err != ESP_OK) ESP_LOGW(TAG, "Early SD mount failed (%s); media will retry", esp_err_to_name(err));
    }
    const esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = -1,
        /* Every RGB565 source in this project is real RGB565 with red in the high
           five bits: the embedded school artwork (assets/school-*.rgb565, which
           matches assets/source/school.png channel for channel) and what
           picture.c packs from PNG/JPEG/BMP. Telling the panel the data were BGR
           made it swap red and blue, so the artwork's blue sky came out orange
           and the documented pink/cyan accents never matched the screen. The byte
           swap in board_lcd_flush() below is a different thing: it fixes the word
           order on the SPI wire, and getting *that* wrong garbles the picture
           instead of swapping two channels. */
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_st7789(panel_io, &panel_config, &panel));
    ESP_ERROR_CHECK(esp_lcd_panel_reset(panel));
    ESP_ERROR_CHECK(esp_lcd_panel_init(panel));
    ESP_ERROR_CHECK(esp_lcd_panel_invert_color(panel, true));
    ESP_ERROR_CHECK(esp_lcd_panel_swap_xy(panel, true));
    ESP_ERROR_CHECK(esp_lcd_panel_mirror(panel, true, false));
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel, true));
    const esp_lcd_panel_io_callbacks_t callbacks = {.on_color_trans_done = color_done};
    ESP_ERROR_CHECK(esp_lcd_panel_io_register_event_callbacks(panel_io, &callbacks, NULL));
}

bool board_lcd_set_orientation(board_orient_t orientation)
{
    if (!panel || !board_lcd_wait_idle()) return false;
    const bool portrait = orientation == BOARD_ORIENT_PORTRAIT ||
                          orientation == BOARD_ORIENT_PORTRAIT_INV;
    const bool inverted = orientation == BOARD_ORIENT_LANDSCAPE_INV ||
                          orientation == BOARD_ORIENT_PORTRAIT_INV;
    /* A failed register write must not reset the board: the current pose is still
       usable, so log, report the failure and let the caller retry later. A partial
       swap/mirror pair (swap went through, mirror did not) is treated as a failure
       too, which is rare enough to be covered by the same log. */
    esp_err_t err = esp_lcd_panel_swap_xy(panel, !portrait);
    if (err == ESP_OK) {
        err = portrait ? esp_lcd_panel_mirror(panel, inverted, inverted)
                       : esp_lcd_panel_mirror(panel, !inverted, inverted);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Panel reconfiguration for orientation %d failed (%s)",
                 (int)orientation, esp_err_to_name(err));
        return false;
    }
    board_touch_set_orientation(orientation);
    return true;
}

void board_lcd_bind(lv_display_t *display) { bound_display = display; }

void board_lcd_flush(lv_display_t *display, const lv_area_t *area, uint8_t *pixels)
{
    (void)display;
    const int width = area->x2 - area->x1 + 1;
    const int height = area->y2 - area->y1 + 1;
    lv_draw_sw_rgb565_swap(pixels, (uint32_t)(width * height));
    __atomic_add_fetch(&pending_flushes, 1, __ATOMIC_RELAXED);
    /* Not ESP_ERROR_CHECK: a panel hiccup must not reset the board. This firmware mounts
       FAT and never unmounts it, so aborting here risks trashing the card for the sake of
       one frame. Also notify LVGL and undo the increment above: nothing got queued, so no
       transfer-done callback will ever account for it, and leaving it non-zero would wedge
       board_lcd_flush_wait() forever. Better to drop the frame and keep rendering.
       ESP_ERROR_CHECK_WITHOUT_ABORT is no better here: it prints through esp_rom_printf
       (see IDF esp_err.c), bypassing the log level and any rate limiting, so a persistent
       error would flood the console at frame rate. The throttled ESP_LOGW below is the
       intended trace. */
    const esp_err_t err =
        esp_lcd_panel_draw_bitmap(panel, area->x1, area->y1, area->x2 + 1, area->y2 + 1, pixels);
    if (err != ESP_OK) {
        if (bound_display) lv_display_flush_ready(bound_display);
        if (__atomic_sub_fetch(&pending_flushes, 1, __ATOMIC_RELEASE) == 0 && flush_done_sem) {
            xSemaphoreGive(flush_done_sem);
        }
        static int64_t last_warn;
        const int64_t now = esp_timer_get_time();
        if (now - last_warn >= 1000000) {
            last_warn = now;
            ESP_LOGW(TAG, "LCD flush failed (%s); dropping the frame", esp_err_to_name(err));
        }
    }
}

bool board_lcd_wait_idle(void)
{
    const int64_t deadline = esp_timer_get_time() + 50000;
    while (__atomic_load_n(&pending_flushes, __ATOMIC_ACQUIRE) > 0) {
        /* Deadline check first, wait second: a wakeup that never comes would
           otherwise outlast the bound by its own timeout. */
        const int64_t now = esp_timer_get_time();
        if (now >= deadline) {
            static int64_t last_warn;
            if (now - last_warn >= 1000000) {
                last_warn = now;
                ESP_LOGW(TAG, "LCD flush still pending; defer orientation change");
            }
            return false;
        }
        xSemaphoreTake(flush_done_sem, pdMS_TO_TICKS(10));
    }
    return true;
}

void board_lcd_flush_wait(void)
{
    /* Deliberately unbounded, unlike board_lcd_wait_idle() above. LVGL clears
       disp->flushing as soon as this returns, so giving up on a timeout would let it
       swap a buffer the DMA is still reading. Yielding rather than spinning is what
       keeps the lower-priority media and audio tasks running in the meantime.

       The transfer's own completion signals flush_done_sem (color_done), so a chunk
       whose DMA has finished is handed back to LVGL immediately rather than waiting
       for the next 1 ms tick (CONFIG_FREERTOS_HZ=1000). The 1-tick timeout is a net
       for a wakeup that was missed: the loop re-checks the counter either way.

       The trade-off: a transfer that never retires now yields instead of spinning, so
       the idle task keeps feeding the task watchdog and the board no longer reboots
       its way out. The screen stays frozen and this logs once a second. If that turns
       out to matter in practice, the watchdog subscription for this task is the knob,
       not a timeout here. */
    const int64_t started = esp_timer_get_time();
    while (__atomic_load_n(&pending_flushes, __ATOMIC_ACQUIRE) > 0) {
        if (esp_timer_get_time() - started > 500000) {
            static int64_t last_warn;
            const int64_t now = esp_timer_get_time();
            if (now - last_warn >= 1000000) {
                last_warn = now;
                ESP_LOGW(TAG, "LCD flush still pending after 500 ms; waiting on the panel");
            }
        }
        xSemaphoreTake(flush_done_sem, 1);
    }
}

void *board_lcd_alloc(size_t size)
{
    return spi_bus_dma_memory_alloc(BOARD_LCD_HOST, size, 0);
}
