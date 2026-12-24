/* capture.c — save a camera still into /sdcard/DCIM/IMG_NNNN.JPG.
   A native JPEG still is written as-is; an RGB565 still (GC0308 DVP) is
   encoded to baseline JPEG with esp32-camera's fmt2jpg at CAPTURE_JPEG_QUALITY.
   Numbering is max existing + 1. */
#include "media.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#if defined(__unix__) || defined(__APPLE__) || defined(ESP_PLATFORM)
#include <unistd.h>
#endif

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "img_converters.h"

static const char *TAG = "s3media_capture";

#define CAPTURE_DIR "/sdcard/DCIM"
#define CAPTURE_PREFIX "IMG_"
#define CAPTURE_JPEG_QUALITY 80
#define CAPTURE_NUM_WIDTH 4

static int parse_img_number(const char *name)
{
    /* IMG_NNNN.ext — case-insensitive prefix, exactly 4 digits, then a dot. */
    if (strncasecmp(name, CAPTURE_PREFIX, 4) != 0) return -1;
    const char *p = name + 4;
    int n = 0;
    int digits = 0;
    while (digits < CAPTURE_NUM_WIDTH && p[digits] >= '0' && p[digits] <= '9') {
        n = n * 10 + (p[digits] - '0');
        ++digits;
    }
    if (digits != CAPTURE_NUM_WIDTH || p[digits] != '.') return -1;
    const char *ext = p + digits + 1;
    if (strcasecmp(ext, "jpg") != 0 && strcasecmp(ext, "jpeg") != 0 && strcasecmp(ext, "bmp") != 0) {
        return -1;
    }
    return n;
}

static int next_img_number(void)
{
    DIR *dir = opendir(CAPTURE_DIR);
    int max_n = 0;
    if (!dir) return 1;
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        int n = parse_img_number(entry->d_name);
        if (n > max_n) max_n = n;
    }
    closedir(dir);
    if (max_n >= 9999) return -1; /* IMG_9999 taken — caller must not overwrite */
    return max_n + 1;
}

static esp_err_t ensure_dcim(void)
{
    struct stat st;
    if (stat(CAPTURE_DIR, &st) == 0) {
        if (S_ISDIR(st.st_mode)) return ESP_OK;
        ESP_LOGE(TAG, "%s exists but is not a directory", CAPTURE_DIR);
        return ESP_ERR_INVALID_STATE;
    }
    if (mkdir(CAPTURE_DIR, 0775) != 0 && errno != EEXIST) {
        ESP_LOGE(TAG, "mkdir %s failed: errno=%d", CAPTURE_DIR, errno);
        return ESP_FAIL;
    }
    return ESP_OK;
}

static esp_err_t write_jpeg(const char *path, const uint8_t *data, size_t len)
{
    FILE *fp = fopen(path, "wb");
    if (!fp) {
        ESP_LOGE(TAG, "open %s failed: errno=%d", path, errno);
        return ESP_FAIL;
    }
    size_t wrote = fwrite(data, 1, len, fp);
    int err = ferror(fp);
    if (fflush(fp) != 0) err = 1;
#if defined(__unix__) || defined(__APPLE__) || defined(ESP_PLATFORM)
    /* Best-effort durable flush to the SD card before close. */
    if (fsync(fileno(fp)) != 0) err = 1;
#endif
    if (fclose(fp) != 0) err = 1;
    if (wrote != len || err) {
        ESP_LOGE(TAG, "write %s failed (%zu/%zu)", path, wrote, len);
        remove(path);
        return ESP_FAIL;
    }
    return ESP_OK;
}

/* camera.h delivers RGB565 little-endian; fmt2jpg reads the sensor's native
   big-endian order, so swap into a scratch copy (PSRAM first) before encoding. */
static esp_err_t encode_rgb565_jpeg(const uint16_t *pixels, int width, int height,
                                    uint8_t **jpg_out, size_t *jpg_len)
{
    const size_t count = (size_t)width * (size_t)height;
    uint16_t *be = (uint16_t *)heap_caps_malloc(count * sizeof(uint16_t),
                                                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!be) be = (uint16_t *)malloc(count * sizeof(uint16_t));
    if (!be) return ESP_ERR_NO_MEM;
    for (size_t i = 0; i < count; ++i) {
        const uint16_t v = pixels[i];
        be[i] = (uint16_t)((v << 8) | (v >> 8));
    }
    *jpg_out = NULL;
    *jpg_len = 0;
    const bool ok = fmt2jpg((uint8_t *)be, count * sizeof(uint16_t), (uint16_t)width,
                            (uint16_t)height, PIXFORMAT_RGB565, CAPTURE_JPEG_QUALITY,
                            jpg_out, jpg_len);
    free(be);
    if (!ok || !*jpg_out || *jpg_len == 0) {
        free(*jpg_out);
        *jpg_out = NULL;
        ESP_LOGE(TAG, "JPEG encode %dx%d failed", width, height);
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t media_capture_save(const camera_still_t *still, char *path_out, size_t path_out_len)
{
    if (!still || !still->data || still->len == 0) return ESP_ERR_INVALID_ARG;
    esp_err_t err = ensure_dcim();
    if (err != ESP_OK) return err;

    const int num = next_img_number();
    if (num < 1) {
        ESP_LOGE(TAG, "DCIM full: IMG_9999 already exists, refusing overwrite");
        return ESP_ERR_NO_MEM;
    }
    char path[96];
    size_t saved_len = still->len;

    snprintf(path, sizeof(path), "%s/%s%04d.JPG", CAPTURE_DIR, CAPTURE_PREFIX, num);
    if (still->is_jpeg) {
        err = write_jpeg(path, still->data, still->len);
    } else {
        /* RGB565 still: width*height little-endian pixels in data. */
        if (still->width <= 0 || still->height <= 0) return ESP_ERR_INVALID_ARG;
        const size_t need = (size_t)still->width * (size_t)still->height * sizeof(uint16_t);
        if (still->len < need) {
            ESP_LOGE(TAG, "RGB565 still too small: %zu < %zu", still->len, need);
            return ESP_ERR_INVALID_SIZE;
        }
        uint8_t *jpg = NULL;
        err = encode_rgb565_jpeg((const uint16_t *)still->data, still->width, still->height,
                                 &jpg, &saved_len);
        if (err == ESP_OK) err = write_jpeg(path, jpg, saved_len);
        free(jpg);
    }

    if (err != ESP_OK) return err;
    if (path_out && path_out_len > 0) {
        snprintf(path_out, path_out_len, "%s", path);
    }
    ESP_LOGI(TAG, "saved %s (%zu bytes, %s)", path, saved_len,
             still->is_jpeg ? "jpeg passthrough" : "rgb565->jpeg");
    return ESP_OK;
}

int media_capture_count(void)
{
    DIR *dir = opendir(CAPTURE_DIR);
    if (!dir) return 0;
    int count = 0;
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        if (parse_img_number(entry->d_name) >= 0) ++count;
    }
    closedir(dir);
    return count;
}
