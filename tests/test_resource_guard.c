#include <assert.h>
#include <stdio.h>
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "resource_guard.h"
#include "resource_policy.h"

struct HostMutex { bool held; };
static struct HostMutex startup;
static resource_memory_t available;
static bool create_ok;

SemaphoreHandle_t xSemaphoreCreateMutex(void)
{
    return create_ok ? &startup : NULL;
}

int xSemaphoreTake(SemaphoreHandle_t mutex, TickType_t ticks)
{
    assert(mutex == &startup && ticks == portMAX_DELAY && !mutex->held);
    mutex->held = true;
    return pdPASS;
}

int xSemaphoreGive(SemaphoreHandle_t mutex)
{
    assert(mutex == &startup && mutex->held);
    mutex->held = false;
    return pdPASS;
}

size_t heap_caps_get_free_size(unsigned caps)
{
    assert(caps & MALLOC_CAP_8BIT);
    return caps & MALLOC_CAP_SPIRAM ? available.psram_free : available.internal_free;
}

size_t heap_caps_get_largest_free_block(unsigned caps)
{
    assert(caps & MALLOC_CAP_8BIT);
    return caps & MALLOC_CAP_SPIRAM ? available.psram_largest : available.internal_largest;
}

int esp_reset_reason(void) { return 0; }
unsigned uxTaskGetStackHighWaterMark(TaskHandle_t handle) { assert(handle == NULL); return 0; }

int main(void)
{
    assert(resource_guard_begin(RESOURCE_REMOTE) == ESP_ERR_INVALID_STATE && !startup.held);
    resource_guard_end();
    assert(!startup.held);
    assert(resource_guard_init() == ESP_ERR_NO_MEM);
    create_ok = true;
    assert(resource_guard_init() == ESP_OK);

    available = (resource_memory_t){72 * 1024, 8 * 1024, 4608 * 1024, 2048 * 1024};
    assert(resource_guard_begin(RESOURCE_VOICE) == ESP_OK && startup.held);
    resource_guard_end();
    assert(!startup.held);
    --available.internal_free;
    assert(resource_guard_begin(RESOURCE_VOICE) == ESP_ERR_NO_MEM && !startup.held);
    assert(resource_guard_begin(RESOURCE_REMOTE) == ESP_OK);
    resource_guard_end();
    available.internal_free = 72 * 1024;
    --available.psram_largest;
    assert(resource_guard_begin(RESOURCE_VOICE) == ESP_ERR_NO_MEM && !startup.held);
    available.psram_largest = 2048 * 1024;
    --available.psram_free;
    assert(resource_guard_begin(RESOURCE_VOICE) == ESP_ERR_NO_MEM && !startup.held);
    available.internal_largest = 4 * 1024;
    assert(resource_guard_begin(RESOURCE_REMOTE) == ESP_ERR_NO_MEM && !startup.held);
    available.internal_largest = 8 * 1024;
    assert(resource_guard_begin(RESOURCE_REMOTE) == ESP_OK && startup.held);
    resource_guard_end();
    assert(!resource_memory_allows(available, (resource_feature_t)99));
    assert(resource_guard_begin((resource_feature_t)99) == ESP_ERR_NO_MEM && !startup.held);
    puts("PASS resources: startup allocation, heap boundaries, fragmentation, release and retry");
}
