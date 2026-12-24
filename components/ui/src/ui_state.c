#include "ui_priv.h"

lv_display_t *ui_display;
board_orient_t ui_orientation = BOARD_ORIENT_LANDSCAPE;
int ui_screen_w = BOARD_LCD_WIDTH;
int ui_screen_h = BOARD_LCD_HEIGHT;
ui_page_t ui_page = PAGE_MENU;
bool ui_auto_rotate = true;
bool ui_accent_cyan;
uint32_t ui_modules = SETTINGS_MODULES_ALL;
uint32_t ui_active_modules;
lv_obj_t *ui_root;
bool ui_rebuild_requested;

const ui_module_meta_t ui_module_meta[UI_MODULE_META_COUNT] = {
    {SETTINGS_MODULE_SETTING, PAGE_HOME, _binary_icon_settings_rgb565a8_start, "SETTING", "CORE", 0xA855F7, 0xFFFFFF},
    {SETTINGS_MODULE_GALLERY, PAGE_GALLERY, _binary_icon_gallery_rgb565a8_start, "GALLERY", "PIC", 0xCCFF00, 0x09090B},
    {SETTINGS_MODULE_VIDEO, PAGE_VIDEO, _binary_icon_video_rgb565a8_start, "VIDEO", "AVI", 0xFF4D00, 0xFFFFFF},
    {SETTINGS_MODULE_AUDIO, PAGE_AUDIO, _binary_icon_audio_rgb565a8_start, "AUDIO", "FLAC", 0x3B82F6, 0xFFFFFF},
    {SETTINGS_MODULE_CAMERA, PAGE_CAMERA, _binary_icon_camera_rgb565a8_start, "CAMERA", "QVGA", 0x10B981, 0xFFFFFF},
};

static const ui_page_ops_t s_page_table[PAGE_COUNT] = {
    [PAGE_MENU] = {.enter = ui_menu_enter},
    [PAGE_HOME] = {.enter = ui_home_enter, .leave_before_clean = ui_home_leave_before_clean},
    [PAGE_GALLERY] = {
        .enter = ui_gallery_enter,
        .leave_before_clean = ui_gallery_leave_before_clean,
        .leave_after_clean = ui_gallery_leave_after_clean,
    },
    [PAGE_AUDIO] = {
        .enter = ui_audio_enter,
        .leave_before_clean = ui_audio_leave_before_clean,
        .leave_after_clean = ui_audio_leave_after_clean,
    },
    [PAGE_CAMERA] = {
        .enter = ui_camera_enter,
        .leave_before_clean = ui_camera_leave_before_clean,
        .leave_after_clean = ui_camera_leave_after_clean,
    },
    [PAGE_WIFI] = {.enter = ui_wifi_enter, .leave_before_clean = ui_wifi_leave_before_clean},
    [PAGE_VIDEO] = {
        .enter = ui_video_enter,
        .leave_before_clean = ui_video_leave_before_clean,
        .leave_after_clean = ui_video_leave_after_clean,
    },
    [PAGE_MODULES] = {.enter = ui_modules_enter, .leave_before_clean = ui_modules_leave_before_clean},
};

const ui_page_ops_t *ui_page_ops(ui_page_t page)
{
    if ((int)page < 0 || page >= PAGE_COUNT) return NULL;
    return &s_page_table[page];
}
