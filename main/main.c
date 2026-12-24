#include "board.h"
#include "esp_log.h"
#include "resource_guard.h"
#include "media.h"
#include "settings_store.h"
#include "ui.h"
#include "voice_control.h"
#include "remote_control.h"
#include "wifi.h"

static const char *TAG = "s3media_menu";

void app_main(void)
{
    ESP_LOGI(TAG, "Starting S3 Media LVGL 9 orientation-aware menu (320x240 initial)");
    if (resource_guard_init() != ESP_OK) ESP_LOGW(TAG, "resource guard init failed");
    resource_guard_boot_report();
    /* NVS first: settings_store and wifi share the default partition; both
       init paths are idempotent, and the module mask is read before any module
       can start. */
    settings_t settings = {.auto_rotate = true, .accent_cyan = false, .modules = SETTINGS_MODULES_ALL};
    if (settings_store_init() != ESP_OK || settings_store_load(&settings) != ESP_OK) {
        ESP_LOGW(TAG, "settings unavailable; every module stays enabled");
        settings.modules = SETTINGS_MODULES_ALL;
    }
    /* The saved mask decides which boot steps run. Wi-Fi serves the Setting
       page (its Wi-Fi entry and the voice/phone rows); the media suite is one
       task shared by Gallery, Video, Audio and Camera. */
    const bool wifi_module = SETTINGS_MODULE_ON(settings.modules, SETTINGS_MODULE_SETTING);
    const bool media_module = SETTINGS_MODULE_ON(settings.modules, SETTINGS_MODULES_MEDIA);
    const bool audio_module = SETTINGS_MODULE_ON(settings.modules, SETTINGS_MODULE_AUDIO);
    board_init(media_module);
    if (wifi_module) {
        /* No saved credentials: wait for on-device Wi-Fi setup in STA mode. */
        if (wifi_init() != ESP_OK) ESP_LOGW(TAG, "wifi_init failed");
    } else {
        ESP_LOGI(TAG, "Wi-Fi skipped: Setting is disabled");
    }
    /* Media cannot report failure to the caller: a task that never started
       only shows up in the serial log. */
    if (media_module) {
        media_start(board_i2c_bus(), board_aw9523(), audio_module);
    } else {
        ESP_LOGI(TAG, "Media skipped: Gallery, Video, Audio and Camera are disabled");
    }
    /* Voice control dispatches to the audio player and loads the speech model
       when enabled; phone control starts idle and is module-independent. */
    if (audio_module) {
        if (voice_control_init() != ESP_OK) ESP_LOGW(TAG, "voice control unavailable");
    } else {
        ESP_LOGI(TAG, "Voice control skipped: Audio is disabled");
    }
    if (remote_control_init() != ESP_OK) ESP_LOGW(TAG, "phone control unavailable");
    ui_start(&settings);
}
