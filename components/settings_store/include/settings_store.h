/* ESP32-S3 settings persistence (NVS namespace "s3media_set").
 * settings_store_init() is idempotent and safe to call before or after
 * wifi_init(): both use the default NVS partition, nvs_flash_init() is
 * refcount-free and returns ESP_OK when already initialised. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Desktop feature blocks. The mask in settings_t.modules decides which menu
 * pages exist and which boot steps run, so the bit values are persisted --
 * never renumber them. All blocks are enabled by default. */
typedef enum {
    SETTINGS_MODULE_SETTING = 1u << 0,
    SETTINGS_MODULE_GALLERY = 1u << 1,
    SETTINGS_MODULE_VIDEO = 1u << 2,
    SETTINGS_MODULE_AUDIO = 1u << 3,
    SETTINGS_MODULE_CAMERA = 1u << 4,
} settings_module_t;

#define SETTINGS_MODULES_MEDIA \
    ((uint32_t)(SETTINGS_MODULE_GALLERY | SETTINGS_MODULE_VIDEO | SETTINGS_MODULE_AUDIO | SETTINGS_MODULE_CAMERA))
#define SETTINGS_MODULES_ALL \
    ((uint32_t)(SETTINGS_MODULES_MEDIA | SETTINGS_MODULE_SETTING))
#define SETTINGS_MODULE_ON(mask, module) (((uint32_t)(mask) & (uint32_t)(module)) != 0)

typedef struct {
    bool auto_rotate;
    bool accent_cyan;
    /* Bits of settings_module_t. Callers seed this with SETTINGS_MODULES_ALL;
       keys never written keep the caller's defaults. */
    uint32_t modules;
} settings_t;

esp_err_t settings_store_init(void);
/* Fills *out; keys never written keep the caller's defaults. */
esp_err_t settings_store_load(settings_t *out);
/* Non-blocking latest-value command for UI callers (requires settings_store_init). */
esp_err_t settings_store_request_save(const settings_t *in);
/* Blocking final save for callers that restart right after: supersedes a save
 * still queued by the worker and waits for its in-flight write, so the
 * persisted snapshot cannot be overwritten by an older one afterwards. */
esp_err_t settings_store_save_now(const settings_t *in);
#ifdef __cplusplus
}
#endif
