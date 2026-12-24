#include "ui_priv.h"

#include <stdio.h>

#include "esp_log.h"

static const char *TAG = "s3media_menu";

#define MENU_MAX (UI_MODULE_META_COUNT + 1)

static ui_page_t menu_pages[MENU_MAX];
static lv_image_dsc_t menu_icon_dsc[MENU_MAX];

static const lv_style_prop_t menu_press_props[] = {LV_STYLE_OPA, LV_STYLE_PROP_INV};
static lv_style_transition_dsc_t menu_press_transition = {menu_press_props, NULL, lv_anim_path_ease_out, 110, 0};

static void menu_event(lv_event_t *event)
{
    if (lv_event_get_code(event) != LV_EVENT_CLICKED) return;
    const int index = (int)(intptr_t)lv_event_get_user_data(event);
    if (index < 0 || index >= MENU_MAX) return;
    ui_page = menu_pages[index];
    ESP_LOGI(TAG, "Open page %d", (int)ui_page);
    ui_rebuild_requested = true;
}

static void create_top_strip(lv_obj_t *screen)
{
    lv_obj_t *bar = lv_obj_create(screen);
    lv_obj_remove_style_all(bar);
    lv_obj_set_size(bar, ui_screen_w - 2 * UI_MARGIN, 24);
    lv_obj_set_pos(bar, UI_MARGIN, 6);
    ui_panel_style(bar, 6);
    lv_obj_clear_flag(bar, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *dot = lv_obj_create(bar);
    lv_obj_remove_style_all(dot);
    lv_obj_set_size(dot, 8, 8);
    lv_obj_set_style_radius(dot, 2, 0);
    lv_obj_set_style_bg_color(dot, lv_color_hex(UI_ACCENT), 0);
    lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
    lv_obj_clear_flag(dot, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_align(dot, LV_ALIGN_LEFT_MID, 8, 0);

    lv_obj_t *brand = ui_label(bar, "AG // OS v2", 12, UI_TEXT);
    lv_obj_align(brand, LV_ALIGN_LEFT_MID, 22, 0);

    lv_obj_t *rot = ui_label(bar, ui_auto_rotate ? "ROT:ON" : "ROT:LCK", 12, UI_TEXT_MUTED);
    lv_obj_align(rot, LV_ALIGN_RIGHT_MID, -30, 0);

    lv_obj_t *wifi_icon = ui_wifi_status_icon_create(bar);
    lv_obj_align(wifi_icon, LV_ALIGN_RIGHT_MID, -8, 0);
}

void ui_menu_enter(void)
{
    lv_obj_t *screen = lv_screen_active();
    lv_obj_clear_flag(screen, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(screen, lv_color_hex(UI_BG_TOP), 0);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_grad_dir(screen, LV_GRAD_DIR_NONE, 0);

    create_top_strip(screen);

    const ui_module_meta_t *entries[MENU_MAX];
    int count = 0;
    int enabled_count = 0;
    for (int i = 0; i < UI_MODULE_META_COUNT; ++i) {
        if (!SETTINGS_MODULE_ON(ui_active_modules, ui_module_meta[i].mask)) continue;
        menu_pages[count] = ui_module_meta[i].page;
        entries[count] = &ui_module_meta[i];
        ++count;
        ++enabled_count;
    }

    static char mod_tag[16];
    snprintf(mod_tag, sizeof(mod_tag), "%d/%d", enabled_count, UI_MODULE_META_COUNT);
    static ui_module_meta_t modules_entry;
    modules_entry = (ui_module_meta_t){
        0, PAGE_MODULES, _binary_icon_modules_rgb565a8_start, "MODULES", mod_tag, UI_DANGER, 0xFFFFFF,
    };
    menu_pages[count] = PAGE_MODULES;
    entries[count] = &modules_entry;
    ++count;

    const bool portrait = ui_screen_h > ui_screen_w;
    const int cols = portrait ? 2 : (count <= 4 ? (count == 4 ? 2 : count) : 3);
    const int rows = (count + cols - 1) / cols;
    const int gap = 6;
    const int area_x = UI_MARGIN;
    const int area_y = 36;
    const int area_w = ui_screen_w - 2 * UI_MARGIN;
    const int area_h = ui_screen_h - area_y - UI_MARGIN;
    const int tile_w = (area_w - (cols - 1) * gap) / cols;
    const int tile_h = (area_h - (rows - 1) * gap) / rows;

    for (int i = 0; i < count; ++i) {
        const int col = i % cols;
        const int row = i / cols;
        const int x = area_x + col * (tile_w + gap);
        const int y = area_y + row * (tile_h + gap);

        lv_obj_t *tile = lv_button_create(screen);
        lv_obj_set_pos(tile, x, y);
        lv_obj_set_size(tile, tile_w, tile_h);
        ui_panel_style(tile, UI_CARD_RADIUS);
        lv_obj_set_style_pad_all(tile, 0, 0);
        lv_obj_clear_flag(tile, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_style_opa(tile, LV_OPA_70, LV_STATE_PRESSED);
        lv_obj_set_style_transition(tile, &menu_press_transition, LV_STATE_PRESSED);
        lv_obj_set_style_transition(tile, &menu_press_transition, LV_STATE_DEFAULT);
        lv_obj_add_event_cb(tile, menu_event, LV_EVENT_CLICKED, (void *)(intptr_t)i);

        /* Glyph sits inset inside the 66x66 icon blob; offset (-4, -4) aligns it to the tile corner. */
        ui_bind_rgb565a8(&menu_icon_dsc[i], entries[i]->icon_blob, UI_ICON_EDGE, UI_ICON_EDGE);
        lv_obj_t *icon = lv_image_create(tile);
        lv_image_set_src(icon, &menu_icon_dsc[i]);
        lv_obj_set_pos(icon, -4, -4);

        lv_obj_t *badge = ui_label(tile, entries[i]->tag, 12, entries[i]->badge_ink);
        lv_obj_set_style_bg_color(badge, lv_color_hex(entries[i]->color), 0);
        lv_obj_set_style_bg_opa(badge, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(badge, 4, 0);
        lv_obj_set_style_pad_hor(badge, 5, 0);
        lv_obj_set_style_pad_ver(badge, 1, 0);
        lv_obj_align(badge, LV_ALIGN_TOP_RIGHT, -6, 6);

        lv_obj_t *name = ui_label(tile, entries[i]->label, 12, UI_TEXT);
        lv_obj_align(name, LV_ALIGN_BOTTOM_LEFT, 7, -6);

        lv_obj_t *arrow = ui_label(tile, ">", 12, UI_TEXT_MUTED);
        lv_obj_align(arrow, LV_ALIGN_BOTTOM_RIGHT, -7, -6);

        ui_entrance(tile, 20 + i * 35);
    }
}
