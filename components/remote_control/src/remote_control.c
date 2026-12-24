#include "remote_control.h"
#include "remote_protocol.h"
#include "resource_guard.h"
#include "camera.h"
#include "media.h"
#include "voice_control.h"
#include "cJSON.h"
#include "esp_attr.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>
#include <sys/stat.h>

#define REMOTE_PORT 8080
#define REMOTE_PREVIEW_GRAB_TIMEOUT_MS 40
#ifndef HTTPD_SOCK_ERR_TIMEOUT
#define HTTPD_SOCK_ERR_TIMEOUT (-3)
#endif
static const char *TAG = "remote_control";
static SemaphoreHandle_t lock;
static TaskHandle_t worker;
static remote_status_t status;
static uint32_t generation;
static char token[33];
static unsigned bad_pins;
static int64_t locked_until;
static httpd_handle_t server;
extern const char remote_html_start[] __asm__("_binary_remote_html_start");
extern const char remote_html_end[] __asm__("_binary_remote_html_end");

static void secure_zero(void *p, size_t n)
{
    volatile unsigned char *v = (volatile unsigned char *)p;
    while (n--) *v++ = 0;
}

static bool sta_host(char *host, size_t cap)
{
    esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_ip_info_t ip;
    if (!netif || !esp_netif_is_netif_up(netif) ||
        esp_netif_get_ip_info(netif, &ip) != ESP_OK || !ip.ip.addr) return false;
    snprintf(host, cap, IPSTR ":%d", IP2STR(&ip.ip), REMOTE_PORT);
    return true;
}

/* Check the numeric station address to prevent DNS rebinding. No CORS; a
   browser Origin, when present, must exactly match the same http://Host. */
static bool host_allowed(httpd_req_t *req)
{
    char host[48], expected[48], origin[64], same[64];
    if (httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host)) != ESP_OK) return false;
    bool ok = sta_host(expected, sizeof(expected)) && strcmp(host, expected) == 0;
    if (!ok) return false;
    if (httpd_req_get_hdr_value_len(req, "Origin")) {
        snprintf(same, sizeof(same), "http://%s", host);
        if (httpd_req_get_hdr_value_str(req, "Origin", origin, sizeof(origin)) != ESP_OK || strcmp(origin, same))
            return false;
    }
    return true;
}

static esp_err_t reply(httpd_req_t *req, const char *code, const char *body)
{
    httpd_resp_set_status(req, code);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
    bool close = code[0] == '4' || code[0] == '5';
    if (close) httpd_resp_set_hdr(req, "Connection", "close");
    esp_err_t err = httpd_resp_sendstr(req, body);
    /* Do not reuse a socket with an unread/rejected request body. */
    return close ? ESP_FAIL : err;
}

/* Called while lock is held, including immediately before mutations. */
static bool authorized(httpd_req_t *req)
{
    char auth[48];
    return status.enabled && status.running && status.paired &&
        httpd_req_get_hdr_value_str(req, "Authorization", auth, sizeof(auth)) == ESP_OK &&
        strlen(auth) == 39 && memcmp(auth, "Bearer ", 7) == 0 && remote_equal(auth + 7, token, 32);
}

static bool paired_request(httpd_req_t *req)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    bool ok = authorized(req);
    xSemaphoreGive(lock);
    return ok;
}

static bool require_paired(httpd_req_t *req, esp_err_t *err_out)
{
    if (!host_allowed(req)) {
        *err_out = reply(req, "403 Forbidden", "{\"error\":\"host\"}");
        return false;
    }
    if (!paired_request(req)) {
        *err_out = reply(req, "401 Unauthorized", "{\"error\":\"pair_required\"}");
        return false;
    }
    return true;
}

static esp_err_t body_read(httpd_req_t *req, char *body, size_t cap)
{
    if (req->content_len == 0 || req->content_len >= cap) return ESP_ERR_INVALID_SIZE;
    size_t got = 0;
    const int64_t deadline = esp_timer_get_time() + 2000000;
    while (got < req->content_len) {
        if (esp_timer_get_time() >= deadline) return ESP_ERR_TIMEOUT;
        int n = httpd_req_recv(req, body + got, req->content_len - got);
        if (n == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (n <= 0) return ESP_ERR_TIMEOUT;
        got += (size_t)n;
    }
    body[got] = 0;
    return ESP_OK;
}

static esp_err_t root(httpd_req_t *req)
{
    if (!host_allowed(req)) return reply(req, "403 Forbidden", "{\"error\":\"host\"}");
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "X-Frame-Options", "DENY");
    httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
    httpd_resp_set_hdr(req, "Referrer-Policy", "no-referrer");
    httpd_resp_set_hdr(req, "Content-Security-Policy", "default-src 'none'; style-src 'unsafe-inline'; script-src 'unsafe-inline'; connect-src 'self'; img-src 'self' data:; frame-ancestors 'none'; base-uri 'none'; form-action 'self'");
    return httpd_resp_send(req, remote_html_start, remote_html_end - remote_html_start - 1);
}

static esp_err_t pair(httpd_req_t *req)
{
    if (!host_allowed(req)) return reply(req, "403 Forbidden", "{\"error\":\"host\"}");
    char body[8] = {0};
    if (body_read(req, body, sizeof(body)) != ESP_OK || req->content_len != 6) {
        secure_zero(body, sizeof(body));
        return reply(req, "400 Bad Request", "{\"error\":\"six_digits_required\"}");
    }
    xSemaphoreTake(lock, portMAX_DELAY);
    int64_t now = esp_timer_get_time();
    const char *code = "403 Forbidden", *error = "{\"error\":\"wrong_pin\"}";
    char response[64];
    /* A zero PIN means no session is ready to pair: enable() clears the PIN and
       token before the worker has swapped the listener, so an all-zero body must
       never compare equal to the stored code. */
    if (!status.enabled || !status.running || status.paired || status.pin[0] == 0) {
        code = "409 Conflict"; error = "{\"error\":\"restart_remote_on_device\"}";
    } else if (locked_until > now) {
        code = "429 Too Many Requests"; error = "{\"error\":\"retry_after_60_seconds\"}";
    } else if (remote_equal(body, status.pin, 6)) {
        status.paired = true;
        secure_zero(status.pin, sizeof(status.pin));
        snprintf(response, sizeof(response), "{\"token\":\"%s\"}", token);
        code = "200 OK"; error = response;
    } else if (++bad_pins >= 5) {
        bad_pins = 0;
        locked_until = now + 60000000;
        code = "429 Too Many Requests"; error = "{\"error\":\"retry_after_60_seconds\"}";
    }
    secure_zero(body, sizeof(body));
    xSemaphoreGive(lock);
    return reply(req, code, error);
}

static esp_err_t snapshot(httpd_req_t *req)
{
    esp_err_t err;
    if (!require_paired(req, &err)) return err;
    media_audio_info_t audio;
    voice_status_t voice;
    media_camera_info_t camera;
    media_audio_info(&audio);
    voice_control_status(&voice);
    media_camera_info(&camera);
    char json[512];
    /* Only numeric/boolean fields: no unescaped SD names, SSIDs or credentials. */
    snprintf(json, sizeof(json),
        "{\"state\":%d,\"track\":%d,\"tracks\":%d,\"position_ms\":%d,\"duration_ms\":%d,"
        "\"volume\":%d,\"sd_ready\":%s,\"voice_enabled\":%s,\"voice_state\":%d,\"voice_error\":%d,"
        "\"camera_ready\":%s,\"last_command\":%d,\"capture_busy\":%s,\"capture_count\":%d,\"capture_seq\":%lu,\"capture_error\":%d}",
        audio.state, audio.count ? audio.index + 1 : 0, audio.count, audio.position_ms, audio.duration_ms,
        media_audio_volume(), media_sd_ready() ? "true" : "false", voice.enabled ? "true" : "false",
        voice.state, (int)voice.error, camera_state() == CAMERA_STATE_STREAMING ? "true" : "false", voice.last_command, camera.busy ? "true" : "false", camera.count,
        (unsigned long)camera.seq, (int)camera.error);
    return reply(req, "200 OK", json);
}

static esp_err_t command(httpd_req_t *req)
{
    /* Reject unauthenticated bodies before reading them, then recheck at commit. */
    esp_err_t err;
    if (!require_paired(req, &err)) return err;
    char body[32];
    err = body_read(req, body, sizeof(body));
    if (err != ESP_OK) return reply(req, "400 Bad Request", "{\"error\":\"invalid_body\"}");
    int value = 0;
    remote_command_t cmd = remote_parse(body, req->content_len, &value);
    if (cmd == REMOTE_INVALID) return reply(req, "400 Bad Request", "{\"error\":\"unknown_command\"}");
    xSemaphoreTake(lock, portMAX_DELAY);
    if (!authorized(req)) {
        xSemaphoreGive(lock);
        return reply(req, "401 Unauthorized", "{\"error\":\"pair_required\"}");
    }
    bool accepted = false;
    switch (cmd) {
    case REMOTE_PLAY: accepted = media_audio_control(MEDIA_AUDIO_PLAY); break;
    case REMOTE_PAUSE: accepted = media_audio_control(MEDIA_AUDIO_PAUSE); break;
    case REMOTE_NEXT: accepted = media_audio_control(MEDIA_AUDIO_NEXT); break;
    case REMOTE_PREVIOUS: accepted = media_audio_control(MEDIA_AUDIO_PREV); break;
    case REMOTE_VOLUME: media_audio_set_volume(value); accepted = true; break;
    case REMOTE_VOICE_ON: accepted = voice_control_enable(true) == ESP_OK; break;
    case REMOTE_VOICE_OFF: accepted = voice_control_enable(false) == ESP_OK; break;
    case REMOTE_CAPTURE: accepted = media_camera_capture() == ESP_OK; break;
    case REMOTE_INVALID: break;
    }
    xSemaphoreGive(lock);
    return accepted ? reply(req, "202 Accepted", "{\"accepted\":true}") :
                      reply(req, "409 Conflict", "{\"error\":\"not_ready_or_busy\"}");
}

/* HTTP task owns upload state; worker cleans it only after httpd_stop joins. */
#define UPLOAD_LIMIT (128U * 1024U * 1024U)
#define UPLOAD_CHUNK (32U * 1024U)
static EXT_RAM_BSS_ATTR char upload_buffer[4096];
static struct {
    char path[128], temporary[160], id[17];
    FILE *file;
    size_t total, received;
    int64_t touched;
} upload;

static void upload_clear(void)
{
    if (upload.file) fclose(upload.file);
    if (upload.temporary[0]) remove(upload.temporary);
    memset(&upload, 0, sizeof(upload));
}

static esp_err_t camera_preview(httpd_req_t *req)
{
    esp_err_t err;
    if (!require_paired(req, &err)) return err;
    camera_still_t still = {0};
    if (camera_capture_still(&still, REMOTE_PREVIEW_GRAB_TIMEOUT_MS) != ESP_OK)
        return reply(req, "409 Conflict", "{\"error\":\"camera_not_ready\"}");
    if (still.is_jpeg || still.width != CAMERA_FRAME_W || still.height != CAMERA_FRAME_H ||
        still.len != CAMERA_FRAME_W * CAMERA_FRAME_H * 2) {
        camera_still_free(&still);
        return reply(req, "503 Service Unavailable", "{\"error\":\"frame_format\"}");
    }
    if (!paired_request(req)) {
        camera_still_free(&still);
        return reply(req, "401 Unauthorized", "{\"error\":\"pair_required\"}");
    }
    httpd_resp_set_type(req, "application/octet-stream");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
    err = httpd_resp_send(req, (const char *)still.data, still.len);
    camera_still_free(&still);
    return err;
}

static esp_err_t upload_start(httpd_req_t *req)
{
    esp_err_t err;
    if (!require_paired(req, &err)) return err;
    if (!media_sd_ready()) return reply(req, "409 Conflict", "{\"error\":\"sd_not_ready\"}");
    char body[512];
    if (body_read(req, body, sizeof(body)) != ESP_OK)
        return reply(req, "400 Bad Request", "{\"error\":\"invalid_body\"}");
    cJSON *json = cJSON_Parse(body);
    const cJSON *name = cJSON_GetObjectItemCaseSensitive(json, "name");
    const cJSON *size = cJSON_GetObjectItemCaseSensitive(json, "size");
    const char *dir = cJSON_IsString(name) ? remote_upload_directory(name->valuestring) : NULL;
    bool valid = dir && cJSON_IsNumber(size) && size->valuedouble >= 1 &&
        size->valuedouble <= UPLOAD_LIMIT && size->valuedouble == (size_t)size->valuedouble;
    if (!valid) {
        cJSON_Delete(json);
        return reply(req, "400 Bad Request", "{\"error\":\"unsupported_name_format_or_size\"}");
    }
    if (upload.id[0] && esp_timer_get_time() - upload.touched < 60000000) {
        cJSON_Delete(json);
        return reply(req, "409 Conflict", "{\"error\":\"upload_busy\"}");
    }
    upload_clear();
    char path[128];
    snprintf(path, sizeof(path), "%s/%s", dir, name->valuestring);
    struct stat st;
    if (stat(path, &st) == 0) {
        cJSON_Delete(json);
        return reply(req, "409 Conflict", "{\"error\":\"file_exists\"}");
    }
    if (mkdir(dir, 0775) != 0 && errno != EEXIST) {
        cJSON_Delete(json);
        return reply(req, "507 Insufficient Storage", "{\"error\":\"sd_write_failed\"}");
    }
    if (!paired_request(req)) {
        cJSON_Delete(json);
        return reply(req, "401 Unauthorized", "{\"error\":\"pair_required\"}");
    }
    strcpy(upload.path, path);
    upload.total = (size_t)size->valuedouble;
    cJSON_Delete(json);
    snprintf(upload.id, sizeof(upload.id), "%08lx%08lx", (unsigned long)esp_random(), (unsigned long)esp_random());
    snprintf(upload.temporary, sizeof(upload.temporary), "%s/.upload-%s.part", dir, upload.id);
    upload.file = fopen(upload.temporary, "wx");
    if (!upload.file) {
        /* Never remove an existing file if exclusive creation failed. */
        memset(&upload, 0, sizeof(upload));
        return reply(req, "507 Insufficient Storage", "{\"error\":\"sd_write_failed\"}");
    }
    upload.touched = esp_timer_get_time();
    char result[80];
    snprintf(result, sizeof(result), "{\"id\":\"%s\",\"chunk_size\":%u}", upload.id, UPLOAD_CHUNK);
    return reply(req, "200 OK", result);
}

static esp_err_t upload_chunk(httpd_req_t *req)
{
    esp_err_t err;
    if (!require_paired(req, &err)) return err;
    char id[24], offset[24], expected[24];
    snprintf(expected, sizeof(expected), "%zu", upload.received);
    if (!upload.id[0] || httpd_req_get_hdr_value_str(req, "X-Upload-Id", id, sizeof(id)) != ESP_OK ||
        strcmp(id, upload.id)) return reply(req, "409 Conflict", "{\"error\":\"upload_not_found\"}");
    if (esp_timer_get_time() - upload.touched >= 60000000) {
        upload_clear();
        return reply(req, "408 Request Timeout", "{\"error\":\"upload_expired\"}");
    }
    if (httpd_req_get_hdr_value_str(req, "X-Upload-Offset", offset, sizeof(offset)) != ESP_OK ||
        strcmp(offset, expected) || !req->content_len || req->content_len > UPLOAD_CHUNK ||
        req->content_len > upload.total - upload.received)
        return reply(req, "400 Bad Request", "{\"error\":\"invalid_chunk\"}");
    const char *error = "sd_write_failed";
    bool ok = media_sd_ready();
    size_t got = 0;
    int64_t deadline = esp_timer_get_time() + 5000000;
    while (ok && got < req->content_len) {
        if (esp_timer_get_time() > deadline) { ok = false; error = "upload_interrupted"; break; }
        size_t want = req->content_len - got;
        if (want > sizeof(upload_buffer)) want = sizeof(upload_buffer);
        int n = httpd_req_recv(req, upload_buffer, want);
        if (n == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (n <= 0) { ok = false; error = "upload_interrupted"; break; }
        if (fwrite(upload_buffer, 1, (size_t)n, upload.file) != (size_t)n) { ok = false; break; }
        got += (size_t)n;
    }
    bool done = upload.received + got == upload.total;
    if (ok && done) {
        /* FatFS syncs at close. Acknowledge completion only after it succeeds. */
        if (fflush(upload.file) != 0) ok = false;
        if (fclose(upload.file) != 0) ok = false;
        upload.file = NULL;
    }
    if (!ok) {
        upload_clear();
        char body[80]; snprintf(body, sizeof(body), "{\"error\":\"%s\"}", error);
        return reply(req, "503 Service Unavailable", body);
    }
    upload.received += got;
    upload.touched = esp_timer_get_time();
    bool queued = false;
    /* Serialize the final mutation with remote disable/session rotation. */
    xSemaphoreTake(lock, portMAX_DELAY);
    bool allowed = authorized(req);
    if (allowed && done) {
        struct stat st;
        ok = stat(upload.temporary, &st) == 0 && (size_t)st.st_size == upload.total &&
             stat(upload.path, &st) != 0 && rename(upload.temporary, upload.path) == 0;
        if (ok) {
            upload.temporary[0] = 0;
            queued = media_import_file(upload.path);
        }
    }
    xSemaphoreGive(lock);
    if (!allowed || !ok) {
        upload_clear();
        return reply(req, allowed ? "507 Insufficient Storage" : "401 Unauthorized",
                     allowed ? "{\"error\":\"commit_failed\"}" : "{\"error\":\"pair_required\"}");
    }
    char body[128];
    snprintf(body, sizeof(body), "{\"received\":%zu,\"done\":%s,\"catalog_queued\":%s}",
             upload.received, done ? "true" : "false", queued ? "true" : "false");
    if (done) upload_clear();
    return reply(req, "200 OK", body);
}

static esp_err_t upload_cancel(httpd_req_t *req)
{
    esp_err_t err;
    if (!require_paired(req, &err)) return err;
    char id[24];
    if (httpd_req_get_hdr_value_str(req, "X-Upload-Id", id, sizeof(id)) == ESP_OK && !strcmp(id, upload.id))
        upload_clear();
    return reply(req, "200 OK", "{\"cancelled\":true}");
}

static esp_err_t start_server(void)
{
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port = REMOTE_PORT;
    cfg.ctrl_port = 32769;
    cfg.max_open_sockets = 3;
    cfg.max_uri_handlers = 8;
    cfg.stack_size = 6144;
    cfg.lru_purge_enable = true;
    cfg.recv_wait_timeout = 1;
    cfg.send_wait_timeout = 1;
    esp_err_t err = httpd_start(&server, &cfg);
    if (err != ESP_OK) { server = NULL; return err; }
    const httpd_uri_t routes[] = {
        {.uri = "/", .method = HTTP_GET, .handler = root},
        {.uri = "/api/pair", .method = HTTP_POST, .handler = pair},
        {.uri = "/api/status", .method = HTTP_GET, .handler = snapshot},
        {.uri = "/api/command", .method = HTTP_POST, .handler = command},
        {.uri = "/api/camera/frame", .method = HTTP_GET, .handler = camera_preview},
        {.uri = "/api/upload/start", .method = HTTP_POST, .handler = upload_start},
        {.uri = "/api/upload/chunk", .method = HTTP_POST, .handler = upload_chunk},
        {.uri = "/api/upload/cancel", .method = HTTP_POST, .handler = upload_cancel},
    };
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); ++i) {
        err = httpd_register_uri_handler(server, &routes[i]);
        if (err != ESP_OK) return err; /* Worker owns joining even a partial listener. */
    }
    return ESP_OK;
}

/* Publish credentials only for a fully started, still-requested listener. */
static void server_ready(uint32_t session, esp_err_t err, const char *new_token, const char *pin)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    if (generation == session && status.enabled) {
        status.running = err == ESP_OK;
        status.error = err;
        if (err == ESP_OK) {
            memcpy(token, new_token, sizeof(token));
            memcpy(status.pin, pin, sizeof(status.pin));
            status.paired = false;
            bad_pins = 0;
            locked_until = 0;
        } else status.enabled = false;
    }
    xSemaphoreGive(lock);
}

static bool retire_if_idle(void)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    bool idle = !status.enabled && !server;
    if (idle) worker = NULL;
    xSemaphoreGive(lock);
    return idle;
}

static void remote_worker(void *arg)
{
    (void)arg;
    uint32_t active_generation = 0;
    uint32_t stop_error_generation = 0;
    bool reported_stop_error = false;
    for (;;) {
        xSemaphoreTake(lock, portMAX_DELAY);
        bool enabled = status.enabled;
        uint32_t session = generation;
        xSemaphoreGive(lock);
        if (server && (!enabled || session != active_generation)) {
            /* No mutex: an in-flight handler may need it. A failed shutdown
               signal leaves the task live and owning the upload file. */
            esp_err_t err = httpd_stop(server);
            if (err != ESP_OK) {
                xSemaphoreTake(lock, portMAX_DELAY);
                bool report = generation == session && status.error == ESP_OK;
                if (report) {
                    status.error = err;
                    stop_error_generation = session;
                    reported_stop_error = true;
                }
                xSemaphoreGive(lock);
                if (report) ESP_LOGW(TAG, "httpd_stop failed: %s", esp_err_to_name(err));
                ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(250));
                continue;
            }
            upload_clear();
            server = NULL;
            xSemaphoreTake(lock, portMAX_DELAY);
            status.running = false;
            if (reported_stop_error && generation == stop_error_generation) status.error = ESP_OK;
            reported_stop_error = false;
            xSemaphoreGive(lock);
        }
        if (enabled && !server) {
            uint8_t random[16];
            esp_fill_random(random, sizeof(random));
            char new_token[33], pin[7];
            for (int i = 0; i < 16; ++i) snprintf(new_token + i * 2, 3, "%02x", random[i]);
            snprintf(pin, sizeof(pin), "%06lu", (unsigned long)(esp_random() % 1000000));
            esp_err_t err = resource_guard_begin(RESOURCE_REMOTE);
            if (err == ESP_OK) {
                err = start_server();
                resource_guard_end();
            }
            active_generation = session;
            server_ready(session, err, new_token, pin);
            secure_zero(random, sizeof(random));
            secure_zero(new_token, sizeof(new_token));
            secure_zero(pin, sizeof(pin));
            /* Recheck a switch change that raced startup, without sleeping. */
            continue;
        }
        if (retire_if_idle()) {
            resource_guard_log("remote worker retiring");
            vTaskDelete(NULL);
            return;
        }
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    }
}

esp_err_t remote_control_init(void)
{
    if (lock) return ESP_OK;
    esp_err_t err = resource_guard_init();
    if (err != ESP_OK) return err;
    lock = xSemaphoreCreateMutex();
    return lock ? ESP_OK : ESP_ERR_NO_MEM;
}

esp_err_t remote_control_enable(bool enabled)
{
    if (!lock) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(lock, portMAX_DELAY);
    if (enabled != status.enabled) {
        ++generation;
        status.enabled = enabled;
        /* `running` describes the current session's listener only. Clear it here:
           the PIN and token are wiped below, but the previous httpd was still up
           until the worker stops it, and that window must not look authorized. */
        status.running = false;
        status.paired = false;
        status.error = ESP_OK;
        secure_zero(token, sizeof(token));
        secure_zero(status.pin, sizeof(status.pin));
    }
    esp_err_t err = ESP_OK;
    if (status.enabled && !worker) {
        if (xTaskCreate(remote_worker, "remote_ctl", 3072, NULL, 3, &worker) != pdPASS) {
            worker = NULL;
            status.enabled = false;
            status.error = err = ESP_ERR_NO_MEM;
        }
    }
    if (worker) xTaskNotifyGive(worker);
    xSemaphoreGive(lock);
    return err;
}

void remote_control_status(remote_status_t *out)
{
    if (!out) return;
    if (!lock) { *out = (remote_status_t){.error = ESP_ERR_INVALID_STATE}; return; }
    xSemaphoreTake(lock, portMAX_DELAY);
    *out = status;
    xSemaphoreGive(lock);
    char host[48];
    if (sta_host(host, sizeof(host)))
        snprintf(out->address, sizeof(out->address), "http://%.39s", host);
}
