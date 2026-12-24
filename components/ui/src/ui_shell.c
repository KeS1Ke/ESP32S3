#include "ui.h"
#include "ui_priv.h"
#include "ui_video_keys.h"

#include <stdio.h>
#include <string.h>

#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "settings_store.h"

static const char *TAG = "s3media_menu";
static int s_mounted_page = -1;

static void keys_camera_capture(void)
{
    if (media_camera_capture() != ESP_OK) ESP_LOGW(TAG, "Camera capture request rejected");
}

static const char *orientation_name(board_orient_t orientation)
{
    switch (orientation) {
    case BOARD_ORIENT_LANDSCAPE: return "landscape";
    case BOARD_ORIENT_PORTRAIT: return "portrait";
    case BOARD_ORIENT_LANDSCAPE_INV: return "landscape-inverted";
    case BOARD_ORIENT_PORTRAIT_INV: return "portrait-inverted";
    }
    return "unknown";
}

/* Physical key map (board reports down/up/level; shell times ~400 ms holds):
 *   Menu:    touch only; physical keys are drained and ignored.
 *   Home/Modules: K0 = back (immediate on press).
 *   Gallery: K0 short = back, K0 long = delete confirm (K2 deletes, K0/K1 cancel);
 *            K1/K2 short = prev/next, long = toggle zoom.
 *   Audio:   K0 = play/pause, K1 = previous, K2 = next (immediate on press).
 *   Video:   delegated to ui_video_keys_tick() (K0 short = play/pause,
 *            K1/K2 = volume, hold K0 + K1/K2 = previous/next).
 *   Camera:  K0 short = capture, K0 long = back; K1 = review; K2 = fit/fill.
 *   Wi-Fi:   K0 short = confirm, K0 long = back; K1/K2 = prev/next AP.
 */

void ui_go_back(void)
{
    if (ui_page == PAGE_MENU) return;
    if (ui_page == PAGE_WIFI && ui_wifi_back()) return;
    switch (ui_page) {
    case PAGE_WIFI: ui_page = PAGE_HOME; break;
    default: ui_page = PAGE_MENU; break;
    }
    ui_rebuild_requested = true;
}

static void keys_go_back(void)
{
    ESP_LOGI(TAG, "Navigation: physical key -> parent from page %d", (int)ui_page);
    ui_go_back();
}

static void keys_short(board_key_t key)
{
    switch (ui_page) {
    case PAGE_WIFI:
        if (key == BOARD_KEY_K0) ui_wifi_key_confirm();
        else if (key == BOARD_KEY_K1) ui_wifi_key_prev();
        else if (key == BOARD_KEY_K2) ui_wifi_key_next();
        break;
    case PAGE_GALLERY:
        ui_gallery_key_short(key);
        break;
    case PAGE_AUDIO:
        if (key == BOARD_KEY_K0) {
            ESP_LOGI(TAG, "Audio K0: play/pause");
            media_audio_toggle();
        } else if (key == BOARD_KEY_K1) {
            ESP_LOGI(TAG, "Audio K1: previous track");
            media_audio_prev();
        } else if (key == BOARD_KEY_K2) {
            ESP_LOGI(TAG, "Audio K2: next track");
            media_audio_next();
        }
        break;
    case PAGE_CAMERA:
        if (key == BOARD_KEY_K0) {
            ESP_LOGI(TAG, "Camera K0: capture");
            keys_camera_capture();
        } else if (key == BOARD_KEY_K1) {
            ESP_LOGI(TAG, "Camera K1: last-shot review");
            ui_camera_toggle_review();
        } else if (key == BOARD_KEY_K2) {
            ESP_LOGI(TAG, "Camera K2: fit/fill");
            ui_camera_cycle_fit();
        }
        break;
    default:
        break;
    }
}

/* Returns true only when a long-press action actually ran; otherwise release
 * still delivers the short-press action. */
static bool keys_long(board_key_t key)
{
    if (ui_page == PAGE_WIFI && key == BOARD_KEY_K0) {
        keys_go_back();
        return true;
    }
    if (ui_page == PAGE_GALLERY) {
        return ui_gallery_key_long(key);
    }
    if (ui_page == PAGE_CAMERA && key == BOARD_KEY_K0) {
        ESP_LOGI(TAG, "Camera K0 long: back");
        keys_go_back();
        return true;
    }
    return false;
}

static void ui_keys_tick(void)
{
    static uint32_t s_armed;
    static uint32_t s_long_done;
    static int64_t s_down_us[BOARD_KEY_COUNT];

    const uint32_t down = board_keys_poll();
    const uint32_t up = board_keys_released();
    const uint32_t level = board_keys_level();
    const int64_t now = esp_timer_get_time();

    ui_video_keys_tick(down, up, level, now, ui_page == PAGE_VIDEO);
    if (ui_page == PAGE_VIDEO || ui_page == PAGE_MENU) {
        /* Drain edges while touch-only menu or Video owns the keys so a held
         * key never leaks into the next page. */
        s_armed = 0;
        s_long_done = 0;
        return;
    }

    /* Process track/view steps before K0 transport/back in a same-poll burst. */
    static const board_key_t key_order[BOARD_KEY_COUNT] = {BOARD_KEY_K1, BOARD_KEY_K2, BOARD_KEY_K0};
    for (int oi = 0; oi < BOARD_KEY_COUNT; ++oi) {
        const board_key_t key = key_order[oi];
        const int i = (int)key;
        const uint32_t bit = BOARD_KEY_MASK(key);

        /* Audio has fixed press-only functions regardless of hold duration. */
        if ((down & bit) && ui_page == PAGE_AUDIO) {
            keys_short(key);
            s_armed &= ~bit;
            s_long_done &= ~bit;
            continue;
        }

        /* Setting (PAGE_HOME) and Modules have K0=back only, no long-press map. */
        if (ui_page == PAGE_HOME || ui_page == PAGE_MODULES) {
            if ((down & bit) && key == BOARD_KEY_K0) keys_go_back();
            s_armed &= ~bit;
            s_long_done &= ~bit;
            continue;
        }

        if (down & bit) {
            s_armed |= bit;
            s_long_done &= ~bit;
            s_down_us[i] = now;
            /* A key that already released between polls fires immediately. */
            if (!(level & bit)) {
                keys_short(key);
                s_armed &= ~bit;
            }
            continue;
        }

        if (!(s_armed & bit)) continue;

        if ((level & bit) && !(s_long_done & bit) && (now - s_down_us[i]) >= UI_KEY_LONG_US) {
            if (keys_long(key)) s_long_done |= bit;
        }

        if ((up & bit) || !(level & bit)) {
            if (!(s_long_done & bit)) keys_short(key);
            s_armed &= ~bit;
            s_long_done &= ~bit;
        }
    }
}

void ui_show_page(void)
{
    const bool switching = (s_mounted_page != (int)ui_page);
    const ui_page_ops_t *prev_ops = (s_mounted_page >= 0) ? ui_page_ops((ui_page_t)s_mounted_page) : NULL;

    lv_indev_reset(NULL, NULL);

    /* Phase 1: stop page timers, wipe sensitive widgets, clear static pointers. */
    if (prev_ops && prev_ops->leave_before_clean) {
        prev_ops->leave_before_clean(switching);
    }

    /* Update media subsystem visibility for the destination page. */
    media_camera_visible(ui_page == PAGE_CAMERA);
    if (ui_page != PAGE_GALLERY && ui_page != PAGE_VIDEO) media_view_halt();
    media_audio_visible(ui_page == PAGE_AUDIO);

    /* Phase 2: destroy all LVGL widgets on the active screen. */
    lv_obj_clean(lv_screen_active());

    /* Phase 3: drop LVGL image caches and release PSRAM buffers / frame leases. */
    if (prev_ops && prev_ops->leave_after_clean) {
        prev_ops->leave_after_clean(switching);
    }

    ui_root = lv_screen_active();
    lv_obj_clear_flag(ui_root, LV_OBJ_FLAG_SCROLLABLE);
    if (ui_page != PAGE_MENU) {
        /* Inner pages: calm solid backdrop with a subtle vertical lift. */
        lv_obj_set_style_bg_color(ui_root, lv_color_hex(UI_BG_TOP), 0);
        lv_obj_set_style_bg_grad_color(ui_root, lv_color_hex(UI_BG_BOTTOM), 0);
        lv_obj_set_style_bg_grad_dir(ui_root, LV_GRAD_DIR_VER, 0);
        lv_obj_set_style_bg_opa(ui_root, LV_OPA_COVER, 0);
    }

    s_mounted_page = (int)ui_page;
    const ui_page_ops_t *next_ops = ui_page_ops(ui_page);
    if (next_ops && next_ops->enter) {
        next_ops->enter();
    }
}

static bool orientation_apply(board_orient_t next)
{
    if (!board_lcd_set_orientation(next)) {
        ESP_LOGW(TAG, "Panel reconfiguration for %s failed", orientation_name(next));
        return false;
    }
    const bool portrait = next == BOARD_ORIENT_PORTRAIT || next == BOARD_ORIENT_PORTRAIT_INV;
    ui_screen_w = portrait ? BOARD_LCD_NATIVE_WIDTH : BOARD_LCD_WIDTH;
    ui_screen_h = portrait ? BOARD_LCD_NATIVE_HEIGHT : BOARD_LCD_HEIGHT;
    lv_display_set_resolution(ui_display, ui_screen_w, ui_screen_h);
    ui_orientation = next;
    ui_show_page();
    ESP_LOGI(TAG, "Orientation changed to %s (%dx%d)", orientation_name(next), ui_screen_w, ui_screen_h);
    return true;
}

static void apply_pending(void)
{
    if (!ui_rebuild_requested) return;
    ui_rebuild_requested = false;
    ui_show_page();
}

static void accel_changed(void)
{
    if (ui_page == PAGE_HOME) ui_rebuild_requested = true;
}

static void settings_persist_tick(void)
{
    static settings_t prior;
    static bool init;
    settings_t now = {.auto_rotate = ui_auto_rotate, .accent_cyan = ui_accent_cyan, .modules = ui_modules};
    if (!init) { prior = now; init = true; return; }
    if (prior.auto_rotate == now.auto_rotate && prior.accent_cyan == now.accent_cyan &&
        prior.modules == now.modules)
        return;
    if (settings_store_request_save(&now) == ESP_OK) prior = now;
}

static void lvgl_task(void *arg)
{
    (void)arg;
    int64_t last_sample = 0;
    int64_t last_recover = 0;
    int64_t candidate_since_us = 0;
    board_orient_t tracked_candidate = BOARD_ORIENT_LANDSCAPE;
    bool tracked_valid = false;
    while (true) {
        if (media_audio_page_requested()) {
            if (SETTINGS_MODULE_ON(ui_active_modules, SETTINGS_MODULE_AUDIO)) {
                if (ui_page != PAGE_AUDIO) {
                    ui_page = PAGE_AUDIO;
                    ui_rebuild_requested = true;
                    apply_pending();
                } else {
                    media_audio_visible(true);
                }
            }
        }
        /* Read touch before deciding to rotate, so a press during the previous delay is visible. */
        uint32_t wait_ms = lv_timer_handler();
        ui_keys_tick();
        apply_pending();
        /* A frame the Video page just rebound is worth painting now: lv_timer_handler()
           alone would leave it dirty until the next LV_DEF_REFR_PERIOD (33 ms) tick,
           which is a third of a frame interval at video rates. */
        if (ui_video_paint_requested()) lv_refr_now(ui_display);
        settings_persist_tick();

        const int64_t now = esp_timer_get_time();
        if (!board_accel_ready() && now - last_recover >= 1000000) {
            last_recover = now;
            board_accel_recover();
            apply_pending();
        }
        if (board_accel_ready() && ui_auto_rotate && now - last_sample >= 100000) {
            last_sample = now;
            board_orient_t candidate = ui_orientation;
            if (board_accel_poll(&candidate)) {
                if (!tracked_valid || tracked_candidate != candidate) {
                    tracked_candidate = candidate;
                    tracked_valid = true;
                    candidate_since_us = now;
                } else if (now - candidate_since_us >= 400000 && candidate != ui_orientation) {
                    lv_indev_data_t fresh;
                    board_touch_read(NULL, &fresh);
                    if (!board_touch_pressed()) {
                        /* A failed panel reconfiguration keeps the current pose; restart
                           the stability window so the next try is another 400 ms away
                           instead of re-running the 50 ms idle wait every 100 ms. */
                        candidate_since_us = orientation_apply(candidate) ? 0 : now;
                    }
                }
            } else {
                candidate_since_us = 0;
                tracked_valid = false;
            }
            apply_pending();
        } else if (!ui_auto_rotate || !board_accel_ready()) {
            candidate_since_us = 0;
            tracked_valid = false;
            /* With auto rotate off nothing else polls the sensor, so Settings would
               keep showing Online after the chip dropped off the bus. One poll per
               second only refreshes the online flag; the pose result is discarded. */
            if (board_accel_ready() && !ui_auto_rotate && now - last_sample >= 1000000) {
                last_sample = now;
                board_orient_t ignored;
                board_accel_poll(&ignored);
                apply_pending();
            }
        }
        const uint32_t min_wait_ms = (ui_page == PAGE_VIDEO) ? UI_VIDEO_REFRESH_MS : 10;
        if (wait_ms < min_wait_ms) wait_ms = min_wait_ms;
        if (wait_ms > 100) wait_ms = 100;
        vTaskDelay(pdMS_TO_TICKS(wait_ms));
    }
}

/* Without this LVGL busy-waits on disp->flushing inside lv_timer_handler(), which
   starves the lower-priority media task (MP3 lookahead first) for the whole
   transfer. LVGL calls the callback once and then clears disp->flushing
   unconditionally, so the wait has to loop here rather than sleep once. */
static void flush_wait(lv_display_t *display)
{
    (void)display;
    board_lcd_flush_wait();
}

static void lvgl_tick(void *arg)
{
    (void)arg;
    lv_tick_inc(2);
}

void ui_start(const settings_t *initial_settings)
{
    if (initial_settings) {
        ui_auto_rotate = initial_settings->auto_rotate;
        ui_accent_cyan = initial_settings->accent_cyan;
        ui_modules = initial_settings->modules;
        ui_active_modules = initial_settings->modules;
    } else {
        ui_auto_rotate = true;
        ui_accent_cyan = false;
        ui_modules = SETTINGS_MODULES_ALL;
        ui_active_modules = SETTINGS_MODULES_ALL;
    }

    ESP_ERROR_CHECK((size_t)(_binary_school_320x240_rgb565_end - _binary_school_320x240_rgb565_start) ==
                            BOARD_LCD_WIDTH * BOARD_LCD_HEIGHT * sizeof(uint16_t)
                        ? ESP_OK
                        : ESP_ERR_INVALID_SIZE);
    ESP_ERROR_CHECK((size_t)(_binary_school_240x320_rgb565_end - _binary_school_240x320_rgb565_start) ==
                            BOARD_LCD_NATIVE_WIDTH * BOARD_LCD_NATIVE_HEIGHT * sizeof(uint16_t)
                        ? ESP_OK
                        : ESP_ERR_INVALID_SIZE);

    /* Every menu icon is one 66x66 RGB565A8 blob: 66*66*2 bytes of colour followed
       by 66*66 bytes of alpha (assets/icons/make_icons.py). Checking the embedded
       length here catches an EMBED_FILES list that drifted from UI_ICON_EDGE before
       the menu ever draws. */
    static const struct {
        const char *name;
        const uint8_t *start;
        const uint8_t *end;
    } icon_assets[] = {
        {"settings", _binary_icon_settings_rgb565a8_start, _binary_icon_settings_rgb565a8_end},
        {"gallery", _binary_icon_gallery_rgb565a8_start, _binary_icon_gallery_rgb565a8_end},
        {"video", _binary_icon_video_rgb565a8_start, _binary_icon_video_rgb565a8_end},
        {"audio", _binary_icon_audio_rgb565a8_start, _binary_icon_audio_rgb565a8_end},
        {"camera", _binary_icon_camera_rgb565a8_start, _binary_icon_camera_rgb565a8_end},
        {"modules", _binary_icon_modules_rgb565a8_start, _binary_icon_modules_rgb565a8_end},
    };
    for (size_t i = 0; i < sizeof(icon_assets) / sizeof(icon_assets[0]); ++i) {
        const size_t bytes = (size_t)(icon_assets[i].end - icon_assets[i].start);
        if (bytes != UI_ICON_BYTES) {
            ESP_LOGE(TAG, "%s icon is %zu bytes, expected %d", icon_assets[i].name, bytes, UI_ICON_BYTES);
        }
        ESP_ERROR_CHECK(bytes == UI_ICON_BYTES ? ESP_OK : ESP_ERR_INVALID_SIZE);
    }

    board_accel_on_changed(accel_changed);
    lv_init();
    ui_display = lv_display_create(BOARD_LCD_WIDTH, BOARD_LCD_HEIGHT);
    size_t buffer_size = BOARD_LCD_WIDTH * BOARD_LCD_DRAW_LINES * sizeof(lv_color16_t);
    /* Wi-Fi and network stacks are up by the time the UI starts, so two full DMA
     * draw buffers may not fit in internal RAM. Halving once is enough to
     * boot; a still-missing buffer is a real failure. */
    void *buffer1 = board_lcd_alloc(buffer_size);
    void *buffer2 = board_lcd_alloc(buffer_size);
    if (!buffer1 || !buffer2) {
        if (buffer1) heap_caps_free(buffer1);
        if (buffer2) heap_caps_free(buffer2);
        buffer_size /= 2;
        ESP_LOGW(TAG, "LCD draw buffers halved to %u bytes (largest DMA block %u)",
                 (unsigned)buffer_size,
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
        buffer1 = board_lcd_alloc(buffer_size);
        buffer2 = board_lcd_alloc(buffer_size);
    }
    ESP_ERROR_CHECK(buffer1 && buffer2 ? ESP_OK : ESP_ERR_NO_MEM);
    lv_display_set_buffers(ui_display, buffer1, buffer2, buffer_size, LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_color_format(ui_display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_flush_cb(ui_display, board_lcd_flush);
    lv_display_set_flush_wait_cb(ui_display, flush_wait);
    board_lcd_bind(ui_display);

    const esp_timer_create_args_t tick_args = {.callback = lvgl_tick, .name = "lvgl_tick"};
    esp_timer_handle_t tick_timer;
    ESP_ERROR_CHECK(esp_timer_create(&tick_args, &tick_timer));
    ESP_ERROR_CHECK(esp_timer_start_periodic(tick_timer, 2000));

    ui_show_page();
    lv_indev_t *touch = lv_indev_create();
    lv_indev_set_type(touch, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(touch, board_touch_read);
    BaseType_t lvgl_started = xTaskCreatePinnedToCore(lvgl_task, "lvgl", 10240, NULL, 5, NULL, 1);
    if (lvgl_started != pdPASS) ESP_LOGE(TAG, "lvgl task not started");
    ESP_LOGI(TAG, "Menu ready: modules=0x%02x; touch CHSC5432 at 0x2E; orientation auto=%s",
             (unsigned)ui_modules, board_accel_ready() ? "on" : "off");
    ESP_LOGI(TAG, "Free PSRAM heap: %zu bytes", heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
}
