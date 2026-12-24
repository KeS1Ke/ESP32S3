#include <assert.h>
#include <stdio.h>
#include <string.h>

/* Compile the station control unit against deterministic event-loop, Wi-Fi
   driver and NVS doubles. Events are delivered only when the test requests. */
static size_t host_strlcpy(char *dst, const char *src, size_t size)
{
    const size_t length = strlen(src);
    if (size) snprintf(dst, size, "%s", src);
    return length;
}
#define strlcpy host_strlcpy
#define taskENTER_CRITICAL portENTER_CRITICAL
#define taskEXIT_CRITICAL portEXIT_CRITICAL
#define ESP_ERROR_CHECK(operation) assert((operation) == ESP_OK)
#include "esp_event.h"
#include "esp_timer.h"
#include "../components/wifi/src/wifi.c"

static const char wifi_events[] = "wifi", ip_events[] = "ip";
const esp_event_base_t WIFI_EVENT = wifi_events, IP_EVENT = ip_events;
static esp_event_handler_t wifi_event_handler, ip_event_handler;
static unsigned connects, saves, disconnects, stored_enable_writes, destroyed_station;
static unsigned locks_created, locks_deleted, wifi_inited, wifi_deinited;
static unsigned event_regs, event_unregs, event_reg_calls, timers_deleted, timer_create_calls;
static unsigned event_reg_fail_at, timer_create_fail_at;
static esp_err_t next_scan_error, storage_error, next_save_error, erase_error;
static esp_err_t radio_start_error, radio_stop_error, control_start_error, save_enabled_error;
static char target_ssid[WIFI_SSID_MAX + 1];
static char saved_ssid[WIFI_SSID_MAX + 1] = "previous";
static char saved_pass[WIFI_PASS_MAX + 1] = "old-wireless";
struct esp_netif { int unused; };
static struct esp_netif station;
struct esp_timer { unsigned state; };
static struct esp_timer delays[2];
static unsigned timer_count;
struct HostMutex { bool held; };
static struct HostMutex wifi_mutex;

SemaphoreHandle_t xSemaphoreCreateMutex(void) { ++locks_created; return &wifi_mutex; }
void vSemaphoreDelete(SemaphoreHandle_t mutex) { assert(mutex == &wifi_mutex && !mutex->held); ++locks_deleted; }
int xSemaphoreTake(SemaphoreHandle_t mutex, TickType_t ticks)
{
    (void)ticks;
    assert(mutex == &wifi_mutex && !mutex->held);
    mutex->held = true;
    return pdTRUE;
}
int xSemaphoreGive(SemaphoreHandle_t mutex)
{
    assert(mutex == &wifi_mutex && mutex->held);
    mutex->held = false;
    return pdTRUE;
}
void portENTER_CRITICAL(portMUX_TYPE *mux) { assert(mux->depth++ == 0); }
void portEXIT_CRITICAL(portMUX_TYPE *mux) { assert(--mux->depth == 0); }

esp_err_t nvs_flash_init(void) { return ESP_OK; }
esp_err_t nvs_flash_erase(void) { assert(false); return ESP_FAIL; }
esp_err_t wifi_store_load(char ssid[WIFI_SSID_MAX + 1], char pass[WIFI_PASS_MAX + 1])
{
    (void)ssid; (void)pass;
    return ESP_ERR_NVS_NOT_FOUND;
}
esp_err_t wifi_store_save(const char *ssid, const char *pass)
{
    ++saves;
    if (next_save_error) return next_save_error;
    strcpy(saved_ssid, ssid);
    strcpy(saved_pass, pass);
    return ESP_OK;
}
esp_err_t wifi_store_erase(void)
{
    if (erase_error) return erase_error;
    saved_ssid[0] = saved_pass[0] = '\0';
    return ESP_OK;
}
bool wifi_store_load_enabled(void) { return true; }
esp_err_t wifi_store_save_enabled(bool on)
{
    (void)on;
    if (save_enabled_error) return save_enabled_error;
    ++stored_enable_writes;
    return ESP_OK;
}

esp_err_t esp_netif_init(void) { return ESP_OK; }
esp_netif_t *esp_netif_create_default_wifi_sta(void) { return &station; }
void esp_netif_destroy_default_wifi(void *netif) { assert(netif == &station); ++destroyed_station; }
esp_err_t esp_netif_set_hostname(esp_netif_t *netif, const char *name)
{
    assert(netif == &station && name[0]);
    return ESP_OK;
}
esp_err_t esp_wifi_init(const wifi_init_config_t *initial) { assert(initial); ++wifi_inited; return ESP_OK; }
esp_err_t esp_wifi_deinit(void) { ++wifi_deinited; return ESP_OK; }
esp_err_t esp_wifi_set_storage(int storage) { assert(storage == WIFI_STORAGE_RAM); return storage_error; }
esp_err_t esp_wifi_set_mode(int mode) { assert(mode == WIFI_MODE_STA); return ESP_OK; }
esp_err_t esp_wifi_start(void) { assert(!storage_error); return radio_start_error; }
esp_err_t esp_wifi_stop(void) { return radio_stop_error; }
esp_err_t esp_wifi_set_config(int iface, wifi_config_t *configuration)
{
    assert(iface == WIFI_IF_STA);
    memcpy(target_ssid, configuration->sta.ssid, sizeof(configuration->sta.ssid));
    return ESP_OK;
}
esp_err_t esp_wifi_connect(void) { assert(target_ssid[0]); ++connects; return ESP_OK; }
esp_err_t esp_wifi_disconnect(void) { ++disconnects; return ESP_OK; }
esp_err_t esp_wifi_sta_get_ap_info(wifi_ap_record_t *info)
{
    memcpy(info->ssid, target_ssid, sizeof(info->ssid));
    info->rssi = -50;
    return ESP_OK;
}
esp_err_t esp_event_loop_create_default(void) { return ESP_OK; }
esp_err_t esp_event_handler_instance_register(esp_event_base_t base, int32_t id,
                                              esp_event_handler_t cb, void *arg, void **instance)
{
    assert(!arg && instance);
    if (++event_reg_calls == event_reg_fail_at) return ESP_FAIL;
    if (base == WIFI_EVENT) {
        assert(id == ESP_EVENT_ANY_ID);
        wifi_event_handler = cb;
        *instance = (void *)&wifi_event_handler;
    } else {
        assert(base == IP_EVENT && id == IP_EVENT_STA_GOT_IP);
        ip_event_handler = cb;
        *instance = (void *)&ip_event_handler;
    }
    ++event_regs;
    return ESP_OK;
}
esp_err_t esp_event_handler_instance_unregister(esp_event_base_t base, int32_t id,
                                                esp_event_handler_instance_t instance)
{
    if (base == WIFI_EVENT) assert(id == ESP_EVENT_ANY_ID && instance == (void *)&wifi_event_handler);
    else assert(base == IP_EVENT && id == IP_EVENT_STA_GOT_IP && instance == (void *)&ip_event_handler);
    ++event_unregs;
    return ESP_OK;
}
esp_err_t esp_timer_create(const esp_timer_create_args_t *args, esp_timer_handle_t *timer)
{
    assert(args->callback && timer_count < 2);
    if (++timer_create_calls == timer_create_fail_at) return ESP_ERR_NO_MEM;
    *timer = &delays[timer_count++];
    return ESP_OK;
}
esp_err_t esp_timer_delete(esp_timer_handle_t timer)
{
    assert(timer && timer_count > 0);
    --timer_count;
    ++timers_deleted;
    return ESP_OK;
}
esp_err_t esp_timer_stop(esp_timer_handle_t timer) { timer->state = 0; return ESP_OK; }
esp_err_t esp_timer_start_once(esp_timer_handle_t timer, uint64_t micros)
{
    assert(micros > 0);
    timer->state = 1;
    return ESP_OK;
}
esp_err_t esp_timer_start_periodic(esp_timer_handle_t timer, uint64_t micros)
{
    return esp_timer_start_once(timer, micros);
}

esp_err_t wifi_control_start(void) { return control_start_error; }
esp_err_t wifi_scan_kick(void) { return next_scan_error; }
void wifi_scan_on_done(void) { wifi_priv_scan_finished(ESP_OK); }
int wifi_scan_copy(wifi_ap_t *out, int max) { (void)out; (void)max; return 0; }

static wifi_status_t read_status(void)
{
    wifi_status_t current;
    wifi_get_status(&current);
    return current;
}
static void got_ip(void)
{
    ip_event_got_ip_t event = {.ip_info.ip.addr = 1};
    ip_event_handler(NULL, IP_EVENT, IP_EVENT_STA_GOT_IP, &event);
}

int main(void)
{
    storage_error = ESP_FAIL;
    assert(wifi_init() == ESP_FAIL && destroyed_station == 1 && wifi_deinited == 1 && locks_deleted == 1);
    storage_error = ESP_OK;
    event_reg_calls = 0; event_reg_fail_at = 2;
    assert(wifi_init() == ESP_FAIL && event_regs == 1 && event_unregs == 1 &&
           wifi_deinited == 2 && destroyed_station == 2 && locks_deleted == 2);
    event_reg_fail_at = 0; timer_create_calls = 0; timer_create_fail_at = 2;
    assert(wifi_init() == ESP_ERR_NO_MEM && timer_count == 0 && timers_deleted == 1 &&
           event_unregs == 3 && wifi_deinited == 3 && destroyed_station == 3 && locks_deleted == 3);
    timer_create_fail_at = 0; control_start_error = ESP_ERR_NO_MEM;
    assert(wifi_init() == ESP_ERR_NO_MEM && timer_count == 0 && timers_deleted == 3 &&
           event_unregs == 5 && wifi_deinited == 4 && destroyed_station == 4 && locks_deleted == 4);
    control_start_error = ESP_OK;
    radio_start_error = ESP_FAIL;
    assert(wifi_init() == ESP_FAIL && !s_enabled && stored_enable_writes == 0);
    radio_start_error = ESP_OK;
    assert(wifi_set_enabled(true) == ESP_OK && s_enabled && stored_enable_writes == 1);
    stored_enable_writes = 0;
    assert(wifi_inited == 5 && wifi_deinited == 4);
    assert(locks_created == 5 && locks_deleted == 4);
    wifi_event_handler(NULL, WIFI_EVENT, WIFI_EVENT_STA_START, NULL);

    assert(wifi_connect("new", "wireless", true) == ESP_OK && connects == 1 && saves == 0);
    wifi_event_sta_disconnected_t bad_auth = {.reason = WIFI_REASON_AUTH_FAIL};
    wifi_event_handler(NULL, WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, &bad_auth);
    assert(read_status().state == WIFI_ST_FAILED && !strcmp(saved_ssid, "previous"));
    assert(wifi_connect("new", "wireless", true) == ESP_OK);
    got_ip();
    assert(read_status().state == WIFI_ST_CONNECTED && saves == 1 && !strcmp(saved_ssid, "new"));
    got_ip(); /* DHCP refresh does not rewrite flash. */
    assert(saves == 1);
    assert(wifi_connect("unsaved", "wireless", true) == ESP_OK);
    next_save_error = ESP_FAIL;
    got_ip();
    assert(read_status().error == ESP_FAIL && saves == 2 && !strcmp(saved_ssid, "new"));
    erase_error = ESP_FAIL;
    assert(wifi_forget() == ESP_FAIL && read_status().state == WIFI_ST_CONNECTED && saved_ssid[0]);

    assert(wifi_scan_start() == ESP_OK && read_status().state == WIFI_ST_CONNECTED);
    assert(wifi_scan_start() == ESP_ERR_INVALID_STATE);
    wifi_event_handler(NULL, WIFI_EVENT, WIFI_EVENT_SCAN_DONE, NULL);
    next_scan_error = ESP_FAIL;
    assert(wifi_scan_start() == ESP_FAIL && read_status().state == WIFI_ST_CONNECTED);
    uint32_t seq;
    bool busy;
    esp_err_t error;
    wifi_scan_status(&seq, &busy, &error);
    assert(seq == 2 && !busy && error == ESP_FAIL);
    next_scan_error = ESP_OK;
    assert(wifi_connect("reconnect", "wireless", true) == ESP_OK);
    unsigned before = disconnects;
    assert(wifi_scan_start() == ESP_OK && read_status().state == WIFI_ST_SCANNING);
    assert(disconnects == before + 1 && s_have_target);
    wifi_event_handler(NULL, WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, &bad_auth);
    assert(!s_ignore_disc);
    wifi_event_handler(NULL, WIFI_EVENT, WIFI_EVENT_SCAN_DONE, NULL);
    assert(read_status().state == WIFI_ST_IDLE && s_have_target && delays[0].state == 1);

    /* Scan again before the pending retry fires. A queued callback can still run. */
    assert(wifi_scan_start() == ESP_OK && delays[0].state == 0);
    unsigned attempts = connects;
    retry_cb(NULL);
    assert(connects == attempts && read_status().state == WIFI_ST_SCANNING);
    wifi_event_handler(NULL, WIFI_EVENT, WIFI_EVENT_SCAN_DONE, NULL);
    assert(read_status().state == WIFI_ST_IDLE && delays[0].state == 1);

    /* Scanning while waiting in backoff timer must neither call disconnect nor
       leave s_ignore_disc dangling for the next connection's auth failure. */
    retry_cb(NULL);
    assert(read_status().state == WIFI_ST_CONNECTING && s_assoc_active);
    wifi_event_sta_disconnected_t transient = {.reason = 200};
    wifi_event_handler(NULL, WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, &transient);
    assert(read_status().state == WIFI_ST_CONNECTING && !s_assoc_active && delays[0].state == 1);
    /* A rejected scan has no SCAN_DONE event to restore the retry timer. */
    next_scan_error = ESP_FAIL;
    assert(wifi_scan_start() == ESP_FAIL);
    assert(read_status().state == WIFI_ST_IDLE && s_have_target && delays[0].state == 1);
    next_scan_error = ESP_OK;
    retry_cb(NULL);
    wifi_event_handler(NULL, WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, &transient);
    assert(read_status().state == WIFI_ST_CONNECTING && !s_assoc_active && delays[0].state == 1);
    before = disconnects;
    assert(wifi_scan_start() == ESP_OK && disconnects == before && !s_ignore_disc && s_have_target);
    wifi_event_handler(NULL, WIFI_EVENT, WIFI_EVENT_SCAN_DONE, NULL);
    assert(read_status().state == WIFI_ST_IDLE && s_have_target && delays[0].state == 1);
    assert(wifi_connect("wrong_after_backoff_scan", "wireless", true) == ESP_OK);
    wifi_event_handler(NULL, WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, &bad_auth);
    assert(read_status().state == WIFI_ST_FAILED);

    erase_error = ESP_OK;
    unsigned disc_before = disconnects;
    assert(wifi_forget() == ESP_OK && disconnects == disc_before);
    assert(wifi_connect("forgetme", "wireless", true) == ESP_OK);
    got_ip();
    disc_before = disconnects;
    assert(wifi_forget() == ESP_OK && disconnects == disc_before + 1 &&
           read_status().state == WIFI_ST_IDLE && !target_ssid[0]);
    assert(wifi_connect("after_forget", "wireless", true) == ESP_OK);
    wifi_event_handler(NULL, WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, &bad_auth);
    assert(read_status().state == WIFI_ST_CONNECTING);
    got_ip();
    assert(read_status().state == WIFI_ST_CONNECTED);

    radio_stop_error = ESP_FAIL;
    assert(wifi_set_enabled(false) == ESP_FAIL && stored_enable_writes == 0);
    assert(wifi_scan_start() == ESP_OK);
    radio_stop_error = ESP_OK;
    assert(wifi_set_enabled(false) == ESP_OK && stored_enable_writes == 1);
    wifi_event_handler(NULL, WIFI_EVENT, WIFI_EVENT_STA_STOP, NULL);
    assert(wifi_scan_start() == ESP_ERR_INVALID_STATE);

    save_enabled_error = ESP_FAIL;
    assert(wifi_set_enabled(true) == ESP_OK && s_enabled);
    wifi_event_handler(NULL, WIFI_EVENT, WIFI_EVENT_STA_START, NULL);
    wifi_scan_status(&seq, &busy, &error);
    uint32_t seq_before_stop = seq;
    esp_err_t err_before_stop = error;
    assert(wifi_set_enabled(false) == ESP_OK && !s_enabled);
    wifi_event_handler(NULL, WIFI_EVENT, WIFI_EVENT_STA_STOP, NULL);
    wifi_scan_status(&seq, &busy, &error);
    assert(seq == seq_before_stop && !busy && error == err_before_stop);
    save_enabled_error = ESP_OK;

    radio_start_error = ESP_FAIL;
    unsigned connects_before = connects;
    assert(wifi_connect("secret_ssid", "secret_pw", true) == ESP_FAIL);
    for (size_t i = 0; i < sizeof(s_pass); ++i) assert(s_pass[i] == 0);
    assert(!s_have_target && !s_ssid[0]);
    radio_start_error = ESP_OK;
    assert(wifi_set_enabled(true) == ESP_OK);
    wifi_event_handler(NULL, WIFI_EVENT, WIFI_EVENT_STA_START, NULL);
    assert(connects == connects_before);
    puts("PASS actual STA events, rollback, forget/ignore_disc, credential zeroing, scan state and radio failures");
}
