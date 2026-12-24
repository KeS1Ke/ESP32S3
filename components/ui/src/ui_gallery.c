#include "ui_priv.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "s3media_menu";

/* Fullscreen gallery: image fills the screen. K0 short returns, K0 long asks
   to delete (K2 confirms, K0/K1 cancel); K1/K2 step, and a long press toggles
   zoom. No touch transport bar. */

#define UI_GALLERY_DELETE_US 5000000
#define UI_GALLERY_DELETE_NOTE_US 2000000

static lv_obj_t *s_image;
static lv_obj_t *s_status;
static lv_timer_t *s_timer;
static lv_image_dsc_t s_image_dsc;
static int s_shown_frame = -1;
static bool s_zoom;
static int s_delete_frame;
static int64_t s_delete_deadline_us;
static int64_t s_delete_note_us;

static void gallery_apply_scale(void)
{
    if (!s_image || s_image_dsc.header.w == 0 || s_image_dsc.header.h == 0) return;
    const uint32_t sx = (uint32_t)ui_screen_w * 256U / s_image_dsc.header.w;
    const uint32_t sy = (uint32_t)ui_screen_h * 256U / s_image_dsc.header.h;
    const uint32_t fit = sx < sy ? sx : sy;
    const uint32_t scale = s_zoom ? fit * 384U / 256U : fit;
    lv_image_set_scale(s_image, scale);
    lv_obj_align(s_image, LV_ALIGN_CENTER, 0, 0);
}

static void gallery_show_placeholder(void)
{
    const bool portrait = ui_screen_h > ui_screen_w;
    ui_bind_rgb565(&s_image_dsc,
                   (const uint16_t *)(portrait ? _binary_school_240x320_rgb565_start : _binary_school_320x240_rgb565_start),
                   portrait ? BOARD_LCD_NATIVE_WIDTH : BOARD_LCD_WIDTH,
                   portrait ? BOARD_LCD_NATIVE_HEIGHT : BOARD_LCD_HEIGHT);
    lv_image_set_src(s_image, &s_image_dsc);
    lv_obj_set_size(s_image, s_image_dsc.header.w, s_image_dsc.header.h);
    gallery_apply_scale();
    s_shown_frame = 0;
    media_view_bound(-1);
}

static bool gallery_prompt_live(void)
{
    if (!s_delete_frame) return false;
    if (ui_page != PAGE_GALLERY || esp_timer_get_time() >= s_delete_deadline_us) {
        s_delete_frame = 0;
        return false;
    }
    return true;
}

static bool gallery_status_override(const char **text)
{
    if (gallery_prompt_live()) {
        *text = "Delete? K2 yes";
        return true;
    }
    if (s_delete_note_us != 0 && esp_timer_get_time() < s_delete_note_us) {
        *text = "Delete failed";
        return true;
    }
    s_delete_note_us = 0;
    return false;
}

static void gallery_start_delete_prompt(void)
{
    media_view_info_t info;
    media_view_info(&info);
    if (info.frame_id <= 0 || info.frame_id != s_shown_frame) return;
    s_delete_frame = s_shown_frame;
    s_delete_deadline_us = esp_timer_get_time() + UI_GALLERY_DELETE_US;
    if (s_status) ui_set_text(s_status, "Delete? K2 yes");
    ESP_LOGI(TAG, "Gallery K0 long: delete?");
}

void ui_gallery_key_short(board_key_t key)
{
    if (gallery_prompt_live()) {
        if (key == BOARD_KEY_K2) {
            ESP_LOGI(TAG, "Gallery K2: delete");
            if (!media_view_delete(s_delete_frame)) s_delete_note_us = esp_timer_get_time() + UI_GALLERY_DELETE_NOTE_US;
        }
        s_delete_frame = 0;
        return;
    }
    if (key == BOARD_KEY_K0) {
        ESP_LOGI(TAG, "Navigation: physical key -> parent from page %d", (int)ui_page);
        ui_go_back();
    } else if (key == BOARD_KEY_K1) {
        media_view_step(-1);
    } else if (key == BOARD_KEY_K2) {
        media_view_step(1);
    }
}

bool ui_gallery_key_long(board_key_t key)
{
    if (gallery_prompt_live()) return true;
    if (key == BOARD_KEY_K0) {
        gallery_start_delete_prompt();
        return true;
    }
    if (key == BOARD_KEY_K1 || key == BOARD_KEY_K2) {
        s_zoom = !s_zoom;
        gallery_apply_scale();
        return true;
    }
    return false;
}

static void gallery_tick(lv_timer_t *timer)
{
    (void)timer;
    if (ui_page != PAGE_GALLERY || !s_image || !s_status) return;

    media_view_info_t info;
    const char *override = NULL;
    media_view_info(&info);
    if (s_delete_frame != info.frame_id) s_delete_frame = 0;
    if (gallery_status_override(&override)) {
        ui_set_text(s_status, override);
        lv_obj_set_style_border_color(s_status, lv_color_hex(UI_DANGER), 0);
    } else {
        lv_obj_set_style_border_color(s_status, lv_color_hex(UI_SCRIM_BORDER), 0);
        if (strcmp(info.detail, "Delete failed") == 0) {
            ui_set_text(s_status, info.detail);
        } else if (info.progress >= 0) {
            char progress[24];
            snprintf(progress, sizeof(progress), "Decoding %d%%", info.progress);
            ui_set_text(s_status, progress);
        } else if (info.frame_id > 0) {
            char counter[32];
            snprintf(counter, sizeof(counter), "%02d / %02d", info.index + 1, info.count);
            ui_set_text(s_status, counter);
        } else {
            ui_set_text(s_status, info.detail);
        }
    }
    if (!info.frame_id && info.progress < 0 && s_shown_frame > 0) {
        gallery_show_placeholder();
    }
    if (info.pixels && info.frame_id != s_shown_frame) {
        ui_bind_rgb565(&s_image_dsc, info.pixels, info.width, info.height);
        lv_image_set_src(s_image, &s_image_dsc);
        lv_obj_set_size(s_image, info.width, info.height);
        gallery_apply_scale();
        s_shown_frame = info.frame_id;
        media_view_bound(info.frame_id);
    }
}

void ui_gallery_leave_before_clean(bool switching)
{
    (void)switching;
    if (s_timer) {
        lv_timer_delete(s_timer);
        s_timer = NULL;
    }
    s_delete_frame = 0;
    s_delete_note_us = 0;
    s_image = NULL;
    s_status = NULL;
}

void ui_gallery_leave_after_clean(bool switching)
{
    (void)switching;
    lv_image_cache_drop(&s_image_dsc);
    memset(&s_image_dsc, 0, sizeof(s_image_dsc));
    s_shown_frame = -1;
    media_view_bound(-1);
}

void ui_gallery_enter(void)
{
    const int box_w = ui_screen_w;
    const int box_h = ui_screen_h;
    /* Pure black stage -- no header, no tool strip. */
    lv_obj_set_style_bg_color(ui_root, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_grad_dir(ui_root, LV_GRAD_DIR_NONE, 0);
    lv_obj_set_style_bg_opa(ui_root, LV_OPA_COVER, 0);

    s_image = lv_image_create(ui_root);
    gallery_show_placeholder();

    /* Compact Antigravity status badge. */
    s_status = ui_label(ui_root, "", 12, 0xCCFF00);
    ui_pill_overlay(s_status, LV_OPA_80, 6, 10, 4);
    lv_obj_align(s_status, LV_ALIGN_BOTTOM_MID, 0, -8);

    media_view_request(box_w, box_h);
    /* The Video page leaves the shared view in VIDEO mode, so the Gallery has to
       claim PICTURE back on entry. */
    media_view_set_mode(MEDIA_VIEW_PICTURE);
    s_timer = lv_timer_create(gallery_tick, UI_MEDIA_REFRESH_MS, NULL);
    ESP_LOGI(TAG, "Gallery fullscreen (keys: K1/K2 step, long zoom; K0 back, long delete)");
}
