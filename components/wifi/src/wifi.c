/* ESP32-S3 Wi-Fi STA HAL: event-driven state machine with exponential
 * back-off reconnect. UI polls wifi_get_status()/wifi_status_seq(); no
 * callbacks into LVGL. Passwords are never logged. */
#include <string.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "sdkconfig.h"
#include "wifi_priv.h"

static const char *TAG = "wifi";

#define RSSI_POLL_US (5 * 1000 * 1000)

/* Status snapshot (guarded by s_mux; touched from event task, esp_timer task, UI). */
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static wifi_status_t s_st = { .state = WIFI_ST_OFF };
static uint32_t s_seq, s_scan_seq;
static bool s_scan_busy;
static esp_err_t s_scan_error;

/* Control state (guarded by s_lock; API callers + event task). */
static SemaphoreHandle_t s_lock;
static bool s_inited, s_enabled, s_started;
static char s_ssid[WIFI_SSID_MAX + 1];
static char s_pass[WIFI_PASS_MAX + 1];
static bool s_save_on_ip;
static bool s_have_target;     /* s_ssid/s_pass valid, auto-(re)connect wanted */
static bool s_ever_up;         /* target has reached GOT_IP at least once */
static bool s_assoc_active;    /* driver currently associating or associated */
static bool s_ignore_disc;     /* swallow the DISCONNECTED caused by our own disconnect */
static int  s_retry;
static esp_timer_handle_t s_retry_tmr, s_rssi_tmr;
static esp_netif_t *s_netif;

/* ---------- status helpers ---------- */
static void st_set(wifi_state_t st, const char *ssid, int8_t rssi, uint32_t ip)
{
    taskENTER_CRITICAL(&s_mux);
    s_st.state = st;
    strlcpy(s_st.ssid, ssid, sizeof(s_st.ssid));
    s_st.rssi = rssi;
    s_st.ip = ip;
    s_st.error = ESP_OK;
    s_seq++;
    taskEXIT_CRITICAL(&s_mux);
}

static wifi_state_t st_get(void)
{
    taskENTER_CRITICAL(&s_mux);
    wifi_state_t st = s_st.state;
    taskEXIT_CRITICAL(&s_mux);
    return st;
}

static void lock(void)   { xSemaphoreTake(s_lock, portMAX_DELAY); }
static void unlock(void) { xSemaphoreGive(s_lock); }

/* ---------- connect plumbing (call with s_lock held) ---------- */
static esp_err_t do_connect_locked(void)
{
    wifi_config_t cfg = { 0 };
    memcpy(cfg.sta.ssid, s_ssid, strlen(s_ssid));            /* not NUL-terminated if 32 */
    memcpy(cfg.sta.password, s_pass, strlen(s_pass));
    cfg.sta.threshold.authmode = s_pass[0] ? WIFI_AUTH_WPA_PSK : WIFI_AUTH_OPEN;
    cfg.sta.pmf_cfg.capable = true;
    cfg.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
    cfg.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    cfg.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &cfg);
    wifi_secure_zero(&cfg, sizeof(cfg));
    if (err == ESP_OK) err = esp_wifi_connect();
    if (err == ESP_OK) {
        s_assoc_active = true;
        st_set(WIFI_ST_CONNECTING, s_ssid, 0, 0);
        ESP_LOGI(TAG, "connecting to \"%s\" (%s, try %d)", s_ssid,
                 s_pass[0] ? "pass=***" : "open", s_retry + 1);
    } else {
        ESP_LOGW(TAG, "connect: %s", esp_err_to_name(err));
    }
    return err;
}

static esp_err_t disconnect_if_active_locked(void)
{
    if (!s_assoc_active) return ESP_OK;
    esp_err_t err = esp_wifi_disconnect();
    if (err == ESP_OK) {
        s_assoc_active = false;
        s_ignore_disc = true;
    }
    return err;
}

static esp_err_t set_enabled_locked(bool on, bool persist)
{
    const bool previous = s_enabled;
    s_enabled = on;
    esp_err_t err = ESP_OK;
    if (on && !s_started) {
        err = esp_wifi_start();                 /* STA_START event connects */
    } else if (!on && s_started) {
        err = esp_wifi_stop();
        if (err == ESP_OK) {
            esp_timer_stop(s_retry_tmr);
            esp_timer_stop(s_rssi_tmr);
        }
    }
    if (err != ESP_OK) {
        s_enabled = previous;
    } else if (persist && previous != on) {
        esp_err_t saved = wifi_store_save_enabled(on);
        if (saved != ESP_OK) ESP_LOGW(TAG, "save radio setting failed: %s", esp_err_to_name(saved));
    }
    return err;
}

static void clear_target_locked(void)
{
    s_have_target = false;
    s_save_on_ip = false;
    s_ever_up = false;
    s_retry = 0;
    wifi_secure_zero(s_pass, sizeof(s_pass));
    s_ssid[0] = '\0';
}

static uint64_t backoff_us(int n)
{
    uint64_t ms = CONFIG_WIFI_BACKOFF_MIN_MS;
    while (n-- > 0 && ms < CONFIG_WIFI_BACKOFF_MAX_MS) ms *= 2;
    if (ms > CONFIG_WIFI_BACKOFF_MAX_MS) ms = CONFIG_WIFI_BACKOFF_MAX_MS;
    return ms * 1000ULL;
}

static bool can_retry_locked(void)
{
    taskENTER_CRITICAL(&s_mux);
    bool scanning = s_scan_busy;
    taskEXIT_CRITICAL(&s_mux);
    return s_enabled && s_started && s_have_target && !s_assoc_active && !scanning;
}

static void resume_retry_after_scan_locked(void)
{
    if (!can_retry_locked()) return;
    esp_timer_stop(s_retry_tmr);
    esp_timer_start_once(s_retry_tmr, backoff_us(s_retry));
}

static void retry_cb(void *arg)
{
    (void)arg;
    lock();
    if (can_retry_locked()) {
        s_ignore_disc = false;
        do_connect_locked();
    }
    unlock();
}

static void rssi_cb(void *arg)
{
    (void)arg;
    if (st_get() != WIFI_ST_CONNECTED) return;
    wifi_ap_record_t ap;
    if (esp_wifi_sta_get_ap_info(&ap) != ESP_OK) return;
    taskENTER_CRITICAL(&s_mux);
    if (s_st.state == WIFI_ST_CONNECTED && s_st.rssi != ap.rssi) { s_st.rssi = ap.rssi; s_seq++; }
    taskEXIT_CRITICAL(&s_mux);
}

void wifi_priv_scan_finished(esp_err_t error)
{
    taskENTER_CRITICAL(&s_mux);
    if (s_st.state == WIFI_ST_SCANNING) { s_st.state = WIFI_ST_IDLE; }
    s_scan_busy = false;
    s_scan_error = error;
    ++s_scan_seq;
    s_seq++;                                    /* results changed -> UI refresh */
    taskEXIT_CRITICAL(&s_mux);
}

static bool is_auth_reason(uint8_t r)
{
    return r == WIFI_REASON_AUTH_FAIL || r == WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT ||
           r == WIFI_REASON_HANDSHAKE_TIMEOUT || r == WIFI_REASON_MIC_FAILURE ||
           r == WIFI_REASON_CONNECTION_FAIL;
}

/* Called with s_lock held, only after GOT_IP matches the current target. */
static esp_err_t save_connected_target(void)
{
    if (!s_save_on_ip) return ESP_OK;
    esp_err_t err = wifi_store_save(s_ssid, s_pass);
    s_save_on_ip = false;
    return err;
}

/* ---------- events (default event loop task) ---------- */
static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_SCAN_DONE) {
        wifi_scan_on_done();
        lock();
        resume_retry_after_scan_locked();
        unlock();
        return;
    }
    lock();
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        s_started = true;
        s_assoc_active = false;
        s_ignore_disc = false;
        st_set(WIFI_ST_IDLE, "", 0, 0);
        if (s_have_target) { s_retry = 0; do_connect_locked(); }
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_STOP) {
        s_started = false;
        s_assoc_active = false;
        s_ignore_disc = false;
        taskENTER_CRITICAL(&s_mux);
        bool was_scanning = s_scan_busy;
        taskEXIT_CRITICAL(&s_mux);
        if (was_scanning) wifi_priv_scan_finished(ESP_ERR_INVALID_STATE);
        st_set(WIFI_ST_OFF, "", 0, 0);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *d = data;
        uint8_t reason = d ? d->reason : 0;
        esp_timer_stop(s_rssi_tmr);
        if (s_ignore_disc) {
            s_ignore_disc = false;
        } else {
            s_assoc_active = false;
            if (!s_enabled || !s_started || !s_have_target) {
                st_set(s_started ? WIFI_ST_IDLE : WIFI_ST_OFF, "", 0, 0);
            } else if (!s_ever_up && (is_auth_reason(reason) ||
                                      s_retry + 1 >= CONFIG_WIFI_CONNECT_RETRIES)) {
                /* New credentials that never worked: give up, let UI ask again. */
                ESP_LOGW(TAG, "\"%s\" failed (reason %u)", s_ssid, reason);
                s_have_target = false;            /* keep NVS; next boot retries */
                wifi_secure_zero(s_pass, sizeof(s_pass));
                st_set(WIFI_ST_FAILED, s_ssid, 0, 0);
            } else {
                uint64_t us = backoff_us(s_retry++);
                ESP_LOGI(TAG, "disconnected (reason %u), retry in %u ms", reason,
                         (unsigned)(us / 1000));
                st_set(WIFI_ST_CONNECTING, s_ssid, 0, 0);
                esp_timer_stop(s_retry_tmr);
                esp_timer_start_once(s_retry_tmr, us);
            }
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *e = data;
        if (!s_enabled || !s_have_target) { unlock(); return; }
        wifi_ap_record_t ap = { 0 };
        if (esp_wifi_sta_get_ap_info(&ap) != ESP_OK || strcmp((const char *)ap.ssid, s_ssid)) {
            unlock(); return;
        }
        esp_err_t saved = save_connected_target();
        if (saved != ESP_OK) ESP_LOGW(TAG, "save credentials failed: %s", esp_err_to_name(saved));
        s_ever_up = true;
        s_retry = 0;
        s_ignore_disc = false;
        st_set(WIFI_ST_CONNECTED, s_ssid, ap.rssi, e->ip_info.ip.addr);
        taskENTER_CRITICAL(&s_mux);
        s_st.error = saved;
        taskEXIT_CRITICAL(&s_mux);
        ESP_LOGI(TAG, "connected \"%s\" ip " IPSTR " rssi %d", s_ssid,
                 IP2STR(&e->ip_info.ip), ap.rssi);
        esp_timer_stop(s_rssi_tmr);
        esp_timer_start_periodic(s_rssi_tmr, RSSI_POLL_US);
    }
    unlock();
}

/* ---------- public API ---------- */
esp_err_t wifi_init(void)
{
    if (s_inited) return ESP_OK;
    esp_err_t err = nvs_flash_init();           /* idempotent if settings_store did it */
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "nvs: %s, erasing", esp_err_to_name(err));
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    if (err != ESP_OK) return err;
    err = esp_netif_init();
    if (err != ESP_OK) return err;
    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return err;

    bool wifi_inited = false;
    esp_event_handler_instance_t wifi_ev = NULL, ip_ev = NULL;

    s_lock = xSemaphoreCreateMutex();
    if (!s_lock) return ESP_ERR_NO_MEM;
    s_netif = esp_netif_create_default_wifi_sta();
    if (!s_netif) { err = ESP_FAIL; goto fail; }
    esp_netif_set_hostname(s_netif, CONFIG_WIFI_HOSTNAME);

    wifi_init_config_t icfg = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&icfg);
    if (err != ESP_OK) goto fail;
    wifi_inited = true;

    err = esp_wifi_set_storage(WIFI_STORAGE_RAM); /* credentials stay in our NVS namespace */
    if (err == ESP_OK) err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (err == ESP_OK)
        err = esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL, &wifi_ev);
    if (err == ESP_OK)
        err = esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL, &ip_ev);
    if (err == ESP_OK) {
        const esp_timer_create_args_t ra = { .callback = retry_cb, .name = "wifi_retry" };
        err = esp_timer_create(&ra, &s_retry_tmr);
    }
    if (err == ESP_OK) {
        const esp_timer_create_args_t pa = { .callback = rssi_cb, .name = "wifi_rssi" };
        err = esp_timer_create(&pa, &s_rssi_tmr);
    }
    if (err == ESP_OK) err = wifi_control_start();
    if (err != ESP_OK) goto fail;
    s_inited = true;

    lock();
    if (!s_have_target && wifi_store_load(s_ssid, s_pass) == ESP_OK) {
        s_have_target = true;
        s_ever_up = true;                       /* saved creds: retry forever, never FAILED */
        ESP_LOGI(TAG, "saved network \"%s\"", s_ssid);
    }
    bool en = wifi_store_load_enabled();
    s_enabled = false;
    err = en ? set_enabled_locked(true, false) : ESP_OK;
    unlock();
    return err;

fail:
    if (s_rssi_tmr) { esp_timer_delete(s_rssi_tmr); s_rssi_tmr = NULL; }
    if (s_retry_tmr) { esp_timer_delete(s_retry_tmr); s_retry_tmr = NULL; }
    if (ip_ev) esp_event_handler_instance_unregister(IP_EVENT, IP_EVENT_STA_GOT_IP, ip_ev);
    if (wifi_ev) esp_event_handler_instance_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_ev);
    if (wifi_inited) esp_wifi_deinit();
    if (s_netif) { esp_netif_destroy_default_wifi(s_netif); s_netif = NULL; }
    vSemaphoreDelete(s_lock);
    s_lock = NULL;
    return err;
}

esp_err_t wifi_set_enabled(bool on)
{
    if (!s_inited) return ESP_ERR_INVALID_STATE;
    lock();
    esp_err_t err = set_enabled_locked(on, true);
    unlock();
    return err;
}

void wifi_scan_status(uint32_t *seq, bool *busy, esp_err_t *error)
{
    taskENTER_CRITICAL(&s_mux);
    *seq = s_scan_seq; *busy = s_scan_busy; *error = s_scan_error;
    taskEXIT_CRITICAL(&s_mux);
}

esp_err_t wifi_scan_start(void)
{
    if (!s_inited) return ESP_ERR_INVALID_STATE;
    lock();
    esp_err_t err = ESP_ERR_INVALID_STATE;
    if (s_enabled && s_started) {
        taskENTER_CRITICAL(&s_mux);
        bool busy = s_scan_busy;
        if (!busy) { s_scan_busy = true; s_scan_error = ESP_OK; }
        taskEXIT_CRITICAL(&s_mux);
        if (busy) { unlock(); return ESP_ERR_INVALID_STATE; }
        wifi_state_t st = st_get();
        /* A previous scan can leave a pending retry even while IDLE. */
        esp_timer_stop(s_retry_tmr);
        if (st == WIFI_ST_CONNECTING) {
            (void)disconnect_if_active_locked();
            st_set(WIFI_ST_IDLE, "", 0, 0);
            st = WIFI_ST_IDLE;
        }
        if (st == WIFI_ST_IDLE || st == WIFI_ST_FAILED) st_set(WIFI_ST_SCANNING, "", 0, 0);
        err = wifi_scan_kick();
        if (err != ESP_OK && (st == WIFI_ST_IDLE || st == WIFI_ST_FAILED)) st_set(st, "", 0, 0);
    }
    taskENTER_CRITICAL(&s_mux);
    if (err != ESP_OK) { s_scan_error = err; s_scan_busy = false; ++s_scan_seq; }
    taskEXIT_CRITICAL(&s_mux);
    if (err != ESP_OK) resume_retry_after_scan_locked();
    unlock();
    return err;
}

int wifi_scan_results(wifi_ap_t *out, int max)
{
    return wifi_scan_copy(out, max);
}

esp_err_t wifi_connect(const char *ssid, const char *pass, bool save)
{
    if (!s_inited) return ESP_ERR_INVALID_STATE;
    if (!ssid) return ESP_ERR_INVALID_ARG;
    if (!pass) pass = "";
    if (!wifi_credentials_lengths_valid(strlen(ssid), strlen(pass))) return ESP_ERR_INVALID_ARG;

    lock();
    esp_timer_stop(s_retry_tmr);
    esp_timer_stop(s_rssi_tmr);
    clear_target_locked();
    strlcpy(s_ssid, ssid, sizeof(s_ssid));
    strlcpy(s_pass, pass, sizeof(s_pass));
    s_have_target = true;
    esp_err_t err = ESP_OK;
    s_save_on_ip = save;
    if (s_enabled && s_started) {
        (void)disconnect_if_active_locked();
        err = do_connect_locked();
    } else if (!s_enabled) {
        err = set_enabled_locked(true, true);
        if (err != ESP_OK) {
            clear_target_locked();
        }
    }
    unlock();
    return err;
}

esp_err_t wifi_forget(void)
{
    if (!s_inited) return ESP_ERR_INVALID_STATE;
    lock();
    esp_err_t err = wifi_store_erase();
    if (err != ESP_OK) {
        unlock();
        ESP_LOGW(TAG, "forget network failed: %s", esp_err_to_name(err));
        return err;
    }
    esp_timer_stop(s_retry_tmr);
    esp_timer_stop(s_rssi_tmr);
    clear_target_locked();
    if (s_started) {
        err = disconnect_if_active_locked();
        /* Drop the driver's RAM copy too: with WIFI_STORAGE_RAM it is the only
           other place the forgotten SSID/password live, and nothing may decide
           to reconnect with it after this call. */
        wifi_config_t empty = { 0 };
        esp_err_t cleared = esp_wifi_set_config(WIFI_IF_STA, &empty);
        if (err == ESP_OK) err = cleared;
        st_set(WIFI_ST_IDLE, "", 0, 0);
    }
    unlock();
    if (err == ESP_OK) ESP_LOGI(TAG, "network forgotten");
    else ESP_LOGW(TAG, "saved network removed, radio cleanup failed: %s", esp_err_to_name(err));
    return err;
}

void wifi_get_status(wifi_status_t *out)
{
    taskENTER_CRITICAL(&s_mux);
    *out = s_st;
    taskEXIT_CRITICAL(&s_mux);
}

uint32_t wifi_status_seq(void)
{
    taskENTER_CRITICAL(&s_mux);
    uint32_t v = s_seq;
    taskEXIT_CRITICAL(&s_mux);
    return v;
}
