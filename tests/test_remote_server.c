
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

/* Compile the complete handler/worker translation unit. Its SDK symbols are
   supplied below, including an idle-wait double for driving its event loop. */
static int test_mkdir(const char *path, int mode);
#define mkdir(path, mode) test_mkdir(path, mode)
#include "../components/remote_control/src/remote_control.c"
#undef mkdir

const char remote_html_start[] = "";
const char remote_html_end[] = "";

struct HostMutex { bool held; };
static struct HostMutex test_mutex;
static bool create_ok=true;
static void (*worker_entry)(void *);
static int64_t now;
static int actions, volume, voice, captures, last_preview_timeout = -1;
static int recv_timeouts_left;
static int64_t recv_timeout_step;
static bool accept=true, revoke_on_read;
static bool server_live;
static unsigned starts, stops, deleted;

static int test_mkdir(const char *path, int mode) { (void)path; (void)mode; return 0; }

SemaphoreHandle_t xSemaphoreCreateMutex(void) { return &test_mutex; }
int xSemaphoreTake(SemaphoreHandle_t mutex, TickType_t ticks)
{
    (void)ticks;
    assert(mutex==&test_mutex && !mutex->held);
    mutex->held=true;
    return pdTRUE;
}
int xSemaphoreGive(SemaphoreHandle_t mutex)
{
    assert(mutex==&test_mutex && mutex->held);
    mutex->held=false;
    return pdTRUE;
}
int xTaskNotifyGive(TaskHandle_t handle)
{
    assert(handle==&test_mutex && test_mutex.held);
    return pdTRUE;
}
int xTaskCreate(void (*fn)(void *), const char *name, unsigned stack, void *arg,
                unsigned priority, TaskHandle_t *handle)
{
    (void)name; (void)stack; (void)arg; (void)priority;
    assert(test_mutex.held);
    if (!create_ok) return 0;
    worker_entry=fn;
    *handle=(TaskHandle_t)&test_mutex;
    return pdPASS;
}
void vTaskDelete(TaskHandle_t handle)
{
    assert(!handle && !server_live && !upload.file && !worker && !test_mutex.held);
    ++deleted;
}
uint32_t ulTaskNotifyTake(int clear_count, TickType_t ticks)
{
    assert(clear_count==pdTRUE && server_live && server && !test_mutex.held);
    if (ticks==portMAX_DELAY) {
        assert(!upload.file && status.running && stops==0);
        upload.file=tmpfile();
        assert(upload.file);
        upload.id[0]='x';
        assert(remote_control_enable(false)==ESP_OK);
    } else {
        assert(ticks==pdMS_TO_TICKS(250) && stops==1);
        /* A failed SDK stop did not join its task. This file is still usable
           and must remain owned by the live listener until the retry. */
        assert(!status.running && status.error==ESP_FAIL && upload.id[0]=='x');
        assert(upload.file && fputc('x',upload.file)=='x');
    }
    return 0;
}

esp_err_t resource_guard_init(void) { return ESP_OK; }
esp_err_t resource_guard_begin(resource_feature_t feature)
{
    assert(feature==RESOURCE_REMOTE);
    return ESP_OK;
}
void resource_guard_end(void) {}
void resource_guard_log(const char *phase) { (void)phase; }
uint32_t esp_random(void) { return 123456; }
void esp_fill_random(void *buffer, size_t length) { memset(buffer, 0x12, length); }
int64_t esp_timer_get_time(void) { return now; }

esp_err_t httpd_start(httpd_handle_t *out, const httpd_config_t *config)
{
    assert(!server_live && config->server_port==8080);
    *out=&server_live;
    server_live=true;
    ++starts;
    return ESP_OK;
}
esp_err_t httpd_register_uri_handler(httpd_handle_t handle, const httpd_uri_t *route)
{
    assert(handle==&server_live && server_live && route->handler);
    return ESP_OK;
}
esp_err_t httpd_stop(httpd_handle_t handle)
{
    assert(handle==&server_live && server_live && upload.file && !test_mutex.held);
    if (++stops==1) return ESP_FAIL;
    server_live=false;
    return ESP_OK;
}
bool httpd_uri_match_wildcard(const char *route, const char *actual, size_t length)
{
    return strlen(route)==length && !memcmp(route,actual,length);
}
struct esp_netif { bool up; };
static struct esp_netif station={true};
esp_netif_t *esp_netif_get_handle_from_ifkey(const char *key)
{
    return strcmp(key,"WIFI_STA_DEF")==0 ? &station : NULL;
}
bool esp_netif_is_netif_up(esp_netif_t *netif) { return netif->up; }
esp_err_t esp_netif_get_ip_info(esp_netif_t *netif, esp_netif_ip_info_t *info)
{
    assert(netif==&station);
    info->ip.addr=(123u<<24) | (43u<<16) | (168u<<8) | 192u;
    return ESP_OK;
}

size_t httpd_req_get_hdr_value_len(httpd_req_t *req, const char *name)
{
    return !strcmp(name,"Origin") && req->origin ? strlen(req->origin) : 0;
}
esp_err_t httpd_req_get_hdr_value_str(httpd_req_t *req, const char *name, char *out, size_t length)
{
    const char *value = !strcmp(name,"Host") ? req->host : !strcmp(name,"Origin") ? req->origin :
        !strcmp(name,"Authorization") ? req->auth :
        !strcmp(name,"X-Upload-Id") ? req->upload_id : req->upload_offset;
    if (!value || strlen(value)>=length) return ESP_ERR_NOT_FOUND;
    strcpy(out,value);
    return ESP_OK;
}
int httpd_req_recv(httpd_req_t *req, char *out, size_t length)
{
    if (revoke_on_read) assert(remote_control_enable(false)==ESP_OK);
    if (recv_timeouts_left > 0) {
        --recv_timeouts_left;
        now += recv_timeout_step;
        return HTTPD_SOCK_ERR_TIMEOUT;
    }
    if (req->recv_limit<0) return -1;
    if (req->recv_limit>0 && length>(size_t)req->recv_limit) length=req->recv_limit;
    memcpy(out,req->body+req->offset,length);
    req->offset+=length;
    return (int)length;
}
esp_err_t httpd_resp_set_status(httpd_req_t *req, const char *code)
{
    snprintf(req->code,sizeof(req->code),"%s",code);
    return ESP_OK;
}
esp_err_t httpd_resp_set_type(httpd_req_t *req, const char *type)
{
    (void)req; (void)type;
    return ESP_OK;
}
esp_err_t httpd_resp_set_hdr(httpd_req_t *req, const char *key, const char *value)
{
    (void)req; (void)key; (void)value;
    return ESP_OK;
}
esp_err_t httpd_resp_send(httpd_req_t *req, const char *body, size_t length)
{
    assert(length<sizeof(req->response));
    memcpy(req->response,body,length);
    req->response[length]=0;
    return ESP_OK;
}
esp_err_t httpd_resp_sendstr(httpd_req_t *req, const char *body)
{
    return httpd_resp_send(req,body,strlen(body));
}
bool media_audio_control(media_audio_action_t action)
{
    (void)action;
    assert(test_mutex.held);
    if (accept) ++actions;
    return accept;
}
void media_audio_set_volume(int percent) { assert(test_mutex.held); volume=percent; }
int media_audio_volume(void) { return volume; }
void media_audio_info(media_audio_info_t *out) { *out=(media_audio_info_t){0}; }
bool media_sd_ready(void) { return true; }
bool media_import_file(const char *path) { (void)path; assert(test_mutex.held); return true; }
esp_err_t media_camera_capture(void) { assert(test_mutex.held); ++captures; return accept ? ESP_OK : ESP_FAIL; }
void media_camera_info(media_camera_info_t *out) { *out=(media_camera_info_t){0}; }
esp_err_t voice_control_enable(bool value) { assert(test_mutex.held); voice=value; return ESP_OK; }
void voice_control_status(voice_status_t *out) { *out=(voice_status_t){.enabled=voice}; }
camera_state_t camera_state(void) { return CAMERA_STATE_CLOSED; }
esp_err_t camera_capture_still(camera_still_t *out, int timeout_ms)
{
    (void)out;
    last_preview_timeout = timeout_ms;
    return ESP_FAIL;
}
void camera_still_free(camera_still_t *still) { (void)still; assert(false); }

static httpd_req_t request(const char *body){return (httpd_req_t){.host="192.168.43.123:8080",.body=body,.content_len=strlen(body)};}
static void handler_cases(void) {
    worker = &test_mutex;
    httpd_req_t r=request("123456");
    pair(&r);assert(!strcmp(r.code,"409 Conflict"));
    status.enabled=status.running=true;strcpy(status.pin,"123456");strcpy(token,"0123456789abcdef0123456789abcdef");
    r=request("123456");r.host="evil.example:8080";pair(&r);assert(!strcmp(r.code,"403 Forbidden"));
    r=request("123456");r.origin="http://evil.example";pair(&r);assert(!strcmp(r.code,"403 Forbidden"));
    r=request("123456");r.origin="null";pair(&r);assert(!strcmp(r.code,"403 Forbidden"));
    for(int i=0;i<5;++i){r=request("000000");pair(&r);assert(!status.paired);}
    assert(!strcmp(r.code,"429 Too Many Requests"));
    r=request("123456");pair(&r);assert(!strcmp(r.code,"429 Too Many Requests"));
    now=60000000;r=request("123456");r.recv_limit=1;r.origin="http://192.168.43.123:8080";pair(&r);
    assert(!strcmp(r.code,"200 OK")&&status.paired&&!status.pin[0]);
    assert(strstr(r.response,token));
    r=request("123456");pair(&r);assert(!strcmp(r.code,"409 Conflict"));
    r=request("play");command(&r);assert(!strcmp(r.code,"401 Unauthorized")&&actions==0);
    const char *auth="Bearer 0123456789abcdef0123456789abcdef";
    r=request("play");r.auth=auth;r.host="192.168.4.1:8080";command(&r);assert(!strcmp(r.code,"403 Forbidden")&&actions==0);
    r=request("play");r.auth=auth;command(&r);assert(!strcmp(r.code,"202 Accepted")&&actions==1);
    r=request("volume=100");r.auth=auth;command(&r);assert(volume==100);
    r=request("voice_on");r.auth=auth;command(&r);assert(voice==1);
    r=request("voice_off");r.auth=auth;command(&r);assert(voice==0);
    r=request("capture");r.auth=auth;command(&r);assert(captures==1);
    r=request("volume=101");r.auth=auth;command(&r);assert(!strcmp(r.code,"400 Bad Request")&&volume==100);
    accept=false;r=request("next");r.auth=auth;command(&r);assert(!strcmp(r.code,"409 Conflict")&&actions==1);
    r=request("play");r.auth=auth;r.recv_limit=-1;command(&r);assert(!strcmp(r.code,"400 Bad Request"));
    /* Transient 1s socket read timeouts retry until deadline in body_read() and upload_chunk(). */
    accept=true;
    recv_timeouts_left=2;recv_timeout_step=500000;
    r=request("play");r.auth=auth;command(&r);assert(!strcmp(r.code,"202 Accepted")&&actions==2&&recv_timeouts_left==0);
    recv_timeouts_left=5;recv_timeout_step=1000000;
    r=request("play");r.auth=auth;command(&r);assert(!strcmp(r.code,"400 Bad Request"));
    recv_timeouts_left=0;recv_timeout_step=0;
    /* Preview grab uses bounded wait (30..50ms) instead of 0ms instant fail. */
    r=request("");r.auth=auth;camera_preview(&r);
    assert(!strcmp(r.code,"409 Conflict") && last_preview_timeout>=30 && last_preview_timeout<=50);
    /* upload_chunk retries transient HTTPD_SOCK_ERR_TIMEOUT before deadline. */
    upload.file=tmpfile();assert(upload.file);
    strcpy(upload.id,"0123456789abcdef");upload.total=10;upload.received=0;upload.touched=now;
    recv_timeouts_left=2;recv_timeout_step=1000000;
    r=request("hello");r.auth=auth;r.upload_id="0123456789abcdef";r.upload_offset="0";
    upload_chunk(&r);
    assert(!strcmp(r.code,"200 OK")&&upload.received==5&&recv_timeouts_left==0);
    upload_clear();
    remote_control_status(NULL);
    r=request("play");r.auth="Bearer 0123456789abcdef0123456789abcdee";command(&r);assert(!strcmp(r.code,"401 Unauthorized"));
    assert(remote_control_enable(false)==ESP_OK);assert(!status.enabled&&!status.paired&&!token[0]&&!status.pin[0]);
    r=request("play");r.auth=auth;command(&r);assert(!strcmp(r.code,"401 Unauthorized")&&actions==2);
    uint32_t stale=generation;
    remote_control_enable(true);
    assert(!status.running);
    r=request("000000");r.body="\0\0\0\0\0\0";pair(&r);
    assert(!strcmp(r.code,"409 Conflict")&&!status.paired);
    server_ready(stale,ESP_OK,"0123456789abcdef0123456789abcdef","123456");
    assert(!status.running&&!token[0]);
    server_ready(generation,ESP_OK,"0123456789abcdef0123456789abcdef","123456");
    r=request("123456");pair(&r);assert(status.running&&status.paired);
    assert(!retire_if_idle());
    remote_control_enable(false);server=(void *)1;
    assert(!retire_if_idle()); /* HTTP server must be torn down before worker exit. */
    server=NULL;assert(retire_if_idle()&&!worker);
    worker_entry=NULL;
    create_ok=false;assert(remote_control_enable(true)==ESP_ERR_NO_MEM);
    assert(!status.enabled&&!status.running&&!worker&&status.error==ESP_ERR_NO_MEM);
    create_ok=true;assert(remote_control_enable(true)==ESP_OK&&worker&&status.enabled);
    assert(!retire_if_idle());
    assert(!test_mutex.held);
    server_ready(generation,ESP_OK,"0123456789abcdef0123456789abcdef","123456");
    r=request("123456");pair(&r);assert(status.paired);
    accept=true;
    int before_revoke=actions;
    r=request("play");r.auth=auth;revoke_on_read=true;command(&r);
    assert(!strcmp(r.code,"401 Unauthorized")&&actions==before_revoke);

    revoke_on_read=false;
    assert(!server && retire_if_idle());
    worker_entry=NULL;
    puts("PASS actual HTTP handlers: STA Host/Origin, pairing/lockout, bearer, allowlist, busy, timeout and revocation");
}

int main(void)
{
    assert(remote_control_init()==ESP_OK);
    handler_cases();
    assert(remote_control_enable(true)==ESP_OK && worker_entry);
    worker_entry(NULL);
    assert(starts==1 && stops==2 && deleted==1 && !upload.file && !server && status.error==ESP_OK);
    puts("PASS failed HTTP stop preserves ownership and retries before retiring");
}
