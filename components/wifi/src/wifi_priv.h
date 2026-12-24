#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include "wifi.h"

/* Keep the historical NVS/driver capacity for already stored credentials. */
#define WIFI_PASS_MAX 64

static inline bool wifi_credentials_lengths_valid(size_t ssid, size_t pass)
{
    return ssid > 0 && ssid <= WIFI_SSID_MAX && pass <= WIFI_PASSWORD_MAX_BYTES &&
           (pass == 0 || pass >= WIFI_PASSWORD_MIN_BYTES);
}

static inline void wifi_secure_zero(void *p, size_t n)
{
    volatile unsigned char *v = (volatile unsigned char *)p;
    while (n--) *v++ = 0;
}

#ifdef __cplusplus
extern "C" {
#endif

/* NVS namespace "s3media_wifi". */
esp_err_t wifi_store_load(char ssid[WIFI_SSID_MAX + 1], char pass[WIFI_PASS_MAX + 1]);
esp_err_t wifi_store_save(const char *ssid, const char *pass);
esp_err_t wifi_store_erase(void);
bool wifi_store_load_enabled(void);
esp_err_t wifi_store_save_enabled(bool on);

/* wifi_scan.c */
esp_err_t wifi_scan_kick(void);
void      wifi_scan_on_done(void);
int       wifi_scan_copy(wifi_ap_t *out, int max);

/* wifi.c internals (blocking lifecycle operations invoked by wifi_control worker) */
esp_err_t wifi_set_enabled(bool on);
esp_err_t wifi_scan_start(void);
esp_err_t wifi_connect(const char *ssid, const char *pass, bool save);
esp_err_t wifi_forget(void);
void      wifi_priv_scan_finished(esp_err_t error);

/* wifi_control.c */
esp_err_t wifi_control_start(void);

#ifdef __cplusplus
}
#endif
