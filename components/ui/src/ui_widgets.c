#include "ui_priv.h"

#include <string.h>

#include "esp_log.h"

static const char *TAG = "s3media_menu";

const lv_font_t *ui_font(uint32_t size)
{
#if LV_FONT_MONTSERRAT_32
    if (size >= 28) return &lv_font_montserrat_32;
#endif
#if LV_FONT_MONTSERRAT_20
    if (size >= 18) return &lv_font_montserrat_20;
#endif
#if LV_FONT_MONTSERRAT_16
    if (size >= 15) return &lv_font_montserrat_16;
#endif
#if LV_FONT_MONTSERRAT_12
    if (size <= 12) return &lv_font_montserrat_12;
#endif
    (void)size;
    return &lv_font_montserrat_14;
}

lv_obj_t *ui_label(lv_obj_t *parent, const char *text, uint32_t size, uint32_t color)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_label_set_text(label, text);
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
    lv_obj_set_style_text_font(label, ui_font(size), 0);
    return label;
}

void ui_set_text(lv_obj_t *label, const char *text)
{
    const char *current = lv_label_get_text(label);
    if (current && strcmp(current, text) == 0) return;
    lv_label_set_text(label, text);
}

void ui_single_line_dot(lv_obj_t *label, int width)
{
    const int line_h = lv_font_get_line_height(lv_obj_get_style_text_font(label, LV_PART_MAIN));
    const int pad_v = lv_obj_get_style_pad_top(label, LV_PART_MAIN) +
                      lv_obj_get_style_pad_bottom(label, LV_PART_MAIN) +
                      2 * lv_obj_get_style_border_width(label, LV_PART_MAIN);
    lv_obj_set_size(label, width, line_h + pad_v);
    lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
}

/* Opacity-only press: no scale transform (avoids layout jitter / overlap feel). */
static const lv_style_prop_t press_props[] = {LV_STYLE_BG_OPA, LV_STYLE_PROP_INV};
static lv_style_transition_dsc_t press_transition = {press_props, NULL, lv_anim_path_ease_out, 100, 0};

lv_obj_t *ui_button(lv_obj_t *parent, const char *text, int width, int height)
{
    lv_obj_t *button = lv_button_create(parent);
    lv_obj_set_size(button, width, height);
    lv_obj_set_style_pad_all(button, 0, 0);
    lv_obj_clear_flag(button, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_radius(button, 8, 0);
    lv_obj_set_style_bg_color(button, lv_color_hex(UI_PANEL_DEEP), 0);
    lv_obj_set_style_bg_opa(button, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(button, 1, 0);
    lv_obj_set_style_border_color(button, lv_color_hex(UI_HAIRLINE), 0);
    lv_obj_set_style_border_opa(button, LV_OPA_COVER, 0);
    lv_obj_set_style_shadow_width(button, 0, 0);
    lv_obj_set_style_outline_width(button, 0, 0);
    lv_obj_set_style_text_color(button, lv_color_hex(UI_TEXT), 0);
    lv_obj_set_style_text_color(button, lv_color_hex(UI_TEXT_MUTED), LV_STATE_DISABLED);
    lv_obj_set_style_bg_opa(button, LV_OPA_70, LV_STATE_PRESSED);
    lv_obj_set_style_transition(button, &press_transition, LV_STATE_PRESSED);
    lv_obj_set_style_transition(button, &press_transition, LV_STATE_DEFAULT);
    lv_obj_set_style_bg_opa(button, LV_OPA_40, LV_STATE_DISABLED);
    /* Child label omits local text color so it inherits from the button across states. */
    lv_obj_t *label = lv_label_create(button);
    lv_label_set_text(label, text);
    lv_obj_set_style_text_font(label, ui_font(12), 0);
    lv_obj_center(label);
    return button;
}

lv_obj_t *ui_button_primary(lv_obj_t *parent, const char *text, int width, int height)
{
    lv_obj_t *button = ui_button(parent, text, width, height);
    lv_obj_set_style_bg_color(button, lv_color_hex(UI_ACCENT), 0);
    lv_obj_set_style_border_width(button, 0, 0);
    lv_obj_set_style_text_color(button, lv_color_hex(UI_INK), 0);
    lv_obj_set_style_bg_opa(button, LV_OPA_80, LV_STATE_PRESSED);
    return button;
}

lv_obj_t *ui_card(lv_obj_t *parent, int width, int height)
{
    lv_obj_t *card = lv_obj_create(parent);
    lv_obj_set_size(card, width, height);
    lv_obj_set_style_radius(card, UI_CARD_RADIUS, 0);
    lv_obj_set_style_bg_color(card, lv_color_hex(UI_PANEL), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_border_color(card, lv_color_hex(UI_HAIRLINE), 0);
    lv_obj_set_style_border_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_outline_width(card, 0, 0);
    lv_obj_set_style_shadow_width(card, 0, 0);
    lv_obj_set_style_pad_all(card, 10, 0);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    return card;
}

lv_obj_t *ui_scroll_body(lv_obj_t *parent, int pad_bottom)
{
    lv_obj_t *body = lv_obj_create(parent);
    lv_obj_set_pos(body, 0, UI_HEADER_H);
    lv_obj_set_size(body, ui_screen_w, ui_screen_h - UI_HEADER_H);
    lv_obj_set_style_bg_opa(body, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(body, 0, 0);
    lv_obj_set_style_pad_hor(body, UI_MARGIN, 0);
    lv_obj_set_style_pad_top(body, 8, 0);
    lv_obj_set_style_pad_bottom(body, pad_bottom, 0);
    lv_obj_set_style_pad_row(body, 6, 0);
    lv_obj_set_style_radius(body, 0, 0);
    lv_obj_set_scroll_dir(body, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(body, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(body, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(body, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(body, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START);
    return body;
}

void ui_pill_overlay(lv_obj_t *obj, lv_opa_t bg_opa, int32_t radius, int32_t pad_hor, int32_t pad_ver)
{
    lv_obj_set_style_bg_color(obj, lv_color_hex(UI_SCRIM_BG), 0);
    lv_obj_set_style_bg_opa(obj, bg_opa, 0);
    lv_obj_set_style_border_width(obj, 1, 0);
    lv_obj_set_style_border_color(obj, lv_color_hex(UI_SCRIM_BORDER), 0);
    lv_obj_set_style_border_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_hor(obj, pad_hor, 0);
    lv_obj_set_style_pad_ver(obj, pad_ver, 0);
    lv_obj_set_style_radius(obj, radius, 0);
}

void ui_google_dots(lv_obj_t *parent, int dot_size, int step, lv_align_t align, int x_ofs, int y_ofs)
{
    static const uint32_t google_dots[4] = {
        UI_GOOGLE_BLUE,
        UI_GOOGLE_RED,
        UI_GOOGLE_YELLOW,
        UI_GOOGLE_GREEN,
    };
    for (int i = 0; i < 4; ++i) {
        lv_obj_t *dot = lv_obj_create(parent);
        lv_obj_remove_style_all(dot);
        lv_obj_set_size(dot, dot_size, dot_size);
        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(dot, lv_color_hex(google_dots[i]), 0);
        lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
        lv_obj_clear_flag(dot, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_align(dot, align, x_ofs + i * step, y_ofs);
    }
}

lv_obj_t *ui_pill_bar(lv_obj_t *parent, int width, int height)
{
    lv_obj_t *bar = lv_bar_create(parent);
    lv_obj_set_size(bar, width, height);
    lv_obj_clear_flag(bar, LV_OBJ_FLAG_CLICKABLE);
    lv_bar_set_range(bar, 0, 100);
    lv_bar_set_value(bar, 0, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(bar, lv_color_hex(UI_PANEL_DEEP), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(bar, 3, LV_PART_MAIN);
    lv_obj_set_style_bg_color(bar, lv_color_hex(UI_ACCENT), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_radius(bar, 3, LV_PART_INDICATOR);
    lv_obj_set_style_border_width(bar, 0, 0);
    return bar;
}

lv_obj_t *ui_hairline(lv_obj_t *parent, int width)
{
    lv_obj_t *line = lv_obj_create(parent);
    lv_obj_remove_style_all(line);
    lv_obj_set_size(line, width, 1);
    lv_obj_set_style_bg_color(line, lv_color_hex(UI_HAIRLINE), 0);
    lv_obj_set_style_bg_opa(line, LV_OPA_COVER, 0);
    lv_obj_clear_flag(line, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    return line;
}

static void entrance_opa_cb(void *obj, int32_t value)
{
    lv_obj_set_style_opa((lv_obj_t *)obj, (lv_opa_t)value, 0);
}

void ui_entrance(lv_obj_t *obj, int delay)
{
    lv_obj_set_style_opa(obj, LV_OPA_TRANSP, 0);
    lv_anim_t anim;
    lv_anim_init(&anim);
    lv_anim_set_var(&anim, obj);
    lv_anim_set_path_cb(&anim, lv_anim_path_ease_out);
    lv_anim_set_duration(&anim, 160);
    lv_anim_set_delay(&anim, (uint32_t)delay);
    lv_anim_set_values(&anim, 0, 255);
    lv_anim_set_exec_cb(&anim, entrance_opa_cb);
    lv_anim_start(&anim);
}

static void back_event(lv_event_t *event)
{
    if (lv_event_get_code(event) != LV_EVENT_CLICKED) return;
    ui_go_back();
    ESP_LOGI(TAG, "Return to page %d", (int)ui_page);
}

void ui_page_header(const char *title)
{
    /* Antigravity 38 px instrument masthead: solid backdrop, ESC pill, centered title, Wi-Fi bars. */
    lv_obj_t *bar = lv_obj_create(ui_root);
    lv_obj_remove_style_all(bar);
    lv_obj_set_size(bar, ui_screen_w, UI_HEADER_H - 1);
    lv_obj_set_pos(bar, 0, 0);
    lv_obj_set_style_bg_color(bar, lv_color_hex(UI_HEADER_BG), 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    lv_obj_clear_flag(bar, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *back = ui_button(ui_root, "< ESC", 50, 24);
    lv_obj_set_style_bg_color(back, lv_color_hex(UI_PANEL), 0);
    lv_obj_set_style_radius(back, 6, 0);
    lv_obj_align(back, LV_ALIGN_TOP_LEFT, UI_MARGIN, 7);
    lv_obj_add_event_cb(back, back_event, LV_EVENT_CLICKED, NULL);

    lv_obj_t *heading = ui_label(ui_root, title, 14, UI_TEXT);
    lv_obj_set_style_text_align(heading, LV_TEXT_ALIGN_CENTER, 0);
    ui_single_line_dot(heading, ui_screen_w - 130);
    lv_obj_align(heading, LV_ALIGN_TOP_MID, 0, 11);

    lv_obj_t *wifi_icon = ui_wifi_status_icon_create(ui_root);
    lv_obj_align(wifi_icon, LV_ALIGN_TOP_RIGHT, -UI_MARGIN, 12);

    lv_obj_t *rule = ui_hairline(ui_root, ui_screen_w);
    lv_obj_align(rule, LV_ALIGN_TOP_LEFT, 0, UI_HEADER_H - 1);

    ui_entrance(back, 0);
    ui_entrance(heading, 20);
    ui_entrance(rule, 30);
}

void ui_bind_rgb565(lv_image_dsc_t *desc, const uint16_t *pixels, int width, int height)
{
    memset(desc, 0, sizeof(*desc));
    desc->header.magic = LV_IMAGE_HEADER_MAGIC;
    desc->header.cf = LV_COLOR_FORMAT_RGB565;
    desc->header.flags = 0;
    desc->header.w = (uint32_t)width;
    desc->header.h = (uint32_t)height;
    desc->header.stride = (uint32_t)width * 2;
    desc->data_size = (uint32_t)width * height * 2;
    desc->data = (const uint8_t *)pixels;
}

void ui_bind_rgb565a8(lv_image_dsc_t *desc, const uint8_t *blob, int width, int height)
{
    memset(desc, 0, sizeof(*desc));
    desc->header.magic = LV_IMAGE_HEADER_MAGIC;
    desc->header.cf = LV_COLOR_FORMAT_RGB565A8;
    desc->header.flags = 0;
    desc->header.w = (uint32_t)width;
    desc->header.h = (uint32_t)height;
    desc->header.stride = (uint32_t)width * 2;
    desc->data_size = (uint32_t)width * height * 3;
    desc->data = blob;
}

/* Shared by Setting and Modules so the two switch lists cannot drift apart. */
void ui_switch_style(lv_obj_t *sw)
{
    lv_obj_set_style_radius(sw, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_bg_color(sw, lv_color_hex(UI_PANEL_DEEP), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(sw, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(sw, 1, LV_PART_MAIN);
    lv_obj_set_style_border_color(sw, lv_color_hex(UI_TEXT_MUTED), LV_PART_MAIN);
    lv_obj_set_style_border_opa(sw, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_color(sw, lv_color_hex(UI_ACCENT), LV_PART_MAIN | LV_STATE_CHECKED);
    lv_obj_set_style_radius(sw, LV_RADIUS_CIRCLE, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(sw, lv_color_hex(UI_ACCENT), LV_PART_INDICATOR | LV_STATE_CHECKED);
    lv_obj_set_style_bg_opa(sw, LV_OPA_COVER, LV_PART_INDICATOR | LV_STATE_CHECKED);
    lv_obj_set_style_bg_grad_dir(sw, LV_GRAD_DIR_NONE, LV_PART_INDICATOR | LV_STATE_CHECKED);
    lv_obj_set_style_radius(sw, LV_RADIUS_CIRCLE, LV_PART_KNOB);
    lv_obj_set_style_bg_color(sw, lv_color_hex(UI_TEXT), LV_PART_KNOB);
    lv_obj_set_style_bg_color(sw, lv_color_hex(UI_INK), LV_PART_KNOB | LV_STATE_CHECKED);
    lv_obj_set_style_bg_opa(sw, LV_OPA_COVER, LV_PART_KNOB);
    lv_obj_set_style_shadow_width(sw, 0, LV_PART_KNOB);
    lv_obj_set_style_pad_all(sw, -3, LV_PART_KNOB);
}
