/* Media orchestrator: owns media_task, audio/video/gallery playback state,
   command FIFO dispatch, and double-buffered frame publication. */
#include "media.h"
#include "media_internal.h"
#include "media_command_queue.h"
#include "media_audio_policy.h"
#include "board.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "s3media_media";

typedef struct {
    i2c_master_bus_handle_t bus;
    i2c_master_dev_handle_t aw;
} media_start_t;

/* What each frame buffer holds so stepping back/re-entering avoids re-decoding
   a large PNG on this chip. Media-task-only. */
typedef struct {
    int mode; /* -1 when the buffer holds nothing that can be republished */
    int index;
    int box_w;
    int box_h;
    int w;
    int h;
    char info[48];
} frame_content_t;

/* ---- Core lifecycle flags ------------------------------------------------- */
static bool s_sd_ready;
/* Set only after catalog allocation and media_task creation succeed. */
static volatile int s_media_ok;
static media_start_t s_start_args;

/* ---- Audio playback state -------------------------------------------------
   Media-task-owned except for the atomic cross-thread fields (page_request,
   position_ms, duration_ms); UI reads coherent snapshots from s_status. */
static struct {
    media_player_state_t state;
    audio_file_t *file;
    bool codec_ready;
    /* A jump arms the flush here; audio_slice() flushes once the replacement
       stream's first PCM is decoded so slow SD reads never drain the DMA ring. */
    bool flush_pending;
    bool module_enabled;
    char detail[64];
    volatile int page_request;
    volatile int position_ms;
    volatile int duration_ms;
} s_audio = {
    .state = MEDIA_PLAYER_STOPPED,
    .detail = "No SD card",
};

/* ---- Frame double-buffer & UI handshake -----------------------------------
   s_frame.mux keeps buffer pointer, dimensions, and frame serial coherent across
   cores; decoding always runs outside the lock. */
static struct {
    portMUX_TYPE mux;
    uint16_t *bufs[2];
    volatile int front;
    volatile int w;
    volatile int h;
    volatile int id;
    volatile int buf_id[2];
    /* Frame id currently displayed by LVGL, -1 when none (written by UI task). */
    volatile int ui_bound_frame;
    /* 0..99 while decoding a picture, -1 when idle (written by media_task). */
    volatile int decode_progress;
    /* Media-task-only cache descriptors matching bufs[0..1]. */
    frame_content_t content[2];
} s_frame = {
    .mux = portMUX_INITIALIZER_UNLOCKED,
    .buf_id = {-1, -1},
    .ui_bound_frame = -1,
    .decode_progress = -1,
    .content = {{.mode = -1}, {.mode = -1}},
};

/* ---- Picture prefetch cache (media-task-only) ----------------------------- */
static struct {
    uint16_t *buf;
    int index;
    int failed_index;
    int target;
    int box_w;
    int box_h;
    int w;
    int h;
    char info[48];
    bool running;
    bool serving_cmd;
} s_prefetch = {
    .index = -1,
    .failed_index = -1,
    .target = -1,
};

/* ---- Command FIFO & view/video control ------------------------------------
   Producers and media_task share queue/epoch/cancel/want_video under s_ctrl.mux.
   Critical sections stay short: no logging, file, decoder, font, or I2C work. */
static struct {
    portMUX_TYPE mux;
    media_command_queue_t queue;
    uint32_t view_epoch;
    int view_cancel;
    uint32_t view_cancel_epoch;
    volatile int box_w;
    volatile int box_h;
    volatile int box_serial;
    volatile int video_stop;
    volatile int video_pause;
    volatile int video_active;
    volatile int view_armed;
    volatile int view_mode;
    volatile int want_video;
    uint32_t want_video_epoch;
    /* Under mux: frame that actually depicts the selected picture, or 0. */
    int picture_frame;
    /* Media-task-only render tracking and detail string. */
    int decoded_serial;
    char view_detail[72];
} s_ctrl = {
    .mux = portMUX_INITIALIZER_UNLOCKED,
    .box_w = 280,
    .box_h = 120,
    .decoded_serial = -1,
    .view_detail = "No SD card",
};

/* ---- Published UI status snapshots ---------------------------------------- */
static struct {
    portMUX_TYPE mux;
    media_audio_info_t audio;
    media_view_info_t view;
} s_status = {
    .mux = portMUX_INITIALIZER_UNLOCKED,
    .audio = {.detail = "No SD card"},
    .view = {.detail = "No SD card"},
};

static media_kind_t view_kind(media_view_t selected)
{
    return selected == MEDIA_VIEW_VIDEO ? MEDIA_KIND_VIDEO : MEDIA_KIND_PICTURE;
}

static const char *view_empty_detail(media_view_t selected)
{
    return selected == MEDIA_VIEW_VIDEO ? "No videos" : "No pictures";
}

static const char *audio_title_text(void)
{
    if (!s_sd_ready) return "No SD card";
    if (media_catalog_count(MEDIA_KIND_AUDIO) > 0) {
        return media_catalog_base_name(
            media_catalog_path(MEDIA_KIND_AUDIO, media_catalog_index(MEDIA_KIND_AUDIO)));
    }
    return "No music";
}

/* Publish decoder progress for the UI task. Only media_task may touch s_audio.file. */
static void publish_audio_progress(void)
{
    const int position = s_audio.file ? audio_file_position_ms(s_audio.file) : 0;
    const int duration = s_audio.file ? audio_file_duration_ms(s_audio.file) : 0;
    __atomic_store_n(&s_audio.position_ms, position, __ATOMIC_RELEASE);
    __atomic_store_n(&s_audio.duration_ms, duration, __ATOMIC_RELEASE);
}

static void close_audio(void)
{
    audio_file_close(s_audio.file);
    s_audio.file = NULL;
    __atomic_store_n(&s_audio.position_ms, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&s_audio.duration_ms, 0, __ATOMIC_RELEASE);
}

static void set_audio_state(media_player_state_t state)
{
    s_audio.state = state;
    audio_hw_set_active(state == MEDIA_PLAYER_PLAYING);
}

/* `flush` distinguishes an explicit track jump (drop stale ring PCM once the
   new stream produces its first frames) from a natural end-of-track advance. */
static bool open_audio_index(int index, bool flush)
{
    close_audio();
    if (flush) s_audio.flush_pending = true;
    audio_hw_reset_stream();
    if (!s_sd_ready || media_catalog_count(MEDIA_KIND_AUDIO) <= 0 || !s_audio.codec_ready) return false;
    media_catalog_set_index(MEDIA_KIND_AUDIO, index);
    const int idx = media_catalog_index(MEDIA_KIND_AUDIO);
    s_audio.file = audio_file_open(media_catalog_path(MEDIA_KIND_AUDIO, idx));
    /* Defer title render to the next pass so the speaker gets its first PCM first. */
    media_title_mark_dirty();
    publish_audio_progress();
    if (!s_audio.file) {
        snprintf(s_audio.detail, sizeof(s_audio.detail), "Cannot open");
        return false;
    }
    return true;
}

static void audio_slice(void)
{
    const media_audio_slice_t slice = media_audio_decide_slice(
        s_audio.state, media_title_is_visible(),
        __atomic_load_n(&s_audio.page_request, __ATOMIC_ACQUIRE) != 0);
    if (slice == MEDIA_AUDIO_SKIP_SLICE) return;
    const int count = media_catalog_count(MEDIA_KIND_AUDIO);
    const int idx = media_catalog_index(MEDIA_KIND_AUDIO);
    if (slice == MEDIA_AUDIO_PAUSE_SLICE) {
        set_audio_state(MEDIA_PLAYER_PAUSED);
        snprintf(s_audio.detail, sizeof(s_audio.detail), "Paused %d/%d", idx + 1, count);
        return;
    }
    if (!s_audio.file && !open_audio_index(idx, true)) {
        set_audio_state(MEDIA_PLAYER_STOPPED);
        return;
    }
    static EXT_RAM_BSS_ATTR int16_t pcm[MP3_MAX_FRAME_SAMPLES * 2];
    int channels = 0, hz = 0;
    const int frames = audio_file_pull(s_audio.file, pcm, MP3_MAX_FRAME_SAMPLES, &channels, &hz);
    if (frames > 0 && channels > 0 && hz > 0) {
        if (s_audio.flush_pending) {
            if (!audio_hw_flush_output()) {
                /* Reopen from the beginning on Play so the first block isn't lost. */
                close_audio();
                set_audio_state(MEDIA_PLAYER_STOPPED);
                snprintf(s_audio.detail, sizeof(s_audio.detail), "Audio reset timeout");
                return;
            }
            s_audio.flush_pending = false;
        }
        audio_hw_write(pcm, frames, channels, hz);
        snprintf(s_audio.detail, sizeof(s_audio.detail), "Playing %d/%d",
                 media_catalog_index(MEDIA_KIND_AUDIO) + 1, count);
        return;
    }
    if (frames == 0) {
        if (!audio_file_finished(s_audio.file)) {
            const int cur = media_catalog_index(MEDIA_KIND_AUDIO);
            snprintf(s_audio.detail, sizeof(s_audio.detail), "Cannot decode %d/%d", cur + 1, count);
            ESP_LOGW(TAG, "audio %d/%d stalled (%s)", cur + 1, count,
                     media_catalog_path(MEDIA_KIND_AUDIO, cur));
            set_audio_state(MEDIA_PLAYER_STOPPED);
            return;
        }
        const int next = count ? (media_catalog_index(MEDIA_KIND_AUDIO) + 1) % count : 0;
        if (!open_audio_index(next, false)) set_audio_state(MEDIA_PLAYER_STOPPED);
    }
}

bool media_should_yield(void)
{
    media_command_t head;
    bool pending;
    bool sole_step = false;
    bool halt;
    bool armed;
    bool stop;
    uint32_t epoch;

    portENTER_CRITICAL(&s_ctrl.mux);
    pending = media_command_queue_peek(&s_ctrl.queue, &head);
    halt = s_ctrl.view_cancel && s_ctrl.view_cancel_epoch == s_ctrl.view_epoch;
    armed = __atomic_load_n(&s_ctrl.view_armed, __ATOMIC_RELAXED) != 0;
    epoch = s_ctrl.view_epoch;
    stop = __atomic_load_n(&s_ctrl.video_stop, __ATOMIC_RELAXED) != 0;
    /* A matching picture step may finish the prefetch when it is the only
       queued command, epoch/armed match, and stop/halt are absent. */
    if (pending && s_ctrl.queue.count == 1 && !halt && !stop && armed && head.view_epoch == epoch &&
        (head.kind == MEDIA_COMMAND_VIEW_NEXT || head.kind == MEDIA_COMMAND_VIEW_PREV)) {
        sole_step = true;
    }
    portEXIT_CRITICAL(&s_ctrl.mux);
    if (sole_step && s_prefetch.running && s_prefetch.target >= 0 && media_view_get() == MEDIA_VIEW_PICTURE) {
        const int count = media_catalog_count(MEDIA_KIND_PICTURE);
        if (count > 1) {
            const int cur = media_catalog_index(MEDIA_KIND_PICTURE);
            const int want = (head.kind == MEDIA_COMMAND_VIEW_NEXT) ? (cur + 1) % count : (cur + count - 1) % count;
            if (want == s_prefetch.target) {
                s_prefetch.serving_cmd = true;
                return false;
            }
        }
    }
    return pending || halt || stop;
}

void media_idle_slice(void)
{
    if (!__atomic_load_n(&s_ctrl.video_active, __ATOMIC_ACQUIRE) && s_audio.state == MEDIA_PLAYER_PLAYING) {
        audio_slice();
        return;
    }
    /* Yield periodically for the idle watchdog without stalling long decodes. */
    static int64_t last_yield_us;
    const int64_t now = esp_timer_get_time();
    if (now - last_yield_us < 500000) return;
    last_yield_us = now;
    vTaskDelay(1);
}

static void take_audio_cmd(media_command_kind_t command)
{
    const media_player_state_t previous = s_audio.state;
    const int count = media_catalog_count(MEDIA_KIND_AUDIO);
    const int cur = media_catalog_index(MEDIA_KIND_AUDIO);
    const media_audio_decision_t decision = media_audio_decide_command(
        command, s_sd_ready, s_audio.codec_ready, count, cur, previous, media_title_is_visible());
    if (decision.page == MEDIA_AUDIO_PAGE_DISMISS) {
        __atomic_store_n(&s_audio.page_request, 0, __ATOMIC_RELEASE);
    }
    switch (decision.effect) {
    case MEDIA_AUDIO_KEEP:
        if (decision.page == MEDIA_AUDIO_PAGE_REQUEST) {
            __atomic_store_n(&s_audio.page_request, 1, __ATOMIC_RELEASE);
        }
        break;
    case MEDIA_AUDIO_NO_CARD:
        snprintf(s_audio.detail, sizeof(s_audio.detail), "No SD card");
        break;
    case MEDIA_AUDIO_NO_CODEC:
        snprintf(s_audio.detail, sizeof(s_audio.detail), "Speaker offline");
        break;
    case MEDIA_AUDIO_NO_TRACK:
        snprintf(s_audio.detail, sizeof(s_audio.detail), "No music");
        break;
    case MEDIA_AUDIO_SELECT: {
        const bool opened = open_audio_index(decision.track, true);
        set_audio_state(media_audio_selected_state(previous, opened));
        if (opened && previous != MEDIA_PLAYER_PLAYING) {
            snprintf(s_audio.detail, sizeof(s_audio.detail), "Ready %d/%d",
                     media_catalog_index(MEDIA_KIND_AUDIO) + 1, count);
        }
        break;
    }
    case MEDIA_AUDIO_STOP_FEEDING:
        set_audio_state(MEDIA_PLAYER_PAUSED);
        snprintf(s_audio.detail, sizeof(s_audio.detail), "Paused %d/%d", cur + 1, count);
        break;
    case MEDIA_AUDIO_START: {
        const bool started = s_audio.file || open_audio_index(cur, true);
        if (started) set_audio_state(MEDIA_PLAYER_PLAYING);
        if (started && decision.page == MEDIA_AUDIO_PAGE_REQUEST) {
            __atomic_store_n(&s_audio.page_request, 1, __ATOMIC_RELEASE);
        }
        break;
    }
    }
}

/* Caller holds s_ctrl.mux. Populates mode, index, count, and name. */
static void fill_view_snapshot_locked(media_view_info_t *info, media_view_t mode)
{
    const bool card_ready = __atomic_load_n(&s_sd_ready, __ATOMIC_ACQUIRE);
    info->mode = mode;
    media_catalog_copy_view_locked(view_kind(mode), card_ready, &info->index, &info->count,
                                   info->name, sizeof(info->name));
}

static void publish_media_status(void)
{
    media_audio_info_t audio_info = {
        .state = s_audio.state,
        .index = media_catalog_index(MEDIA_KIND_AUDIO),
        .count = media_catalog_count(MEDIA_KIND_AUDIO),
        .position_ms = __atomic_load_n(&s_audio.position_ms, __ATOMIC_RELAXED),
        .duration_ms = __atomic_load_n(&s_audio.duration_ms, __ATOMIC_RELAXED),
    };
    memcpy(audio_info.detail, s_audio.detail, sizeof(audio_info.detail));

    portENTER_CRITICAL(&s_ctrl.mux);
    media_view_info_t view_info = {0};
    fill_view_snapshot_locked(&view_info, media_view_get());
    const frame_content_t *front = &s_frame.content[s_frame.front];
    const bool matches = view_info.mode == MEDIA_VIEW_PICTURE && view_info.count > 0 &&
                         front->mode == MEDIA_VIEW_PICTURE && front->index == view_info.index &&
                         front->box_w == s_ctrl.box_w && front->box_h == s_ctrl.box_h &&
                         s_ctrl.decoded_serial == s_ctrl.box_serial;
    s_ctrl.picture_frame = matches ? s_frame.id : 0;
    view_info.frame_id = s_ctrl.picture_frame;
    memcpy(view_info.detail, s_ctrl.view_detail, sizeof(view_info.detail));
    portENTER_CRITICAL(&s_status.mux);
    s_status.audio = audio_info;
    s_status.view = view_info;
    portEXIT_CRITICAL(&s_status.mux);
    portEXIT_CRITICAL(&s_ctrl.mux);
}

static void forget_frames(void)
{
    s_frame.content[0].mode = -1;
    s_frame.content[1].mode = -1;
    s_prefetch.index = -1;
    s_prefetch.failed_index = -1;
}

static void take_view_delete(void)
{
    /* A successful unlink can put another file at the same index. */
    portENTER_CRITICAL(&s_ctrl.mux);
    s_ctrl.picture_frame = 0;
    portEXIT_CRITICAL(&s_ctrl.mux);
    if (media_catalog_execute_delete(&s_ctrl.mux, s_ctrl.view_detail, sizeof(s_ctrl.view_detail))) {
        forget_frames();
        s_ctrl.decoded_serial = -1;
    }
}

/* Applies one view command already popped from the FIFO. Epoch check and state
   update share s_ctrl.mux; no decode or file work runs here. */
static void take_view_cmd(media_command_kind_t kind, uint32_t epoch)
{
    portENTER_CRITICAL(&s_ctrl.mux);
    if (epoch != s_ctrl.view_epoch || s_ctrl.view_armed == 0) {
        portEXIT_CRITICAL(&s_ctrl.mux);
        return;
    }
    const media_view_t selected = media_view_get();
    const media_kind_t cat_kind = view_kind(selected);
    switch (kind) {
    case MEDIA_COMMAND_VIEW_NEXT:
    case MEDIA_COMMAND_VIEW_PREV:
        if (s_sd_ready && media_catalog_count_locked(cat_kind) > 0) {
            s_ctrl.picture_frame = 0;
            media_catalog_step_locked(cat_kind, kind == MEDIA_COMMAND_VIEW_NEXT ? 1 : -1);
        }
        s_ctrl.decoded_serial = -1;
        if (selected == MEDIA_VIEW_VIDEO) {
            s_ctrl.want_video = s_sd_ready && media_catalog_count_locked(MEDIA_KIND_VIDEO) > 0;
            if (s_ctrl.want_video) s_ctrl.want_video_epoch = epoch;
        }
        break;
    case MEDIA_COMMAND_VIEW_PLAY:
        if (selected == MEDIA_VIEW_VIDEO) {
            s_ctrl.want_video = s_sd_ready && media_catalog_count_locked(MEDIA_KIND_VIDEO) > 0;
            if (s_ctrl.want_video) s_ctrl.want_video_epoch = epoch;
            __atomic_store_n(&s_ctrl.video_pause, 0, __ATOMIC_RELEASE);
        }
        break;
    default:
        break;
    }
    portEXIT_CRITICAL(&s_ctrl.mux);
}

static void dispatch_one_command(void)
{
    media_command_t command;
    portENTER_CRITICAL(&s_ctrl.mux);
    const bool have = media_command_queue_pop(&s_ctrl.queue, &command);
    portEXIT_CRITICAL(&s_ctrl.mux);
    if (!have) return;
    if (media_command_is_audio(command.kind)) {
        take_audio_cmd(command.kind);
    } else if (command.kind == MEDIA_COMMAND_VIEW_DELETE) {
        take_view_delete();
    } else {
        take_view_cmd(command.kind, command.view_epoch);
    }
}

/* Wait until LVGL is no longer scanning out `back`, aborting on pending
   commands and capping the wait at 1 s so a stale bound id never deadlocks. */
static bool wait_frame_buffer(int back)
{
    const int serial = __atomic_load_n(&s_frame.buf_id[back], __ATOMIC_ACQUIRE);
    if (serial < 0) return true;
    const int64_t started = esp_timer_get_time();
    static int64_t last_warn = -10000000;
    while (serial == __atomic_load_n(&s_frame.ui_bound_frame, __ATOMIC_ACQUIRE)) {
        if (media_should_yield()) return false;
        const int64_t now = esp_timer_get_time();
        if (now - started > 1000000) {
            if (now - last_warn > 1000000) {
                last_warn = now;
                ESP_LOGW(TAG, "frame %d still displayed after 1 s, overwriting", serial);
            }
            return true;
        }
        vTaskDelay(1);
    }
    return true;
}

/* The two rendering buffers are required; prefetch is optional. */
static bool alloc_gallery_buffers(size_t bytes, uint16_t **first_out, uint16_t **second_out, uint16_t **prefetch_out)
{
    const unsigned caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    *first_out = NULL;
    *second_out = NULL;
    *prefetch_out = NULL;
    uint16_t *first = heap_caps_malloc(bytes, caps);
    if (!first) return false;
    uint16_t *second = heap_caps_malloc(bytes, caps);
    if (!second) {
        heap_caps_free(first);
        return false;
    }
    *first_out = first;
    *second_out = second;
    *prefetch_out = heap_caps_malloc(bytes, caps);
    return true;
}

static void release_gallery_if_idle(void)
{
    uint16_t *old[3] = {0};
    portENTER_CRITICAL(&s_ctrl.mux);
    const bool idle = !(__atomic_load_n(&s_ctrl.view_armed, __ATOMIC_ACQUIRE) ||
                        __atomic_load_n(&s_ctrl.video_active, __ATOMIC_ACQUIRE) ||
                        __atomic_load_n(&s_frame.ui_bound_frame, __ATOMIC_ACQUIRE) >= 0);
    if (idle) {
        portENTER_CRITICAL(&s_frame.mux);
        old[0] = s_frame.bufs[0];
        old[1] = s_frame.bufs[1];
        old[2] = s_prefetch.buf;
        s_frame.bufs[0] = NULL;
        s_frame.bufs[1] = NULL;
        s_prefetch.buf = NULL;
        s_frame.w = 0;
        s_frame.h = 0;
        portEXIT_CRITICAL(&s_frame.mux);
    }
    portEXIT_CRITICAL(&s_ctrl.mux);
    if (!idle) return;
    for (int i = 0; i < 3; ++i) heap_caps_free(old[i]);
    if (old[0] || old[1] || old[2]) {
        forget_frames();
        s_ctrl.decoded_serial = -1;
        image_release_resources();
    }
}

static void prepare_gallery_resources(void)
{
    static int64_t retry_after;
    if (!__atomic_load_n(&s_ctrl.view_armed, __ATOMIC_ACQUIRE) || s_frame.bufs[0]) return;
    const int64_t now = esp_timer_get_time();
    if (now < retry_after) return;
    const size_t bytes = MEDIA_MAX_W * MEDIA_MAX_H * sizeof(uint16_t);
    uint16_t *first = NULL;
    uint16_t *second = NULL;
    uint16_t *prefetch = NULL;
    if (!alloc_gallery_buffers(bytes, &first, &second, &prefetch)) {
        snprintf(s_ctrl.view_detail, sizeof(s_ctrl.view_detail), "Gallery low memory - retry");
        retry_after = now + 2000000;
        return;
    }
    portENTER_CRITICAL(&s_frame.mux);
    s_frame.bufs[0] = first;
    s_frame.bufs[1] = second;
    portEXIT_CRITICAL(&s_frame.mux);
    s_prefetch.buf = prefetch;
    retry_after = 0;
    forget_frames();
    s_ctrl.decoded_serial = -1;
}

static void publish_frame(int back, int out_w, int out_h)
{
    portENTER_CRITICAL(&s_frame.mux);
    __atomic_store_n(&s_frame.w, out_w, __ATOMIC_RELEASE);
    __atomic_store_n(&s_frame.h, out_h, __ATOMIC_RELEASE);
    __atomic_store_n(&s_frame.front, back, __ATOMIC_RELEASE);
    const int id = __atomic_add_fetch(&s_frame.id, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&s_frame.buf_id[back], id, __ATOMIC_RELEASE);
    portEXIT_CRITICAL(&s_frame.mux);
}

static void show_view(void)
{
    if (!s_frame.bufs[0] || !s_frame.bufs[1]) return;
    if (!__atomic_load_n(&s_ctrl.view_armed, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&s_ctrl.video_active, __ATOMIC_ACQUIRE)) {
        return;
    }
    const int serial = __atomic_load_n(&s_ctrl.box_serial, __ATOMIC_ACQUIRE);
    if (serial == s_ctrl.decoded_serial) return;
    const int width = __atomic_load_n(&s_ctrl.box_w, __ATOMIC_ACQUIRE);
    const int height = __atomic_load_n(&s_ctrl.box_h, __ATOMIC_ACQUIRE);
    const int front = __atomic_load_n(&s_frame.front, __ATOMIC_ACQUIRE);
    const int back = 1 - front;
    if (!s_sd_ready) {
        snprintf(s_ctrl.view_detail, sizeof(s_ctrl.view_detail), "No SD card");
        s_ctrl.decoded_serial = serial;
        return;
    }
    const media_view_t selected = media_view_get();
    const media_kind_t cat_kind = view_kind(selected);
    const int count = media_catalog_count(cat_kind);
    if (count <= 0) {
        snprintf(s_ctrl.view_detail, sizeof(s_ctrl.view_detail), "%s", view_empty_detail(selected));
        s_ctrl.decoded_serial = serial;
        return;
    }
    const int idx = media_catalog_index(cat_kind);
    if (selected == MEDIA_VIEW_VIDEO) {
        snprintf(s_ctrl.view_detail, sizeof(s_ctrl.view_detail), "%d/%d Video", idx + 1, count);
        s_ctrl.decoded_serial = serial;
        return;
    }

    const char *path = media_catalog_path(MEDIA_KIND_PICTURE, idx);
    int out_w = 0, out_h = 0;
    char info[48] = {0};

    frame_content_t *current = &s_frame.content[front];
    if (current->mode == MEDIA_VIEW_PICTURE && current->index == idx &&
        current->box_w == width && current->box_h == height) {
        snprintf(s_ctrl.view_detail, sizeof(s_ctrl.view_detail), "%d/%d %s", idx + 1, count, current->info);
        s_ctrl.decoded_serial = serial;
        ESP_LOGI(TAG, "view %d/%d from the current frame buffer", idx + 1, count);
        return;
    }
    frame_content_t *cached = &s_frame.content[back];
    if (cached->mode == MEDIA_VIEW_PICTURE && cached->index == idx &&
        cached->box_w == width && cached->box_h == height) {
        snprintf(s_ctrl.view_detail, sizeof(s_ctrl.view_detail), "%d/%d %s", idx + 1, count, cached->info);
        publish_frame(back, cached->w, cached->h);
        s_ctrl.decoded_serial = serial;
        ESP_LOGI(TAG, "view %d/%d from the other frame buffer", idx + 1, count);
        return;
    }
    const bool prefetched = s_prefetch.index == idx && s_prefetch.box_w == width && s_prefetch.box_h == height;
    if (!wait_frame_buffer(back)) return;
    /* Retire the back cache key before any pixel write can overwrite it. */
    s_frame.content[back].mode = -1;
    bool ok = false;
    if (prefetched) {
        memcpy(s_frame.bufs[back], s_prefetch.buf, (size_t)s_prefetch.w * s_prefetch.h * sizeof(uint16_t));
        out_w = s_prefetch.w;
        out_h = s_prefetch.h;
        snprintf(info, sizeof(info), "%s", s_prefetch.info);
        s_prefetch.index = -1;
        ok = true;
        ESP_LOGI(TAG, "view %d/%d from the prefetch", idx + 1, count);
    } else {
        publish_media_status();
        __atomic_store_n(&s_frame.decode_progress, 0, __ATOMIC_RELEASE);
        ok = image_decode_file(path, s_frame.bufs[back], width, height, &out_w, &out_h, info, sizeof(info));
        __atomic_store_n(&s_frame.decode_progress, -1, __ATOMIC_RELEASE);
    }
    if (media_should_yield()) return;
    if (!ok) {
        snprintf(s_ctrl.view_detail, sizeof(s_ctrl.view_detail), "%s", info[0] ? info : "Cannot decode");
        s_ctrl.decoded_serial = serial;
        return;
    }
    snprintf(s_ctrl.view_detail, sizeof(s_ctrl.view_detail), "%d/%d %s", idx + 1, count, info);
    frame_content_t *now = &s_frame.content[back];
    now->mode = MEDIA_VIEW_PICTURE;
    now->index = idx;
    now->box_w = width;
    now->box_h = height;
    now->w = out_w;
    now->h = out_h;
    snprintf(now->info, sizeof(now->info), "%s", info);
    publish_frame(back, out_w, out_h);
    s_ctrl.decoded_serial = serial;
}

static void prefetch_next_picture(void)
{
    if (!__atomic_load_n(&s_ctrl.view_armed, __ATOMIC_ACQUIRE) || media_view_get() != MEDIA_VIEW_PICTURE) return;
    const int count = media_catalog_count(MEDIA_KIND_PICTURE);
    if (!s_prefetch.buf || !s_sd_ready || count < 2) return;
    if (__atomic_load_n(&s_ctrl.video_active, __ATOMIC_ACQUIRE) || s_audio.state == MEDIA_PLAYER_PLAYING) return;
    const int width = __atomic_load_n(&s_ctrl.box_w, __ATOMIC_ACQUIRE);
    const int height = __atomic_load_n(&s_ctrl.box_h, __ATOMIC_ACQUIRE);
    if (s_prefetch.box_w != width || s_prefetch.box_h != height) {
        s_prefetch.index = -1;
        s_prefetch.failed_index = -1;
        s_prefetch.box_w = width;
        s_prefetch.box_h = height;
    }
    const int next = (media_catalog_index(MEDIA_KIND_PICTURE) + 1) % count;
    if (s_prefetch.index == next || s_prefetch.failed_index == next) return;
    for (int i = 0; i < 2; ++i) {
        const frame_content_t *cached = &s_frame.content[i];
        if (cached->mode == MEDIA_VIEW_PICTURE && cached->index == next &&
            cached->box_w == width && cached->box_h == height) {
            return;
        }
    }
    int out_w = 0, out_h = 0;
    char info[48] = {0};
    s_prefetch.target = next;
    s_prefetch.running = true;
    s_prefetch.serving_cmd = false;
    s_prefetch.index = -1;
    const int64_t started = esp_timer_get_time();
    const bool ok = image_decode_file(media_catalog_path(MEDIA_KIND_PICTURE, next), s_prefetch.buf,
                                      width, height, &out_w, &out_h, info, sizeof(info));
    __atomic_store_n(&s_frame.decode_progress, -1, __ATOMIC_RELEASE);
    s_prefetch.running = false;
    s_prefetch.target = -1;
    const int elapsed_ms = (int)((esp_timer_get_time() - started) / 1000);
    if (!ok) {
        if (!media_should_yield()) s_prefetch.failed_index = next;
        ESP_LOGI(TAG, "prefetch %d/%d abandoned after %d ms (%s)", next + 1, count, elapsed_ms, info);
        s_prefetch.serving_cmd = false;
        return;
    }
    s_prefetch.w = out_w;
    s_prefetch.h = out_h;
    snprintf(s_prefetch.info, sizeof(s_prefetch.info), "%s", info);
    s_prefetch.index = next;
    ESP_LOGI(TAG, "prefetch %d/%d ready in %d ms%s", next + 1, count, elapsed_ms,
             s_prefetch.serving_cmd ? " (serving a pending step)" : "");
}

static void mount_card(void)
{
    const esp_err_t err = board_sd_mount();
    if (err != ESP_OK) {
        __atomic_store_n(&s_sd_ready, false, __ATOMIC_RELEASE);
        snprintf(s_audio.detail, sizeof(s_audio.detail), "No SD card");
        snprintf(s_ctrl.view_detail, sizeof(s_ctrl.view_detail), "No SD card");
        const int64_t now = esp_timer_get_time();
        static int64_t last_log = -10000000;
        if (now - last_log > 5000000) {
            last_log = now;
            ESP_LOGW(TAG, "SD mount failed: %s", esp_err_to_name(err));
        }
        return;
    }
    if (mkdir("/sdcard/DCIM", 0775) != 0 && errno != EEXIST) {
        ESP_LOGW(TAG, "mkdir /sdcard/DCIM failed: errno=%d", errno);
    }
    media_catalog_scan(&s_ctrl.mux);
    __atomic_store_n(&s_sd_ready, true, __ATOMIC_RELEASE);
    forget_frames();
    media_title_mark_dirty();
    const int audio_count = media_catalog_count(MEDIA_KIND_AUDIO);
    if (audio_count > 0) {
        snprintf(s_audio.detail, sizeof(s_audio.detail), "Ready %d/%d",
                 media_catalog_index(MEDIA_KIND_AUDIO) + 1, audio_count);
    } else {
        snprintf(s_audio.detail, sizeof(s_audio.detail), "No music");
    }
    s_ctrl.decoded_serial = -1;
    ESP_LOGI(TAG, "SD card mounted");
}

void media_capture_catalog_changed(const char *path)
{
    const char *name = strrchr(path, '/');
    if (name) media_catalog_add_file(&s_ctrl.mux, MEDIA_KIND_PICTURE, "/sdcard/DCIM", name + 1);
    forget_frames();
    s_ctrl.decoded_serial = -1;
}

bool media_import_file(const char *path)
{
    if (!media_ready()) return false;
    return media_catalog_stage_import(&s_ctrl.mux, path);
}

static void import_pending_file(void)
{
    media_kind_t kind = MEDIA_KIND_AUDIO;
    if (media_catalog_consume_import(&s_ctrl.mux, s_sd_ready, &kind) && kind == MEDIA_KIND_PICTURE) {
        forget_frames();
        s_ctrl.decoded_serial = -1;
    }
}

static void media_task(void *arg)
{
    media_start_t *start = arg;
    s_audio.codec_ready = audio_hw_init(start->bus, start->aw);
    int codec_tries = 1;
    int64_t codec_last_try = esp_timer_get_time();
    /* Negative start so cold boot mounts immediately on the first pass while
       missing-card retries stay rate-limited to every 2 s without blocking the
       loop (camera preview, title marquee, and volume stay responsive). */
    int64_t sd_last_try = -2000000;
    if (s_audio.codec_ready) audio_hw_set_volume(media_audio_volume());
    else snprintf(s_audio.detail, sizeof(s_audio.detail), "Speaker offline");

    while (true) {
        release_gallery_if_idle();
        media_camera_control_poll(s_sd_ready);
        import_pending_file();
        prepare_gallery_resources();
        media_title_update_resources();
        media_title_tick(audio_title_text());

        portENTER_CRITICAL(&s_ctrl.mux);
        if (s_ctrl.view_cancel) {
            if (s_ctrl.view_cancel_epoch == s_ctrl.view_epoch) {
                s_ctrl.want_video = false;
                __atomic_store_n(&s_ctrl.video_pause, 0, __ATOMIC_RELEASE);
            }
            s_ctrl.view_cancel = 0;
        }
        portEXIT_CRITICAL(&s_ctrl.mux);

        media_apply_pending_volume();

        if (!s_audio.codec_ready && codec_tries < 3 && esp_timer_get_time() - codec_last_try >= 2000000) {
            codec_last_try = esp_timer_get_time();
            ++codec_tries;
            s_audio.codec_ready = audio_hw_init(start->bus, start->aw);
            if (s_audio.codec_ready) {
                audio_hw_set_volume(media_audio_volume());
                const int audio_count = media_catalog_count(MEDIA_KIND_AUDIO);
                if (s_sd_ready && audio_count > 0) {
                    snprintf(s_audio.detail, sizeof(s_audio.detail), "Ready %d/%d",
                             media_catalog_index(MEDIA_KIND_AUDIO) + 1, audio_count);
                } else {
                    snprintf(s_audio.detail, sizeof(s_audio.detail), "No music");
                }
                ESP_LOGI(TAG, "Speaker ready after retry %d/3", codec_tries);
            }
        }

        dispatch_one_command();
        publish_audio_progress();
        publish_media_status();

        if (!s_sd_ready) {
            const int64_t now = esp_timer_get_time();
            if (now - sd_last_try >= 2000000) {
                sd_last_try = now;
                mount_card();
                publish_media_status();
            }
            if (!s_sd_ready) {
                vTaskDelay(pdMS_TO_TICKS(20));
                continue;
            }
        }

        bool run_video = false;
        portENTER_CRITICAL(&s_ctrl.mux);
        {
            const bool ready = s_ctrl.want_video && s_ctrl.want_video_epoch == s_ctrl.view_epoch &&
                               __atomic_load_n(&s_ctrl.view_armed, __ATOMIC_ACQUIRE) &&
                               media_view_get() == MEDIA_VIEW_VIDEO &&
                               media_catalog_count_locked(MEDIA_KIND_VIDEO) > 0 &&
                               s_frame.bufs[0] && s_frame.bufs[1];
            if (!ready) {
                s_ctrl.want_video = false;
            } else if (media_command_queue_pending(&s_ctrl.queue)) {
                __atomic_store_n(&s_ctrl.video_stop, 1, __ATOMIC_RELEASE);
            } else {
                __atomic_store_n(&s_ctrl.video_stop, 0, __ATOMIC_RELEASE);
                __atomic_store_n(&s_ctrl.video_active, 1, __ATOMIC_RELEASE);
                s_ctrl.want_video = false;
                run_video = true;
            }
        }
        portEXIT_CRITICAL(&s_ctrl.mux);

        if (run_video) {
            if (s_audio.state == MEDIA_PLAYER_PLAYING) {
                set_audio_state(MEDIA_PLAYER_PAUSED);
                snprintf(s_audio.detail, sizeof(s_audio.detail), "Paused %d/%d",
                         media_catalog_index(MEDIA_KIND_AUDIO) + 1,
                         media_catalog_count(MEDIA_KIND_AUDIO));
            }
            publish_media_status();
            video_target_t target = {
                .bufs = {s_frame.bufs[0], s_frame.bufs[1]},
                .front = &s_frame.front,
                .publish = publish_frame,
                .bound = &s_frame.ui_bound_frame,
                .buf_serial = s_frame.buf_id,
                .box_w = &s_ctrl.box_w,
                .box_h = &s_ctrl.box_h,
                .stop = &s_ctrl.video_stop,
                .pause = &s_ctrl.video_pause,
                .info = s_ctrl.view_detail,
                .info_len = sizeof(s_ctrl.view_detail),
                .publish_status = publish_media_status,
            };
            forget_frames();
            const int vid_idx = media_catalog_index(MEDIA_KIND_VIDEO);
            video_play_file(media_catalog_path(MEDIA_KIND_VIDEO, vid_idx), &target);
            portENTER_CRITICAL(&s_ctrl.mux);
            __atomic_store_n(&s_ctrl.video_active, 0, __ATOMIC_RELEASE);
            __atomic_store_n(&s_ctrl.video_pause, 0, __ATOMIC_RELEASE);
            portEXIT_CRITICAL(&s_ctrl.mux);
            publish_media_status();
            continue;
        }

        __atomic_store_n(&s_ctrl.video_stop, 0, __ATOMIC_RELEASE);
        if (s_audio.state == MEDIA_PLAYER_PLAYING) audio_slice();
        show_view();
        publish_media_status();
        prefetch_next_picture();
        vTaskDelay(pdMS_TO_TICKS(s_audio.state == MEDIA_PLAYER_PLAYING ? 1 : 20));
    }
}

void media_start(i2c_master_bus_handle_t bus, i2c_master_dev_handle_t aw, bool audio_enabled)
{
    s_audio.module_enabled = audio_enabled;
    media_title_init();
    /* Page-owned image/title buffers are allocated on first use by media_task. */
    if (!media_catalog_init()) {
        ESP_LOGE(TAG, "Media catalog allocation failed");
        snprintf(s_audio.detail, sizeof(s_audio.detail), "Media OOM");
        snprintf(s_ctrl.view_detail, sizeof(s_ctrl.view_detail), "Media OOM");
        publish_media_status();
        return;
    }
    portENTER_CRITICAL(&s_ctrl.mux);
    media_command_queue_init(&s_ctrl.queue);
    portEXIT_CRITICAL(&s_ctrl.mux);
    s_start_args.bus = bus;
    s_start_args.aw = aw;
    /* Stack comes from PSRAM; TCB stays in internal RAM per FreeRTOS contract. */
    StackType_t *media_stack = heap_caps_malloc(32768, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    StaticTask_t *media_tcb = heap_caps_malloc(sizeof(StaticTask_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    TaskHandle_t media_task_handle = NULL;
    if (!media_stack || !media_tcb) {
        ESP_LOGE(TAG, "media task alloc failed; largest internal %u spiram %u",
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
    } else {
        media_task_handle = xTaskCreateStaticPinnedToCore(media_task, "media", 32768, &s_start_args, 4,
                                                          media_stack, media_tcb, 1);
    }
    if (media_task_handle == NULL) {
        heap_caps_free(media_stack);
        heap_caps_free(media_tcb);
        media_catalog_free();
        ESP_LOGE(TAG, "media task not started");
        snprintf(s_audio.detail, sizeof(s_audio.detail), "Media task fail");
        snprintf(s_ctrl.view_detail, sizeof(s_ctrl.view_detail), "Media task fail");
        publish_media_status();
        return;
    }
    __atomic_store_n(&s_media_ok, 1, __ATOMIC_RELEASE);
}

/* Media task/controller ready (buffers allocated, task created). Deliberately
   distinct from media_sd_ready() so camera preview still runs without a card. */
bool media_ready(void) { return __atomic_load_n(&s_media_ok, __ATOMIC_ACQUIRE) != 0; }

bool media_sd_ready(void) { return __atomic_load_n(&s_sd_ready, __ATOMIC_ACQUIRE); }

void media_sd_summary(char *buffer, size_t length)
{
    if (!buffer || length == 0) return;
    if (!__atomic_load_n(&s_media_ok, __ATOMIC_ACQUIRE)) {
        snprintf(buffer, length, "media fail");
        return;
    }
    if (!__atomic_load_n(&s_sd_ready, __ATOMIC_ACQUIRE)) {
        snprintf(buffer, length, "no card");
        return;
    }
    snprintf(buffer, length, "%da %dp %dv", media_catalog_count(MEDIA_KIND_AUDIO),
             media_catalog_count(MEDIA_KIND_PICTURE), media_catalog_count(MEDIA_KIND_VIDEO));
}

void media_audio_info(media_audio_info_t *out)
{
    if (!out) return;
    portENTER_CRITICAL(&s_status.mux);
    *out = s_status.audio;
    portEXIT_CRITICAL(&s_status.mux);
}

static void note_command_dropped(uint32_t dropped)
{
    static uint32_t seen;
    static int64_t last_warn = -10000000;
    bool warn = false;
    const int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_ctrl.mux);
    if (dropped != 0 && dropped != seen && now - last_warn >= 5000000) {
        last_warn = now;
        seen = dropped;
        warn = true;
    }
    portEXIT_CRITICAL(&s_ctrl.mux);
    if (warn) ESP_LOGW(TAG, "command queue full, dropped %u", (unsigned)dropped);
}

static bool submit_command(media_command_kind_t kind, bool stop_if_video)
{
    if (!__atomic_load_n(&s_media_ok, __ATOMIC_ACQUIRE)) return false;
    if (!media_sd_ready()) return false;
    portENTER_CRITICAL(&s_ctrl.mux);
    const media_command_t command = {.kind = kind, .view_epoch = s_ctrl.view_epoch};
    const media_command_submission_t result =
        media_command_queue_submit(&s_ctrl.queue, command, s_audio.module_enabled, s_ctrl.view_armed != 0);
    if (result == MEDIA_COMMAND_QUEUED && stop_if_video && __atomic_load_n(&s_ctrl.video_active, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&s_ctrl.video_stop, 1, __ATOMIC_RELEASE);
    }
    const uint32_t dropped = s_ctrl.queue.dropped;
    portEXIT_CRITICAL(&s_ctrl.mux);
    if (result == MEDIA_COMMAND_FULL) note_command_dropped(dropped);
    return result == MEDIA_COMMAND_QUEUED;
}

bool media_audio_control(media_audio_action_t action)
{
    switch (action) {
    case MEDIA_AUDIO_PLAY: return submit_command(MEDIA_COMMAND_AUDIO_PLAY, true);
    case MEDIA_AUDIO_PAUSE: return submit_command(MEDIA_COMMAND_AUDIO_PAUSE, true);
    case MEDIA_AUDIO_NEXT: return submit_command(MEDIA_COMMAND_AUDIO_NEXT, true);
    case MEDIA_AUDIO_PREV: return submit_command(MEDIA_COMMAND_AUDIO_PREV, true);
    }
    return false;
}

void media_audio_toggle(void) { submit_command(MEDIA_COMMAND_AUDIO_TOGGLE, true); }
void media_audio_next(void) { submit_command(MEDIA_COMMAND_AUDIO_NEXT, true); }
void media_audio_prev(void) { submit_command(MEDIA_COMMAND_AUDIO_PREV, true); }

media_view_t media_view_get(void)
{
    return (media_view_t)__atomic_load_n(&s_ctrl.view_mode, __ATOMIC_ACQUIRE);
}

void media_view_set_mode(media_view_t want)
{
    if (!__atomic_load_n(&s_media_ok, __ATOMIC_ACQUIRE)) return;
    portENTER_CRITICAL(&s_ctrl.mux);
    const bool changed = media_view_get() != want;
    if (changed) {
        s_ctrl.picture_frame = 0;
        __atomic_store_n(&s_ctrl.view_mode, want, __ATOMIC_RELEASE);
        __atomic_fetch_add(&s_ctrl.box_serial, 1, __ATOMIC_RELEASE);
    }
    const bool card_ready = __atomic_load_n(&s_sd_ready, __ATOMIC_ACQUIRE);
    s_ctrl.want_video = card_ready && want == MEDIA_VIEW_VIDEO && media_catalog_count_locked(MEDIA_KIND_VIDEO) > 0;
    if (s_ctrl.want_video) s_ctrl.want_video_epoch = s_ctrl.view_epoch;

    media_view_info_t view_info = {0};
    fill_view_snapshot_locked(&view_info, want);
    const bool replace_detail = !card_ready || view_info.count <= 0 || changed;
    if (!card_ready) snprintf(view_info.detail, sizeof(view_info.detail), "No SD card");
    else if (view_info.count <= 0) snprintf(view_info.detail, sizeof(view_info.detail), "%s", view_empty_detail(want));
    else if (changed && want == MEDIA_VIEW_VIDEO) {
        snprintf(view_info.detail, sizeof(view_info.detail), "%d/%d Video", view_info.index + 1, view_info.count);
    }
    portENTER_CRITICAL(&s_status.mux);
    s_status.view.mode = view_info.mode;
    s_status.view.frame_id = s_ctrl.picture_frame;
    s_status.view.index = view_info.index;
    s_status.view.count = view_info.count;
    memcpy(s_status.view.name, view_info.name, sizeof(s_status.view.name));
    if (replace_detail) memcpy(s_status.view.detail, view_info.detail, sizeof(s_status.view.detail));
    portEXIT_CRITICAL(&s_status.mux);
    portEXIT_CRITICAL(&s_ctrl.mux);
}

void media_view_info(media_view_info_t *out)
{
    if (!out) return;
    portENTER_CRITICAL(&s_status.mux);
    *out = s_status.view;
    portEXIT_CRITICAL(&s_status.mux);
    if (!media_ready()) {
        out->progress = -1;
        return;
    }
    out->playing = __atomic_load_n(&s_ctrl.video_active, __ATOMIC_ACQUIRE) != 0;
    out->paused = __atomic_load_n(&s_ctrl.video_pause, __ATOMIC_ACQUIRE) != 0;
    portENTER_CRITICAL(&s_frame.mux);
    const int current = __atomic_load_n(&s_frame.id, __ATOMIC_ACQUIRE);
    /* Video publishes continuously. A photo must match the catalog snapshot. */
    if (out->mode == MEDIA_VIEW_VIDEO) out->frame_id = current;
    else if (out->frame_id != current) out->frame_id = 0;
    const int front = __atomic_load_n(&s_frame.front, __ATOMIC_ACQUIRE);
    out->width = __atomic_load_n(&s_frame.w, __ATOMIC_ACQUIRE);
    out->height = __atomic_load_n(&s_frame.h, __ATOMIC_ACQUIRE);
    out->pixels = out->frame_id > 0 ? s_frame.bufs[front] : NULL;
    portEXIT_CRITICAL(&s_frame.mux);
    out->progress = __atomic_load_n(&s_frame.decode_progress, __ATOMIC_ACQUIRE);
}

void media_view_request(int width, int height)
{
    if (width < 16) width = 16;
    if (height < 16) height = 16;
    if (width > MEDIA_MAX_W) width = MEDIA_MAX_W;
    if (height > MEDIA_MAX_H) height = MEDIA_MAX_H;
    portENTER_CRITICAL(&s_ctrl.mux);
    __atomic_store_n(&s_ctrl.box_w, width, __ATOMIC_RELEASE);
    __atomic_store_n(&s_ctrl.box_h, height, __ATOMIC_RELEASE);
    __atomic_store_n(&s_ctrl.view_armed, 1, __ATOMIC_RELEASE);
    s_ctrl.picture_frame = 0;
    s_ctrl.view_epoch++;
    media_command_queue_discard_stale_view(&s_ctrl.queue, s_ctrl.view_epoch);
    __atomic_fetch_add(&s_ctrl.box_serial, 1, __ATOMIC_RELEASE);
    portEXIT_CRITICAL(&s_ctrl.mux);
}

void media_view_step(int delta)
{
    submit_command(delta >= 0 ? MEDIA_COMMAND_VIEW_NEXT : MEDIA_COMMAND_VIEW_PREV, true);
}

bool media_view_delete(int frame_id)
{
    bool rejected = false;
    uint32_t dropped = 0;

    if (!__atomic_load_n(&s_media_ok, __ATOMIC_ACQUIRE) || !media_sd_ready()) return false;
    portENTER_CRITICAL(&s_ctrl.mux);
    if (!s_ctrl.view_armed || media_view_get() != MEDIA_VIEW_PICTURE ||
        frame_id <= 0 || frame_id != s_ctrl.picture_frame ||
        frame_id != __atomic_load_n(&s_frame.ui_bound_frame, __ATOMIC_ACQUIRE) ||
        !media_catalog_stage_delete_locked()) {
        portEXIT_CRITICAL(&s_ctrl.mux);
        return false;
    }
    const media_command_t command = {.kind = MEDIA_COMMAND_VIEW_DELETE, .view_epoch = s_ctrl.view_epoch};
    if (!media_command_queue_push(&s_ctrl.queue, command)) {
        media_catalog_abort_delete_locked();
        rejected = true;
        dropped = s_ctrl.queue.dropped;
    } else if (__atomic_load_n(&s_ctrl.video_active, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&s_ctrl.video_stop, 1, __ATOMIC_RELEASE);
    }
    portEXIT_CRITICAL(&s_ctrl.mux);
    if (rejected) note_command_dropped(dropped);
    return !rejected;
}

void media_view_play_toggle(void)
{
    bool rejected = false;
    uint32_t dropped = 0;

    if (!__atomic_load_n(&s_media_ok, __ATOMIC_ACQUIRE)) return;
    portENTER_CRITICAL(&s_ctrl.mux);
    if (!media_sd_ready() || __atomic_load_n(&s_ctrl.view_armed, __ATOMIC_RELAXED) == 0) {
        portEXIT_CRITICAL(&s_ctrl.mux);
        return;
    }
    if (__atomic_load_n(&s_ctrl.video_active, __ATOMIC_ACQUIRE)) {
        const int paused = __atomic_load_n(&s_ctrl.video_pause, __ATOMIC_ACQUIRE);
        __atomic_store_n(&s_ctrl.video_pause, paused ? 0 : 1, __ATOMIC_RELEASE);
    } else {
        const media_command_t command = {.kind = MEDIA_COMMAND_VIEW_PLAY, .view_epoch = s_ctrl.view_epoch};
        if (!media_command_queue_push(&s_ctrl.queue, command)) {
            rejected = true;
            dropped = s_ctrl.queue.dropped;
        }
    }
    portEXIT_CRITICAL(&s_ctrl.mux);
    if (rejected) note_command_dropped(dropped);
}

void media_view_halt(void)
{
    if (!__atomic_load_n(&s_media_ok, __ATOMIC_ACQUIRE)) return;
    portENTER_CRITICAL(&s_ctrl.mux);
    if (__atomic_load_n(&s_ctrl.video_active, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&s_ctrl.video_stop, 1, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&s_ctrl.video_pause, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&s_ctrl.view_armed, 0, __ATOMIC_RELEASE);
    s_ctrl.view_epoch++;
    s_ctrl.view_cancel = 1;
    s_ctrl.view_cancel_epoch = s_ctrl.view_epoch;
    media_command_queue_discard_stale_view(&s_ctrl.queue, s_ctrl.view_epoch);
    portEXIT_CRITICAL(&s_ctrl.mux);
}

void media_view_bound(int frame_id)
{
    __atomic_store_n(&s_frame.ui_bound_frame, frame_id, __ATOMIC_RELEASE);
}

void media_decode_progress(int percent)
{
    if (s_prefetch.running && !s_prefetch.serving_cmd) return;
    if (percent < 0) percent = 0;
    if (percent > 99) percent = 99;
    __atomic_store_n(&s_frame.decode_progress, percent, __ATOMIC_RELEASE);
}

bool media_audio_page_requested(void)
{
    return __atomic_load_n(&s_audio.page_request, __ATOMIC_ACQUIRE) != 0;
}

void media_audio_visible(bool visible)
{
    if (visible) __atomic_store_n(&s_audio.page_request, 0, __ATOMIC_RELEASE);
    media_title_set_visible(visible);
}
