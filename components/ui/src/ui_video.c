#include "ui_priv.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "s3media_video";

/* Fullscreen AVI/MJPEG player. The media task decodes frames into its two frame
   buffers and owns the audio track; this page only rebinds the published frame.
   K1/K2 adjust volume; a held K0 changes them to file selection. K0 short
   toggles playback. Controls hide after inactivity to leave the frame clear.
   The back chip hides while a file is actually playing and returns on pause. */

/* Worst case one status line can hold: name[63] + "  " + two ints + detail[71]. */
#define VIDEO_STATUS_MAX 200

static lv_obj_t *s_image;
static lv_obj_t *s_status;
static lv_obj_t *s_title;
static lv_obj_t *s_back;
static lv_obj_t *s_controls;
static lv_obj_t *s_hint;
static lv_obj_t *s_volume;
static int64_t s_controls_until;
static int64_t s_status_due;
static bool s_selecting;
static bool s_back_hidden;
static lv_image_dsc_t s_dsc;
static lv_timer_t *s_timer;
static int s_shown_frame = -1;
/* Set by video_tick() when it rebinds, consumed by the shell: one paint per new
   frame, right away, instead of leaving it dirty until the display's own refresh
   period comes round. */
static volatile bool s_paint_request;

void ui_video_show_controls(bool selecting)
{
    /* A held key also restores this state after an orientation rebuild. */
    if (selecting && s_selecting) return;
    s_selecting = selecting;
    s_controls_until = esp_timer_get_time() + 2500000;
    s_status_due = 0;
}

bool ui_video_paint_requested(void)
{
    if (!s_paint_request) return false;
    s_paint_request = false;
    return true;
}

/* Shrink to fit, never crop or stretch: a frame whose aspect ratio differs from
   the screen keeps its shape and is letterboxed. */
static void apply_scale(void)
{
    if (!s_image || s_dsc.header.w == 0 || s_dsc.header.h == 0) return;
    const uint32_t sx = (uint32_t)ui_screen_w * 256U / s_dsc.header.w;
    const uint32_t sy = (uint32_t)ui_screen_h * 256U / s_dsc.header.h;
    lv_image_set_scale(s_image, sx < sy ? sx : sy);
    lv_obj_align(s_image, LV_ALIGN_CENTER, 0, 0);
}

static void video_back(lv_event_t *event)
{
    if (lv_event_get_code(event) != LV_EVENT_CLICKED) return;
    ui_go_back();
}

static void video_delete(lv_event_t *event)
{
    (void)event;
    if (s_timer) lv_timer_delete(s_timer);
    s_timer = NULL;
    s_image = NULL;
    s_status = NULL;
    s_title = s_back = s_controls = s_hint = s_volume = NULL;
    s_back_hidden = false;
    s_shown_frame = -1;
    s_paint_request = false;
    /* Scaled frames go through LVGL's image cache; release that entry like the
       Gallery does, so a later page cannot reuse a transform of a frame buffer. */
    lv_image_cache_drop(&s_dsc);
    memset(&s_dsc, 0, sizeof(s_dsc));
}

static void video_tick(lv_timer_t *timer)
{
    (void)timer;
    media_view_info_t info;
    media_view_info(&info);
    const int64_t now = esp_timer_get_time();
    /* Keep the 5 ms frame handshake, but avoid formatting text every frame. */
    if (now >= s_status_due) {
        s_status_due = now + 200000;
        char line[VIDEO_STATUS_MAX];
        ui_set_text(s_title, info.name[0] ? info.name : "Video");
        if (info.count <= 0) {
            ui_set_text(s_status, info.detail);
        } else {
            snprintf(line, sizeof(line), "%d/%d  %s", info.index + 1, info.count,
                     info.playing ? (info.paused ? "Paused" : "Playing") : info.detail);
            ui_set_text(s_status, line);
        }
        const int volume = media_audio_volume();
        snprintf(line, sizeof(line), "Vol %d%%", volume);
        ui_set_text(s_volume, line);
        ui_set_text(s_hint, s_selecting ? "K1 Previous  /  K2 Next" : "K0 Play/Pause  |  K1- K2+");
        const bool visible = s_selecting || !info.playing || info.paused || now < s_controls_until;
        if (visible) {
            lv_obj_remove_flag(s_controls, LV_OBJ_FLAG_HIDDEN);
            lv_obj_remove_flag(s_title, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(s_controls, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(s_title, LV_OBJ_FLAG_HIDDEN);
        }
    }
    /* Hide only while frames are moving. Pause, stop, end and errors keep
       the chip: it is the only way off this page. Checked every tick so a
       pause does not wait out the 200 ms text refresh. */
    const bool hide_back = info.playing && !info.paused;
    if (hide_back != s_back_hidden) {
        s_back_hidden = hide_back;
        if (hide_back) lv_obj_add_flag(s_back, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_remove_flag(s_back, LV_OBJ_FLAG_HIDDEN);
    }

    if (info.pixels && info.width > 0 && info.frame_id > 0 && info.frame_id != s_shown_frame) {
        ui_bind_rgb565(&s_dsc, info.pixels, info.width, info.height);
        lv_image_set_src(s_image, &s_dsc);
        lv_obj_set_size(s_image, info.width, info.height);
        apply_scale();
        s_shown_frame = info.frame_id;
        /* The media task waits for this before decoding over the other buffer. */
        media_view_bound(info.frame_id);
        s_paint_request = true;
    }
}

void ui_create_video(void)
{
    s_image = NULL;
    s_status = NULL;
    s_title = s_back = s_controls = s_hint = s_volume = NULL;
    s_back_hidden = false;
    ui_video_show_controls(false);
    s_shown_frame = -1;
    memset(&s_dsc, 0, sizeof(s_dsc));

    /* Black stage, no masthead: the video is the page. */
    lv_obj_set_style_bg_color(ui_root, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_grad_dir(ui_root, LV_GRAD_DIR_NONE, 0);
    lv_obj_set_style_bg_opa(ui_root, LV_OPA_COVER, 0);

    s_image = lv_image_create(ui_root);
    lv_obj_clear_flag(s_image, LV_OBJ_FLAG_CLICKABLE);

    /* K0 is the transport key here, so the page needs its own touch return. */
    s_back = ui_button(ui_root, "< ESC", 52, 26);
    lv_obj_set_style_radius(s_back, 6, 0);
    lv_obj_set_style_bg_color(s_back, lv_color_hex(0xFF4D00), 0);
    lv_obj_set_style_border_width(s_back, 0, 0);
    lv_obj_set_style_text_color(s_back, lv_color_hex(0x000000), 0);
    lv_obj_align(s_back, LV_ALIGN_TOP_LEFT, 8, 8);
    lv_obj_add_event_cb(s_back, video_back, LV_EVENT_CLICKED, NULL);

    s_title = ui_label(ui_root, "Video", 12, 0xFAFAFA);
    ui_pill_overlay(s_title, LV_OPA_80, 6, 10, 4);
    ui_single_line_dot(s_title, ui_screen_w - 80);
    lv_obj_align(s_title, LV_ALIGN_TOP_RIGHT, -8, 8);

    s_controls = lv_obj_create(ui_root);
    lv_obj_set_size(s_controls, ui_screen_w - 16, 76);
    lv_obj_align(s_controls, LV_ALIGN_BOTTOM_MID, 0, -8);
    ui_pill_overlay(s_controls, (lv_opa_t)224, 10, 10, 8);
    lv_obj_set_style_border_color(s_controls, lv_color_hex(0xFF4D00), 0);
    lv_obj_set_style_shadow_width(s_controls, 0, 0);
    lv_obj_set_style_outline_width(s_controls, 0, 0);
    lv_obj_clear_flag(s_controls, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    s_status = ui_label(s_controls, "Opening SD...", 14, 0xFAFAFA);
    ui_single_line_dot(s_status, ui_screen_w - 112);
    lv_obj_align(s_status, LV_ALIGN_TOP_LEFT, 0, 0);
    s_volume = ui_label(s_controls, "", 14, 0xCCFF00);
    lv_obj_align(s_volume, LV_ALIGN_TOP_RIGHT, 0, 0);
    s_hint = ui_label(s_controls, "", 12, 0x9CA3AF);
    ui_single_line_dot(s_hint, ui_screen_w - 38);
    lv_obj_align(s_hint, LV_ALIGN_TOP_LEFT, 0, 20);
    lv_obj_t *chord_hint = ui_label(s_controls, "Hold K0, then K1/K2", 12, 0x9CA3AF);
    ui_single_line_dot(chord_hint, ui_screen_w - 38);
    lv_obj_align(chord_hint, LV_ALIGN_TOP_LEFT, 0, 39);

    /* Holder object: cleaning the screen deletes the page timer with it. */
    lv_obj_t *lifetime = lv_obj_create(ui_root);
    lv_obj_remove_style_all(lifetime);
    lv_obj_set_size(lifetime, 0, 0);
    lv_obj_clear_flag(lifetime, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(lifetime, video_delete, LV_EVENT_DELETE, NULL);
    s_timer = lv_timer_create(video_tick, UI_VIDEO_REFRESH_MS, NULL);

    /* Arm the box first, then declare the mode: the media task starts the file
       the current index points at. */
    media_view_request(ui_screen_w, ui_screen_h);
    media_view_set_mode(MEDIA_VIEW_VIDEO);
    ESP_LOGI(TAG, "Video: K1/K2 volume, K0 short play/pause, hold K0 + K1/K2 select");
}
