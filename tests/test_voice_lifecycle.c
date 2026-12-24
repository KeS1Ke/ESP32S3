#include "audio_input.h"
#include "media.h"
#include "resource_guard.h"
#include "voice_control.h"
#include "voice_session.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include <assert.h>
#include <stddef.h>
#include <stdio.h>

struct HostMutex { bool held; };
static struct HostMutex mutex;
static bool create_ok = true;
static void (*queued_worker)(void *);
static bool queue_ok = true;
static media_audio_action_t last_action;
static unsigned accepted;
static unsigned stop_calls;
static esp_err_t stop_result;
static unsigned sessions;
static uint32_t first;

SemaphoreHandle_t xSemaphoreCreateMutex(void) { return &mutex; }
int xSemaphoreTake(SemaphoreHandle_t handle, TickType_t ticks)
{
    assert(handle == &mutex && !mutex.held && ticks == portMAX_DELAY);
    mutex.held = true;
    return pdTRUE;
}

int xSemaphoreGive(SemaphoreHandle_t handle)
{
    assert(handle == &mutex && mutex.held);
    mutex.held = false;
    return pdTRUE;
}

int xTaskCreate(void (*task)(void *), const char *name, unsigned stack,
                void *arg, unsigned priority, TaskHandle_t *handle)
{
    (void)name;
    (void)stack;
    (void)priority;
    assert(mutex.held && !queued_worker && !arg);
    if (!create_ok) return 0;
    queued_worker = task;
    *handle = &mutex;
    return pdPASS;
}

int xTaskCreatePinnedToCore(void (*task)(void *), const char *name, unsigned stack,
                            void *arg, unsigned priority, TaskHandle_t *handle, int core)
{
    (void)core;
    return xTaskCreate(task, name, stack, arg, priority, handle);
}

void vTaskDelete(TaskHandle_t task)
{
    assert(!task && !mutex.held && queued_worker);
    queued_worker = NULL;
}

esp_err_t resource_guard_init(void) { return ESP_OK; }
void resource_guard_log(const char *phase) { assert(phase); }

esp_err_t audio_input_stop(void)
{
    assert(!mutex.held);
    ++stop_calls;
    return stop_result;
}

bool media_audio_control(media_audio_action_t action)
{
    assert(mutex.held);
    if (!queue_ok) return false;
    last_action = action;
    ++accepted;
    return true;
}

static void check_status(bool enabled, voice_state_t state, esp_err_t err)
{
    voice_status_t snapshot;
    voice_control_status(&snapshot);
    assert(snapshot.enabled == enabled && snapshot.state == state && snapshot.error == err);
}

esp_err_t voice_session_run(uint32_t session, const voice_session_hooks_t *hooks)
{
    assert(hooks->current(session));
    check_status(true, VOICE_STARTING, ESP_OK);
    hooks->listening(session);
    check_status(true, VOICE_LISTENING, ESP_OK);
    if (++sessions == 1) {
        first = session;
        for (int id = 1; id <= 4; ++id) {
            assert(hooks->dispatch(session, id) && last_action == (media_audio_action_t)(id - 1));
        }
        assert(!hooks->dispatch(session, 0) && !hooks->dispatch(session, 5) && accepted == 4);
        queue_ok = false;
        assert(!hooks->dispatch(session, 1) && accepted == 4);
        voice_status_t snapshot;
        voice_control_status(&snapshot);
        assert(snapshot.last_command == 4);
        queue_ok = true;
        assert(voice_control_enable(false) == ESP_OK);
        check_status(false, VOICE_STOPPING, ESP_OK);
        assert(!hooks->current(session) && !hooks->dispatch(session, 3));
        assert(voice_control_enable(true) == ESP_OK);
        hooks->listening(session);
        check_status(true, VOICE_STARTING, ESP_OK);
        assert(!hooks->dispatch(session, 3));
    } else {
        assert(session != first && !hooks->dispatch(first, 3));
    }
    return ESP_FAIL;
}

static void run_worker(void)
{
    assert(queued_worker);
    queued_worker(NULL);
    assert(!queued_worker && !mutex.held);
}

int main(void)
{
    assert(voice_control_enable(true) == ESP_ERR_INVALID_STATE);
    assert(voice_control_init() == ESP_OK);
    check_status(false, VOICE_OFF, ESP_OK);
    assert(voice_control_enable(true) == ESP_OK);
    run_worker();
    assert(sessions == 2 && accepted == 4);
    check_status(false, VOICE_ERROR, ESP_FAIL);

    stop_result = ESP_FAIL;
    assert(voice_control_enable(false) == ESP_OK);
    check_status(false, VOICE_STOPPING, ESP_OK);
    run_worker();
    assert(stop_calls == 1);
    check_status(false, VOICE_ERROR, ESP_FAIL);
    stop_result = ESP_OK;
    assert(voice_control_enable(false) == ESP_OK);
    run_worker();
    assert(stop_calls == 2);
    check_status(false, VOICE_OFF, ESP_OK);

    create_ok = false;
    assert(voice_control_enable(true) == ESP_ERR_NO_MEM);
    check_status(false, VOICE_ERROR, ESP_ERR_NO_MEM);
    assert(!queued_worker);
    create_ok = true;
    assert(voice_control_enable(true) == ESP_OK);
    run_worker();
    assert(sessions == 3);
    puts("PASS voice lifecycle: current session, allowlist, full queue, rapid off/on, stale callbacks and teardown retry");
}
