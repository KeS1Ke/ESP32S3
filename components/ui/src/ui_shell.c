#include "ui_priv.h"
#include "ui_video_keys.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "settings_store.h"

static const char *TAG = "s3media_menu";

#if defined(__has_include) && __has_include("camera.h")
#include "camera.h"
#else
#error "camera.h required (components/camera/include); 艾拉 owns the HAL"
#endif

/* The camera HAL comes from components/camera; ui_camera.c owns the page.
   A host backend existed in the removed simulator. GNU weak fallbacks used to
   live here, but a weak
   definition already satisfies the reference, so the archive members with the real
   implementations were never pulled in: the firmware linked the stubs and ui_camera.c was
   dead code. They also do not compile under MSVC. */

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


/* Physical keys -- board reports down/up (or level) only; shell times long-press (~400 ms).
   Stacked on Sanya PR #3 / cae2f66 dispatch (+ a7aade2 menu remap). Page map (ui-v4 + camera):
   Gallery: K0 short=back, K0 long=ask to delete the picture; K1/K2 short=prev/next, long=toggle zoom.
            While the prompt is up: K2 deletes the file, K0 or K1 cancels.
   Audio:   K0=play/pause, K1=previous, K2=next (one action on press, no hold map)
   Video:   K0 short=play/pause; K1/K2=volume; hold K0 then K1/K2=previous/next
   Camera:  K0 short=capture, K0 long=back; K1=last-shot review; K2=fit/fill cycle
   Menu:    touch only; physical keys are ignored.
            Home: K0=back */
#define UI_GALLERY_DELETE_US 5000000
#define UI_GALLERY_DELETE_NOTE_US 2000000

static bool ui_gallery_delete_prompt;
static int64_t ui_gallery_delete_deadline_us;
static int64_t ui_gallery_delete_note_us;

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

static void keys_gallery_zoom(void)
{
    ui_gallery_zoom = !ui_gallery_zoom;
    ui_gallery_apply_scale();
}

static bool gallery_prompt_live(void)
{
    if (!ui_gallery_delete_prompt) return false;
    if (ui_page != PAGE_GALLERY || esp_timer_get_time() >= ui_gallery_delete_deadline_us) {
        ui_gallery_delete_prompt = false;
        return false;
    }
    return true;
}

static bool keys_gallery_delete_prompt(void)
{
    media_view_info_t info;
    if (gallery_prompt_live()) return true;
    media_view_info(&info);
    if (info.mode != MEDIA_VIEW_PICTURE || info.count <= 0) return false;
    ui_gallery_delete_prompt = true;
    ui_gallery_delete_deadline_us = esp_timer_get_time() + UI_GALLERY_DELETE_US;
    if (ui_gallery_status) ui_set_text(ui_gallery_status, "Delete? K2 yes");
    ESP_LOGI(TAG, "Gallery K0 long: delete?");
    return true;
}

bool ui_gallery_status_override(const char **text)
{
    if (gallery_prompt_live()) {
        *text = "Delete? K2 yes";
        return true;
    }
    if (ui_gallery_delete_note_us != 0 && esp_timer_get_time() < ui_gallery_delete_note_us) {
        *text = "Delete failed";
        return true;
    }
    ui_gallery_delete_note_us = 0;
    return false;
}

static void keys_short(board_key_t key)
{
    if (ui_page == PAGE_WIFI) {
        if (key == BOARD_KEY_K0) ui_wifi_key_confirm();
        else if (key == BOARD_KEY_K1) ui_wifi_key_prev();
        else if (key == BOARD_KEY_K2) ui_wifi_key_next();
        return;
    }

    if (ui_page == PAGE_MENU) return;
    if (ui_page == PAGE_HOME || ui_page == PAGE_MODULES) {
        if (key == BOARD_KEY_K0) keys_go_back();
        return;
    }
    if (ui_page == PAGE_GALLERY) {
        if (gallery_prompt_live()) {
            ui_gallery_delete_prompt = false;
            if (key == BOARD_KEY_K2) {
                ESP_LOGI(TAG, "Gallery K2: delete");
                if (!media_view_delete()) ui_gallery_delete_note_us = esp_timer_get_time() + UI_GALLERY_DELETE_NOTE_US;
            }
            return;
        }
        if (key == BOARD_KEY_K0) keys_go_back();
        else if (key == BOARD_KEY_K1) media_view_step(-1);
        else if (key == BOARD_KEY_K2) media_view_step(1);
        return;
    }
    if (ui_page == PAGE_AUDIO) {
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
        return;
    }
    if (ui_page == PAGE_CAMERA) {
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
    }
}

/* Returns true only when a long-press action actually ran. Home / Settings
   have no long map, so a held key must still get its release action. */
static bool keys_long(board_key_t key)
{
    if (ui_page == PAGE_WIFI && key == BOARD_KEY_K0) {
        keys_go_back();
        return true;
    }

    if (ui_page == PAGE_GALLERY) {
        if (key == BOARD_KEY_K0) return keys_gallery_delete_prompt();
        if (gallery_prompt_live()) return true;
        if (key == BOARD_KEY_K1 || key == BOARD_KEY_K2) {
            keys_gallery_zoom();
            return true;
        }
        return false;
    }
    if (ui_page == PAGE_CAMERA) {
        if (key == BOARD_KEY_K0) {
            ESP_LOGI(TAG, "Camera K0 long: back");
            keys_go_back();
            return true;
        }
        return false;
    }
    return false;
}

void ui_keys_tick(void)
{
    static uint32_t s_armed;
    static uint32_t s_long_done;
    static int64_t s_down_us[BOARD_KEY_COUNT];

    const uint32_t down = board_keys_poll();
    const uint32_t up = board_keys_released();
    const uint32_t level = board_keys_level();
    const int64_t now = esp_timer_get_time();

    ui_video_keys_tick(down, up, level, now, ui_page == PAGE_VIDEO);
    if (ui_page == PAGE_VIDEO) {
        s_armed = s_long_done = 0;
        return;
    }

    /* Drain edges while the touch-only menu is shown. A held menu key must not
       carry an armed short/long action into the page opened by a touch. */
    if (ui_page == PAGE_MENU) {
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

        /* Audio has fixed key functions, regardless of hold duration.
           Trigger once on the debounced press; holding/releasing cannot change
           volume or turn K0 into Back. The header is the page's touch return
           control. */
        if ((down & bit) && ui_page == PAGE_AUDIO) {
            keys_short(key);
            s_armed &= ~bit;
            s_long_done &= ~bit;
            continue;
        }

        /* Home: K0 is immediate back. Gallery K0 stays armed so a short release
           returns and a hold can ask to delete. */
        if ((down & bit) && key == BOARD_KEY_K0 && ui_page == PAGE_HOME) {
            keys_go_back();
            s_armed &= ~bit;
            s_long_done &= ~bit;
            continue;
        }

        if (down & bit) {
            s_armed |= bit;
            s_long_done &= ~bit;
            s_down_us[i] = now;
            /* Camera K0: short=capture, long=back.
               Host posts level before edge on holds, so:
               - level set  → real/sim hold: arm only, wait for long or release
                 (confirm-non-long-before-capture).
               - level clear → short pulse: capture immediately so two sim_ctl
                 shorts cannot coalesce/defer into a single DCIM write.
               摄像头 K0：短按拍照 / 长按返回。host 长按先 level 后 edge，因此
               有 level=等待长按或抬起；无 level=短脉冲立刻拍照，避免两下短按
               被延后合并成一次落盘。 */
            if (ui_page == PAGE_CAMERA && key == BOARD_KEY_K0) {
                if (level & bit) continue;
                keys_short(key);
                s_armed &= ~bit;
                continue;
            }
            /* Other pages/keys: sim_ctl short pulses (down with level never held)
               still fire immediately as a short click. */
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
    lv_indev_reset(NULL, NULL);
    if (ui_home_timer) {
        lv_timer_delete(ui_home_timer);
        ui_home_timer = NULL;
    }
    if (ui_camera_timer) {
        lv_timer_delete(ui_camera_timer);
        ui_camera_timer = NULL;
    }
    memset(ui_home_labels, 0, sizeof(ui_home_labels));
    media_camera_visible(ui_page == PAGE_CAMERA);
    /* Gallery and Video own the view session; every other page releases it. */
    if (ui_page != PAGE_GALLERY && ui_page != PAGE_VIDEO) media_view_halt();
    /* Leaving pauses audio and releases title resources. The remote service
       stays online and an explicit play can request this page again. */
    media_audio_visible(ui_page == PAGE_AUDIO);
    /* The clean below destroys the image objects, so whatever frame was on
       screen is gone and the media task may reuse that buffer at once. Entering
       the Gallery rebinds on the first refresh. */
    /* Release the Gallery lease only after its LVGL image has been destroyed. */
    ui_gallery_delete_prompt = false;
    ui_gallery_delete_note_us = 0;
    ui_gallery_image = NULL;
    ui_gallery_status = NULL;
    ui_audio_volume_label = ui_audio_time_label = NULL;
    ui_audio_volume_slider = NULL;
    ui_audio_title_image = NULL;
    ui_audio_total_label = ui_audio_status_label = NULL;
    ui_audio_progress = NULL;
    lv_obj_clean(lv_screen_active());
    lv_image_cache_drop(&ui_gallery_image_dsc);
    media_view_bound(-1);
    if (ui_page != PAGE_CAMERA) ui_camera_release_resources();
    if (ui_page != PAGE_AUDIO) {
        lv_image_cache_drop(&ui_audio_title_dsc);
        heap_caps_free(ui_audio_title_buf); ui_audio_title_buf = NULL;
        heap_caps_free(ui_audio_title_mask); ui_audio_title_mask = NULL;
    } else {
        if (!ui_audio_title_buf) ui_audio_title_buf = heap_caps_malloc(
            (size_t)UI_TITLE_BUF_W * UI_AUDIO_TITLE_BUF_H * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!ui_audio_title_mask) ui_audio_title_mask = heap_caps_malloc(
            (size_t)UI_TITLE_BUF_W * UI_AUDIO_TITLE_BUF_H, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!ui_audio_title_buf || !ui_audio_title_mask) {
            heap_caps_free(ui_audio_title_buf); ui_audio_title_buf = NULL;
            heap_caps_free(ui_audio_title_mask); ui_audio_title_mask = NULL;
            ESP_LOGW(TAG, "Audio title buffers unavailable; playback remains usable");
        }
    }
    ui_root = lv_screen_active();
    lv_obj_clear_flag(ui_root, LV_OBJ_FLAG_SCROLLABLE);
    if (ui_page == PAGE_MENU) {
        ui_create_menu();
        return;
    }
    /* Inner pages: calm solid backdrop with a very slight vertical lift. */
    lv_obj_set_style_bg_color(ui_root, lv_color_hex(UI_BG_TOP), 0);
    lv_obj_set_style_bg_grad_color(ui_root, lv_color_hex(UI_BG_BOTTOM), 0);
    lv_obj_set_style_bg_grad_dir(ui_root, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(ui_root, LV_OPA_COVER, 0);
    /* 卢基尼 owns the create dispatch (incl. PAGE_CAMERA → ui_create_camera). */
    ui_create_for_page(ui_page);

}

static bool orientation_apply(board_orient_t next)
{
    if (!board_lcd_wait_idle()) return false;
    const bool portrait = next == BOARD_ORIENT_PORTRAIT || next == BOARD_ORIENT_PORTRAIT_INV;
    const bool inverted = next == BOARD_ORIENT_LANDSCAPE_INV || next == BOARD_ORIENT_PORTRAIT_INV;
    esp_lcd_panel_handle_t panel = board_lcd_panel();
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
        ESP_LOGW(TAG, "Panel reconfiguration for %s failed (%s)", orientation_name(next), esp_err_to_name(err));
        return false;
    }
    ui_screen_w = portrait ? BOARD_LCD_NATIVE_WIDTH : BOARD_LCD_WIDTH;
    ui_screen_h = portrait ? BOARD_LCD_NATIVE_HEIGHT : BOARD_LCD_HEIGHT;
    lv_display_set_resolution(ui_display, ui_screen_w, ui_screen_h);
    ui_orientation = next;
    board_touch_set_orientation(next);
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
                } else media_audio_visible(true);
            }
        }
        // Read touch before deciding to rotate, so a press during the previous delay is visible.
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
        if (wait_ms < 10) wait_ms = 10;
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

void ui_start(uint32_t active_modules)
{
    ui_active_modules = active_modules;
    ui_modules = active_modules;
    settings_t settings = {.auto_rotate = ui_auto_rotate, .accent_cyan = ui_accent_cyan,
                           .modules = active_modules};
    if (settings_store_load(&settings) == ESP_OK) {
        ui_auto_rotate = settings.auto_rotate;
        ui_accent_cyan = settings.accent_cyan;
        ui_modules = settings.modules;
    }

    ESP_ERROR_CHECK((size_t)(_binary_menu_bg_320x240_rgb565_end - _binary_menu_bg_320x240_rgb565_start) ==
                            BOARD_LCD_WIDTH * BOARD_LCD_HEIGHT * sizeof(uint16_t)
                        ? ESP_OK
                        : ESP_ERR_INVALID_SIZE);
    ESP_ERROR_CHECK((size_t)(_binary_menu_bg_240x320_rgb565_end - _binary_menu_bg_240x320_rgb565_start) ==
                            BOARD_LCD_NATIVE_WIDTH * BOARD_LCD_NATIVE_HEIGHT * sizeof(uint16_t)
                        ? ESP_OK
                        : ESP_ERR_INVALID_SIZE);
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
    lv_timer_create(ui_refresh_media, UI_MEDIA_REFRESH_MS, NULL);
    lv_indev_t *touch = lv_indev_create();
    lv_indev_set_type(touch, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(touch, board_touch_read);
    BaseType_t lvgl_started = xTaskCreatePinnedToCore(lvgl_task, "lvgl", 10240, NULL, 5, NULL, 1);
    if (lvgl_started != pdPASS) ESP_LOGE(TAG, "lvgl task not started");
    ESP_LOGI(TAG, "Menu ready: modules=0x%02x; touch CHSC5432 at 0x2E; orientation auto=%s",
             (unsigned)ui_modules, board_accel_ready() ? "on" : "off");
    ESP_LOGI(TAG, "Free PSRAM heap: %zu bytes", heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
}
