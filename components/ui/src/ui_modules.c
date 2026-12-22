#include "ui_priv.h"

#include "esp_log.h"
#include "esp_system.h"

static const char *TAG = "s3media_menu";

typedef struct {
    uint32_t mask;
    const char *title;
    uint32_t color;
    uint32_t badge_ink;
} module_row_t;

static const module_row_t module_rows[] = {
    {SETTINGS_MODULE_SETTING, "SETTING", 0xA855F7, 0xFFFFFF},
    {SETTINGS_MODULE_GALLERY, "GALLERY", 0xCCFF00, 0x09090B},
    {SETTINGS_MODULE_VIDEO, "VIDEO", 0xFF4D00, 0xFFFFFF},
    {SETTINGS_MODULE_AUDIO, "AUDIO", 0x3B82F6, 0xFFFFFF},
    {SETTINGS_MODULE_CAMERA, "CAMERA", 0x10B981, 0xFFFFFF},
};
#define MODULE_ROW_COUNT (int)(sizeof(module_rows) / sizeof(module_rows[0]))

static lv_obj_t *s_badges[MODULE_ROW_COUNT];
static lv_obj_t *s_dots[MODULE_ROW_COUNT];
static lv_obj_t *s_rows[MODULE_ROW_COUNT];

static void refresh_breaker_row(int idx)
{
    const bool on = SETTINGS_MODULE_ON(ui_modules, module_rows[idx].mask);
    const uint32_t color = module_rows[idx].color;
    lv_obj_set_style_border_color(s_rows[idx], lv_color_hex(on ? color : UI_HAIRLINE), 0);
    lv_obj_set_style_bg_color(s_dots[idx], lv_color_hex(on ? color : UI_PANEL_DEEP), 0);
    ui_set_text(s_badges[idx], on ? "ONLINE" : "CUT");
    lv_obj_set_style_bg_color(s_badges[idx], lv_color_hex(on ? color : UI_PANEL_DEEP), 0);
    lv_obj_set_style_text_color(s_badges[idx], lv_color_hex(on ? module_rows[idx].badge_ink : UI_TEXT_MUTED), 0);
}

static void module_event(lv_event_t *event)
{
    if (lv_event_get_code(event) != LV_EVENT_CLICKED) return;
    const int idx = (int)(intptr_t)lv_event_get_user_data(event);
    if (idx < 0 || idx >= MODULE_ROW_COUNT) return;
    const uint32_t mask = module_rows[idx].mask;
    const bool on = !SETTINGS_MODULE_ON(ui_modules, mask);
    ui_modules = on ? (ui_modules | mask) : (ui_modules & ~mask);
    refresh_breaker_row(idx);
    ESP_LOGI(TAG, "Module 0x%02x %s; requested mask 0x%02x", (unsigned)mask, on ? "on" : "off",
             (unsigned)ui_modules);
}

static void restart_event(lv_event_t *event)
{
    if (lv_event_get_code(event) != LV_EVENT_CLICKED) return;
    settings_t settings = {.auto_rotate = ui_auto_rotate, .accent_cyan = ui_accent_cyan, .modules = ui_modules};
    esp_err_t err = settings_store_save_now(&settings);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "Restart requested from Modules");
        esp_restart();
        return;
    }
    ESP_LOGW(TAG, "Settings save failed: %s", esp_err_to_name(err));
    lv_obj_t *btn = lv_event_get_target(event);
    lv_obj_t *lbl = lv_obj_get_child(btn, 0);
    if (lbl) ui_set_text(lbl, "Save failed. Please retry.");
    lv_obj_set_style_bg_color(btn, lv_color_hex(UI_DANGER), 0);
}

void ui_create_modules(void)
{
    ui_page_header("BREAKER PANEL");

    const int content_w = ui_screen_w - 2 * UI_MARGIN;
    const int area_y = UI_HEADER_H + 6;
    const int area_h = ui_screen_h - area_y - UI_MARGIN;
    const int gap = 4;
    const int btn_h = 30;
    const int row_h = (area_h - btn_h - gap * MODULE_ROW_COUNT) / MODULE_ROW_COUNT;

    for (int i = 0; i < MODULE_ROW_COUNT; ++i) {
        const int y = area_y + i * (row_h + gap);
        lv_obj_t *row = lv_button_create(ui_root);
        lv_obj_set_pos(row, UI_MARGIN, y);
        lv_obj_set_size(row, content_w, row_h);
        lv_obj_set_style_radius(row, 8, 0);
        lv_obj_set_style_bg_color(row, lv_color_hex(UI_PANEL), 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(row, 1, 0);
        lv_obj_set_style_border_opa(row, LV_OPA_COVER, 0);
        lv_obj_set_style_shadow_width(row, 0, 0);
        lv_obj_set_style_outline_width(row, 0, 0);
        lv_obj_set_style_pad_all(row, 0, 0);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_event_cb(row, module_event, LV_EVENT_CLICKED, (void *)(intptr_t)i);

        lv_obj_t *dot = lv_obj_create(row);
        lv_obj_remove_style_all(dot);
        lv_obj_set_size(dot, 10, 10);
        lv_obj_set_style_radius(dot, 2, 0);
        lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
        lv_obj_clear_flag(dot, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_align(dot, LV_ALIGN_LEFT_MID, 10, 0);

        lv_obj_t *title = ui_label(row, module_rows[i].title, 12, UI_TEXT);
        lv_obj_align(title, LV_ALIGN_LEFT_MID, 28, 0);

        lv_obj_t *badge = ui_label(row, "ONLINE", 12, UI_INK);
        lv_obj_set_style_bg_opa(badge, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(badge, 4, 0);
        lv_obj_set_style_pad_hor(badge, 6, 0);
        lv_obj_set_style_pad_ver(badge, 2, 0);
        lv_obj_align(badge, LV_ALIGN_RIGHT_MID, -8, 0);

        s_rows[i] = row;
        s_dots[i] = dot;
        s_badges[i] = badge;
        refresh_breaker_row(i);
        ui_entrance(row, 20 + i * 20);
    }

    lv_obj_t *restart = ui_button_primary(ui_root, "APPLY & REBOOT", content_w, btn_h);
    lv_obj_set_pos(restart, UI_MARGIN, ui_screen_h - UI_MARGIN - btn_h);
    if (ui_modules != ui_active_modules) {
        lv_obj_set_style_bg_color(restart, lv_color_hex(UI_WARNING), 0);
        lv_obj_set_style_text_color(restart, lv_color_hex(0x000000), 0);
    }
    lv_obj_add_event_cb(restart, restart_event, LV_EVENT_CLICKED, NULL);
    ui_entrance(restart, 130);
}
