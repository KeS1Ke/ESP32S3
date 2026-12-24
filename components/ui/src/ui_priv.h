#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "board.h"
#include "lvgl.h"
#include "media.h"
#include "settings_store.h"
#include "ui_video_keys.h"
#include "wifi.h"

/* UI architecture overview:
 *   Boot: app_main() -> ui_start() -> ui_show_page() builds the first page.
 *   Runtime: ui_start() then starts lvgl_task(), which owns all widget updates.
 *   Pages: each page lives in its own ui_<name>.c file and registers
 *          enter / leave_before_clean / leave_after_clean hooks in ui_state.c.
 *   Callbacks request a rebuild via ui_rebuild_requested = true.
 */

typedef enum {
    PAGE_MENU = 0,
    PAGE_HOME,
    PAGE_GALLERY,
    PAGE_AUDIO,
    PAGE_CAMERA,
    PAGE_WIFI,
    PAGE_VIDEO,
    PAGE_MODULES,
    PAGE_COUNT
} ui_page_t;

/* Antigravity OS v2 tokens: Dual Theme (SOLAR VOID dark <-> ZERO-G PORCELAIN light) */
#define UI_ACCENT          0xFF4D00
#define UI_ACCENT2         (ui_accent_cyan ? 0x2563EB : 0xCCFF00)
#define UI_ACCENT_SOFT     (ui_accent_cyan ? 0xFFE6DC : 0x2B140A)
#define UI_ON_ACCENT_SOFT  (ui_accent_cyan ? 0x9A2E00 : 0xFF8A50)

#define UI_BG_TOP          (ui_accent_cyan ? 0xF2F2EE : 0x000000)
#define UI_BG_BOTTOM       (ui_accent_cyan ? 0xEAEAE4 : 0x000000)
#define UI_PANEL           (ui_accent_cyan ? 0xFFFFFF : 0x111217)
#define UI_PANEL_DEEP      (ui_accent_cyan ? 0xE5E5DF : 0x1A1C23)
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

#define UI_CARD_RADIUS     10
#define UI_MARGIN          8
#define UI_HEADER_H        38

/* The largest title the media task publishes, and therefore the size of the
   UI-owned copy of it: 320 is MEDIA_MAX_W, 16 is the one cell height the Audio
   line draws at (TITLE_MAX_H in components/media/src/media_title.c,
   TEXT_TITLE_LINE_H in media_internal.h). */
#define UI_TITLE_BUF_W 320
#define UI_AUDIO_TITLE_BUF_H 16
/* Refresh cadences owned by each page's timer: Gallery polls at 200 ms for
   decode progress/status, Audio polls at 40 ms for the 24 px/s title marquee,
   and Video polls at 5 ms for frame-buffer handshakes. */
#define UI_MEDIA_REFRESH_MS 200
#define UI_AUDIO_REFRESH_MS 40
#define UI_VIDEO_REFRESH_MS 5

/* Shell-level shared state (page-private widgets/timers live as static in each page). */
extern ui_page_t ui_page;
extern bool ui_rebuild_requested;
extern lv_display_t *ui_display;
extern board_orient_t ui_orientation;
extern int ui_screen_w;
extern int ui_screen_h;
extern bool ui_auto_rotate;
extern bool ui_accent_cyan;
/* Saved module mask (settings_module_t bits). Disabled blocks are hidden from
 * the menu and skipped by the boot chain after the next restart. */
extern uint32_t ui_modules;
/* Immutable boot mask; edits to ui_modules take effect only after restart. */
extern uint32_t ui_active_modules;
extern lv_obj_t *ui_root;

extern const uint8_t _binary_school_320x240_rgb565_start[];
extern const uint8_t _binary_school_320x240_rgb565_end[];
extern const uint8_t _binary_school_240x320_rgb565_start[];
extern const uint8_t _binary_school_240x320_rgb565_end[];

/* The six menu icons are one size and one format: 66x66 RGB565A8 blobs made by
   assets/icons/make_icons.py (66*66*2 bytes of colour, then 66*66 bytes of
   alpha). Swapping the art means rerunning that script and keeping this edge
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

/* Shared metadata for the 5 toggleable desktop modules (used by Menu & Modules). */
typedef struct {
    uint32_t mask;
    ui_page_t page;
    const uint8_t *icon_blob;
    const char *label;
    const char *tag;
    uint32_t color;
    uint32_t badge_ink;
} ui_module_meta_t;

#define UI_MODULE_META_COUNT 5
extern const ui_module_meta_t ui_module_meta[UI_MODULE_META_COUNT];

/* Uniform page lifecycle hooks executed by ui_show_page() on every transition/rebuild. */
typedef struct {
    void (*enter)(void);
    /* Runs before lv_obj_clean(): delete page timers, clear widget pointers, wipe sensitive text. */
    void (*leave_before_clean)(bool switching);
    /* Runs after lv_obj_clean(): drop LVGL image caches and release PSRAM buffers. */
    void (*leave_after_clean)(bool switching);
} ui_page_ops_t;

const ui_page_ops_t *ui_page_ops(ui_page_t page);

/* Widget builders (ui_widgets.c). */
/* size picks a Montserrat font bucket: 12, 14, 16, 20, or 32. */
const lv_font_t *ui_font(uint32_t size);
lv_obj_t *ui_label(lv_obj_t *parent, const char *text, uint32_t size, uint32_t color);
void ui_single_line_dot(lv_obj_t *label, int width);
lv_obj_t *ui_button(lv_obj_t *parent, const char *text, int width, int height);
/* Solid accent fill for the main action. */
lv_obj_t *ui_button_primary(lv_obj_t *parent, const char *text, int width, int height);
/* Apply the shared flat panel surface (UI_PANEL fill, 1 px hairline, no shadow/outline). */
void ui_panel_style(lv_obj_t *obj, int32_t radius);
/* Themed surface card: UI_PANEL fill, UI_CARD_RADIUS (10 px), 1 px hairline, 10 px pad. */
lv_obj_t *ui_card(lv_obj_t *parent, int width, int height);
lv_obj_t *ui_scroll_body(lv_obj_t *parent, int pad_bottom);
void ui_pill_overlay(lv_obj_t *obj, lv_opa_t bg_opa, int32_t radius, int32_t pad_hor, int32_t pad_ver);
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
/* Themed toggle switch used by the Wi-Fi enable control. */
void ui_switch_style(lv_obj_t *sw);

/* Shell navigation. */
void ui_go_back(void);
void ui_show_page(void);

/* Page entry / leave hooks and page-specific key handlers. */
void ui_menu_enter(void);

void ui_home_enter(void);
void ui_home_leave_before_clean(bool switching);

void ui_modules_enter(void);
void ui_modules_leave_before_clean(bool switching);

void ui_gallery_enter(void);
void ui_gallery_leave_before_clean(bool switching);
void ui_gallery_leave_after_clean(bool switching);
void ui_gallery_key_short(board_key_t key);
bool ui_gallery_key_long(board_key_t key);

void ui_audio_enter(void);
void ui_audio_leave_before_clean(bool switching);
void ui_audio_leave_after_clean(bool switching);

void ui_camera_enter(void);
void ui_camera_leave_before_clean(bool switching);
void ui_camera_leave_after_clean(bool switching);
void ui_camera_toggle_review(void);
void ui_camera_cycle_fit(void);
void ui_camera_toggle_mirror(void);
void ui_camera_toggle_flip(void);
void ui_camera_toggle_rotate(void);

void ui_video_enter(void);
void ui_video_leave_before_clean(bool switching);
void ui_video_leave_after_clean(bool switching);
/* True once per frame the Video page has just rebound, and clears it. The shell
   paints the display right after lv_timer_handler() so a fresh frame does not wait
   out LV_DEF_REFR_PERIOD (33 ms) on top of the poll period. */
bool ui_video_paint_requested(void);

void ui_wifi_enter(void);
void ui_wifi_leave_before_clean(bool switching);
lv_obj_t *ui_wifi_status_icon_create(lv_obj_t *parent);
bool ui_wifi_back(void);
void ui_wifi_key_next(void);
void ui_wifi_key_prev(void);
void ui_wifi_key_confirm(void);
