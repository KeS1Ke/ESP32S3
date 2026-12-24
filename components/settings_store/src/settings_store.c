/* ESP32-S3 settings persistence (NVS namespace "s3media_set") and latest-value
 * on-demand write worker. All NVS writes serialize through s_write_lock so no
 * caller can race with the worker or overwrite a newer snapshot. */
#include "settings_store.h"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "settings_store";
#define SETTINGS_NAMESPACE "s3media_set"

/* Lock order: s_write_lock -> s_lock (never reverse).
 * s_write_lock serializes NVS I/O; s_lock guards the queued snapshot and worker handle. */
static SemaphoreHandle_t s_lock;
static SemaphoreHandle_t s_write_lock;
static TaskHandle_t s_worker;
static settings_t s_pending;
static bool s_dirty;
static bool s_ready;

#define LOCK()   xSemaphoreTake(s_lock, portMAX_DELAY)
#define UNLOCK() xSemaphoreGive(s_lock)

static void store_task(void *arg);

esp_err_t settings_store_init(void)
{
    if (s_ready) return ESP_OK;
    esp_err_t err = nvs_flash_init(); /* ESP_OK if wifi_init() already did it */
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS %s, erasing", esp_err_to_name(err));
        err = nvs_flash_erase();
        if (err == ESP_OK) err = nvs_flash_init();
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs init failed: %s", esp_err_to_name(err));
        return err;
    }
    if (!s_lock) {
        s_lock = xSemaphoreCreateMutex();
        if (!s_lock) return ESP_ERR_NO_MEM;
    }
    if (!s_write_lock) {
        s_write_lock = xSemaphoreCreateMutex();
        if (!s_write_lock) {
            vSemaphoreDelete(s_lock);
            s_lock = NULL;
            return ESP_ERR_NO_MEM;
        }
    }
    s_ready = true;
    return ESP_OK;
}

static esp_err_t save_to_nvs_locked(const settings_t *in)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(SETTINGS_NAMESPACE, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_u8(h, "rot", in->auto_rotate ? 1 : 0);
        if (err == ESP_OK) err = nvs_set_u8(h, "acc", in->accent_cyan ? 1 : 0);
        if (err == ESP_OK) err = nvs_set_u32(h, "mods", in->modules & SETTINGS_MODULES_ALL);
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
    }
    if (err != ESP_OK) ESP_LOGW(TAG, "save failed: %s", esp_err_to_name(err));
    return err;
}

esp_err_t settings_store_load(settings_t *out)
{
    if (!out) return ESP_ERR_INVALID_ARG;
    esp_err_t err = settings_store_init();
    if (err != ESP_OK) return err;
    xSemaphoreTake(s_write_lock, portMAX_DELAY);
    nvs_handle_t h;
    err = nvs_open(SETTINGS_NAMESPACE, NVS_READONLY, &h);
    if (err == ESP_OK) {
        uint8_t v = 0;
        if (nvs_get_u8(h, "rot", &v) == ESP_OK) out->auto_rotate = v != 0;
        if (nvs_get_u8(h, "acc", &v) == ESP_OK) out->accent_cyan = v != 0;
        uint32_t mods = 0;
        if (nvs_get_u32(h, "mods", &mods) == ESP_OK) out->modules = mods & SETTINGS_MODULES_ALL;
        nvs_close(h);
    } else if (err == ESP_ERR_NVS_NOT_FOUND) {
        err = ESP_OK; /* first boot: preserve caller defaults */
    }
    xSemaphoreGive(s_write_lock);
    return err;
}

esp_err_t settings_store_request_save(const settings_t *in)
{
    if (!in) return ESP_ERR_INVALID_ARG;
    if (!s_ready) return ESP_ERR_INVALID_STATE;
    LOCK();
    if (!s_worker && xTaskCreate(store_task, "settings_store", 4096, NULL, 3, &s_worker) != pdPASS) {
        s_worker = NULL;
        UNLOCK();
        return ESP_ERR_NO_MEM;
    }
    s_pending = *in;
    s_dirty = true;
    UNLOCK();
    return ESP_OK;
}

esp_err_t settings_store_save_now(const settings_t *in)
{
    if (!in) return ESP_ERR_INVALID_ARG;
    if (!s_ready) return ESP_ERR_INVALID_STATE;
    /* Serialize with any in-flight write before discarding the queued value. */
    xSemaphoreTake(s_write_lock, portMAX_DELAY);
    LOCK();
    s_dirty = false;
    UNLOCK();
    const esp_err_t err = save_to_nvs_locked(in);
    xSemaphoreGive(s_write_lock);
    return err;
}

static void store_task(void *arg)
{
    (void)arg;
    for (;;) {
        xSemaphoreTake(s_write_lock, portMAX_DELAY);
        LOCK();
        const bool dirty = s_dirty;
        const settings_t settings = s_pending;
        s_dirty = false;
        UNLOCK();
        if (dirty) {
            const esp_err_t err = save_to_nvs_locked(&settings);
            if (err != ESP_OK) ESP_LOGW(TAG, "async save failed: %s", esp_err_to_name(err));
        }
        xSemaphoreGive(s_write_lock);

        /* Release s_write_lock before retiring so a racing request_save() is
           picked up by this task instead of spawning a second worker while
           s_write_lock is still held. */
        LOCK();
        if (!s_dirty) {
            s_worker = NULL;
            UNLOCK();
            vTaskDelete(NULL);
            return;
        }
        UNLOCK();
    }
}
