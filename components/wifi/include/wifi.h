/* ESP32-S3 Wi-Fi HAL: asynchronous on-device setup. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"
#ifdef __cplusplus
extern "C" {
#endif

#define WIFI_SSID_MAX 32
#define WIFI_PASSWORD_MIN_BYTES 8
#define WIFI_PASSWORD_MAX_BYTES 63

typedef enum { WIFI_ST_OFF, WIFI_ST_IDLE, WIFI_ST_SCANNING, WIFI_ST_CONNECTING,
               WIFI_ST_CONNECTED, WIFI_ST_FAILED } wifi_state_t;
typedef struct { char ssid[33]; int8_t rssi; uint8_t secure; } wifi_ap_t;
typedef struct { wifi_state_t state; char ssid[33]; int8_t rssi; uint32_t ip; esp_err_t error; } wifi_status_t;

esp_err_t wifi_init(void);                      /* No credentials: STA idle; set up on device. */
int       wifi_scan_results(wifi_ap_t *out, int max);
void      wifi_get_status(wifi_status_t *out);
uint32_t  wifi_status_seq(void);

/* Non-blocking UI command API; poll snapshots above for results. */
typedef enum { WIFI_CMD_ENABLE, WIFI_CMD_DISABLE, WIFI_CMD_FORGET,
               WIFI_CMD_SCAN, WIFI_CMD_CONNECT } wifi_command_t;
esp_err_t wifi_request(wifi_command_t command);
esp_err_t wifi_request_connect(const char *ssid, const char *pass);
/* Completion of the queued operation; scan completion has a separate snapshot. */
void wifi_request_status(uint32_t *seq, wifi_command_t *command, esp_err_t *error);
void wifi_scan_status(uint32_t *seq, bool *busy, esp_err_t *error);

#ifdef __cplusplus
}
#endif
