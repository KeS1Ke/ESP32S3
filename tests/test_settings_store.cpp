#include <cassert>
#include <cstdio>
#include <cstring>
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "settings_store.h"

struct HostMutex { bool held; };
static HostMutex mutexes[2];
static int mutex_count, fail_mutex_at;
static bool task_create_ok = true;
static void (*worker)(void *);
static int init_calls, erases, opens, closes, commits;
static bool namespace_exists, open;
static esp_err_t save_error;
static settings_t stored, staged;
static constexpr auto nvs_handle = 7;

SemaphoreHandle_t xSemaphoreCreateMutex(void)
{
    if (fail_mutex_at && mutex_count + 1 == fail_mutex_at) return nullptr;
    assert(mutex_count < 2);
    return &mutexes[mutex_count++];
}

int xSemaphoreTake(SemaphoreHandle_t mutex, TickType_t ticks)
{
    assert(ticks == portMAX_DELAY && !mutex->held);
    mutex->held = true;
    return pdPASS;
}

int xSemaphoreGive(SemaphoreHandle_t mutex)
{
    assert(mutex->held);
    mutex->held = false;
    return pdPASS;
}

void vSemaphoreDelete(SemaphoreHandle_t mutex)
{
    assert(!mutex->held);
    --mutex_count;
}

int xTaskCreate(void (*task)(void *), const char *, unsigned, void *, unsigned,
                TaskHandle_t *handle)
{
    assert(mutexes[0].held && worker == nullptr);
    if (!task_create_ok) return 0;
    worker = task;
    *handle = &worker;
    return pdPASS;
}

void vTaskDelete(TaskHandle_t)
{
    assert(!mutexes[0].held && !mutexes[1].held);
    worker = nullptr;
}

esp_err_t nvs_flash_init(void)
{
    return ++init_calls == 1 ? ESP_ERR_NVS_NO_FREE_PAGES : ESP_OK;
}

esp_err_t nvs_flash_erase(void)
{
    ++erases;
    return ESP_OK;
}

esp_err_t nvs_open(const char *name, nvs_open_mode_t mode, nvs_handle_t *handle)
{
    assert(std::strcmp(name, "s3media_set") == 0 && !open);
    if (mode == NVS_READONLY && !namespace_exists) return ESP_ERR_NVS_NOT_FOUND;
    *handle = nvs_handle;
    staged = stored;
    ++opens;
    open = true;
    return ESP_OK;
}

void nvs_close(nvs_handle_t handle)
{
    assert(open && handle == nvs_handle);
    ++closes;
    open = false;
}

esp_err_t nvs_get_u8(nvs_handle_t handle, const char *key, uint8_t *value)
{
    assert(open && handle == nvs_handle);
    *value = std::strcmp(key, "rot") == 0 ? stored.auto_rotate : stored.accent_cyan;
    return ESP_OK;
}

esp_err_t nvs_get_u32(nvs_handle_t handle, const char *key, uint32_t *value)
{
    assert(open && handle == nvs_handle && std::strcmp(key, "mods") == 0);
    *value = stored.modules;
    return ESP_OK;
}

esp_err_t nvs_set_u8(nvs_handle_t handle, const char *key, uint8_t value)
{
    assert(open && handle == nvs_handle);
    if (std::strcmp(key, "rot") == 0) staged.auto_rotate = value;
    else staged.accent_cyan = value;
    return ESP_OK;
}

esp_err_t nvs_set_u32(nvs_handle_t handle, const char *key, uint32_t value)
{
    assert(open && handle == nvs_handle && std::strcmp(key, "mods") == 0);
    if (save_error != ESP_OK) return save_error;
    staged.modules = value;
    return ESP_OK;
}

esp_err_t nvs_commit(nvs_handle_t handle)
{
    assert(open && handle == nvs_handle);
    ++commits;
    stored = staged;
    namespace_exists = true;
    return ESP_OK;
}

int main()
{
    settings_t defaults{true, false, SETTINGS_MODULES_ALL};
    const settings_t first{true, false, SETTINGS_MODULE_CAMERA};
    const settings_t last{false, true, SETTINGS_MODULE_AUDIO | (1u << 31)};
    assert(settings_store_request_save(&first) == ESP_ERR_INVALID_STATE);
    assert(settings_store_save_now(&first) == ESP_ERR_INVALID_STATE);
    fail_mutex_at = 2;
    assert(settings_store_load(&defaults) == ESP_ERR_NO_MEM && mutex_count == 0);
    fail_mutex_at = 0;
    assert(settings_store_load(&defaults) == ESP_OK);
    assert(defaults.auto_rotate && !defaults.accent_cyan && defaults.modules == SETTINGS_MODULES_ALL);
    assert(init_calls == 3 && erases == 1 && closes == 0 && mutex_count == 2);
    assert(settings_store_load(nullptr) == ESP_ERR_INVALID_ARG);
    assert(settings_store_request_save(nullptr) == ESP_ERR_INVALID_ARG);
    assert(settings_store_save_now(nullptr) == ESP_ERR_INVALID_ARG);

    task_create_ok = false;
    assert(settings_store_request_save(&first) == ESP_ERR_NO_MEM && !worker);
    task_create_ok = true;
    assert(settings_store_request_save(&first) == ESP_OK);
    assert(settings_store_request_save(&last) == ESP_OK);
    worker(nullptr);
    assert(commits == 1 && !worker);
    assert(!stored.auto_rotate && stored.accent_cyan && stored.modules == SETTINGS_MODULE_AUDIO);

    assert(settings_store_request_save(&last) == ESP_OK);
    assert(settings_store_save_now(nullptr) == ESP_ERR_INVALID_ARG);
    worker(nullptr);
    assert(commits == 2 && stored.modules == SETTINGS_MODULE_AUDIO && !worker);

    assert(settings_store_request_save(&last) == ESP_OK);
    assert(settings_store_save_now(&first) == ESP_OK);
    worker(nullptr);
    assert(commits == 3 && stored.modules == SETTINGS_MODULE_CAMERA && !worker);

    save_error = ESP_ERR_NO_MEM;
    assert(settings_store_save_now(&last) == save_error);
    assert(commits == 3 && stored.modules == SETTINGS_MODULE_CAMERA);
    assert(settings_store_load(&defaults) == ESP_OK);
    assert(defaults.auto_rotate && !defaults.accent_cyan && defaults.modules == SETTINGS_MODULE_CAMERA);
    assert(opens == closes && !open);
    std::puts("PASS settings: NVS defaults/recovery, scoped handles, latest worker save, blocking save, failed save");
}
