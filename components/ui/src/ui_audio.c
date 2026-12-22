#include "ui_priv.h"

#include <stdio.h>
#include <string.h>

static uint32_t ui_media_period = UI_MEDIA_REFRESH_MS;
static int s_last_playing = -1;
static lv_obj_t *s_disc_ring;
static lv_obj_t *s_disc_orb;

static void refresh_volume(void)
{
    const int volume = media_audio_volume();
    char text[16];
    snprintf(text, sizeof(text), "VOL %02d%%", volume);
    ui_set_text(ui_audio_volume_label, text);
    if (!lv_slider_is_dragged(ui_audio_volume_slider) &&
        lv_slider_get_value(ui_audio_volume_slider) != volume) {
        lv_slider_set_value(ui_audio_volume_slider, volume, LV_ANIM_OFF);
    }
}

static void volume_changed(lv_event_t *event)
{
    lv_obj_t *slider = lv_event_get_target(event);
    media_audio_set_volume((int)lv_slider_get_value(slider));
    refresh_volume();
}

static lv_obj_t *create_vinyl_disc(lv_obj_t *parent, int size)
{
    lv_obj_t *disc = lv_obj_create(parent);
    lv_obj_remove_style_all(disc);
    lv_obj_set_size(disc, size, size);
    lv_obj_set_style_radius(disc, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(disc, lv_color_hex(0x14161D), 0);
    lv_obj_set_style_bg_opa(disc, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(disc, 2, 0);
    lv_obj_set_style_border_color(disc, lv_color_hex(UI_ACCENT), 0);
    lv_obj_set_style_border_opa(disc, LV_OPA_COVER, 0);
    lv_obj_clear_flag(disc, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);

    const int hub_sz = size / 2;
    lv_obj_t *hub = lv_obj_create(disc);
    lv_obj_remove_style_all(hub);
    lv_obj_set_size(hub, hub_sz, hub_sz);
    lv_obj_set_style_radius(hub, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(hub, lv_color_hex(UI_ACCENT), 0);
    lv_obj_set_style_bg_opa(hub, LV_OPA_COVER, 0);
    lv_obj_clear_flag(hub, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_center(hub);

    lv_obj_t *hole = lv_obj_create(hub);
    lv_obj_remove_style_all(hole);
    lv_obj_set_size(hole, 10, 10);
    lv_obj_set_style_radius(hole, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(hole, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(hole, LV_OPA_COVER, 0);
    lv_obj_center(hole);

    s_disc_orb = lv_obj_create(disc);
    lv_obj_remove_style_all(s_disc_orb);
    lv_obj_set_size(s_disc_orb, 8, 8);
    lv_obj_set_style_radius(s_disc_orb, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_disc_orb, lv_color_hex(UI_ACCENT2), 0);
    lv_obj_set_style_bg_opa(s_disc_orb, LV_OPA_COVER, 0);
    lv_obj_align(s_disc_orb, LV_ALIGN_TOP_MID, 0, 3);
    return disc;
}

void ui_create_audio(void)
{
    ui_page_header("SONIC DECK");
    s_last_playing = -1;
    s_disc_ring = NULL;
    s_disc_orb = NULL;

    const int volume = media_audio_volume();
    const bool portrait = ui_screen_h > ui_screen_w;
    const int content_w = ui_screen_w - 2 * UI_MARGIN;
    const int card_y = UI_HEADER_H + 6;
    const int card_pad = 10;
    const int vol_h = 34;
    const int hint_h = portrait ? 28 : 16;
    const int card_h = ui_screen_h - card_y - vol_h - hint_h - 18;

    lv_obj_t *card = ui_card(ui_root, content_w, card_h);
    lv_obj_set_pos(card, UI_MARGIN, card_y);
    lv_obj_set_style_pad_all(card, card_pad, 0);

    const int inner_w = content_w - 2 * (card_pad + 1);
    const int inner_h = card_h - 2 * (card_pad + 1);
    const int disc_sz = portrait ? 86 : 78;
    s_disc_ring = create_vinyl_disc(card, disc_sz);

    int info_x = 0;
    int info_w = inner_w;
    int info_y = 0;
    if (portrait) {
        lv_obj_align(s_disc_ring, LV_ALIGN_TOP_MID, 0, 2);
        info_y = disc_sz + 12;
    } else {
        lv_obj_align(s_disc_ring, LV_ALIGN_LEFT_MID, 0, 0);
        info_x = disc_sz + 10;
        info_w = inner_w - info_x;
    }

    const int title_max_h = UI_AUDIO_TITLE_BUF_H;
    media_title_area(info_w - 10, title_max_h);

    ui_audio_time_label = ui_label(card, "0:00", 20, UI_TEXT);
    lv_obj_set_pos(ui_audio_time_label, info_x, info_y);

    ui_audio_total_label = ui_label(card, "/ 0:00", 12, UI_TEXT_MUTED);
    lv_obj_update_layout(ui_audio_time_label);
    lv_obj_align_to(ui_audio_total_label, ui_audio_time_label, LV_ALIGN_OUT_RIGHT_BOTTOM, 6, -2);

    const int box_y = info_y + 28;
    lv_obj_t *title_box = lv_obj_create(card);
    lv_obj_remove_style_all(title_box);
    lv_obj_set_pos(title_box, info_x, box_y);
    lv_obj_set_size(title_box, info_w, 24);
    lv_obj_set_style_radius(title_box, 6, 0);
    lv_obj_set_style_bg_color(title_box, lv_color_hex(UI_BG_TOP), 0);
    lv_obj_set_style_bg_opa(title_box, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(title_box, 1, 0);
    lv_obj_set_style_border_color(title_box, lv_color_hex(UI_HAIRLINE), 0);
    lv_obj_set_style_border_opa(title_box, LV_OPA_COVER, 0);
    lv_obj_clear_flag(title_box, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);

    ui_audio_title_image = lv_image_create(title_box);
    lv_obj_add_flag(ui_audio_title_image, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_style_bg_opa(ui_audio_title_image, LV_OPA_TRANSP, 0);
    lv_obj_set_style_image_recolor(ui_audio_title_image, lv_color_hex(UI_TEXT), 0);
    lv_obj_set_style_image_recolor_opa(ui_audio_title_image, LV_OPA_COVER, 0);
    lv_obj_align(ui_audio_title_image, LV_ALIGN_LEFT_MID, 5, 0);

    ui_audio_status_label = ui_label(card, "Opening SD...", 12, UI_TEXT_DIM);
    ui_single_line_dot(ui_audio_status_label, info_w);
    lv_obj_set_pos(ui_audio_status_label, info_x, box_y + 30);

    const int prog_y = portrait ? (inner_h - 8) : (box_y + 52);
    ui_audio_progress = ui_pill_bar(card, info_w, 6);
    lv_obj_set_pos(ui_audio_progress, info_x, prog_y);

    /* Volume Card */
    const int vol_y = card_y + card_h + 6;
    lv_obj_t *vol_card = ui_card(ui_root, content_w, vol_h);
    lv_obj_set_pos(vol_card, UI_MARGIN, vol_y);
    lv_obj_set_style_pad_hor(vol_card, 10, 0);
    lv_obj_set_style_pad_ver(vol_card, 0, 0);

    ui_audio_volume_label = ui_label(vol_card, "VOL 25%", 12, UI_TEXT);
    lv_obj_align(ui_audio_volume_label, LV_ALIGN_LEFT_MID, 0, 0);

    ui_audio_volume_slider = lv_slider_create(vol_card);
    lv_obj_remove_style_all(ui_audio_volume_slider);
    lv_obj_set_size(ui_audio_volume_slider, inner_w - 64, 10);
    lv_obj_align(ui_audio_volume_slider, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_clear_flag(ui_audio_volume_slider, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_ext_click_area(ui_audio_volume_slider, 14);
    lv_slider_set_range(ui_audio_volume_slider, 0, 100);
    lv_slider_set_value(ui_audio_volume_slider, volume, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(ui_audio_volume_slider, lv_color_hex(UI_PANEL_DEEP), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(ui_audio_volume_slider, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(ui_audio_volume_slider, 3, LV_PART_MAIN);
    lv_obj_set_style_bg_color(ui_audio_volume_slider, lv_color_hex(UI_ACCENT), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(ui_audio_volume_slider, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_radius(ui_audio_volume_slider, 3, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(ui_audio_volume_slider, lv_color_hex(UI_ACCENT2), LV_PART_KNOB);
    lv_obj_set_style_bg_opa(ui_audio_volume_slider, LV_OPA_COVER, LV_PART_KNOB);
    lv_obj_set_style_radius(ui_audio_volume_slider, 3, LV_PART_KNOB);
    lv_obj_set_style_pad_all(ui_audio_volume_slider, 4, LV_PART_KNOB);
    lv_obj_add_event_cb(ui_audio_volume_slider, volume_changed, LV_EVENT_VALUE_CHANGED, NULL);

    lv_obj_t *hint = ui_label(ui_root, portrait ? "K1 PREV  |  K2 NEXT\nK0 PLAY / PAUSE"
                                                : "K1 PREV   |   K0 PLAY / PAUSE   |   K2 NEXT",
                              12, UI_TEXT_MUTED);
    lv_obj_set_style_text_align(hint, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -4);

    ui_entrance(card, 25);
    ui_entrance(vol_card, 55);
    refresh_volume();
    ui_audio_shown_title = -1;
}

static void format_clock(char *text, size_t length, int milliseconds)
{
    if (milliseconds < 0) milliseconds = 0;
    int seconds = milliseconds / 1000;
    snprintf(text, length, "%d:%02d", seconds / 60, seconds % 60);
}

static void bind_audio_title_mask(lv_image_dsc_t *desc, const uint8_t *mask, int width, int height)
{
    memset(desc, 0, sizeof(*desc));
    desc->header.magic = LV_IMAGE_HEADER_MAGIC;
    desc->header.cf = LV_COLOR_FORMAT_A8;
    desc->header.flags = 0;
    desc->header.w = (uint32_t)width;
    desc->header.h = (uint32_t)height;
    desc->header.stride = (uint32_t)width;
    desc->data_size = (uint32_t)width * (uint32_t)height;
    desc->data = mask;
}

static void refresh_title(void)
{
    int width = 0;
    int height = 0;
    int id = 0;
    if (!ui_audio_title_buf || !ui_audio_title_mask ||
        !media_audio_title_copy(ui_audio_shown_title, ui_audio_title_buf, UI_TITLE_BUF_W, UI_AUDIO_TITLE_BUF_H, &width, &height, &id)) return;
    const int pixels = width * height;
    for (int i = 0; i < pixels; ++i) ui_audio_title_mask[i] = ui_audio_title_buf[i] == 0 ? 255 : 0;
    bind_audio_title_mask(&ui_audio_title_dsc, ui_audio_title_mask, width, height);
    lv_image_set_src(ui_audio_title_image, &ui_audio_title_dsc);
    lv_obj_set_size(ui_audio_title_image, width, height);
    lv_obj_remove_flag(ui_audio_title_image, LV_OBJ_FLAG_HIDDEN);
    ui_audio_shown_title = id;
}

static void refresh_audio(const media_audio_info_t *info)
{
    char now[12], total[12], line[32];
    format_clock(now, sizeof(now), info->position_ms);
    format_clock(total, sizeof(total), info->duration_ms);
    const char *prev_time = lv_label_get_text(ui_audio_time_label);
    const bool time_changed = !prev_time || strcmp(prev_time, now) != 0;
    ui_set_text(ui_audio_time_label, now);
    snprintf(line, sizeof(line), "/ %s", total);
    ui_set_text(ui_audio_total_label, line);
    if (time_changed) {
        lv_obj_update_layout(ui_audio_time_label);
        lv_obj_align_to(ui_audio_total_label, ui_audio_time_label, LV_ALIGN_OUT_RIGHT_BOTTOM, 6, -2);
    }

    const int playing = info->state == 1 ? 1 : 0;
    if (playing != s_last_playing) {
        s_last_playing = playing;
        lv_obj_set_style_text_color(ui_audio_status_label,
                                    lv_color_hex(playing ? UI_ACCENT : UI_TEXT_DIM), 0);
        if (s_disc_ring) {
            lv_obj_set_style_border_color(s_disc_ring,
                                          lv_color_hex(playing ? UI_ACCENT : UI_HAIRLINE), 0);
        }
        if (s_disc_orb) {
            lv_obj_set_style_bg_color(s_disc_orb,
                                      lv_color_hex(playing ? UI_ACCENT2 : UI_TEXT_MUTED), 0);
        }
    }
    if (info->state == 1 || info->state == 2) {
        char status[96];
        snprintf(status, sizeof(status), "%s - %s",
                 info->state == 1 ? "Playing" : "Paused", info->detail);
        ui_set_text(ui_audio_status_label, status);
    } else {
        ui_set_text(ui_audio_status_label, info->detail);
    }

    if (info->duration_ms > 0) {
        int percent = (int)((int64_t)info->position_ms * 100 / info->duration_ms);
        if (percent < 0) percent = 0;
        if (percent > 100) percent = 100;
        if (lv_bar_get_value(ui_audio_progress) != percent) lv_bar_set_value(ui_audio_progress, percent, LV_ANIM_OFF);
    }

    refresh_volume();
    refresh_title();
}

void ui_refresh_media(lv_timer_t *timer)
{
    const uint32_t want = ui_page == PAGE_AUDIO ? UI_AUDIO_REFRESH_MS : UI_MEDIA_REFRESH_MS;
    if (ui_media_period != want) {
        ui_media_period = want;
        lv_timer_set_period(timer, want);
    }
    if (ui_page == PAGE_AUDIO && ui_audio_time_label) {
        media_audio_info_t info;
        media_audio_info(&info);
        refresh_audio(&info);
    }
    if (ui_page == PAGE_GALLERY && ui_gallery_image && ui_gallery_status) {
        media_view_info_t info;
        const char *override = NULL;
        media_view_info(&info);
        if (ui_gallery_status_override(&override)) {
            ui_set_text(ui_gallery_status, override);
            lv_obj_set_style_border_color(ui_gallery_status, lv_color_hex(UI_DANGER), 0);
        } else {
            lv_obj_set_style_border_color(ui_gallery_status, lv_color_hex(UI_SCRIM_BORDER), 0);
            if (strcmp(info.detail, "Delete failed") == 0) {
                ui_set_text(ui_gallery_status, info.detail);
            } else if (info.progress >= 0) {
                char progress[24];
                snprintf(progress, sizeof(progress), "Decoding %d%%", info.progress);
                ui_set_text(ui_gallery_status, progress);
            } else if (info.count > 0) {
                char counter[32];
                snprintf(counter, sizeof(counter), "%02d / %02d", info.index + 1, info.count);
                ui_set_text(ui_gallery_status, counter);
            } else {
                ui_set_text(ui_gallery_status, info.detail);
            }
        }
        if (info.count <= 0) {
            if (ui_gallery_shown_frame > 0) ui_gallery_show_placeholder();
        }
        const bool show_sd = info.count > 0 && info.pixels && info.width > 0 && info.frame_id > 0;
        if (show_sd && info.frame_id != ui_gallery_shown_frame) {
            ui_bind_rgb565(&ui_gallery_image_dsc, info.pixels, info.width, info.height);
            lv_image_set_src(ui_gallery_image, &ui_gallery_image_dsc);
            lv_obj_set_size(ui_gallery_image, info.width, info.height);
            ui_gallery_apply_scale();
            ui_gallery_shown_frame = info.frame_id;
            media_view_bound(info.frame_id);
        }
    }
}
