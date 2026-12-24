#include "resource_guard.h"
#include "resource_policy.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static SemaphoreHandle_t startup;
static const char *TAG = "resource_guard";

static resource_memory_t memory(void)
{
    const unsigned internal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    const unsigned external = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    return (resource_memory_t){heap_caps_get_free_size(internal), heap_caps_get_largest_free_block(internal),
                               heap_caps_get_free_size(external), heap_caps_get_largest_free_block(external)};
}

void resource_guard_log(const char *phase)
{
    resource_memory_t m = memory();
    ESP_LOGI(TAG, "%s: internal free=%u largest=%u; PSRAM free=%u largest=%u; task stack minimum=%u bytes",
             phase, (unsigned)m.internal_free, (unsigned)m.internal_largest,
             (unsigned)m.psram_free, (unsigned)m.psram_largest,
             (unsigned)uxTaskGetStackHighWaterMark(NULL));
}

void resource_guard_boot_report(void)
{
    ESP_LOGI(TAG, "boot reset_reason=%d (panic=%d, task_wdt=%d, brownout=%d)",
             (int)esp_reset_reason(), (int)ESP_RST_PANIC, (int)ESP_RST_TASK_WDT, (int)ESP_RST_BROWNOUT);
    resource_guard_log("boot");
}

esp_err_t resource_guard_init(void)
{
    /* Initialization is serial in app_main, before either feature can start. */
    if (!startup) startup = xSemaphoreCreateMutex();
    return startup ? ESP_OK : ESP_ERR_NO_MEM;
}

static const char *feature_phase(resource_feature_t feature)
{
    switch (feature) {
    case RESOURCE_VOICE:  return "voice admission";
    case RESOURCE_REMOTE: return "remote admission";
    default:              return "unknown admission";
    }
}

esp_err_t resource_guard_begin(resource_feature_t feature)
{
    if (!startup) return ESP_ERR_INVALID_STATE;
    if (xSemaphoreTake(startup, portMAX_DELAY) != pdTRUE) return ESP_ERR_TIMEOUT;
    resource_guard_log(feature_phase(feature));
    if (!resource_memory_allows(memory(), feature)) {
        ESP_LOGW(TAG, "startup refused: insufficient heap/headroom or fragmentation");
        xSemaphoreGive(startup);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void resource_guard_end(void)
{
    if (!startup) {
        ESP_LOGE(TAG, "resource_guard_end called before init");
        return;
    }
    resource_guard_log("startup finished");
    if (xSemaphoreGive(startup) != pdTRUE) {
        ESP_LOGW(TAG, "resource_guard_end called without active begin");
    }
}
