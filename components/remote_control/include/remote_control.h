#pragma once
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool enabled;
    bool running;
    bool paired;
    esp_err_t error;
    char address[48];
    char pin[7]; /* Physical display only; never returned over HTTP/logged. */
} remote_status_t;

/* Init once before UI. Starts no HTTP listener until enabled on the device. */
esp_err_t remote_control_init(void);
esp_err_t remote_control_enable(bool enabled);
void remote_control_status(remote_status_t *out);

#ifdef __cplusplus
}
#endif
