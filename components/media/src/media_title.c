/* Scrolling Audio track title double-buffer, marquee timer, and PSRAM lifecycle. */
#include "media.h"
#include "media_internal.h"

#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "s3media_title";

/* The Audio title is a single bitmap line at one fixed cell height: the same
   renderer draws Latin, CJK and JP, and a name wider than the box scrolls
   instead of wrapping or shrinking. The UI may ask for any height; the title
   area normalises it to this line. */
#define TITLE_MAX_W MEDIA_MAX_W
#define TITLE_MAX_H TEXT_TITLE_LINE_H
#define TITLE_MIN_W 64
/* Marquee: hold the start, scroll right at a steady rate, hold the end, then jump
   back. The holds are what make the first and last characters readable. */
#define TITLE_MARQUEE_PX_PER_SEC 24
#define TITLE_MARQUEE_HOLD_US 900000

/* A task mutex keeps the front buffer pinned during the PSRAM copy, with
   interrupts enabled. Both the media task and the UI can take it. */
static StaticSemaphore_t s_title_mutex_storage;
static SemaphoreHandle_t s_title_mutex;

static struct {
    /* Cross-thread state (mutex / atomic): two buffers so the media task draws
       into the back one while LVGL copies the front one. */
    uint16_t *bufs[2];
    volatile int front;
    volatile int front_w;
    volatile int id;
    volatile int target_w;
    volatile int dirty;
    volatile int visible;

    /* Media-task-only marquee state: prepared glyph cells and scroll clock. */
    title_line_t *line;
    int natural_w;
    int view_w;
    int published_offset;
    int phase;
    int64_t phase_us;
    bool seen;
    int64_t fail_us;
    int64_t alloc_retry_after;
    /* Track name currently prepared in `line`; sentinel forces initial prepare. */
    char source[MEDIA_PATH_MAX];
} s_title = {
    .front_w = 300,
    .target_w = 300,
    .published_offset = -1,
    .source = "\x01",
};

void media_title_init(void)
{
    s_title_mutex = xSemaphoreCreateMutexStatic(&s_title_mutex_storage);
}

void media_title_mark_dirty(void)
{
    __atomic_store_n(&s_title.dirty, 1, __ATOMIC_RELEASE);
}

void media_title_set_visible(bool visible)
{
    if (visible) {
        /* Re-arm repaint as well: the box may not have changed since the last
           visit, and media_title_area() only marks dirty on a width change. */
        __atomic_store_n(&s_title.visible, 1, __ATOMIC_RELEASE);
        __atomic_store_n(&s_title.dirty, 1, __ATOMIC_RELEASE);
    } else {
        __atomic_store_n(&s_title.visible, 0, __ATOMIC_RELEASE);
    }
}

bool media_title_is_visible(void)
{
    return __atomic_load_n(&s_title.visible, __ATOMIC_ACQUIRE) != 0;
}

static int title_box_width(void)
{
    int width = __atomic_load_n(&s_title.target_w, __ATOMIC_ACQUIRE);
    if (width < TITLE_MIN_W) width = TITLE_MIN_W;
    if (width > TITLE_MAX_W) width = TITLE_MAX_W;
    return width;
}

static void title_paint(int width, int offset)
{
    if (!s_title.line || !s_title.bufs[0] || !s_title.bufs[1]) return;
    const int front = __atomic_load_n(&s_title.front, __ATOMIC_ACQUIRE);
    const int back = 1 - front;
    text_title_render(s_title.line, s_title.bufs[back], width, TEXT_TITLE_LINE_H, offset);
    xSemaphoreTake(s_title_mutex, portMAX_DELAY);
    __atomic_store_n(&s_title.front_w, width, __ATOMIC_RELEASE);
    __atomic_store_n(&s_title.front, back, __ATOMIC_RELEASE);
    __atomic_fetch_add(&s_title.id, 1, __ATOMIC_RELEASE);
    xSemaphoreGive(s_title_mutex);
}

/* Make the prepared line match `title`. Glyphs are read here -- once per track
   change -- and never during a repaint; a failure is retried at most every 2 s
   so a 1 ms audio pass does not spin on it. */
static bool title_ensure(const char *title)
{
    if (strcmp(title, s_title.source) == 0) return false;
    const int64_t now = esp_timer_get_time();
    if (s_title.fail_us && now - s_title.fail_us < 2000000) return false;
    title_line_t *fresh = text_title_prepare(title);
    if (!fresh) {
        s_title.fail_us = now;
        return false;
    }
    s_title.fail_us = 0;
    text_title_free(s_title.line);
    s_title.line = fresh;
    s_title.natural_w = text_title_width(fresh);
    snprintf(s_title.source, sizeof(s_title.source), "%s", title);
    ESP_LOGI(TAG, "title \"%s\": %d px wide", title, s_title.natural_w);
    return true;
}

/* Offset for the current phase: hold at start, scroll at steady rate derived
   from elapsed time, hold at end, then wrap. A title that fits stays at 0. */
static int title_marquee_offset(int64_t now_us, int distance)
{
    if (distance <= 0) {
        s_title.phase = 0;
        s_title.phase_us = now_us;
        return 0;
    }
    for (;;) {
        int64_t elapsed = now_us - s_title.phase_us;
        if (elapsed < 0) elapsed = 0;
        if (s_title.phase == 0) {
            if (elapsed < TITLE_MARQUEE_HOLD_US) return 0;
            s_title.phase = 1;
            s_title.phase_us += TITLE_MARQUEE_HOLD_US;
            continue;
        }
        if (s_title.phase == 1) {
            const int offset = (int)(elapsed * TITLE_MARQUEE_PX_PER_SEC / 1000000);
            if (offset < distance) return offset;
            s_title.phase = 2;
            s_title.phase_us += (int64_t)distance * 1000000 / TITLE_MARQUEE_PX_PER_SEC;
            continue;
        }
        if (elapsed < TITLE_MARQUEE_HOLD_US) return distance;
        s_title.phase = 0;
        s_title.phase_us += TITLE_MARQUEE_HOLD_US;
    }
}

/* Restart at the first character; -1 forces repaint even when new offset is 0. */
static void title_restart(int64_t now_us)
{
    s_title.phase = 0;
    s_title.phase_us = now_us;
    s_title.published_offset = -1;
}

void media_title_update_resources(void)
{
    if (!media_title_is_visible()) {
        xSemaphoreTake(s_title_mutex, portMAX_DELAY);
        uint16_t *first = s_title.bufs[0];
        uint16_t *second = s_title.bufs[1];
        s_title.bufs[0] = NULL;
        s_title.bufs[1] = NULL;
        __atomic_store_n(&s_title.front_w, 0, __ATOMIC_RELEASE);
        xSemaphoreGive(s_title_mutex);
        heap_caps_free(first);
        heap_caps_free(second);
        if (s_title.line) {
            text_title_free(s_title.line);
            s_title.line = NULL;
            s_title.source[0] = '\0';
        }
        if (first || second) text_release_resources();
        return;
    }
    if (s_title.bufs[0]) return;
    const int64_t now = esp_timer_get_time();
    if (now < s_title.alloc_retry_after) return;
    const size_t bytes = (size_t)TITLE_MAX_W * TITLE_MAX_H * sizeof(uint16_t);
    uint16_t *first = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    uint16_t *second = first ? heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : NULL;
    if (!first || !second) {
        heap_caps_free(first);
        heap_caps_free(second);
        s_title.alloc_retry_after = now + 2000000;
        return;
    }
    xSemaphoreTake(s_title_mutex, portMAX_DELAY);
    s_title.bufs[0] = first;
    s_title.bufs[1] = second;
    __atomic_store_n(&s_title.front_w, 0, __ATOMIC_RELEASE);
    xSemaphoreGive(s_title_mutex);
    s_title.alloc_retry_after = 0;
    media_title_mark_dirty();
}

void media_title_tick(const char *title_text)
{
    if (!media_title_is_visible()) {
        s_title.seen = false;
        return;
    }
    if (!s_title.bufs[0] || !s_title.bufs[1]) return;
    const int64_t now = esp_timer_get_time();
    if (__atomic_exchange_n(&s_title.dirty, 0, __ATOMIC_ACQ_REL)) title_restart(now);
    if (!s_title.seen) {
        s_title.seen = true;
        s_title.view_w = 0;
        title_restart(now);
    }
    if (title_ensure(title_text)) {
        s_title.view_w = 0;
        title_restart(now);
    }
    const int width = title_box_width();
    if (width != s_title.view_w) {
        s_title.view_w = width;
        title_restart(now);
    }
    if (!s_title.line) return;
    const int distance = s_title.natural_w > s_title.view_w ? s_title.natural_w - s_title.view_w : 0;
    const int offset = title_marquee_offset(now, distance);
    if (offset != s_title.published_offset) {
        s_title.published_offset = offset;
        title_paint(s_title.view_w, offset);
    }
}

void media_title_area(int width, int height)
{
    (void)height; /* Public compatibility parameter; titles have one fixed height. */
    if (width < TITLE_MIN_W) width = TITLE_MIN_W;
    if (width > TITLE_MAX_W) width = TITLE_MAX_W;
    if (width == __atomic_load_n(&s_title.target_w, __ATOMIC_ACQUIRE)) return;
    __atomic_store_n(&s_title.target_w, width, __ATOMIC_RELEASE);
    __atomic_store_n(&s_title.dirty, 1, __ATOMIC_RELEASE);
}

bool media_audio_title_copy(int last_id, uint16_t *dst, int dst_cap_w, int dst_cap_h,
                            int *out_w, int *out_h, int *out_id)
{
    if (!s_title_mutex) return false;
    xSemaphoreTake(s_title_mutex, portMAX_DELAY);
    const int id = __atomic_load_n(&s_title.id, __ATOMIC_ACQUIRE);
    const int width = __atomic_load_n(&s_title.front_w, __ATOMIC_ACQUIRE);
    const uint16_t *pixels = s_title.bufs[__atomic_load_n(&s_title.front, __ATOMIC_ACQUIRE)];
    bool ok = false;
    if (last_id != id && pixels && dst && width >= 1 && width <= dst_cap_w && TEXT_TITLE_LINE_H <= dst_cap_h) {
        memcpy(dst, pixels, (size_t)width * TEXT_TITLE_LINE_H * sizeof(uint16_t));
        if (out_w) *out_w = width;
        if (out_h) *out_h = TEXT_TITLE_LINE_H;
        if (out_id) *out_id = id;
        ok = true;
    }
    xSemaphoreGive(s_title_mutex);
    return ok;
}
