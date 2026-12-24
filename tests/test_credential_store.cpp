#include "nvs.h"
#include "nvs_flash.h"
#include "wifi_priv.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <string_view>

namespace {
constexpr nvs_handle_t wifi_handle = 2;
nvs_handle_t current_handle;
bool handle_open;
bool force_zero_handle;
esp_err_t enabled_write_result;
unsigned opened, closed, erased_ssid, erased_pass;
esp_err_t erase_ssid_result = ESP_OK;
esp_err_t erase_pass_result = ESP_OK;
char legacy_password[WIFI_PASS_MAX + 1];
}

esp_err_t nvs_flash_init(void) { return ESP_OK; }
esp_err_t nvs_flash_erase(void) { return ESP_OK; }

esp_err_t nvs_open(const char *space, nvs_open_mode_t, nvs_handle_t *handle)
{
    assert(!handle_open);
    assert(std::string_view(space) == "s3media_wifi");
    current_handle = force_zero_handle ? 0 : wifi_handle;
    handle_open = true;
    *handle = current_handle;
    ++opened;
    return ESP_OK;
}

void nvs_close(nvs_handle_t handle)
{
    assert(handle_open && handle == current_handle);
    handle_open = false;
    current_handle = 0;
    ++closed;
}

esp_err_t nvs_get_str(nvs_handle_t handle, const char *key, char *out, size_t *length)
{
    assert(handle_open && handle == current_handle);
    const std::string_view name(key);
    assert(name == "ssid" || name == "pass");
    const char *value = name == "ssid" ? "network" : legacy_password;
    if (!*value) return ESP_ERR_NVS_NOT_FOUND;
    const size_t needed = std::strlen(value) + 1;
    assert(needed <= *length);
    std::memcpy(out, value, needed);
    *length = needed;
    return ESP_OK;
}

esp_err_t nvs_set_str(nvs_handle_t handle, const char *, const char *)
{
    assert(handle_open && handle == current_handle);
    return ESP_OK;
}

esp_err_t nvs_erase_key(nvs_handle_t handle, const char *key)
{
    assert(handle_open && handle == current_handle);
    const std::string_view name(key);
    assert(name == "ssid" || name == "pass");
    if (name == "ssid") { ++erased_ssid; return erase_ssid_result; }
    ++erased_pass;
    return erase_pass_result;
}

esp_err_t nvs_commit(nvs_handle_t handle)
{
    assert(handle_open && handle == current_handle);
    return ESP_OK;
}

esp_err_t nvs_erase_all(nvs_handle_t) { assert(false && "must preserve 'en' key"); return ESP_FAIL; }
esp_err_t nvs_get_u8(nvs_handle_t, const char *, uint8_t *out) { *out = 0; return ESP_OK; }
esp_err_t nvs_set_u8(nvs_handle_t, const char *, uint8_t) { return enabled_write_result; }

int main()
{
    std::memset(legacy_password, 'a', WIFI_PASS_MAX);
    char ssid[WIFI_SSID_MAX + 1], pass[WIFI_PASS_MAX + 1];
    assert(wifi_store_load(ssid, pass) == ESP_OK && std::strlen(pass) == WIFI_PASS_MAX);
    assert(!wifi_store_load_enabled());
    enabled_write_result = ESP_FAIL;
    assert(wifi_store_save_enabled(true) == ESP_FAIL);

    /* NvsHandle tracks open state via flag, not handle != 0. */
    force_zero_handle = true;
    const unsigned zero_opened = opened;
    assert(!wifi_store_load_enabled() && opened == zero_opened + 1 && closed == opened);
    force_zero_handle = false;

    /* wifi_store_erase deletes only ssid/pass and preserves radio "en". */
    assert(wifi_store_erase() == ESP_OK && erased_ssid == 1 && erased_pass == 1);
    assert(!wifi_store_load_enabled());
    erase_ssid_result = ESP_ERR_NVS_NOT_FOUND;
    erase_pass_result = ESP_ERR_NVS_NOT_FOUND;
    assert(wifi_store_erase() == ESP_OK && erased_ssid == 2 && erased_pass == 2);
    erase_ssid_result = ESP_FAIL;
    assert(wifi_store_erase() == ESP_FAIL);
    erase_ssid_result = erase_pass_result = ESP_OK;

    assert(!handle_open && current_handle == 0 && opened == closed);
    std::puts("PASS wifi credential store: NVS close, selective erase, zero-handle and Wi-Fi errors");
}
