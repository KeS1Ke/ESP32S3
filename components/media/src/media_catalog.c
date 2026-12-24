/* SD media catalog scanning, sorting, incremental import, and confirmed delete. */
#include "media_internal.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "s3media_catalog";

typedef struct {
    /* A FAT long name can reach 255 bytes and the scan prefixes a directory
       ("/sdcard/PICTURE"), so 288 covers dir + '/' + name + '\0'. */
    char path[MEDIA_PATH_MAX];
} catalog_item_t;

/* media_task owns the catalog. Shared snapshots and pending operations use s_ctrl.mux. */
static struct {
    catalog_item_t *items;
    int counts[MEDIA_KIND_COUNT];
    int indexes[MEDIA_KIND_COUNT];
    char pending_import[MEDIA_PATH_MAX];
    char pending_delete_path[MEDIA_PATH_MAX];
    int pending_delete;
} s_cat;

static catalog_item_t *list_of(media_kind_t kind)
{
    return s_cat.items + (size_t)kind * MEDIA_CATALOG_MAX_ITEMS;
}

const char *media_catalog_base_name(const char *path)
{
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

static bool ext_is(const char *ext, const char *want)
{
    if (!ext) return false;
    while (*ext && *want) {
        const char a = (*ext >= 'A' && *ext <= 'Z') ? (char)(*ext + 32) : *ext;
        const char b = (*want >= 'A' && *want <= 'Z') ? (char)(*want + 32) : *want;
        if (a != b) return false;
        ++ext;
        ++want;
    }
    return *ext == '\0' && *want == '\0';
}

static int classify_name(const char *name)
{
    const char *dot = strrchr(name, '.');
    const char *ext = dot ? dot + 1 : NULL;
    if (!ext || name[0] == '.') return -1;
    if (ext_is(ext, "mp3") || ext_is(ext, "wav") || ext_is(ext, "flac")) return MEDIA_KIND_AUDIO;
    if (ext_is(ext, "png") || ext_is(ext, "jpg") || ext_is(ext, "jpeg") || ext_is(ext, "bmp")) return MEDIA_KIND_PICTURE;
    if (ext_is(ext, "avi")) return MEDIA_KIND_VIDEO;
    return -1;
}

static int compare_items(const void *left, const void *right)
{
    return strcasecmp(media_catalog_base_name(((const catalog_item_t *)left)->path),
                      media_catalog_base_name(((const catalog_item_t *)right)->path));
}

static bool path_on_card(const char *path)
{
    if (strncmp(path, "/sdcard/", 8) != 0 || path[8] == '\0') return false;
    for (const char *dotdot = path; (dotdot = strstr(dotdot, "..")) != NULL; dotdot += 2) {
        const char before = (dotdot == path) ? '/' : dotdot[-1];
        const char after = dotdot[2];
        if (before == '/' && (after == '/' || after == '\0')) return false;
    }
    return true;
}

bool media_catalog_init(void)
{
    s_cat.items = heap_caps_calloc(MEDIA_KIND_COUNT * MEDIA_CATALOG_MAX_ITEMS, sizeof(catalog_item_t),
                                   MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return s_cat.items != NULL;
}

void media_catalog_free(void)
{
    heap_caps_free(s_cat.items);
    s_cat.items = NULL;
}

int media_catalog_count(media_kind_t kind)
{
    return __atomic_load_n(&s_cat.counts[kind], __ATOMIC_ACQUIRE);
}

int media_catalog_count_locked(media_kind_t kind)
{
    return s_cat.counts[kind];
}

int media_catalog_index(media_kind_t kind)
{
    return s_cat.indexes[kind];
}

void media_catalog_set_index(media_kind_t kind, int index)
{
    const int count = s_cat.counts[kind];
    if (count <= 0) {
        s_cat.indexes[kind] = 0;
        return;
    }
    if (index < 0) index = count - 1;
    if (index >= count) index = 0;
    s_cat.indexes[kind] = index;
}

int media_catalog_step_locked(media_kind_t kind, int delta)
{
    const int count = s_cat.counts[kind];
    if (count <= 0) return 0;
    const int step = delta >= 0 ? 1 : count - 1;
    s_cat.indexes[kind] = (s_cat.indexes[kind] + step) % count;
    return s_cat.indexes[kind];
}

const char *media_catalog_path(media_kind_t kind, int index)
{
    return list_of(kind)[index].path;
}

void media_catalog_copy_view_locked(media_kind_t kind, bool card_ready, int *out_index, int *out_count,
                                    char *name_out, size_t name_len)
{
    const int count = card_ready ? s_cat.counts[kind] : 0;
    const int index = (count > 0 && s_cat.indexes[kind] >= 0 && s_cat.indexes[kind] < count) ? s_cat.indexes[kind] : 0;
    *out_index = index;
    *out_count = count;
    if (count > 0) {
        snprintf(name_out, name_len, "%.*s", (int)name_len - 1, media_catalog_base_name(list_of(kind)[index].path));
    } else if (name_len > 0) {
        name_out[0] = '\0';
    }
}

void media_catalog_add_file(portMUX_TYPE *lock, media_kind_t kind, const char *dir, const char *name)
{
    if (__atomic_load_n(&s_cat.counts[kind], __ATOMIC_ACQUIRE) >= MEDIA_CATALOG_MAX_ITEMS) return;
    char full[MEDIA_PATH_MAX];
    const int wrote = snprintf(full, sizeof(full), "%s/%s", dir, name);
    if (wrote <= 0 || wrote >= (int)sizeof(full)) {
        static int64_t last_warn = -10000000;
        const int64_t now = esp_timer_get_time();
        if (now - last_warn > 5000000) {
            last_warn = now;
            ESP_LOGW(TAG, "path too long, skipped: %s/%s", dir, name);
        }
        return;
    }
    portENTER_CRITICAL(lock);
    if (s_cat.counts[kind] < MEDIA_CATALOG_MAX_ITEMS) {
        memcpy(list_of(kind)[s_cat.counts[kind]].path, full, (size_t)wrote + 1);
        __atomic_fetch_add(&s_cat.counts[kind], 1, __ATOMIC_RELEASE);
    }
    portEXIT_CRITICAL(lock);
}

static void scan_dir(portMUX_TYPE *lock, const char *dir)
{
    DIR *handle = opendir(dir);
    if (!handle) return;
    struct dirent *entry;
    while ((entry = readdir(handle)) != NULL) {
        if (entry->d_type == DT_DIR) continue;
        /* Reject names carrying separators so nothing walks out of the root. */
        if (strchr(entry->d_name, '/') || strchr(entry->d_name, '\\')) continue;
        const int kind = classify_name(entry->d_name);
        if (kind >= 0) media_catalog_add_file(lock, (media_kind_t)kind, dir, entry->d_name);
    }
    closedir(handle);
}

void media_catalog_scan(portMUX_TYPE *lock)
{
    /* Home reads counts from the UI task, so reset atomically before scanning. */
    for (int kind = 0; kind < MEDIA_KIND_COUNT; ++kind) {
        __atomic_store_n(&s_cat.counts[kind], 0, __ATOMIC_RELEASE);
    }
    static const char *dirs[] = {"/sdcard", "/sdcard/MUSIC", "/sdcard/PICTURE", "/sdcard/DCIM", "/sdcard/VIDEO"};
    for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); ++i) scan_dir(lock, dirs[i]);
    for (int kind = 0; kind < MEDIA_KIND_COUNT; ++kind) {
        if (s_cat.counts[kind] > 1) {
            qsort(list_of((media_kind_t)kind), (size_t)s_cat.counts[kind], sizeof(catalog_item_t), compare_items);
        }
        if (s_cat.indexes[kind] >= s_cat.counts[kind]) s_cat.indexes[kind] = 0;
    }
    ESP_LOGI(TAG, "SD catalog: %d audio, %d pictures, %d videos",
             s_cat.counts[MEDIA_KIND_AUDIO], s_cat.counts[MEDIA_KIND_PICTURE], s_cat.counts[MEDIA_KIND_VIDEO]);
}

bool media_catalog_stage_import(portMUX_TYPE *lock, const char *path)
{
    if (!path || strlen(path) >= sizeof(s_cat.pending_import)) return false;
    const int kind = classify_name(media_catalog_base_name(path));
    if (kind < 0 || media_catalog_count((media_kind_t)kind) >= MEDIA_CATALOG_MAX_ITEMS) return false;
    portENTER_CRITICAL(lock);
    const bool available = s_cat.pending_import[0] == '\0';
    if (available) strcpy(s_cat.pending_import, path);
    portEXIT_CRITICAL(lock);
    return available;
}

bool media_catalog_consume_import(portMUX_TYPE *lock, bool sd_ready, media_kind_t *out_kind)
{
    char path[sizeof(s_cat.pending_import)];
    portENTER_CRITICAL(lock);
    memcpy(path, s_cat.pending_import, sizeof(path));
    s_cat.pending_import[0] = '\0';
    portEXIT_CRITICAL(lock);
    char *name = strrchr(path, '/');
    if (!name || !sd_ready) return false;
    *name++ = '\0';
    const int kind = classify_name(name);
    if (kind < 0) return false;
    media_catalog_add_file(lock, (media_kind_t)kind, path, name);
    if (out_kind) *out_kind = (media_kind_t)kind;
    return true;
}

bool media_catalog_stage_delete_locked(void)
{
    const int index = s_cat.indexes[MEDIA_KIND_PICTURE];
    const int count = s_cat.counts[MEDIA_KIND_PICTURE];
    if (s_cat.pending_delete || count <= 0 || index < 0 || index >= count ||
        !path_on_card(list_of(MEDIA_KIND_PICTURE)[index].path)) {
        return false;
    }
    memcpy(s_cat.pending_delete_path, list_of(MEDIA_KIND_PICTURE)[index].path, sizeof(s_cat.pending_delete_path));
    s_cat.pending_delete_path[sizeof(s_cat.pending_delete_path) - 1] = '\0';
    s_cat.pending_delete = 1;
    return true;
}

void media_catalog_abort_delete_locked(void)
{
    s_cat.pending_delete = 0;
}

/* Caller holds lock. Removes the picture whose path still matches. */
static void drop_picture_locked(const char *path)
{
    catalog_item_t *list = list_of(MEDIA_KIND_PICTURE);
    const int count = s_cat.counts[MEDIA_KIND_PICTURE];
    int found = -1;
    for (int i = 0; i < count; ++i) {
        if (strcmp(list[i].path, path) == 0) {
            found = i;
            break;
        }
    }
    if (found < 0) return;
    if (found < count - 1) {
        memmove(&list[found], &list[found + 1], (size_t)(count - found - 1) * sizeof(*list));
    }
    memset(&list[count - 1], 0, sizeof(*list));
    const int left = count - 1;
    if (s_cat.indexes[MEDIA_KIND_PICTURE] > found) s_cat.indexes[MEDIA_KIND_PICTURE]--;
    else if (s_cat.indexes[MEDIA_KIND_PICTURE] == found && found >= left) {
        s_cat.indexes[MEDIA_KIND_PICTURE] = left > 0 ? left - 1 : 0;
    }
    if (left <= 0) s_cat.indexes[MEDIA_KIND_PICTURE] = 0;
    else if (s_cat.indexes[MEDIA_KIND_PICTURE] >= left) s_cat.indexes[MEDIA_KIND_PICTURE] = left - 1;
    __atomic_store_n(&s_cat.counts[MEDIA_KIND_PICTURE], left, __ATOMIC_RELEASE);
}

bool media_catalog_execute_delete(portMUX_TYPE *lock, char *detail_out, size_t detail_len)
{
    char path[MEDIA_PATH_MAX];
    portENTER_CRITICAL(lock);
    if (!s_cat.pending_delete) {
        portEXIT_CRITICAL(lock);
        return false;
    }
    memcpy(path, s_cat.pending_delete_path, sizeof(path));
    path[sizeof(path) - 1] = '\0';
    s_cat.pending_delete = 0;
    portEXIT_CRITICAL(lock);

    if (!path_on_card(path)) {
        snprintf(detail_out, detail_len, "Delete failed");
        ESP_LOGW(TAG, "refusing to delete %s", path);
        return false;
    }
    if (remove(path) != 0 && errno != ENOENT) {
        snprintf(detail_out, detail_len, "Delete failed");
        ESP_LOGW(TAG, "delete %s failed: errno=%d", path, errno);
        return false;
    }
    portENTER_CRITICAL(lock);
    drop_picture_locked(path);
    portEXIT_CRITICAL(lock);
    ESP_LOGI(TAG, "deleted %s", path);
    return true;
}
