#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "board.h"
#include "lvgl.h"
#include "media.h"
#include "settings_store.h"
#include "ui_video_keys.h"
#include "wifi.h"

typedef enum {
    PAGE_MENU,
    PAGE_HOME,
    PAGE_GALLERY,
    PAGE_AUDIO,
    PAGE_CAMERA = 5,
    PAGE_WIFI,
    PAGE_VIDEO,
    PAGE_MODULES
} ui_page_t;

/* Antigravity OS v2 tokens: Dual Extreme Theme (SOLAR VOID <-> ZERO-G PORCELAIN) */
#define UI_ACCENT          0xFF4D00
#define UI_ACCENT2         (ui_accent_cyan ? 0x2563EB : 0xCCFF00)
#define UI_ACCENT_SOFT     (ui_accent_cyan ? 0xFFE6DC : 0x2B140A)
#define UI_ON_ACCENT_SOFT  (ui_accent_cyan ? 0x9A2E00 : 0xFF8A50)

#define UI_GOOGLE_BLUE     0x3B82F6
#define UI_GOOGLE_RED      0xFF4D00
#define UI_GOOGLE_YELLOW   0xCCFF00
#define UI_GOOGLE_GREEN    0x10B981

#define UI_BG_TOP          (ui_accent_cyan ? 0xF2F2EE : 0x000000)
#define UI_BG_BOTTOM       (ui_accent_cyan ? 0xEAEAE4 : 0x000000)
#define UI_PANEL           (ui_accent_cyan ? 0xFFFFFF : 0x111217)
#define UI_PANEL_DEEP      (ui_accent_cyan ? 0xE5E5DF : 0x1A1C23)
#define UI_SURFACE_TONAL   (ui_accent_cyan ? 0xEAEAE4 : 0x161820)
#define UI_HEADER_BG       (ui_accent_cyan ? 0xEAEAE4 : 0x090A0D)

#define UI_TEXT            (ui_accent_cyan ? 0x09090B : 0xFAFAFA)
#define UI_TEXT_DIM        (ui_accent_cyan ? 0x3F3F46 : 0x9CA3AF)
#define UI_TEXT_MUTED      (ui_accent_cyan ? 0x52525B : 0x8B91A3)
#define UI_INK             (ui_accent_cyan ? 0xFFFFFF : 0x000000)
#define UI_HAIRLINE        (ui_accent_cyan ? 0x18181B : 0x2B2E3B)

#define UI_WARNING         0xFACC15
#define UI_DANGER          0xF43F5E

#define UI_SCRIM_BG        0x090A0D
#define UI_SCRIM_BORDER    0x2B2E3B
#define UI_MENU_FALLBACK   (ui_accent_cyan ? 0xF2F2EE : 0x000000)

#define UI_CARD_RADIUS     10
#define UI_MARGIN          8
#define UI_HEADER_H        38

/* The largest title the media task publishes, and therefore the size of the
   UI-owned copy of it: 320 is MEDIA_MAX_W, 16 is the one cell height the Audio
   line draws at (TITLE_MAX_H in components/media/src/media.c, TEXT_TITLE_LINE_H
   in media_internal.h). Those macros are private to the media task, so the
   numbers are repeated here instead of being exported. */
#define UI_TITLE_BUF_W 320
#define UI_AUDIO_TITLE_BUF_H 16
/* The media refresh timer: 200 ms is enough for the status/progress lines, but
   the Audio marquee republishes a frame about every 42 ms (24 px/s), so the
   Audio page polls at that rhythm and every other page keeps the slow one. */
#define UI_MEDIA_REFRESH_MS 200
#define UI_AUDIO_REFRESH_MS 40
/* The media task decodes a video frame as fast as it can, so a rebind is worth
   painting the moment it happens rather than up to a refresh period later; the Video
   page polls this fast and asks for the repaint (ui_video_paint_requested()). */
#define UI_VIDEO_REFRESH_MS 5

extern ui_page_t ui_page;
extern bool ui_rebuild_requested;
void ui_go_back(void);
extern lv_display_t *ui_display;
extern board_orient_t ui_orientation;
extern int ui_screen_w;
extern int ui_screen_h;
extern bool ui_auto_rotate;
extern bool ui_accent_cyan;
extern bool ui_gallery_zoom;
/* Saved module mask (settings_module_t bits). Disabled blocks are hidden from
 * the menu and skipped by the boot chain after the next restart. */
extern uint32_t ui_modules;
/* Immutable boot mask; edits to ui_modules take effect only after restart. */
extern uint32_t ui_active_modules;
extern lv_obj_t *ui_root;
extern lv_obj_t *ui_gallery_image;
extern lv_obj_t *ui_audio_volume_label;
extern lv_obj_t *ui_audio_volume_slider;
extern lv_obj_t *ui_audio_time_label;
extern lv_obj_t *ui_audio_title_image;
extern lv_obj_t *ui_audio_total_label;
extern lv_obj_t *ui_audio_status_label;
extern lv_obj_t *ui_audio_progress;
extern lv_obj_t *ui_gallery_status;
extern lv_image_dsc_t ui_audio_title_dsc;
extern lv_image_dsc_t ui_gallery_image_dsc;
/* UI-owned Audio title copy (see media_audio_title_copy()). NULL when PSRAM did
   not give it out. One 16 px line wide. */
extern uint16_t *ui_audio_title_buf;
/* A8 mask of the Audio title, same pixel count as ui_audio_title_buf. */
extern uint8_t *ui_audio_title_mask;
extern int ui_gallery_shown_frame;
extern int ui_audio_shown_title;
extern lv_timer_t *ui_home_timer;
extern lv_timer_t *ui_camera_timer;
extern lv_obj_t *ui_home_labels[3];

extern const uint8_t _binary_menu_bg_320x240_rgb565_start[];
extern const uint8_t _binary_menu_bg_320x240_rgb565_end[];
extern const uint8_t _binary_menu_bg_240x320_rgb565_start[];
extern const uint8_t _binary_menu_bg_240x320_rgb565_end[];

extern const uint8_t _binary_school_320x240_rgb565_start[];
extern const uint8_t _binary_school_320x240_rgb565_end[];
extern const uint8_t _binary_school_240x320_rgb565_start[];
extern const uint8_t _binary_school_240x320_rgb565_end[];

/* The six menu icons are one size and one format: 66x66 RGB565A8 blobs made by
   assets/icons/make_icons.py (66*66*2 bytes of colour, then 66*66 bytes of
   alpha). The blob holds a 56 px app tile plus 5 px of room for its baked drop
   shadow. Swapping the art means rerunning that script and keeping this edge
   length in step with it. */
#define UI_ICON_EDGE 66
#define UI_ICON_BYTES (UI_ICON_EDGE * UI_ICON_EDGE * 3)

extern const uint8_t _binary_icon_settings_rgb565a8_start[];
extern const uint8_t _binary_icon_settings_rgb565a8_end[];
extern const uint8_t _binary_icon_gallery_rgb565a8_start[];
extern const uint8_t _binary_icon_gallery_rgb565a8_end[];
extern const uint8_t _binary_icon_video_rgb565a8_start[];
extern const uint8_t _binary_icon_video_rgb565a8_end[];
extern const uint8_t _binary_icon_audio_rgb565a8_start[];
extern const uint8_t _binary_icon_audio_rgb565a8_end[];
extern const uint8_t _binary_icon_camera_rgb565a8_start[];
extern const uint8_t _binary_icon_camera_rgb565a8_end[];
extern const uint8_t _binary_icon_modules_rgb565a8_start[];
extern const uint8_t _binary_icon_modules_rgb565a8_end[];

/* size picks a Montserrat font bucket: 12, 14, 16, 20, or 32. */
const lv_font_t *ui_font(uint32_t size);
lv_obj_t *ui_label(lv_obj_t *parent, const char *text, uint32_t size, uint32_t color);
void ui_single_line_dot(lv_obj_t *label, int width);
lv_obj_t *ui_button(lv_obj_t *parent, const char *text, int width, int height);
/* Solid accent fill for the main action. */
lv_obj_t *ui_button_primary(lv_obj_t *parent, const char *text, int width, int height);
/* Material 3 elevated card: white surface, 12 px radius, 1 px hairline. */
lv_obj_t *ui_card(lv_obj_t *parent, int width, int height);
lv_obj_t *ui_scroll_body(lv_obj_t *parent, int pad_bottom);
void ui_pill_overlay(lv_obj_t *obj, lv_opa_t bg_opa, int32_t radius, int32_t pad_hor, int32_t pad_ver);
void ui_google_dots(lv_obj_t *parent, int dot_size, int step, lv_align_t align, int x_ofs, int y_ofs);
lv_obj_t *ui_pill_bar(lv_obj_t *parent, int width, int height);
/* Sets the text only when it differs from what the label already shows. */
void ui_set_text(lv_obj_t *label, const char *text);
void ui_page_header(const char *title);
/* Thin horizontal rule used as editorial divider. */
lv_obj_t *ui_hairline(lv_obj_t *parent, int width);
/* One-shot entrance motion: fade in after `delay` ms. */
void ui_entrance(lv_obj_t *obj, int delay);
void ui_bind_rgb565(lv_image_dsc_t *desc, const uint16_t *pixels, int width, int height);
/* Binds a make_icons.py blob: the RGB565 colour plane at stride width*2 followed
   by the alpha plane at stride width, which is the order LVGL reads RGB565A8 in. */
void ui_bind_rgb565a8(lv_image_dsc_t *desc, const uint8_t *blob, int width, int height);
/* Material 3 switch: track with 1 px outline, accent checked fill, white knob. */
void ui_switch_style(lv_obj_t *sw);

void ui_keys_tick(void);
void ui_create_menu(void);
void ui_create_home(void);
void ui_create_modules(void);
void ui_create_gallery(void);
void ui_gallery_apply_scale(void);
void ui_gallery_show_placeholder(void);
/* While a delete confirm or a rejected delete is on screen, the status line
   belongs to that message. *text is a stable literal. */
bool ui_gallery_status_override(const char **text);
void ui_create_audio(void);
void ui_create_camera(void);
void ui_create_video(void);
/* True once per frame the Video page has just rebound, and clears it. The shell
   paints the display right after lv_timer_handler() so a fresh frame does not wait
   out LV_DEF_REFR_PERIOD (33 ms) on top of the poll period. */
bool ui_video_paint_requested(void);
/* Create dispatch for inner pages (incl. PAGE_CAMERA). */
void ui_create_for_page(ui_page_t page);
void ui_camera_toggle_review(void);
void ui_camera_cycle_fit(void);
void ui_camera_toggle_mirror(void);
void ui_camera_toggle_flip(void);
void ui_camera_toggle_rotate(void);
void ui_show_page(void);
void ui_refresh_media(lv_timer_t *timer);

void ui_create_wifi(void);
lv_obj_t *ui_wifi_status_icon_create(lv_obj_t *parent);
bool ui_wifi_back(void);
void ui_wifi_key_next(void);
void ui_wifi_key_prev(void);
void ui_wifi_key_confirm(void);

void ui_camera_release_resources(void);
