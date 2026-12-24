/* Commands from LVGL; lifecycle, capture and SD work run on the media task. */
#include "media.h"
#include "media_internal.h"
#include <string.h>

#include "freertos/FreeRTOS.h"
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
#define LOCK() portENTER_CRITICAL(&s_lock)
#define UNLOCK() portEXIT_CRITICAL(&s_lock)

static bool s_visible, s_capture;
static media_camera_info_t s_info;

void media_camera_visible(bool visible)
{
    LOCK();
    s_visible = visible;
    UNLOCK();
    if (visible) media_view_halt();
}

esp_err_t media_camera_capture(void)
{
    if (!media_ready()) return ESP_ERR_INVALID_STATE;
    LOCK();
    if (!s_visible || s_info.busy) {
        UNLOCK();
        return ESP_ERR_INVALID_STATE;
    }
    s_info.busy = true;
    s_capture = true;
    UNLOCK();
    return ESP_OK;
}

void media_camera_info(media_camera_info_t *out)
{
    if (!out) return;
    LOCK();
    *out = s_info;
    UNLOCK();
}

void media_camera_control_poll(bool sd_ready)
{
    LOCK();
    bool visible = s_visible;
    bool capture = s_capture;
    s_capture = false;
    UNLOCK();

    if (visible && camera_state() == CAMERA_STATE_CLOSED) {
        (void)camera_open();
    } else if (!visible && camera_state() != CAMERA_STATE_CLOSED) {
        camera_close();
    }
    if (!capture) return;

    camera_still_t still = {0};
    char path[96] = {0};
    esp_err_t err = (!visible || !sd_ready) ? ESP_ERR_INVALID_STATE :
                    camera_capture_still(&still, 2000);
    if (err == ESP_OK) err = media_capture_save(&still, path, sizeof(path));
    camera_still_free(&still);
    int count = 0;
    if (err == ESP_OK) {
        media_capture_catalog_changed(path);
        count = media_capture_count();
    }
    LOCK();
    s_info.error = err;
    if (err == ESP_OK) {
        s_info.count = count;
    }
    s_info.busy = false;
    s_info.seq++;
    UNLOCK();
}
