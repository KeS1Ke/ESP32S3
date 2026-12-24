#include "ui_priv.h"

#include <stdio.h>
#include <string.h>

#include "camera.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "s3media_camera";

#define UI_CAMERA_REFRESH_MS 33
#define UI_CAMERA_FLASH_MS 150

static lv_timer_t *s_timer;
static lv_obj_t *s_preview;
static lv_obj_t *s_overlay;
static lv_obj_t *s_shot_label;
static lv_obj_t *s_review_img;
static lv_obj_t *s_review_hint;
static lv_obj_t *s_flash;
static lv_image_dsc_t s_preview_dsc;
static lv_image_dsc_t s_review_dsc;
static camera_frame_t s_held;
static bool s_have_held;
static uint32_t s_last_seq;
static uint32_t s_capture_seq;
static uint16_t *s_frame_copy;
static int s_shot_count;
static int64_t s_flash_until_us;
static bool s_fill_mode; /* false = letterbox/fit, true = crop/fill */
static bool s_review_on;
static uint16_t *s_review_buf;
static int s_review_w;
static int s_review_h;
/* UI-side preview pixel remap toggles (HAL frame orientation stays untouched). */
static bool s_mirror;  /* horizontal */
static bool s_flip;    /* vertical */
static bool s_rotate;  /* 90 deg clockwise, for portrait */
static uint16_t *s_xform_buf;
static size_t s_xform_cap; /* pixels */
static lv_obj_t *s_btn_mirror;
static lv_obj_t *s_btn_flip;
static lv_obj_t *s_btn_rotate;

static void apply_stage_scale(lv_obj_t *img, const lv_image_dsc_t *dsc, bool fill)
{
    if (dsc->header.w == 0 || dsc->header.h == 0) return;
    const int area_w = ui_screen_w;
    const int area_h = ui_screen_h - UI_HEADER_H;
    if (area_w < 1 || area_h < 1) return;
    const uint32_t sx = (uint32_t)area_w * 256U / dsc->header.w;
    const uint32_t sy = (uint32_t)area_h * 256U / dsc->header.h;
    const uint32_t scale = fill ? (sx > sy ? sx : sy) : (sx < sy ? sx : sy);
    lv_image_set_scale(img, scale ? scale : 256);
    lv_obj_align(img, LV_ALIGN_CENTER, 0, 0);
}

static void refresh_overlay(camera_state_t state)
{
    if (state == CAMERA_STATE_STREAMING || s_review_on) {
        lv_obj_add_flag(s_overlay, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    lv_obj_remove_flag(s_overlay, LV_OBJ_FLAG_HIDDEN);
    if (state == CAMERA_STATE_OPENING) {
        ui_set_text(s_overlay, "Opening camera...");
    } else if (state == CAMERA_STATE_ERROR) {
        ui_set_text(s_overlay, "Camera error");
    } else {
        ui_set_text(s_overlay, "Camera not ready -- check GC0308 (J8)");
    }
}

static void refresh_shot_label(void)
{
    char text[64];
    snprintf(text, sizeof(text), "EXP %03d  %s%s%s%s", s_shot_count, s_fill_mode ? "FILL" : "FIT",
             s_mirror ? "  M" : "", s_flip ? "  F" : "", s_rotate ? "  R90" : "");
    ui_set_text(s_shot_label, text);
}

static bool snapshot_review_from_held(void)
{
    if (!s_have_held || !s_held.pixels || s_held.width < 1 || s_held.height < 1) return false;
    const size_t bytes = (size_t)s_held.width * (size_t)s_held.height * sizeof(uint16_t);
    uint16_t *buf = s_review_buf;
    if (!buf || s_review_w != s_held.width || s_review_h != s_held.height) {
        heap_caps_free(s_review_buf);
        s_review_buf = NULL;
        buf = (uint16_t *)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!buf) return false;
        s_review_buf = buf;
        s_review_w = s_held.width;
        s_review_h = s_held.height;
    }
    memcpy(s_review_buf, s_held.pixels, bytes);
    ui_bind_rgb565(&s_review_dsc, s_review_buf, s_review_w, s_review_h);
    lv_image_set_src(s_review_img, &s_review_dsc);
    lv_obj_set_size(s_review_img, s_review_w, s_review_h);
    apply_stage_scale(s_review_img, &s_review_dsc, false);
    return true;
}

/* Remap src into the UI-owned buffer. Returns NULL when no transform is on
   (caller binds the camera frame directly) or on allocation failure. */
static const uint16_t *transform_frame(const camera_frame_t *f, int *out_w, int *out_h)
{
    *out_w = f->width;
    *out_h = f->height;
    if (!s_mirror && !s_flip && !s_rotate) {
        if (s_xform_buf) {
            heap_caps_free(s_xform_buf);
            s_xform_buf = NULL;
            s_xform_cap = 0;
        }
        return NULL;
    }
    const size_t n = (size_t)f->width * (size_t)f->height;
    if (!s_xform_buf || s_xform_cap < n) {
        heap_caps_free(s_xform_buf);
        s_xform_buf = (uint16_t *)heap_caps_malloc(n * sizeof(uint16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        s_xform_cap = s_xform_buf ? n : 0;
        if (!s_xform_buf) return NULL;
    }
    const int w = f->width, h = f->height;
    const uint16_t *src = (const uint16_t *)f->pixels;
    uint16_t *dst = s_xform_buf;
    if (!s_rotate) {
        for (int y = 0; y < h; ++y) {
            const int sy = s_flip ? (h - 1 - y) : y;
            const uint16_t *row = src + (size_t)sy * w;
            uint16_t *drow = dst + (size_t)y * w;
            if (s_mirror) {
                for (int x = 0; x < w; ++x) drow[x] = row[w - 1 - x];
            } else {
                memcpy(drow, row, (size_t)w * sizeof(uint16_t));
            }
        }
    } else {
        /* 16x16 cache-blocked 90-deg CW transpose to minimize PSRAM cache misses. */
        const int TILE = 16;
        for (int dy0 = 0; dy0 < w; dy0 += TILE) {
            const int dy1 = (dy0 + TILE < w) ? (dy0 + TILE) : w;
            for (int dx0 = 0; dx0 < h; dx0 += TILE) {
                const int dx1 = (dx0 + TILE < h) ? (dx0 + TILE) : h;
                for (int dy = dy0; dy < dy1; ++dy) {
                    uint16_t *drow = dst + (size_t)dy * h;
                    const int sx = s_mirror ? (w - 1 - dy) : dy;
                    for (int dx = dx0; dx < dx1; ++dx) {
                        const int sy = s_flip ? dx : (h - 1 - dx);
                        drow[dx] = src[(size_t)sy * w + sx];
                    }
                }
            }
        }
        *out_w = h;
        *out_h = w;
    }
    return dst;
}

static void bind_preview(const camera_frame_t *frame)
{
    int w, h;
    const uint16_t *px = transform_frame(frame, &w, &h);
    if (!px) {
        px = (const uint16_t *)frame->pixels;
        w = frame->width;
        h = frame->height;
    }
    ui_bind_rgb565(&s_preview_dsc, px, w, h);
    lv_image_set_src(s_preview, &s_preview_dsc);
    lv_obj_set_size(s_preview, w, h);
    apply_stage_scale(s_preview, &s_preview_dsc, s_fill_mode);
}

/* Copy a live camera frame into UI-owned PSRAM and release the HAL lease before LVGL binds it. */
static bool copy_camera_frame(uint32_t last_seq, uint16_t **storage, camera_frame_t *out)
{
    camera_frame_t frame;
    if (!camera_grab(&frame, last_seq)) return false;
    bool ok = false;
    if (frame.pixels && frame.width == CAMERA_FRAME_W && frame.height == CAMERA_FRAME_H) {
        const size_t bytes = (size_t)CAMERA_FRAME_W * CAMERA_FRAME_H * sizeof(uint16_t);
        if (!*storage) {
            *storage = (uint16_t *)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        }
        if (*storage) {
            memcpy(*storage, frame.pixels, bytes);
            *out = frame;
            out->pixels = *storage;
            ok = true;
        }
    }
    camera_release(&frame);
    return ok;
}

static void camera_tick(lv_timer_t *timer)
{
    (void)timer;
    if (ui_page != PAGE_CAMERA || !s_preview) return;

    media_camera_info_t capture;
    media_camera_info(&capture);
    if (capture.seq != s_capture_seq) {
        s_capture_seq = capture.seq;
        if (capture.error == ESP_OK) {
            s_shot_count = capture.count;
            (void)snapshot_review_from_held();
            refresh_shot_label();
            s_flash_until_us = esp_timer_get_time() + (int64_t)UI_CAMERA_FLASH_MS * 1000;
            lv_obj_remove_flag(s_flash, LV_OBJ_FLAG_HIDDEN);
            ESP_LOGI(TAG, "Capture flash, shots=%d", s_shot_count);
        } else {
            ESP_LOGW(TAG, "Capture failed: %s", esp_err_to_name(capture.error));
        }
    }
    const int64_t now = esp_timer_get_time();
    if (s_flash_until_us > 0) {
        if (now >= s_flash_until_us) {
            lv_obj_add_flag(s_flash, LV_OBJ_FLAG_HIDDEN);
            s_flash_until_us = 0;
        } else {
            lv_obj_remove_flag(s_flash, LV_OBJ_FLAG_HIDDEN);
        }
    }

    const camera_state_t state = camera_state();
    refresh_overlay(state);

    if (s_review_on) {
        /* Review shows the frozen last-shot thumbnail; skip live grab. */
        return;
    }

    if (state != CAMERA_STATE_STREAMING) {
        s_have_held = false;
        return;
    }

    camera_frame_t frame;
    if (!copy_camera_frame(s_last_seq, &s_frame_copy, &frame)) return;
    s_held = frame;
    s_have_held = true;
    s_last_seq = frame.seq;

    bind_preview(&frame);
    lv_obj_remove_flag(s_preview, LV_OBJ_FLAG_HIDDEN);
}

void ui_camera_toggle_review(void)
{
    if (ui_page != PAGE_CAMERA || !s_preview) return;
    if (!s_review_on) {
        /* Only a thumbnail registered on capture completion counts. A live
           preview frame is not a shot, so K1 must not freeze s_held here. */
        if (!s_review_buf) {
            ui_set_text(s_review_hint, "No shot yet -- press K0");
            lv_obj_remove_flag(s_review_hint, LV_OBJ_FLAG_HIDDEN);
            ESP_LOGI(TAG, "Review skipped (no thumbnail)");
            return;
        }
        s_review_on = true;
        lv_obj_add_flag(s_preview, LV_OBJ_FLAG_HIDDEN);
        apply_stage_scale(s_review_img, &s_review_dsc, false);
        lv_obj_remove_flag(s_review_img, LV_OBJ_FLAG_HIDDEN);
        ui_set_text(s_review_hint, "Review -- K1 back to live");
        lv_obj_remove_flag(s_review_hint, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_overlay, LV_OBJ_FLAG_HIDDEN);
    } else {
        s_review_on = false;
        lv_obj_add_flag(s_review_img, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_review_hint, LV_OBJ_FLAG_HIDDEN);
        if (s_have_held) lv_obj_remove_flag(s_preview, LV_OBJ_FLAG_HIDDEN);
        refresh_overlay(camera_state());
    }
    ESP_LOGI(TAG, "Review %s", s_review_on ? "on" : "off");
}

void ui_camera_cycle_fit(void)
{
    if (ui_page != PAGE_CAMERA || !s_preview) return;
    s_fill_mode = !s_fill_mode;
    apply_stage_scale(s_preview, &s_preview_dsc, s_fill_mode);
    refresh_shot_label();
    ESP_LOGI(TAG, "Preview mode %s", s_fill_mode ? "fill" : "fit");
}

static void refresh_toggle_btn(lv_obj_t *btn, bool on)
{
    lv_obj_set_style_bg_color(btn, lv_color_hex(on ? UI_ACCENT : 0x090A0D), 0);
    lv_obj_set_style_bg_opa(btn, on ? LV_OPA_COVER : (lv_opa_t)210, 0);
    lv_obj_set_style_border_width(btn, 1, 0);
    lv_obj_set_style_border_color(btn, lv_color_hex(on ? UI_ACCENT : 0x3F3F46), 0);
    lv_obj_set_style_border_opa(btn, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(btn, lv_color_hex(on ? 0x000000 : 0xFAFAFA), 0);
}

static void orientation_changed(const char *what, bool on)
{
    refresh_toggle_btn(s_btn_mirror, s_mirror);
    refresh_toggle_btn(s_btn_flip, s_flip);
    refresh_toggle_btn(s_btn_rotate, s_rotate);
    /* Re-render the held frame immediately so the change is visible even if
       no new frame arrives (paused stream / same seq). */
    if (s_have_held && s_held.pixels && !s_review_on) bind_preview(&s_held);
    refresh_shot_label();
    ESP_LOGI(TAG, "Preview %s %s", what, on ? "on" : "off");
}

void ui_camera_toggle_mirror(void)
{
    s_mirror = !s_mirror;
    if (ui_page == PAGE_CAMERA && s_btn_mirror) orientation_changed("mirror", s_mirror);
}

void ui_camera_toggle_flip(void)
{
    s_flip = !s_flip;
    if (ui_page == PAGE_CAMERA && s_btn_flip) orientation_changed("flip", s_flip);
}

void ui_camera_toggle_rotate(void)
{
    s_rotate = !s_rotate;
    if (ui_page == PAGE_CAMERA && s_btn_rotate) orientation_changed("rotate90", s_rotate);
}

typedef enum { CAM_TOGGLE_MIRROR = 0, CAM_TOGGLE_FLIP, CAM_TOGGLE_ROTATE } cam_toggle_t;

static void toggle_btn_cb(lv_event_t *e)
{
    switch ((cam_toggle_t)(intptr_t)lv_event_get_user_data(e)) {
    case CAM_TOGGLE_MIRROR: ui_camera_toggle_mirror(); break;
    case CAM_TOGGLE_FLIP: ui_camera_toggle_flip(); break;
    case CAM_TOGGLE_ROTATE: ui_camera_toggle_rotate(); break;
    }
}

static lv_obj_t *make_toggle_btn(const char *text, int y_ofs, cam_toggle_t which)
{
    lv_obj_t *btn = lv_obj_create(ui_root);
    lv_obj_remove_style_all(btn);
    lv_obj_set_size(btn, 40, 22);
    lv_obj_set_style_radius(btn, 6, 0);
    lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(btn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_align(btn, LV_ALIGN_RIGHT_MID, -UI_MARGIN, y_ofs);
    lv_obj_t *lbl = lv_label_create(btn);
    lv_label_set_text(lbl, text);
    lv_obj_set_style_text_font(lbl, ui_font(12), 0);
    lv_obj_clear_flag(lbl, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_center(lbl);
    lv_obj_add_event_cb(btn, toggle_btn_cb, LV_EVENT_CLICKED, (void *)(intptr_t)which);
    return btn;
}

static void add_reticle_corner(lv_obj_t *parent, lv_align_t align, int x_ofs, int y_ofs)
{
    lv_obj_t *h = lv_obj_create(parent);
    lv_obj_remove_style_all(h);
    lv_obj_set_size(h, 12, 2);
    lv_obj_set_style_bg_color(h, lv_color_hex(0xCCFF00), 0);
    lv_obj_set_style_bg_opa(h, LV_OPA_COVER, 0);
    lv_obj_clear_flag(h, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_align(h, align, x_ofs, y_ofs);

    lv_obj_t *v = lv_obj_create(parent);
    lv_obj_remove_style_all(v);
    lv_obj_set_size(v, 2, 12);
    lv_obj_set_style_bg_color(v, lv_color_hex(0xCCFF00), 0);
    lv_obj_set_style_bg_opa(v, LV_OPA_COVER, 0);
    lv_obj_clear_flag(v, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_align(v, align, x_ofs, y_ofs);
}

void ui_camera_leave_before_clean(bool switching)
{
    (void)switching;
    if (s_timer) {
        lv_timer_delete(s_timer);
        s_timer = NULL;
    }
    s_preview = NULL;
    s_overlay = NULL;
    s_shot_label = NULL;
    s_review_img = NULL;
    s_review_hint = NULL;
    s_flash = NULL;
    s_btn_mirror = NULL;
    s_btn_flip = NULL;
    s_btn_rotate = NULL;
    s_flash_until_us = 0;
    s_review_on = false;
}

void ui_camera_leave_after_clean(bool switching)
{
    lv_image_cache_drop(&s_preview_dsc);
    lv_image_cache_drop(&s_review_dsc);
    memset(&s_preview_dsc, 0, sizeof(s_preview_dsc));
    memset(&s_review_dsc, 0, sizeof(s_review_dsc));
    if (!switching) {
        /* Orientation rebuild on Camera: preserve s_review_buf so K1 still shows the last shot. */
        return;
    }
    heap_caps_free(s_frame_copy);
    s_frame_copy = NULL;
    heap_caps_free(s_xform_buf);
    s_xform_buf = NULL;
    s_xform_cap = 0;
    heap_caps_free(s_review_buf);
    s_review_buf = NULL;
    s_review_w = s_review_h = 0;
    s_have_held = false;
    memset(&s_held, 0, sizeof(s_held));
}

void ui_camera_enter(void)
{
    s_have_held = false;
    s_last_seq = 0;

    ui_page_header("OPTICS HUD");

    lv_obj_t *stage = lv_obj_create(ui_root);
    lv_obj_remove_style_all(stage);
    lv_obj_set_size(stage, ui_screen_w, ui_screen_h - UI_HEADER_H);
    lv_obj_set_pos(stage, 0, UI_HEADER_H);
    lv_obj_set_style_bg_color(stage, lv_color_hex(0x050608), 0);
    lv_obj_set_style_bg_opa(stage, LV_OPA_COVER, 0);
    lv_obj_clear_flag(stage, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);

    /* Parent preview and review inside stage so scaled fill+R90 frames clip below the header. */
    s_preview = lv_image_create(stage);
    lv_obj_add_flag(s_preview, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(s_preview, LV_OBJ_FLAG_CLICKABLE);
    memset(&s_preview_dsc, 0, sizeof(s_preview_dsc));

    s_review_img = lv_image_create(stage);
    lv_obj_add_flag(s_review_img, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(s_review_img, LV_OBJ_FLAG_CLICKABLE);
    if (s_review_buf && s_review_w > 0 && s_review_h > 0) {
        ui_bind_rgb565(&s_review_dsc, s_review_buf, s_review_w, s_review_h);
        lv_image_set_src(s_review_img, &s_review_dsc);
        lv_obj_set_size(s_review_img, s_review_w, s_review_h);
    } else {
        memset(&s_review_dsc, 0, sizeof(s_review_dsc));
    }

    s_overlay = ui_label(ui_root, "Camera not ready -- check GC0308 (J8)", 14, 0xF1F3F4);
    ui_pill_overlay(s_overlay, LV_OPA_80, 12, 14, 8);
    lv_obj_set_width(s_overlay, ui_screen_w - 2 * UI_MARGIN);
    lv_label_set_long_mode(s_overlay, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(s_overlay, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(s_overlay, LV_ALIGN_CENTER, 0, 10);

    s_review_hint = ui_label(ui_root, "Review", 12, 0xF1F3F4);
    ui_pill_overlay(s_review_hint, LV_OPA_80, LV_RADIUS_CIRCLE, 12, 4);
    lv_obj_align(s_review_hint, LV_ALIGN_TOP_MID, 0, UI_HEADER_H + 36);
    lv_obj_add_flag(s_review_hint, LV_OBJ_FLAG_HIDDEN);

    s_shot_label = ui_label(ui_root, "", 12, UI_ACCENT);
    ui_pill_overlay(s_shot_label, LV_OPA_80, 6, 8, 3);
    lv_obj_align(s_shot_label, LV_ALIGN_TOP_MID, 0, UI_HEADER_H + 6);
    refresh_shot_label();

    /* Symmetric 4-corner optical reticle inside stage. */
    add_reticle_corner(stage, LV_ALIGN_TOP_LEFT, 8, 8);
    add_reticle_corner(stage, LV_ALIGN_TOP_RIGHT, -8, 8);
    add_reticle_corner(stage, LV_ALIGN_BOTTOM_LEFT, 8, -8);
    add_reticle_corner(stage, LV_ALIGN_BOTTOM_RIGHT, -8, -8);

    /* Vertical mechanical toggle stack on right edge. */
    const int mid_y = UI_HEADER_H / 2;
    s_btn_mirror = make_toggle_btn("MIR", mid_y - 26, CAM_TOGGLE_MIRROR);
    s_btn_flip = make_toggle_btn("FLP", mid_y, CAM_TOGGLE_FLIP);
    s_btn_rotate = make_toggle_btn("R90", mid_y + 26, CAM_TOGGLE_ROTATE);
    refresh_toggle_btn(s_btn_mirror, s_mirror);
    refresh_toggle_btn(s_btn_flip, s_flip);
    refresh_toggle_btn(s_btn_rotate, s_rotate);

    s_flash = lv_obj_create(ui_root);
    lv_obj_remove_style_all(s_flash);
    lv_obj_set_size(s_flash, ui_screen_w, ui_screen_h);
    lv_obj_set_pos(s_flash, 0, 0);
    lv_obj_set_style_bg_color(s_flash, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(s_flash, LV_OPA_COVER, 0);
    lv_obj_clear_flag(s_flash, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_flash, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_flash);

    refresh_overlay(camera_state());

    s_timer = lv_timer_create(camera_tick, UI_CAMERA_REFRESH_MS, NULL);
    ESP_LOGI(TAG, "Camera page (preview %d ms; keys owned by shell)", UI_CAMERA_REFRESH_MS);
}
