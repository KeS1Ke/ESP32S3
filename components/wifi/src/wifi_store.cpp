/* NVS credential storage (namespace "s3media_wifi", keys "ssid"/"pass").
 * Credentials live only in NVS (enable NVS encryption for at-rest protection). */
#include <string.h>
#include "nvs.h"
#include "wifi_priv.h"

#define NS "s3media_wifi"

namespace {
class NvsHandle {
public:
    NvsHandle() = default;
    ~NvsHandle() { if (open_) nvs_close(h_); }
    NvsHandle(const NvsHandle &) = delete;
    NvsHandle &operator=(const NvsHandle &) = delete;
    NvsHandle(NvsHandle &&) = delete;
    NvsHandle &operator=(NvsHandle &&) = delete;

    esp_err_t open(const char *ns, nvs_open_mode_t mode)
    {
        if (open_) { nvs_close(h_); open_ = false; }
        esp_err_t err = nvs_open(ns, mode, &h_);
        open_ = (err == ESP_OK);
        return err;
    }
    nvs_handle_t get() const { return h_; }

private:
    nvs_handle_t h_{0};
    bool open_{false};
};
}

esp_err_t wifi_store_load(char ssid[WIFI_SSID_MAX + 1], char pass[WIFI_PASS_MAX + 1])
{
    NvsHandle nvs;
    esp_err_t err = nvs.open(NS, NVS_READONLY);
    if (err != ESP_OK) return err;              /* NOT_FOUND when never written */
    size_t sl = WIFI_SSID_MAX + 1, pl = WIFI_PASS_MAX + 1;
    err = nvs_get_str(nvs.get(), "ssid", ssid, &sl);
    if (err == ESP_OK) {
        err = nvs_get_str(nvs.get(), "pass", pass, &pl);
        if (err == ESP_ERR_NVS_NOT_FOUND) { pass[0] = '\0'; err = ESP_OK; }
    }
    if (err != ESP_OK || ssid[0] == '\0') {
        wifi_secure_zero(pass, WIFI_PASS_MAX + 1);
        return err != ESP_OK ? err : ESP_ERR_NVS_NOT_FOUND;
    }
    return ESP_OK;
}

esp_err_t wifi_store_save(const char *ssid, const char *pass)
{
    NvsHandle nvs;
    esp_err_t err = nvs.open(NS, NVS_READWRITE);
    if (err != ESP_OK) return err;
    err = nvs_set_str(nvs.get(), "ssid", ssid);
    if (err == ESP_OK) err = nvs_set_str(nvs.get(), "pass", pass);
    if (err == ESP_OK) err = nvs_commit(nvs.get());
    return err;
}

esp_err_t wifi_store_erase(void)
{
    NvsHandle nvs;
    esp_err_t err = nvs.open(NS, NVS_READWRITE);
    if (err != ESP_OK) return err;
    err = nvs_erase_key(nvs.get(), "ssid");
    if (err == ESP_ERR_NVS_NOT_FOUND) err = ESP_OK;
    if (err == ESP_OK) {
        err = nvs_erase_key(nvs.get(), "pass");
        if (err == ESP_ERR_NVS_NOT_FOUND) err = ESP_OK;
    }
    if (err == ESP_OK) err = nvs_commit(nvs.get());
    return err;
}

bool wifi_store_load_enabled(void)
{
    NvsHandle nvs;
    if (nvs.open(NS, NVS_READONLY) != ESP_OK) return true;
    uint8_t enabled = 1;
    return nvs_get_u8(nvs.get(), "en", &enabled) != ESP_OK || enabled != 0;
}

esp_err_t wifi_store_save_enabled(bool on)
{
    NvsHandle nvs;
    esp_err_t err = nvs.open(NS, NVS_READWRITE);
    if (err != ESP_OK) return err;
    err = nvs_set_u8(nvs.get(), "en", on ? 1 : 0);
    return err == ESP_OK ? nvs_commit(nvs.get()) : err;
}
