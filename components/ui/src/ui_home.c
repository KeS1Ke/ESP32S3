#include "ui_priv.h"
#include "voice_control.h"
#include "remote_control.h"

#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "s3media_menu";
static lv_timer_t *s_home_timer;
static lv_obj_t *s_home_labels[3];
static lv_obj_t *s_voice_btn;
static lv_obj_t *s_voice_title;
static lv_obj_t *s_voice_label;
static lv_obj_t *s_remote_btn;
static lv_obj_t *s_remote_title;
static lv_obj_t *s_remote_label;
static lv_obj_t *s_remote_card;
static lv_obj_t *s_remote_addr_label;
static lv_obj_t *s_remote_pin_label;
static lv_obj_t *s_remote_qr;
static lv_obj_t *s_sram_bar;
static lv_obj_t *s_psram_bar;
static bool s_remote_scan_mode;
static char s_remote_qr_address[48];
static bool s_voice_enabled_cache;
static bool s_remote_enabled_cache;

static void style_bento_toggle(lv_obj_t *btn, lv_obj_t *title, lv_obj_t *sub,
                               bool active, uint32_t active_bg, uint32_t active_ink, bool disabled)
{
    if (!btn) return;
    const uint32_t bg = active ? active_bg : UI_PANEL;
    const uint32_t ink = active ? active_ink : UI_TEXT;
    const uint32_t sub_ink = active ? active_ink : UI_TEXT_MUTED;
    lv_obj_set_style_bg_color(btn, lv_color_hex(bg), 0);
    lv_obj_set_style_border_color(btn, lv_color_hex(active ? active_bg : UI_HAIRLINE), 0);
    lv_obj_set_style_opa(btn, disabled ? LV_OPA_50 : LV_OPA_COVER, 0);
    if (disabled) lv_obj_add_state(btn, LV_STATE_DISABLED);
    else lv_obj_remove_state(btn, LV_STATE_DISABLED);
    if (title) lv_obj_set_style_text_color(title, lv_color_hex(ink), 0);
    if (sub) lv_obj_set_style_text_color(sub, lv_color_hex(sub_ink), 0);
}

static void home_refresh(lv_timer_t *timer)
{
    (void)timer;
    if (ui_page != PAGE_HOME) return;

    voice_status_t voice;
    voice_control_status(&voice);
    const bool media_module = SETTINGS_MODULE_ON(ui_active_modules, SETTINGS_MODULES_MEDIA);
    const bool audio_module = SETTINGS_MODULE_ON(ui_active_modules, SETTINGS_MODULE_AUDIO);
    s_voice_enabled_cache = voice.enabled && audio_module;

    if (!audio_module) ui_set_text(s_voice_label, "Needs Audio module");
    else ui_set_text(s_voice_label, voice.error == ESP_ERR_NO_MEM ? "Low memory"
                                                                  : voice_control_state_text(voice.state));
    style_bento_toggle(s_voice_btn, s_voice_title, s_voice_label, s_voice_enabled_cache, UI_ACCENT2,
                       ui_accent_cyan ? 0xFFFFFF : 0x000000, !audio_module);

    remote_status_t remote;
    remote_control_status(&remote);
    s_remote_enabled_cache = remote.enabled;

    const bool remote_ready = remote.enabled && remote.running &&
                              remote.error == ESP_OK && remote.address[0] != '\0';
    char tile_detail[48];
    if (remote.error == ESP_ERR_NO_MEM) snprintf(tile_detail, sizeof(tile_detail), "Low memory");
    else if (remote.error != ESP_OK) snprintf(tile_detail, sizeof(tile_detail), "Remote error");
    else if (!remote.enabled) snprintf(tile_detail, sizeof(tile_detail), "%s",
                                       remote.running ? "Stopping..." : "Port 8080 idle");
    else if (!remote.running) snprintf(tile_detail, sizeof(tile_detail), "Starting...");
    else if (!remote.address[0]) snprintf(tile_detail, sizeof(tile_detail), "Need Wi-Fi");
    else if (remote.paired) snprintf(tile_detail, sizeof(tile_detail), "Paired");
    else snprintf(tile_detail, sizeof(tile_detail), "PIN: %s", remote.pin);
    ui_set_text(s_remote_label, tile_detail);
    style_bento_toggle(s_remote_btn, s_remote_title, s_remote_label, remote.enabled, 0x3B82F6, 0xFFFFFF, false);

    /* Full-width card shows both the complete URL and 6-digit PIN without clipping
     * in both landscape (320x240) and portrait (240x320). */
    if (s_remote_card && s_remote_addr_label && s_remote_pin_label) {
        if (remote_ready) {
            char pin_line[48];
            if (remote.paired) snprintf(pin_line, sizeof(pin_line), "Status: Paired");
            else snprintf(pin_line, sizeof(pin_line), "PIN: %s", remote.pin);
            ui_set_text(s_remote_addr_label, remote.address);
            ui_set_text(s_remote_pin_label, pin_line);
            lv_obj_set_style_text_color(s_remote_pin_label,
                                        lv_color_hex(remote.paired ? UI_ACCENT2 : UI_ACCENT), 0);
            lv_obj_remove_flag(s_remote_card, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(s_remote_card, LV_OBJ_FLAG_HIDDEN);
        }
    }

    if (s_remote_qr) {
        if (!remote_ready) {
            lv_obj_add_flag(lv_obj_get_parent(s_remote_qr), LV_OBJ_FLAG_HIDDEN);
            s_remote_qr_address[0] = 0;
        } else if (strcmp(s_remote_qr_address, remote.address) != 0) {
            if (lv_qrcode_update(s_remote_qr, remote.address, strlen(remote.address)) == LV_RESULT_OK) {
                snprintf(s_remote_qr_address, sizeof(s_remote_qr_address), "%s", remote.address);
                lv_obj_remove_flag(lv_obj_get_parent(s_remote_qr), LV_OBJ_FLAG_HIDDEN);
            } else {
                lv_obj_add_flag(lv_obj_get_parent(s_remote_qr), LV_OBJ_FLAG_HIDDEN);
                ui_set_text(s_remote_label, "QR err - see URL");
            }
        }
    }

    char text[3][48];
    const uint64_t uptime = (uint64_t)esp_timer_get_time() / 1000000ULL;
    char summary[24];
    if (media_module) media_sd_summary(summary, sizeof(summary));
    else snprintf(summary, sizeof(summary), "off");
    snprintf(text[0], sizeof(text[0]), "%s", board_accel_ready() ? "SC7A20H OK" : "Offline");
    snprintf(text[1], sizeof(text[1]), "%llum %02llus",
             (unsigned long long)(uptime / 60), (unsigned long long)(uptime % 60));
    snprintf(text[2], sizeof(text[2]), "SD %s", summary);
    for (int i = 0; i < 3; ++i) {
        if (s_home_labels[i]) ui_set_text(s_home_labels[i], text[i]);
    }

    if (s_sram_bar) {
        size_t free_in = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        size_t tot_in = heap_caps_get_total_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        int pct = tot_in ? (int)(free_in * 100 / tot_in) : 0;
        lv_bar_set_value(s_sram_bar, pct, LV_ANIM_OFF);
    }
    if (s_psram_bar) {
        size_t free_ps = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
        size_t tot_ps = heap_caps_get_total_size(MALLOC_CAP_SPIRAM);
        int pct = tot_ps ? (int)(free_ps * 100 / tot_ps) : 0;
        lv_bar_set_value(s_psram_bar, pct, LV_ANIM_OFF);
    }
}

static void rotate_tile_event(lv_event_t *event)
{
    if (lv_event_get_code(event) != LV_EVENT_CLICKED) return;
    if (!board_accel_ready()) return;
    ui_auto_rotate = !ui_auto_rotate;
    ESP_LOGI(TAG, "Auto rotate %s", ui_auto_rotate ? "enabled" : "disabled");
    ui_rebuild_requested = true;
}

static void accent_event(lv_event_t *event)
{
    if (lv_event_get_code(event) != LV_EVENT_CLICKED) return;
    ui_accent_cyan = !ui_accent_cyan;
    ESP_LOGI(TAG, "Theme changed to %s", ui_accent_cyan ? "porcelain" : "solar_void");
    ui_rebuild_requested = true;
}

static void voice_event(lv_event_t *event)
{
    if (lv_event_get_code(event) != LV_EVENT_CLICKED) return;
    if (!SETTINGS_MODULE_ON(ui_active_modules, SETTINGS_MODULE_AUDIO)) return;
    (void)voice_control_enable(!s_voice_enabled_cache);
    home_refresh(NULL);
}

static void remote_event(lv_event_t *event)
{
    if (lv_event_get_code(event) != LV_EVENT_CLICKED) return;
    (void)remote_control_enable(!s_remote_enabled_cache);
    home_refresh(NULL);
}

static void wifi_event(lv_event_t *event)
{
    if (lv_event_get_code(event) != LV_EVENT_CLICKED) return;
    ui_page = PAGE_WIFI;
    ui_rebuild_requested = true;
}

static void remote_scan_event(lv_event_t *event)
{
    (void)event;
    s_remote_scan_mode = !s_remote_scan_mode;
    ui_rebuild_requested = true;
}

static lv_obj_t *make_bento_tile(lv_obj_t *parent, int w, int h, const char *kicker, const char *val,
                                 lv_obj_t **out_title, lv_obj_t **out_sub)
{
    lv_obj_t *btn = lv_button_create(parent);
    lv_obj_set_size(btn, w, h);
    ui_panel_style(btn, UI_CARD_RADIUS);
    lv_obj_set_style_pad_hor(btn, 8, 0);
    lv_obj_set_style_pad_ver(btn, 6, 0);
    lv_obj_clear_flag(btn, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *top = ui_label(btn, kicker, 12, UI_TEXT);
    lv_obj_align(top, LV_ALIGN_TOP_LEFT, 0, 0);

    lv_obj_t *sub = ui_label(btn, val, 12, UI_TEXT_MUTED);
    ui_single_line_dot(sub, w - 18);
    lv_obj_align(sub, LV_ALIGN_BOTTOM_LEFT, 0, 0);
    if (out_title) *out_title = top;
    if (out_sub) *out_sub = sub;
    return btn;
}

void ui_home_leave_before_clean(bool switching)
{
    (void)switching;
    if (s_home_timer) {
        lv_timer_delete(s_home_timer);
        s_home_timer = NULL;
    }
    memset(s_home_labels, 0, sizeof(s_home_labels));
    s_voice_btn = s_voice_title = s_voice_label = NULL;
    s_remote_btn = s_remote_title = s_remote_label = NULL;
    s_remote_card = s_remote_addr_label = s_remote_pin_label = NULL;
    s_remote_qr = NULL;
    s_sram_bar = s_psram_bar = NULL;
    s_remote_qr_address[0] = 0;
}

void ui_home_enter(void)
{
    ui_page_header("CONTROL DECK");

    const int content_w = ui_screen_w - 2 * UI_MARGIN;
    const int inner_w = content_w - 18;
    const bool sensor = board_accel_ready();

    lv_obj_t *body = ui_scroll_body(ui_root, 10);
    lv_obj_set_style_pad_top(body, 6, 0);
    lv_obj_set_style_pad_row(body, 6, 0);

    /* 1. Telemetry Card with live SRAM/PSRAM bars */
    lv_obj_t *stat_card = ui_card(body, content_w, LV_SIZE_CONTENT);
    lv_obj_set_style_pad_hor(stat_card, 8, 0);
    lv_obj_set_style_pad_ver(stat_card, 6, 0);
    lv_obj_set_flex_flow(stat_card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(stat_card, 4, 0);

    const char *keys[3] = {"SENSOR", "UPTIME", "STORAGE"};
    for (int i = 0; i < 3; ++i) {
        lv_obj_t *row = lv_obj_create(stat_card);
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, inner_w, 16);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);

        lv_obj_t *k = ui_label(row, keys[i], 12, UI_TEXT_MUTED);
        lv_obj_align(k, LV_ALIGN_LEFT_MID, 0, 0);

        s_home_labels[i] = ui_label(row, "...", 12, UI_TEXT);
        ui_single_line_dot(s_home_labels[i], inner_w - 72);
        lv_obj_set_style_text_align(s_home_labels[i], LV_TEXT_ALIGN_RIGHT, 0);
        lv_obj_align(s_home_labels[i], LV_ALIGN_RIGHT_MID, 0, 0);
    }

    lv_obj_t *mem_row = lv_obj_create(stat_card);
    lv_obj_remove_style_all(mem_row);
    lv_obj_set_size(mem_row, inner_w, 22);
    lv_obj_clear_flag(mem_row, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    const int bar_w = (inner_w - 8) / 2;

    lv_obj_t *sram_lbl = ui_label(mem_row, "SRAM", 12, UI_TEXT_DIM);
    lv_obj_set_pos(sram_lbl, 0, 0);
    s_sram_bar = ui_pill_bar(mem_row, bar_w, 5);
    lv_obj_set_pos(s_sram_bar, 0, 16);

    lv_obj_t *psram_lbl = ui_label(mem_row, "PSRAM", 12, UI_TEXT_DIM);
    lv_obj_set_pos(psram_lbl, bar_w + 8, 0);
    s_psram_bar = ui_pill_bar(mem_row, bar_w, 5);
    lv_obj_set_style_bg_color(s_psram_bar, lv_color_hex(UI_ACCENT2), LV_PART_INDICATOR);
    lv_obj_set_pos(s_psram_bar, bar_w + 8, 16);

    /* 2. 2x2 Bento Action Grid */
    lv_obj_t *grid = lv_obj_create(body);
    lv_obj_remove_style_all(grid);
    lv_obj_set_size(grid, content_w, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(grid, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_row(grid, 6, 0);
    lv_obj_set_style_pad_column(grid, 6, 0);
    lv_obj_clear_flag(grid, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);

    const int tile_w = (content_w - 6) / 2;
    const int tile_h = 46;

    lv_obj_t *rot_title = NULL;
    lv_obj_t *rot_sub = NULL;
    lv_obj_t *rot_btn = make_bento_tile(grid, tile_w, tile_h, "ROTATE",
                                        sensor ? (ui_auto_rotate ? "AUTO ON" : "LOCKED") : "OFFLINE",
                                        &rot_title, &rot_sub);
    style_bento_toggle(rot_btn, rot_title, rot_sub, sensor && ui_auto_rotate,
                       UI_ACCENT, UI_INK, !sensor);
    lv_obj_add_event_cb(rot_btn, rotate_tile_event, LV_EVENT_CLICKED, NULL);

    lv_obj_t *acc_btn = make_bento_tile(grid, tile_w, tile_h, "PALETTE",
                                        ui_accent_cyan ? "PORCELAIN" : "SOLAR VOID", NULL, NULL);
    lv_obj_add_event_cb(acc_btn, accent_event, LV_EVENT_CLICKED, NULL);

    s_voice_btn = make_bento_tile(grid, tile_w, tile_h, "VOICE", "Mic off",
                                  &s_voice_title, &s_voice_label);
    lv_obj_add_event_cb(s_voice_btn, voice_event, LV_EVENT_CLICKED, NULL);

    s_remote_btn = make_bento_tile(grid, tile_w, tile_h, "HTTP :8080", "Remote off",
                                   &s_remote_title, &s_remote_label);
    lv_obj_add_event_cb(s_remote_btn, remote_event, LV_EVENT_CLICKED, NULL);

    /* 3. Full-width Phone Remote URL & Pairing PIN Card (visible while HTTP server is up) */
    s_remote_card = ui_card(body, content_w, LV_SIZE_CONTENT);
    lv_obj_set_style_pad_hor(s_remote_card, 8, 0);
    lv_obj_set_style_pad_ver(s_remote_card, 6, 0);
    lv_obj_set_flex_flow(s_remote_card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(s_remote_card, 3, 0);
    lv_obj_add_flag(s_remote_card, LV_OBJ_FLAG_HIDDEN);

    s_remote_addr_label = ui_label(s_remote_card, "", 12, UI_TEXT);
    lv_obj_set_width(s_remote_addr_label, inner_w);
    lv_label_set_long_mode(s_remote_addr_label, LV_LABEL_LONG_WRAP);

    s_remote_pin_label = ui_label(s_remote_card, "", 14, UI_ACCENT);
    lv_obj_set_width(s_remote_pin_label, inner_w);
    lv_label_set_long_mode(s_remote_pin_label, LV_LABEL_LONG_WRAP);

    /* 4. Phone QR & Wi-Fi Link */
    lv_obj_t *scan = ui_button(body, s_remote_scan_mode ? "Hide QR" : "Scan QR", content_w, 30);
    lv_obj_add_event_cb(scan, remote_scan_event, LV_EVENT_CLICKED, NULL);

    if (s_remote_scan_mode) {
        lv_obj_t *qr_panel = lv_obj_create(body);
        lv_obj_remove_style_all(qr_panel);
        lv_obj_set_size(qr_panel, 168, 168);
        lv_obj_set_style_radius(qr_panel, UI_CARD_RADIUS, 0);
        lv_obj_set_style_bg_color(qr_panel, lv_color_white(), 0);
        lv_obj_set_style_bg_opa(qr_panel, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(qr_panel, 2, 0);
        lv_obj_set_style_border_color(qr_panel, lv_color_hex(UI_ACCENT), 0);
        lv_obj_set_style_border_opa(qr_panel, LV_OPA_COVER, 0);
        lv_obj_clear_flag(qr_panel, LV_OBJ_FLAG_SCROLLABLE);
        s_remote_qr = lv_qrcode_create(qr_panel);
        lv_qrcode_set_size(s_remote_qr, 128);
        lv_qrcode_set_dark_color(s_remote_qr, lv_color_black());
        lv_qrcode_set_light_color(s_remote_qr, lv_color_white());
        lv_obj_center(s_remote_qr);
        lv_obj_add_flag(qr_panel, LV_OBJ_FLAG_HIDDEN);
    }

    lv_obj_t *wifi = ui_button_primary(body, "WI-FI LINK >", content_w, 34);
    lv_obj_add_event_cb(wifi, wifi_event, LV_EVENT_CLICKED, NULL);

    lv_obj_t *device = ui_label(body, "ESP32-S3 // AG-OS v2", 12, UI_TEXT_MUTED);
    ui_entrance(stat_card, 20);
    ui_entrance(grid, 45);
    ui_entrance(device, 80);

    home_refresh(NULL);
    if (s_remote_qr && !lv_obj_has_flag(lv_obj_get_parent(s_remote_qr), LV_OBJ_FLAG_HIDDEN))
        lv_obj_scroll_to_view_recursive(lv_obj_get_parent(s_remote_qr), LV_ANIM_OFF);
    s_home_timer = lv_timer_create(home_refresh, 1000, NULL);
    if (!s_home_timer) ESP_LOGW(TAG, "home refresh timer not created");
}
