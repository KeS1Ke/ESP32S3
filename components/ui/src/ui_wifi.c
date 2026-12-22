#include <string.h>
#include <stdio.h>

#include "ui_priv.h"
#include "wifi.h"


/* status.ip is network byte order (esp_ip4_addr_t.addr): first octet in the
 * low byte. Same extraction as esp_netif's IP2STR, local so the sim builds. */
#ifndef IP2STR
#define IP2STR(ipaddr) ((int)((ipaddr) & 0xff)), ((int)(((ipaddr) >> 8) & 0xff)), \
                       ((int)(((ipaddr) >> 16) & 0xff)), ((int)(((ipaddr) >> 24) & 0xff))
#define UI_WIFI_IP_U32(ip) (ip)
#else
#define UI_WIFI_IP_U32(ip) (&(esp_ip4_addr_t){ .addr = (ip) })
#endif

#define WIFI_POLL_MS 250


static lv_obj_t *s_switch, *s_status, *s_forget;
static lv_timer_t *s_timer;

static const char *state_text(const wifi_status_t *st)
{
    switch (st->state) {
    case WIFI_ST_OFF: return "Off";
    case WIFI_ST_IDLE: return "Not connected";
    case WIFI_ST_SCANNING: return "Scanning...";
    case WIFI_ST_CONNECTING: return "Connecting...";
    case WIFI_ST_CONNECTED: return "Connected";
    case WIFI_ST_FAILED: return "Connection failed";
    }
    return "";
}

/* 0 = no signal, 1..3 bars. */
static int rssi_bars(int8_t rssi)
{
    if (rssi >= -60) return 3;
    if (rssi >= -72) return 2;
    return 1;
}

/* ------------------------------------------------------------------ */
/* Status-bar glyph: three code-drawn bars (no font/asset dependency).  */
/* ------------------------------------------------------------------ */
typedef struct { lv_obj_t *bars[3]; lv_obj_t *slash; lv_timer_t *timer; uint32_t seq; int blink; } sb_icon_t;

static void sb_paint(sb_icon_t *ic)
{
    wifi_status_t st;
    wifi_get_status(&st);
    int lit = 0;
    bool off = st.state == WIFI_ST_OFF || st.state == WIFI_ST_IDLE || st.state == WIFI_ST_FAILED;
    if (st.state == WIFI_ST_CONNECTED) lit = rssi_bars(st.rssi);
    else if (st.state == WIFI_ST_CONNECTING || st.state == WIFI_ST_SCANNING) lit = 1 + (ic->blink++ % 3);
    const uint32_t lit_color = st.state == WIFI_ST_CONNECTED ? UI_ACCENT : UI_TEXT;
    for (int i = 0; i < 3; i++) {
        lv_obj_set_style_bg_color(ic->bars[i], lv_color_hex(i < lit ? lit_color : 0x9AA0A6), 0);
    }
    if (off) {
        lv_obj_set_style_bg_color(ic->slash,
                                  lv_color_hex(st.state == WIFI_ST_IDLE ? UI_TEXT_MUTED : UI_DANGER), 0);
        lv_obj_clear_flag(ic->slash, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(ic->slash, LV_OBJ_FLAG_HIDDEN);
    }
}

static void sb_tick(lv_timer_t *t)
{
    sb_icon_t *ic = lv_timer_get_user_data(t);
    wifi_status_t st;
    wifi_get_status(&st);
    uint32_t seq = wifi_status_seq();
    bool anim = st.state == WIFI_ST_CONNECTING || st.state == WIFI_ST_SCANNING;
    if (seq == ic->seq && !anim) return;
    ic->seq = seq;
    sb_paint(ic);
}

static void sb_delete(lv_event_t *e)
{
    sb_icon_t *ic = lv_event_get_user_data(e);
    if (ic->timer) lv_timer_delete(ic->timer);
    lv_free(ic);
}

lv_obj_t *ui_wifi_status_icon_create(lv_obj_t *parent)
{
    lv_obj_t *box = lv_obj_create(parent);
    lv_obj_remove_style_all(box);
    lv_obj_set_size(box, 18, 14);
    lv_obj_clear_flag(box, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    sb_icon_t *ic = lv_malloc(sizeof(*ic));
    memset(ic, 0, sizeof(*ic));
    ic->seq = UINT32_MAX;
    for (int i = 0; i < 3; i++) {
        lv_obj_t *b = lv_obj_create(box);
        lv_obj_remove_style_all(b);
        lv_obj_set_size(b, 4, 5 + i * 4);
        lv_obj_align(b, LV_ALIGN_BOTTOM_LEFT, i * 6, 0);
        lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(b, 1, 0);
        ic->bars[i] = b;
    }
    ic->slash = lv_obj_create(box);
    lv_obj_remove_style_all(ic->slash);
    lv_obj_set_size(ic->slash, 22, 2);
    lv_obj_center(ic->slash);
    lv_obj_set_style_transform_rotation(ic->slash, -450, 0);
    lv_obj_set_style_transform_pivot_x(ic->slash, 11, 0);
    lv_obj_set_style_transform_pivot_y(ic->slash, 1, 0);
    lv_obj_set_style_bg_color(ic->slash, lv_color_hex(UI_DANGER), 0);
    lv_obj_set_style_bg_opa(ic->slash, LV_OPA_COVER, 0);
    sb_paint(ic);
    ic->timer = lv_timer_create(sb_tick, 400, ic);
    lv_obj_add_event_cb(box, sb_delete, LV_EVENT_DELETE, ic);
    return box;
}

/* Device-only network selection and password editor. All widgets and timers
   run on LVGL; radio/NVS operations run on wifi_control. */
#define UI_AP_MAX 24
static lv_obj_t *s_list, *s_scan, *s_hint, *s_editor, *s_password, *s_keyboard, *s_editor_title;
static lv_obj_t *s_rows[UI_AP_MAX];
static wifi_ap_t s_aps[UI_AP_MAX];
static wifi_ap_t s_selected;
static int s_count, s_sel;
static bool s_scan_pending, s_auto_scan;
static uint32_t s_scan_seq, s_request_seq;

static void editor_close(void)
{
    if (!s_editor) return;
    lv_keyboard_set_textarea(s_keyboard, NULL);
    lv_textarea_set_text(s_password, "");
    lv_obj_delete(s_editor);
    s_editor = s_password = s_keyboard = s_editor_title = NULL;
    memset(&s_selected, 0, sizeof(s_selected));
}

bool ui_wifi_back(void)
{
    if (!s_editor) return false;
    editor_close();
    return true;
}

static void connect_selected(void)
{
    const char *pass = lv_textarea_get_text(s_password);
    size_t n = strlen(pass);
    if (s_selected.secure && (n < WIFI_PASSWORD_MIN_BYTES || n > WIFI_PASSWORD_MAX_BYTES)) {
        char detail[32];
        snprintf(detail, sizeof(detail), "Password: %d-%d chars",
                 WIFI_PASSWORD_MIN_BYTES, WIFI_PASSWORD_MAX_BYTES);
        ui_set_text(s_editor_title, detail);
        return;
    }
    esp_err_t err = wifi_request_connect(s_selected.ssid, pass);
    if (err != ESP_OK) {
        ui_set_text(s_editor_title, "Device busy. Please retry.");
        return;
    }
    editor_close();
    ui_set_text(s_hint, "Connecting... credentials saved on success.");
}

static void keyboard_event(lv_event_t *e)
{
    if (lv_event_get_code(e) == LV_EVENT_READY) connect_selected();
    else if (lv_event_get_code(e) == LV_EVENT_CANCEL) editor_close();
}
static void cancel_event(lv_event_t *e) { (void)e; editor_close(); }
static void connect_event(lv_event_t *e) { (void)e; connect_selected(); }
static void show_event(lv_event_t *e)
{
    (void)e;
    lv_textarea_set_password_mode(s_password, !lv_textarea_get_password_mode(s_password));
}

static void style_wifi_row(lv_obj_t *row)
{
    lv_obj_set_style_radius(row, 8, 0);
    lv_obj_set_style_bg_color(row, lv_color_hex(UI_PANEL), 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(row, lv_color_hex(UI_ACCENT_SOFT), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(row, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_obj_set_style_color_filter_opa(row, LV_OPA_TRANSP, LV_STATE_PRESSED);
    lv_obj_set_style_transform_width(row, 0, LV_STATE_PRESSED);
    lv_obj_set_style_border_width(row, 1, 0);
    lv_obj_set_style_border_color(row, lv_color_hex(UI_HAIRLINE), 0);
    lv_obj_set_style_border_opa(row, LV_OPA_COVER, 0);
    lv_obj_set_style_outline_width(row, 0, 0);
    lv_obj_set_style_outline_pad(row, -1, 0);
    lv_obj_set_style_pad_hor(row, 8, 0);
    lv_obj_set_style_pad_ver(row, 7, 0);
    lv_obj_set_style_text_color(row, lv_color_hex(UI_TEXT), 0);
    lv_obj_set_style_text_color(row, lv_color_hex(UI_ON_ACCENT_SOFT), LV_STATE_PRESSED);
    lv_obj_set_style_text_font(row, &lv_font_montserrat_12, 0);
}

static void choose(int index)
{
    if (index < 0 || index >= s_count || s_scan_pending) return;
    wifi_status_t st; wifi_get_status(&st);
    if (st.state == WIFI_ST_OFF) return;
    editor_close();
    s_sel = index;
    s_selected = s_aps[index];
    const int margin = UI_MARGIN;
    const int content_w = ui_screen_w - 2 * margin;
    s_editor = lv_obj_create(ui_root);
    lv_obj_remove_style_all(s_editor);
    lv_obj_set_size(s_editor, ui_screen_w, ui_screen_h - UI_HEADER_H);
    lv_obj_set_pos(s_editor, 0, UI_HEADER_H);
    lv_obj_set_style_bg_color(s_editor, lv_color_hex(UI_BG_TOP), 0);
    lv_obj_set_style_bg_opa(s_editor, LV_OPA_COVER, 0);
    lv_obj_clear_flag(s_editor, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *name = ui_label(s_editor, s_selected.ssid, 14, UI_TEXT);
    s_editor_title = name;
    ui_single_line_dot(name, content_w);
    lv_obj_set_pos(name, margin, 4);

    s_password = lv_textarea_create(s_editor);
    lv_obj_set_size(s_password, content_w - 46, 36);
    lv_obj_set_pos(s_password, margin, 22);
    lv_obj_set_style_radius(s_password, 10, 0);
    lv_obj_set_style_bg_color(s_password, lv_color_hex(UI_PANEL), 0);
    lv_obj_set_style_bg_opa(s_password, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_password, 1, 0);
    lv_obj_set_style_border_color(s_password, lv_color_hex(UI_ACCENT), 0);
    lv_obj_set_style_border_opa(s_password, LV_OPA_COVER, 0);
    lv_obj_set_style_outline_width(s_password, 0, 0);
    lv_obj_set_style_text_color(s_password, lv_color_hex(UI_TEXT), 0);
    lv_obj_set_style_pad_hor(s_password, 10, 0);
    lv_obj_set_style_pad_ver(s_password, 8, 0);
    lv_obj_set_style_border_color(s_password, lv_color_hex(UI_ACCENT), LV_PART_CURSOR | LV_STATE_FOCUSED);
    lv_obj_set_style_text_color(s_password, lv_color_hex(UI_TEXT_MUTED), LV_PART_TEXTAREA_PLACEHOLDER);
    lv_textarea_set_one_line(s_password, true);
    lv_textarea_set_password_mode(s_password, true);
    lv_textarea_set_password_show_time(s_password, 0);
    lv_textarea_set_max_length(s_password, WIFI_PASSWORD_MAX_BYTES);
    char placeholder[32];
    snprintf(placeholder, sizeof(placeholder), "Password (%d-%d bytes)",
             WIFI_PASSWORD_MIN_BYTES, WIFI_PASSWORD_MAX_BYTES);
    lv_textarea_set_placeholder_text(s_password, s_selected.secure ? placeholder : "Open network");
    if (!s_selected.secure) lv_obj_add_state(s_password, LV_STATE_DISABLED);

    lv_obj_t *show = ui_button(s_editor, LV_SYMBOL_EYE_OPEN, 40, 36);
    lv_obj_set_pos(show, margin + content_w - 40, 22);
    lv_obj_add_event_cb(show, show_event, LV_EVENT_CLICKED, NULL);

    lv_obj_t *cancel = ui_button(s_editor, "Cancel", 96, 30);
    lv_obj_set_pos(cancel, margin, 62);
    lv_obj_add_event_cb(cancel, cancel_event, LV_EVENT_CLICKED, NULL);
    lv_obj_t *connect = ui_button_primary(s_editor, "Connect", 104, 30);
    lv_obj_set_pos(connect, margin + content_w - 104, 62);
    lv_obj_add_event_cb(connect, connect_event, LV_EVENT_CLICKED, NULL);

    s_keyboard = lv_keyboard_create(s_editor);
    lv_obj_set_size(s_keyboard, ui_screen_w, ui_screen_h - UI_HEADER_H - 96);
    lv_obj_align(s_keyboard, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(s_keyboard, lv_color_hex(UI_PANEL_DEEP), 0);
    lv_obj_set_style_bg_opa(s_keyboard, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(s_keyboard, 4, 0);
    lv_obj_set_style_pad_gap(s_keyboard, 3, 0);
    lv_obj_set_style_radius(s_keyboard, 6, LV_PART_ITEMS);
    lv_obj_set_style_bg_color(s_keyboard, lv_color_hex(UI_PANEL), LV_PART_ITEMS);
    lv_obj_set_style_bg_opa(s_keyboard, LV_OPA_COVER, LV_PART_ITEMS);
    lv_obj_set_style_text_color(s_keyboard, lv_color_hex(UI_TEXT), LV_PART_ITEMS);
    lv_obj_set_style_shadow_width(s_keyboard, 0, LV_PART_ITEMS);
    lv_obj_set_style_border_width(s_keyboard, 1, LV_PART_ITEMS);
    lv_obj_set_style_border_color(s_keyboard, lv_color_hex(UI_HAIRLINE), LV_PART_ITEMS);
    lv_obj_set_style_bg_color(s_keyboard, lv_color_hex(UI_ACCENT_SOFT), LV_PART_ITEMS | LV_STATE_PRESSED);
    lv_obj_set_style_bg_color(s_keyboard, lv_color_hex(UI_ACCENT_SOFT), LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_text_color(s_keyboard, lv_color_hex(UI_ON_ACCENT_SOFT), LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_keyboard_set_textarea(s_keyboard, s_password);
    lv_obj_add_event_cb(s_keyboard, keyboard_event, LV_EVENT_ALL, NULL);
    if (!s_selected.secure) lv_obj_add_flag(s_keyboard, LV_OBJ_FLAG_HIDDEN);
}

static void row_event(lv_event_t *e) { choose((int)(intptr_t)lv_event_get_user_data(e)); }

static void list_refresh(void)
{
    lv_obj_clean(s_list);
    memset(s_rows, 0, sizeof(s_rows));
    s_count = wifi_scan_results(s_aps, UI_AP_MAX);
    s_sel = 0;
    for (int i = 0; i < s_count; ++i) {
        char label[80];
        /* 32 is the 802.11 SSID limit, so bounding it keeps every real name whole while
           telling the compiler the row cannot overflow: an unbounded "%s" here is a
           -Werror=format-truncation failure once -O2 sizes the source buffer. */
        snprintf(label, sizeof(label), "%.*s  %s  %d dBm", 32, s_aps[i].ssid,
                 s_aps[i].secure ? "WPA" : "Open", s_aps[i].rssi);
        s_rows[i] = lv_list_add_button(s_list, NULL, label);
        style_wifi_row(s_rows[i]);
        lv_obj_add_event_cb(s_rows[i], row_event, LV_EVENT_CLICKED, (void *)(intptr_t)i);
    }
    ui_set_text(s_hint, s_count ? "Tap a network to connect." : "No networks found. Tap Scan to retry.");
}

static void scan_start(void)
{
    if (s_scan_pending || s_editor) return;
    bool busy; esp_err_t error;
    wifi_scan_status(&s_scan_seq, &busy, &error);
    if (busy) s_scan_pending = true;
    else if (wifi_request(WIFI_CMD_SCAN) == ESP_OK) s_scan_pending = true;
    else { ui_set_text(s_hint, "Device busy. Please retry."); return; }
    ui_set_text(s_hint, "Scanning 2.4 GHz networks...");
    lv_obj_add_state(s_scan, LV_STATE_DISABLED);
    lv_obj_add_state(s_list, LV_STATE_DISABLED);
}
static void scan_event(lv_event_t *e) { (void)e; scan_start(); }
static void forget_event(lv_event_t *e)
{
    (void)e;
    ui_set_text(s_hint, wifi_request(WIFI_CMD_FORGET) == ESP_OK ? "Forgetting saved network..." : "Device busy. Retry.");
}
static void switch_event(lv_event_t *e)
{
    bool on = lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED);
    editor_close();
    if (wifi_request(on ? WIFI_CMD_ENABLE : WIFI_CMD_DISABLE) != ESP_OK)
        ui_set_text(s_hint, "Device busy. Retry.");
    s_auto_scan = on;
}

static void page_tick(lv_timer_t *timer)
{
    (void)timer;
    if (ui_page != PAGE_WIFI || !s_status) return;
    wifi_status_t st; wifi_get_status(&st);
    char text[100];
    if (st.state == WIFI_ST_CONNECTED)
        snprintf(text, sizeof(text), "%s  %d.%d.%d.%d", st.ssid, IP2STR(UI_WIFI_IP_U32(st.ip)));
    else snprintf(text, sizeof(text), "%s", state_text(&st));
    ui_set_text(s_status, text);
    if (st.state == WIFI_ST_OFF) lv_obj_remove_state(s_switch, LV_STATE_CHECKED);
    else lv_obj_add_state(s_switch, LV_STATE_CHECKED);
    uint32_t seq; wifi_command_t command; esp_err_t error;
    wifi_request_status(&seq, &command, &error);
    if (seq != s_request_seq) {
        s_request_seq = seq;
        if (error != ESP_OK) {
            ui_set_text(s_hint, "Operation failed. Check Wi-Fi and retry.");
            if (command == WIFI_CMD_SCAN) s_scan_pending = false;
        }
    }
    bool busy;
    wifi_scan_status(&seq, &busy, &error);
    if (s_scan_pending && seq != s_scan_seq && !busy) {
        s_scan_seq = seq; s_scan_pending = false;
        if (error == ESP_OK) list_refresh();
        else ui_set_text(s_hint, "Scan failed. Enable Wi-Fi and retry.");
    }
    if (!s_scan_pending) {
        lv_obj_remove_state(s_scan, LV_STATE_DISABLED);
        lv_obj_remove_state(s_list, LV_STATE_DISABLED);
    }
    if (st.state == WIFI_ST_OFF) {
        editor_close();
        s_scan_pending = false;
        lv_obj_add_state(s_list, LV_STATE_DISABLED);
        lv_obj_add_state(s_scan, LV_STATE_DISABLED);
    }
    if (st.state == WIFI_ST_CONNECTED && st.error != ESP_OK) ui_set_text(s_hint, "Connected, but saving failed. Reconnect to retry.");
    if (st.state == WIFI_ST_FAILED) ui_set_text(s_hint, "Connection failed. Select network and retry password.");
    if (s_auto_scan && st.state != WIFI_ST_OFF) { s_auto_scan = false; scan_start(); }
}

static void page_delete(lv_event_t *e)
{
    (void)e;
    if (s_timer) lv_timer_delete(s_timer);
    s_timer = NULL;
    /* The anchor is created first, before the editor and its textarea. */
    if (s_password) lv_textarea_set_text(s_password, "");
    s_editor = s_password = s_keyboard = s_editor_title = NULL;
    s_switch = s_status = s_forget = s_scan = s_hint = s_list = NULL;
    memset(&s_selected, 0, sizeof(s_selected));
    s_count = 0;
}

void ui_create_wifi(void)
{
    ui_page_header("RADIO LINK");
    lv_obj_t *holder = lv_obj_create(ui_root);
    lv_obj_remove_style_all(holder);
    lv_obj_set_size(holder, 0, 0);
    lv_obj_add_event_cb(holder, page_delete, LV_EVENT_DELETE, NULL);

    const int margin = UI_MARGIN;
    const int content_w = ui_screen_w - 2 * margin;
    const int top = UI_HEADER_H + 6;
    const int btn_w = (content_w - 8) / 2;

    s_status = ui_label(ui_root, "", 14, UI_TEXT);
    lv_obj_set_pos(s_status, margin, top + 5);
    ui_single_line_dot(s_status, content_w - 56);

    s_switch = lv_switch_create(ui_root);
    lv_obj_set_size(s_switch, 48, 26);
    lv_obj_align(s_switch, LV_ALIGN_TOP_RIGHT, -margin, top);
    ui_switch_style(s_switch);
    lv_obj_add_event_cb(s_switch, switch_event, LV_EVENT_VALUE_CHANGED, NULL);

    s_scan = ui_button_primary(ui_root, "Scan", btn_w, 30);
    lv_obj_set_pos(s_scan, margin, top + 32);
    lv_obj_add_event_cb(s_scan, scan_event, LV_EVENT_CLICKED, NULL);

    s_forget = ui_button(ui_root, "Forget", btn_w, 30);
    lv_obj_set_pos(s_forget, margin + content_w - btn_w, top + 32);
    lv_obj_add_event_cb(s_forget, forget_event, LV_EVENT_CLICKED, NULL);

    const int list_top = top + 68;
    s_list = lv_list_create(ui_root);
    lv_obj_set_pos(s_list, margin, list_top);
    lv_obj_set_size(s_list, content_w, ui_screen_h - list_top - 26);
    lv_obj_set_style_radius(s_list, UI_CARD_RADIUS, 0);
    lv_obj_set_style_bg_color(s_list, lv_color_hex(UI_PANEL), 0);
    lv_obj_set_style_bg_opa(s_list, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_list, 1, 0);
    lv_obj_set_style_border_color(s_list, lv_color_hex(UI_HAIRLINE), 0);
    lv_obj_set_style_border_opa(s_list, LV_OPA_COVER, 0);
    lv_obj_set_style_shadow_width(s_list, 0, 0);
    lv_obj_set_style_outline_width(s_list, 0, 0);
    lv_obj_set_style_pad_all(s_list, 4, 0);
    lv_obj_set_style_pad_row(s_list, 3, 0);
    lv_obj_set_scrollbar_mode(s_list, LV_SCROLLBAR_MODE_AUTO);

    s_hint = ui_label(ui_root, "Enable Wi-Fi to scan.", 12, UI_TEXT_DIM);
    lv_obj_set_width(s_hint, content_w);
    lv_label_set_long_mode(s_hint, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_align(s_hint, LV_ALIGN_BOTTOM_LEFT, margin, -6);

    s_scan_pending = false; s_auto_scan = true; s_count = 0;
    wifi_command_t command; esp_err_t error;
    wifi_request_status(&s_request_seq, &command, &error);
    page_tick(NULL);
    s_timer = lv_timer_create(page_tick, WIFI_POLL_MS, NULL);
}

static void move_selection(int delta)
{
    if (s_editor || !s_count || s_scan_pending) return;
    lv_obj_set_style_outline_width(s_rows[s_sel], 0, 0);
    s_sel = (s_sel + s_count + delta) % s_count;
    lv_obj_set_style_outline_width(s_rows[s_sel], 2, 0);
    lv_obj_set_style_outline_color(s_rows[s_sel], lv_color_hex(UI_ACCENT), 0);
    lv_obj_scroll_to_view(s_rows[s_sel], LV_ANIM_OFF);
}
void ui_wifi_key_next(void) { move_selection(1); }
void ui_wifi_key_prev(void) { move_selection(-1); }
void ui_wifi_key_confirm(void)
{
    if (!s_status) return;
    if (s_editor) connect_selected();
    else if (s_count) choose(s_sel);
    else scan_start();
}
