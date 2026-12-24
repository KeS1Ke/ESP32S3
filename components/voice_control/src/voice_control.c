#include "voice_control.h"
#include "voice_policy.h"
#include "voice_session.h"
#include "resource_guard.h"
#include "audio_input.h"
#include "media.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static SemaphoreHandle_t lock;
static TaskHandle_t worker;
static voice_status_t status;
static uint32_t generation;

static bool current(uint32_t session)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    bool active = status.enabled && session == generation;
    xSemaphoreGive(lock);
    return active;
}

static void publish(uint32_t session, voice_state_t state, esp_err_t error)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    if (session == generation) {
        status.state = state;
        status.error = error;
        if (error != ESP_OK) status.enabled = false;
    }
    xSemaphoreGive(lock);
}

static bool command_to_audio_action(int id, media_audio_action_t *action)
{
    switch ((voice_command_id_t)id) {
    case VOICE_CMD_PLAY: *action = MEDIA_AUDIO_PLAY; return true;
    case VOICE_CMD_PAUSE: *action = MEDIA_AUDIO_PAUSE; return true;
    case VOICE_CMD_NEXT: *action = MEDIA_AUDIO_NEXT; return true;
    case VOICE_CMD_PREV: *action = MEDIA_AUDIO_PREV; return true;
    case VOICE_CMD_NONE:
    default: return false;
    }
}

static bool dispatch(uint32_t session, int id)
{
    media_audio_action_t action;
    if (!command_to_audio_action(id, &action)) return false;
    /* Linearize off and submission: once disable returns, no new command from
       this session can enter the FIFO. Already accepted media commands finish. */
    xSemaphoreTake(lock, portMAX_DELAY);
    bool accepted = status.enabled && generation == session &&
                    media_audio_control(action);
    if (accepted) status.last_command = id;
    xSemaphoreGive(lock);
    return accepted;
}

/* Only the worker touches the ADC. A failed shutdown invalidates every
   requested session so neither a stale result nor a rapid on/off hides it. */
static esp_err_t stop_input(void)
{
    esp_err_t err = audio_input_stop();
    if (err != ESP_OK) {
        xSemaphoreTake(lock, portMAX_DELAY);
        ++generation;
        status.enabled = false;
        status.state = VOICE_ERROR;
        status.error = err;
        xSemaphoreGive(lock);
    }
    return err;
}

static void finish_stop(uint32_t session)
{
    esp_err_t err = stop_input();
    if (err == ESP_OK) publish(session, VOICE_OFF, ESP_OK);
}

static void listening(uint32_t session)
{
    publish(session, VOICE_LISTENING, ESP_OK);
}

static const voice_session_hooks_t voice_hooks = {
    .current = current,
    .listening = listening,
    .dispatch = dispatch,
    .stop_input = stop_input,
};

static bool retire_if_idle(void)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    bool idle = !status.enabled && status.state != VOICE_STOPPING;
    if (idle) worker = NULL;
    xSemaphoreGive(lock);
    return idle;
}

static void voice_worker(void *arg)
{
    (void)arg;
    for (;;) {
        xSemaphoreTake(lock, portMAX_DELAY);
        uint32_t session = generation;
        bool enabled = status.enabled;
        bool stopping = status.state == VOICE_STOPPING;
        xSemaphoreGive(lock);
        if (!enabled) {
            if (stopping) finish_stop(session);
            if (retire_if_idle()) {
                resource_guard_log("voice worker retiring");
                vTaskDelete(NULL); /* Idle task reclaims the dynamically allocated stack. */
                return;
            }
            continue;
        }
        publish(session, VOICE_STARTING, ESP_OK);
        esp_err_t err = voice_session_run(session, &voice_hooks);
        publish(session, err == ESP_OK ? VOICE_OFF : VOICE_ERROR, err);
    }
}

esp_err_t voice_control_init(void)
{
    if (lock) return ESP_OK;
    esp_err_t err = resource_guard_init();
    if (err != ESP_OK) return err;
    lock = xSemaphoreCreateMutex();
    return lock ? ESP_OK : ESP_ERR_NO_MEM;
}

esp_err_t voice_control_enable(bool enabled)
{
    if (!lock) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(lock, portMAX_DELAY);
    if (status.enabled != enabled || status.state == VOICE_ERROR) {
        ++generation;
        status.enabled = enabled;
        status.state = enabled ? VOICE_STARTING : VOICE_STOPPING;
        status.last_command = 0;
        status.error = ESP_OK;
    }
    esp_err_t err = ESP_OK;
    if (!worker && (status.enabled || status.state == VOICE_STOPPING)) {
        if (xTaskCreatePinnedToCore(voice_worker, "voice", 8192, NULL, 4, &worker, 1) != pdPASS) {
            worker = NULL;
            status.enabled = false;
            status.state = VOICE_ERROR;
            status.error = err = ESP_ERR_NO_MEM;
        }
    }
    xSemaphoreGive(lock);
    return err;
}

void voice_control_status(voice_status_t *out)
{
    if (!out) return;
    if (!lock) { *out = (voice_status_t){.state = VOICE_ERROR, .error = ESP_ERR_INVALID_STATE}; return; }
    xSemaphoreTake(lock, portMAX_DELAY);
    *out = status;
    xSemaphoreGive(lock);
}

const char *voice_control_state_text(voice_state_t state)
{
    switch (state) {
    case VOICE_OFF: return "Mic off";
    case VOICE_STARTING: return "Starting...";
    case VOICE_LISTENING: return "Listening";
    case VOICE_STOPPING: return "Stopping...";
    case VOICE_ERROR: return "Voice error - retry";
    }
    return "Voice error";
}
