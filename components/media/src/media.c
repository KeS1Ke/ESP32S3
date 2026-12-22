#include "media.h"
#include "media_internal.h"
#include "media_command_queue.h"
#include "media_audio_policy.h"
#include "board.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <errno.h>
#include <sys/stat.h>

#include "driver/gpio.h"

#include "esp_heap_caps.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

static const char *TAG = "s3media_media";
#define MEDIA_MAX_ITEMS 40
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
/* The name the line was prepared from. item_t::path is 288 bytes, so this holds
   every basename the catalog can produce and the comparison that detects a track
   change is exact. */
#define TITLE_SOURCE_MAX 288
#define KIND_AUDIO 0
#define KIND_PICTURE 1
#define KIND_VIDEO 2
#define KIND_TEXT 3

typedef struct {
    /* A FAT long name can reach 255 bytes and the scan prefixes a directory
       ("/sdcard/PICTURE"), so 240 silently dropped long names: 288 covers the
       longest dir + name pair with the separator and the terminator. */
    char path[288];
} item_t;

static item_t *catalog;
static char pending_import[288];
static int counts[4];
static int indexes[4];
static bool sd_ready;
static bool codec_ready;
/* Set only after media_start() allocated every buffer and the media task was
   created. Stays false on OOM or task-create failure so the UI can show it. */
static volatile int media_ok;
static int audio_state;
static int audio_index;
static audio_file_t *audio;
/* A jump (open_audio_index(flush=true)) only arms the drop; audio_slice() consumes it
   when the replacement stream's first PCM is in hand. Flushing where the jump is
   requested would throw the old track's buffered PCM away before the SD read and the
   first decode of the new file are done -- measured on hardware, that window can
   outlast the DMA ring (180 ms of silence on the first skip after a 30 min run, while
   every natural change and every other skip was clean). */
static bool audio_flush_pending;
static int audio_page_request;
static bool audio_module_enabled;
/* Progress is published as a snapshot: the UI task must never dereference the
   decoder handle, which the media task frees on the next track change. */
static volatile int audio_position_ms_snapshot;
static volatile int audio_duration_ms_snapshot;
static char audio_detail[64] = "No SD card";
static char view_detail[72] = "No SD card";
static uint16_t *frames[2];
/* Two title buffers: the media task renders into the back one and LVGL reads the
   front one, so a redraw on a track change cannot tear the image the panel is
   still fetching. */
static uint16_t *audio_title[2];
static volatile int frame_front;
static volatile int frame_w;
static volatile int frame_h;
static volatile int frame_id;
/* Keep buffer, dimensions and serial in one snapshot across both cores. Only
   these few metadata accesses run under the lock; decoding stays outside it. */
static portMUX_TYPE frame_mux = portMUX_INITIALIZER_UNLOCKED;
/* A task mutex keeps the front buffer pinned during the PSRAM copy, with
   interrupts enabled. Both the media task and the UI can take it. */
static StaticSemaphore_t title_mutex_storage;
static SemaphoreHandle_t title_mutex;
/* Publish a coherent status copy without exposing the decoder, catalog or
   strings being updated by the media task. */
static portMUX_TYPE status_mux = portMUX_INITIALIZER_UNLOCKED;
static media_audio_info_t audio_status = {.detail = "No SD card"};
static media_view_info_t view_status = {.detail = "No SD card"};
/* Which frame id each of the two frame buffers currently holds, published with
   the frame itself. Together with ui_bound_frame it lets the media task skip a
   buffer the UI is still scanning out (see wait_frame_buffer()). */
static volatile int frame_buf_id[2] = {-1, -1};
/* Frame id the UI reports as displayed, -1 when none. Written only from the UI
   task through media_view_bound(). */
static volatile int ui_bound_frame = -1;
/* Published as a pair with audio_title_front: the UI only accepts title_pixels
   when the title id it read alongside it is still current. */
static volatile int audio_title_id;
/* Producers and the media task share this FIFO only under command_mux.
   Critical sections stay short: no logging, file, decoder, font or I2C work.
   A full queue rejects the new command. request and halt bump view_epoch and
   drop view commands whose epoch differs; audio commands stay. view_cancel is
   the halt latch paired with the epoch it was published at, so a Gallery
   request that lands first makes a later consume obsolete. */
static media_command_queue_t command_queue;
static portMUX_TYPE command_mux = portMUX_INITIALIZER_UNLOCKED;
/* One confirmed delete. The UI copies the path under command_mux; the media
   task unlinks that path even if the Gallery has since closed. A second
   confirm is rejected until this one is taken. */
static char pending_delete_path[288];
static int pending_delete;
static uint32_t view_epoch;
static int view_cancel;
static uint32_t view_cancel_epoch;
static volatile int box_w = 280;
static volatile int box_h = 120;
static volatile int box_serial;
static volatile int video_stop;
static volatile int video_pause;
static volatile int video_active;
static int view_mode;
static int text_page;
static int text_pages = 1;
static int decoded_serial = -1;
static volatile int view_armed;
/* Staged by the media task with the epoch of the view command that requested
   playback. Video start accepts it only while that epoch is still current. */
static volatile int want_video;
static uint32_t want_video_epoch;
/* Picture decode progress, -1 when none is running. Only the media task writes
   it; the UI reads it as a plain int so a percentage never has to travel as a
   half-written string. */
static volatile int decode_progress = -1;

/* One decoded picture fetched ahead of the one on screen, plus what each frame
   buffer holds. A 1672x941 PNG costs several seconds to decode on this chip, so
   a picture the user has already seen must not be decoded twice. Only the media
   task touches these. */
static uint16_t *prefetch_buf;
static int prefetch_index = -1;
static int prefetch_failed_index = -1; /* avoid decoding a damaged next file every idle loop */
static int prefetch_target = -1;
static int prefetch_box_w, prefetch_box_h, prefetch_w, prefetch_h;
static char prefetch_info[48];
/* Set while the prefetch decode runs so media_decode_progress() can keep quiet:
   the user is looking at a finished picture, not waiting for one. */
static bool prefetch_running;
/* Set when a pending step request is exactly what the running prefetch will
   produce: the decode is then worth finishing rather than throwing away, and the
   progress it publishes is for the picture the user just asked for. */
static bool prefetch_serving_cmd;
/* Title width the Audio page can show. media_title_area() retunes it from the UI
   task, so it is only ever touched atomically. Height is TEXT_TITLE_LINE_H. */
static volatile int title_w = 300;
static volatile int audio_title_front;
/* Geometry the pixels in the audio title's front buffer were actually drawn
   with, published with the buffer itself. title_w stays what the
   next draw is asked for: a retune that has not been rendered yet must not make
   the UI read the published pixels with the new stride. */
static volatile int audio_title_front_w = 300;
/* Set by media_title_area() and cleared by the media task, so the title buffers
   are only ever written from the media task. */
static volatile int audio_title_dirty;
/* Audio page visibility, published by the UI task. The marquee only advances
   while the page is on screen; the media task repaints from the start when it
   comes back, and a dirty flag raised while the page was hidden is not consumed
   until then. Playback uses the same flag: a song that is playing pauses on the
   next slice once the page is gone. */
static volatile int audio_visible;
/* Marquee state. Only the media task touches it: the prepared line (its cells are
   already decoded, so a repaint reads no glyph from the card), the natural width
   the box is compared against, the width and offset the front buffer was
   actually drawn at, and the phase clock the steady scroll is derived from. */
static title_line_t *audio_title_line;
static int audio_title_natural_w;
static int audio_title_view_w;
static int audio_title_published_offset = -1;
static int audio_title_phase;
static int64_t audio_title_phase_us;
/* Set when the media task saw the page become visible, so the first pass after
   that starts the line over even if the box and the name did not change. */
static bool audio_title_seen;
/* Rate limit for a failed prepare, so an OOM does not retry on every 1 ms pass. */
static int64_t audio_title_fail_us;
/* Which title the buffer currently holds, so repeating the same one on every
   playlist move does not read the fonts (and the SD card) again. */
static char audio_title_source[TITLE_SOURCE_MAX] = "\x01";

typedef struct {
    i2c_master_bus_handle_t bus;
    i2c_master_dev_handle_t aw;
} media_start_t;

static media_start_t start_args;

static item_t *list_of(int kind) { return catalog + kind * MEDIA_MAX_ITEMS; }

static const char *base_name(const char *path)
{
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

static bool ext_is(const char *ext, const char *want)
{
    if (!ext) return false;
    while (*ext && *want) {
        char a = *ext >= 'A' && *ext <= 'Z' ? (char)(*ext + 32) : *ext;
        char b = *want >= 'A' && *want <= 'Z' ? (char)(*want + 32) : *want;
        if (a != b) return false;
        ++ext;
        ++want;
    }
    return *ext == 0 && *want == 0;
}

static int classify(const char *name)
{
    const char *dot = strrchr(name, '.');
    const char *ext = dot ? dot + 1 : NULL;
    if (!ext || name[0] == '.') return -1;
    if (ext_is(ext, "mp3") || ext_is(ext, "wav") || ext_is(ext, "flac")) return KIND_AUDIO;
    if (ext_is(ext, "png") || ext_is(ext, "jpg") || ext_is(ext, "jpeg") || ext_is(ext, "bmp")) return KIND_PICTURE;
    if (ext_is(ext, "avi")) return KIND_VIDEO;
    if (ext_is(ext, "txt")) return KIND_TEXT;
    return -1;
}

static int compare_items(const void *left, const void *right)
{
    return strcasecmp(base_name(((const item_t *)left)->path), base_name(((const item_t *)right)->path));
}

static void add_file(int kind, const char *dir, const char *name)
{
    if (__atomic_load_n(&counts[kind], __ATOMIC_ACQUIRE) >= MEDIA_MAX_ITEMS) return;
    char full[288];
    int wrote = snprintf(full, sizeof(full), "%s/%s", dir, name);
    if (wrote <= 0 || wrote >= (int)sizeof(full)) {
        /* The file is dropped from the catalog, so say so instead of leaving the
           user wondering where it went (rate limited: one mount can overflow many). */
        static int64_t last_warn = -10000000;
        int64_t now = esp_timer_get_time();
        if (now - last_warn > 5000000) {
            last_warn = now;
            ESP_LOGW(TAG, "path too long, skipped: %s/%s", dir, name);
        }
        return;
    }
    portENTER_CRITICAL(&command_mux);
    if (counts[kind] < MEDIA_MAX_ITEMS) {
        memcpy(list_of(kind)[counts[kind]].path, full, (size_t)wrote + 1);
        __atomic_fetch_add(&counts[kind], 1, __ATOMIC_RELEASE);
    }
    portEXIT_CRITICAL(&command_mux);
}

static void scan_dir(const char *dir)
{
    DIR *handle = opendir(dir);
    if (!handle) return;
    struct dirent *entry;
    while ((entry = readdir(handle)) != NULL) {
        /* FatFS may leave d_type as DT_UNKNOWN; when it is a directory, skip. */
        if (entry->d_type == DT_DIR) continue;
        /* A name that already contains a path separator must not be joined under
           dir — that would walk out of the catalog root. */
        if (strchr(entry->d_name, '/') || strchr(entry->d_name, '\\')) continue;
        int kind = classify(entry->d_name);
        if (kind >= 0) add_file(kind, dir, entry->d_name);
    }
    closedir(handle);
}

static void scan_card(void)
{
    /* The Home page reads these from the UI task, so the reset is atomic too. */
    for (int kind = 0; kind < 4; ++kind) __atomic_store_n(&counts[kind], 0, __ATOMIC_RELEASE);
    static const char *dirs[] = {"/sdcard", "/sdcard/MUSIC", "/sdcard/PICTURE", "/sdcard/DCIM",
                                 "/sdcard/VIDEO", "/sdcard/TEXT"};
    for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); ++i) scan_dir(dirs[i]);
    for (int kind = 0; kind < 4; ++kind) {
        if (counts[kind] > 1) qsort(list_of(kind), (size_t)counts[kind], sizeof(item_t), compare_items);
        if (indexes[kind] >= counts[kind]) indexes[kind] = 0;
    }
    if (audio_index >= counts[KIND_AUDIO]) audio_index = 0;
    ESP_LOGI(TAG, "SD catalog: %d audio, %d pictures, %d videos, %d texts",
             counts[KIND_AUDIO], counts[KIND_PICTURE], counts[KIND_VIDEO], counts[KIND_TEXT]);
}

static const char *audio_title_text(void)
{
    if (!sd_ready) return "No SD card";
    if (counts[KIND_AUDIO] > 0) return base_name(list_of(KIND_AUDIO)[audio_index].path);
    return "No music";
}

/* Draw one viewport of the prepared line and publish it. Only the media task
   calls this, so it is the single writer of the title buffers; the back buffer is
   the one the UI is not copying, and it only becomes the front under title_mutex. */
static void audio_title_paint(int width, int offset)
{
    if (!audio_title_line || !audio_title[0] || !audio_title[1]) return;
    int front = __atomic_load_n(&audio_title_front, __ATOMIC_ACQUIRE);
    int back = 1 - front;
    text_title_render(audio_title_line, audio_title[back], width, TEXT_TITLE_LINE_H, offset);
    xSemaphoreTake(title_mutex, portMAX_DELAY);
    __atomic_store_n(&audio_title_front_w, width, __ATOMIC_RELEASE);
    __atomic_store_n(&audio_title_front, back, __ATOMIC_RELEASE);
    __atomic_fetch_add(&audio_title_id, 1, __ATOMIC_RELEASE);
    xSemaphoreGive(title_mutex);
}

/* The box the next draw uses, normalised the same way media_title_area() and the
   boot paint are. */
static int audio_title_box(void)
{
    int width = __atomic_load_n(&title_w, __ATOMIC_ACQUIRE);
    if (width < TITLE_MIN_W) width = TITLE_MIN_W;
    if (width > TITLE_MAX_W) width = TITLE_MAX_W;
    return width;
}

/* Make the prepared line match `title`. True when it changed, which is the
   caller's cue to restart the marquee. The glyphs are read here -- once per track
   change -- and never during a repaint; a failure (allocation, or a font that is
   momentarily unreadable) is retried at most every 2 s so a 1 ms audio pass does
   not spin on it. */
static bool audio_title_ensure(const char *title)
{
    if (strcmp(title, audio_title_source) == 0) return false;
    const int64_t now = esp_timer_get_time();
    if (audio_title_fail_us && now - audio_title_fail_us < 2000000) return false;
    title_line_t *fresh = text_title_prepare(title);
    if (!fresh) {
        audio_title_fail_us = now;
        return false;
    }
    audio_title_fail_us = 0;
    text_title_free(audio_title_line);
    audio_title_line = fresh;
    audio_title_natural_w = text_title_width(fresh);
    snprintf(audio_title_source, sizeof(audio_title_source), "%s", title);
    ESP_LOGI(TAG, "title \"%s\": %d px wide", title, audio_title_natural_w);
    return true;
}

/* Render the title at the start of the line and publish it. Called for the boot
   paint, a card mount and a track change; the marquee passes through here too
   when the name or the box changes. */
static void paint_audio_title(const char *title)
{
    if (!audio_title[0] || !audio_title[1]) return;
    const int width = audio_title_box();
    const int64_t now = esp_timer_get_time();
    audio_title_ensure(title);
    audio_title_view_w = width;
    audio_title_published_offset = 0;
    audio_title_phase = 0;
    audio_title_phase_us = now;
    audio_title_paint(width, 0);
}

/* Offset for the current phase. Holds at the start for TITLE_MARQUEE_HOLD_US,
   runs to the end at a steady TITLE_MARQUEE_PX_PER_SEC (derived from the elapsed
   time, never accumulated per pass, so a late or early pass cannot drift the
   speed), holds there, then jumps back to the start. A title that fits is a no-op
   at offset 0. */
static int title_marquee_offset(int64_t now_us, int distance)
{
    if (distance <= 0) {
        audio_title_phase = 0;
        audio_title_phase_us = now_us;
        return 0;
    }
    for (;;) {
        int64_t elapsed = now_us - audio_title_phase_us;
        if (elapsed < 0) elapsed = 0;
        if (audio_title_phase == 0) {
            if (elapsed < TITLE_MARQUEE_HOLD_US) return 0;
            audio_title_phase = 1;
            audio_title_phase_us += TITLE_MARQUEE_HOLD_US;
            continue;
        }
        if (audio_title_phase == 1) {
            const int offset = (int)(elapsed * TITLE_MARQUEE_PX_PER_SEC / 1000000);
            if (offset < distance) return offset;
            audio_title_phase = 2;
            /* Start the end hold when the end was reached, not when this pass
               noticed: a 1 ms pass can only overshoot by one pixel. */
            audio_title_phase_us += (int64_t)distance * 1000000 / TITLE_MARQUEE_PX_PER_SEC;
            continue;
        }
        if (elapsed < TITLE_MARQUEE_HOLD_US) return distance;
        audio_title_phase = 0;
        audio_title_phase_us += TITLE_MARQUEE_HOLD_US;
    }
}

/* Restart the line at the first character. The -1 sentinel is what makes the next
   pass repaint even when the new offset happens to be 0, which is the case for a
   title that fits: "restart" must not depend on the offset having changed. */
static void audio_title_restart(int64_t now_us)
{
    audio_title_phase = 0;
    audio_title_phase_us = now_us;
    audio_title_published_offset = -1;
}

/* Service the title line every pass: consume a retune the UI asked for, prepare a
   new name, and advance the marquee. Nothing is drawn while the Audio page is off
   screen (the dirty flag stays set for the repaint when it opens), and nothing is
   drawn when neither the name, the box nor the offset changed, so a title that
   fits is painted once and then left alone. */
static void tick_audio_title(void)
{
    if (!__atomic_load_n(&audio_visible, __ATOMIC_ACQUIRE)) {
        audio_title_seen = false;
        return;
    }
    if (!audio_title[0] || !audio_title[1]) return;
    const int64_t now = esp_timer_get_time();
    /* Every reason the flag is raised -- a new track, a new box, the page opening
       -- restarts the line, so the first character is always readable before it
       moves. An exchange rather than a load keeps a retune landing right here from
       being lost. */
    if (__atomic_exchange_n(&audio_title_dirty, 0, __ATOMIC_ACQ_REL)) audio_title_restart(now);
    if (!audio_title_seen) {
        /* Page just opened: re-read the box as well, so a rotation while the page
           was elsewhere takes effect on this frame. */
        audio_title_seen = true;
        audio_title_view_w = 0;
        audio_title_restart(now);
    }
    if (audio_title_ensure(audio_title_text())) {
        audio_title_view_w = 0;
        audio_title_restart(now);
    }
    const int width = audio_title_box();
    if (width != audio_title_view_w) {
        audio_title_view_w = width;
        audio_title_restart(now);
    }
    if (!audio_title_line) return;
    const int distance = audio_title_natural_w > audio_title_view_w ? audio_title_natural_w - audio_title_view_w : 0;
    const int offset = title_marquee_offset(now, distance);
    if (offset != audio_title_published_offset) {
        audio_title_published_offset = offset;
        audio_title_paint(audio_title_view_w, offset);
    }
}

/* Publish the decoder's progress for the UI task. Only the media task may read
   the audio handle, and the snapshot is also refreshed after every command and
   at the end of every pass so a track change shows its duration immediately. */
static void publish_audio_progress(void)
{
    int position = audio ? audio_file_position_ms(audio) : 0;
    int duration = audio ? audio_file_duration_ms(audio) : 0;
    __atomic_store_n(&audio_position_ms_snapshot, position, __ATOMIC_RELEASE);
    __atomic_store_n(&audio_duration_ms_snapshot, duration, __ATOMIC_RELEASE);
}

static void close_audio(void)
{
    audio_file_close(audio);
    audio = NULL;
    __atomic_store_n(&audio_position_ms_snapshot, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&audio_duration_ms_snapshot, 0, __ATOMIC_RELEASE);
}

/* audio_state is what the UI shows, and it also keys the speaker off: pausing must
   stop feeding the DAC promptly while the PCM already buffered stays put, so that
   resuming continues exactly where it stopped instead of replaying or skipping. */
static void set_audio_state(int state)
{
    __atomic_store_n(&audio_state, state, __ATOMIC_RELEASE);
    audio_hw_set_active(state == 1);
}

/* `flush` says whether the audio already buffered belongs to a stream the user is
   done with (it does for a track they picked: waiting out the ring would be heard as
   the old song playing on) or to the tail of the track that just ended (it does not:
   cutting it off would shorten the song and leave a gap). */
static bool open_audio_index(int index, bool flush)
{
    close_audio();
    /* Armed, not done: the buffered PCM keeps playing while the new file is opened and
       its first frame decoded, which is exactly where a busy card stalls the producer. */
    if (flush) audio_flush_pending = true;
    audio_hw_reset_stream();
    if (!sd_ready || counts[KIND_AUDIO] <= 0 || !codec_ready) return false;
    if (index < 0) index = counts[KIND_AUDIO] - 1;
    if (index >= counts[KIND_AUDIO]) index = 0;
    audio_index = index;
    audio = audio_file_open(list_of(KIND_AUDIO)[audio_index].path);
    /* The title is rendered by tick_audio_title() on the NEXT pass, not here: this
       function runs on the same task that feeds the speaker, so every millisecond spent
       drawing the name before the first PCM is pulled is a millisecond the output task
       has to cover from what is already buffered. Rendering it after that slice has been
       handed over costs nothing audible. */
    __atomic_store_n(&audio_title_dirty, 1, __ATOMIC_RELEASE);
    /* Both outcomes matter: success publishes the fresh duration, failure zeroes
       the progress that belonged to the track just closed. */
    publish_audio_progress();
    if (!audio) {
        snprintf(audio_detail, sizeof(audio_detail), "Cannot open");
        return false;
    }
    return true;
}

static void audio_slice(void)
{
    const media_audio_slice_t slice = media_audio_decide_slice(
        (media_player_state_t)audio_state,
        __atomic_load_n(&audio_visible, __ATOMIC_ACQUIRE),
        __atomic_load_n(&audio_page_request, __ATOMIC_ACQUIRE));
    if (slice == MEDIA_AUDIO_SKIP_SLICE) return;
    if (slice == MEDIA_AUDIO_PAUSE_SLICE) {
        set_audio_state(MEDIA_PLAYER_PAUSED);
        snprintf(audio_detail, sizeof(audio_detail), "Paused %d/%d", audio_index + 1, counts[KIND_AUDIO]);
        return;
    }
    if (!audio && !open_audio_index(audio_index, true)) {
        set_audio_state(0);
        return;
    }
    static EXT_RAM_BSS_ATTR int16_t pcm[1152 * 2];
    int channels = 0, hz = 0;
    int frames = audio_file_pull(audio, pcm, 1152, &channels, &hz);
    if (frames > 0 && channels > 0 && hz > 0) {
        /* A jump drops the old track here, with its replacement already in hand, so the
           switch costs the DMA ring's ~93 ms of headroom instead of the SD time the open
           and the first decode just took. */
        if (audio_flush_pending) {
            audio_flush_pending = false;
            audio_hw_flush_output();
        }
        audio_hw_write(pcm, frames, channels, hz);
        snprintf(audio_detail, sizeof(audio_detail), "Playing %d/%d", audio_index + 1, counts[KIND_AUDIO]);
        return;
    }
    if (frames == 0) {
        if (!audio_file_finished(audio)) {
            /* The decoder stopped before the end of the file. Advancing here would
               silently walk through the playlist, so report and stop instead. */
            snprintf(audio_detail, sizeof(audio_detail), "Cannot decode %d/%d", audio_index + 1, counts[KIND_AUDIO]);
            ESP_LOGW(TAG, "audio %d/%d stalled (%s)", audio_index + 1, counts[KIND_AUDIO],
                     list_of(KIND_AUDIO)[audio_index].path);
            set_audio_state(0);
            return;
        }
        /* Natural end of a track: the next one is appended behind the audio still
           queued for this one, so the playlist is seamless and no output is dropped. */
        int next = counts[KIND_AUDIO] ? (audio_index + 1) % counts[KIND_AUDIO] : 0;
        if (!open_audio_index(next, false)) set_audio_state(0);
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

    portENTER_CRITICAL(&command_mux);
    pending = media_command_queue_peek(&command_queue, &head);
    halt = view_cancel && view_cancel_epoch == view_epoch;
    armed = __atomic_load_n(&view_armed, __ATOMIC_RELAXED) != 0;
    epoch = view_epoch;
    stop = __atomic_load_n(&video_stop, __ATOMIC_RELAXED) != 0;
    /* Peek only. A matching picture step may finish the prefetch when it is the
       only queued command, the epoch and armed flag still match, and stop/halt
       are absent. Any other queued command has to cancel the prefetch or it
       would be skipped. */
    if (pending && command_queue.count == 1 && !halt && !stop && armed && head.view_epoch == epoch &&
        (head.kind == MEDIA_COMMAND_VIEW_NEXT || head.kind == MEDIA_COMMAND_VIEW_PREV)) {
        sole_step = true;
    }
    portEXIT_CRITICAL(&command_mux);
    if (sole_step && prefetch_running && prefetch_target >= 0 && media_view_get() == MEDIA_VIEW_PICTURE) {
        int count = counts[KIND_PICTURE];
        if (count > 1) {
            int want = head.kind == MEDIA_COMMAND_VIEW_NEXT ? (indexes[KIND_PICTURE] + 1) % count
                                                            : (indexes[KIND_PICTURE] + count - 1) % count;
            if (want == prefetch_target) {
                prefetch_serving_cmd = true;
                return false;
            }
        }
    }
    /* A current halt aborts a decode already running when the user leaves the
       Gallery. An older latch does not: a request has superseded it. */
    return pending || halt || stop;
}

void media_idle_slice(void)
{
    /* Video runs below LVGL and the audio task, so a delay here does not help
       them preempt. Sleeping one tick on every slice (10 ms at 100 Hz), and the
       JPEG writer calls this every 16 blocks, costs more than the decode.
       The idle watchdog still needs a yield inside 5 s; video uses the same
       500 ms gate as a still that has nothing else to feed. */
    if (!__atomic_load_n(&video_active, __ATOMIC_ACQUIRE) && audio_state == 1) {
        audio_slice();
        return;
    }
    /* Nothing to feed, so the only reason to sleep is to let the idle task run
       its watchdog. At one tick per call that cost half the wall time of a long
       picture decode (a 10 ms sleep every 20 ms). The interval only has to stay
       well inside the 5 s task watchdog, so a picture that takes seconds to
       decode spends ~2% of the wall time in that sleep instead of ~10%; the
       decoders still poll media_should_yield() far more often than this, which
       is what keeps a button press responsive. */
    static int64_t last_yield_us;
    int64_t now = esp_timer_get_time();
    if (now - last_yield_us < 500000) return;
    last_yield_us = now;
    vTaskDelay(1);
}

static void take_audio_cmd(media_command_kind_t command)
{
    const media_player_state_t previous = (media_player_state_t)audio_state;
    const media_audio_decision_t decision = media_audio_decide_command(
        command, sd_ready, codec_ready, counts[KIND_AUDIO], audio_index, previous,
        __atomic_load_n(&audio_visible, __ATOMIC_ACQUIRE));
    if (decision.page == MEDIA_AUDIO_PAGE_DISMISS) {
        __atomic_store_n(&audio_page_request, 0, __ATOMIC_RELEASE);
    }
    switch (decision.effect) {
    case MEDIA_AUDIO_KEEP:
        if (decision.page == MEDIA_AUDIO_PAGE_REQUEST) {
            __atomic_store_n(&audio_page_request, 1, __ATOMIC_RELEASE);
        }
        break;
    case MEDIA_AUDIO_NO_CARD:
        snprintf(audio_detail, sizeof(audio_detail), "No SD card");
        break;
    case MEDIA_AUDIO_NO_CODEC:
        snprintf(audio_detail, sizeof(audio_detail), "Speaker offline");
        break;
    case MEDIA_AUDIO_NO_TRACK:
        snprintf(audio_detail, sizeof(audio_detail), "No music");
        break;
    case MEDIA_AUDIO_SELECT: {
        /* Drop queued audio for an explicit track change at the first new PCM. */
        const bool opened = open_audio_index(decision.track, true);
        set_audio_state(media_audio_selected_state(previous, opened));
        if (opened && previous != MEDIA_PLAYER_PLAYING)
            snprintf(audio_detail, sizeof(audio_detail), "Ready %d/%d", audio_index + 1, counts[KIND_AUDIO]);
        break;
    }
    case MEDIA_AUDIO_STOP_FEEDING:
        set_audio_state(MEDIA_PLAYER_PAUSED);
        snprintf(audio_detail, sizeof(audio_detail), "Paused %d/%d", audio_index + 1, counts[KIND_AUDIO]);
        break;
    case MEDIA_AUDIO_START: {
        const bool started = audio || open_audio_index(audio_index, true);
        if (started) set_audio_state(MEDIA_PLAYER_PLAYING);
        if (started && decision.page == MEDIA_AUDIO_PAGE_REQUEST) {
            __atomic_store_n(&audio_page_request, 1, __ATOMIC_RELEASE);
        }
        break;
    }
    }
}

static int view_kind(media_view_t selected)
{
    if (selected == MEDIA_VIEW_VIDEO) return KIND_VIDEO;
    if (selected == MEDIA_VIEW_TEXT) return KIND_TEXT;
    return KIND_PICTURE;
}

static const char *view_empty_detail(media_view_t selected)
{
    if (selected == MEDIA_VIEW_VIDEO) return "No videos";
    if (selected == MEDIA_VIEW_TEXT) return "No text";
    return "No pictures";
}

/* Caller holds command_mux. Populates mode, index, count, page and name. */
static void fill_view_snapshot_locked(media_view_info_t *info, media_view_t mode)
{
    const int kind = view_kind(mode);
    const bool card_ready = __atomic_load_n(&sd_ready, __ATOMIC_ACQUIRE);
    const int count = card_ready ? counts[kind] : 0;
    const int index = (count > 0 && indexes[kind] >= 0 && indexes[kind] < count) ? indexes[kind] : 0;
    info->mode = mode;
    info->index = index;
    info->count = count;
    info->page = __atomic_load_n(&text_page, __ATOMIC_RELAXED);
    if (count > 0) {
        snprintf(info->name, sizeof(info->name), "%.*s", (int)sizeof(info->name) - 1,
                 base_name(list_of(kind)[index].path));
    } else {
        info->name[0] = '\0';
    }
}

static void publish_media_status(void)
{
    media_audio_info_t audio_info = {
        .state = audio_state,
        .index = audio_index,
        .count = counts[KIND_AUDIO],
        .position_ms = __atomic_load_n(&audio_position_ms_snapshot, __ATOMIC_RELAXED),
        .duration_ms = __atomic_load_n(&audio_duration_ms_snapshot, __ATOMIC_RELAXED),
    };
    memcpy(audio_info.detail, audio_detail, sizeof(audio_info.detail));

    portENTER_CRITICAL(&command_mux);
    media_view_info_t view_info = {.pages = text_pages};
    fill_view_snapshot_locked(&view_info, media_view_get());
    memcpy(view_info.detail, view_detail, sizeof(view_info.detail));
    portENTER_CRITICAL(&status_mux);
    audio_status = audio_info;
    view_status = view_info;
    portEXIT_CRITICAL(&status_mux);
    portEXIT_CRITICAL(&command_mux);
}

static void forget_frames(void);

static bool path_on_card(const char *path)
{
    const char *dotdot;
    if (strncmp(path, "/sdcard/", 8) != 0 || path[8] == '\0') return false;
    for (dotdot = path; (dotdot = strstr(dotdot, "..")) != NULL; dotdot += 2) {
        const char before = (dotdot == path) ? '/' : dotdot[-1];
        const char after = dotdot[2];
        if (before == '/' && (after == '/' || after == '\0')) return false;
    }
    return true;
}

/* Caller holds command_mux. Removes the picture whose path still matches. */
static void catalog_drop_picture(const char *path)
{
    item_t *list = list_of(KIND_PICTURE);
    int count = counts[KIND_PICTURE];
    int found = -1;
    int left;
    int i;

    for (i = 0; i < count; ++i) {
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
    left = count - 1;
    if (indexes[KIND_PICTURE] > found) indexes[KIND_PICTURE]--;
    else if (indexes[KIND_PICTURE] == found && found >= left) indexes[KIND_PICTURE] = left > 0 ? left - 1 : 0;
    if (left <= 0) indexes[KIND_PICTURE] = 0;
    else if (indexes[KIND_PICTURE] >= left) indexes[KIND_PICTURE] = left - 1;
    __atomic_store_n(&counts[KIND_PICTURE], left, __ATOMIC_RELEASE);
}

/* Unlink the path captured at confirm time. File work stays outside command_mux. */
static void take_view_delete(void)
{
    char path[288];
    int err;

    portENTER_CRITICAL(&command_mux);
    if (!pending_delete) {
        portEXIT_CRITICAL(&command_mux);
        return;
    }
    memcpy(path, pending_delete_path, sizeof(path));
    path[sizeof(path) - 1] = '\0';
    pending_delete = 0;
    portEXIT_CRITICAL(&command_mux);

    if (!path_on_card(path)) {
        snprintf(view_detail, sizeof(view_detail), "Delete failed");
        ESP_LOGW(TAG, "refusing to delete %s", path);
        return;
    }
    if (remove(path) != 0) {
        err = errno;
        if (err != ENOENT) {
            snprintf(view_detail, sizeof(view_detail), "Delete failed");
            ESP_LOGW(TAG, "delete %s failed: errno=%d", path, err);
            return;
        }
    }
    portENTER_CRITICAL(&command_mux);
    catalog_drop_picture(path);
    portEXIT_CRITICAL(&command_mux);
    /* Indexes no longer name the cached pictures. */
    forget_frames();
    decoded_serial = -1;
    ESP_LOGI(TAG, "deleted %s", path);
}

/* Applies one view command already popped from the FIFO. Epoch check and the
   state update share command_mux. No decode or file work runs here. */
static void take_view_cmd(int cmd, uint32_t epoch)
{
    int kind;

    portENTER_CRITICAL(&command_mux);
    if (epoch != view_epoch || view_armed == 0) {
        portEXIT_CRITICAL(&command_mux);
        return;
    }
    media_view_t selected = media_view_get();
    kind = view_kind(selected);
    /* Consumed even without a card. Mode and page are pure state the UI shows,
       but anything that needs the catalog or a file is skipped, and want_video
       only ever goes high when the card, the mode and a video file allow it. */
    if (cmd == 1 || cmd == 2) {
        if (sd_ready && counts[kind] > 0) {
            int delta = cmd == 1 ? 1 : counts[kind] - 1;
            indexes[kind] = (indexes[kind] + delta) % counts[kind];
        }
        __atomic_store_n(&text_page, 0, __ATOMIC_RELAXED);
        decoded_serial = -1;
        if (selected == MEDIA_VIEW_VIDEO) {
            want_video = sd_ready && counts[KIND_VIDEO] > 0;
            if (want_video) want_video_epoch = epoch;
        }
    } else if (cmd == 3) {
        selected = (media_view_t)((selected + 1) % 3);
        __atomic_store_n(&view_mode, selected, __ATOMIC_RELEASE);
        __atomic_store_n(&text_page, 0, __ATOMIC_RELAXED);
        decoded_serial = -1;
        want_video = sd_ready && selected == MEDIA_VIEW_VIDEO && counts[KIND_VIDEO] > 0;
        if (want_video) want_video_epoch = epoch;
    } else if (cmd == 4 || cmd == 5) {
        __atomic_fetch_add(&text_page, cmd == 4 ? 1 : -1, __ATOMIC_RELAXED);
        decoded_serial = -1;
    } else if (cmd == 6 && selected == MEDIA_VIEW_VIDEO) {
        want_video = sd_ready && counts[KIND_VIDEO] > 0;
        if (want_video) want_video_epoch = epoch;
        __atomic_store_n(&video_pause, 0, __ATOMIC_RELEASE);
    }
    portEXIT_CRITICAL(&command_mux);
}

static void dispatch_one_command(void)
{
    media_command_t command;
    bool have;
    int view_cmd = 0;

    portENTER_CRITICAL(&command_mux);
    have = media_command_queue_pop(&command_queue, &command);
    portEXIT_CRITICAL(&command_mux);
    if (!have) return;
    /* One pop per pass. Kind is mapped out here so take_audio_cmd can open the
       file without holding command_mux. */
    if (command.kind <= MEDIA_COMMAND_AUDIO_PAUSE)
        take_audio_cmd(command.kind);
    else if (command.kind == MEDIA_COMMAND_VIEW_NEXT) view_cmd = 1;
    else if (command.kind == MEDIA_COMMAND_VIEW_PREV) view_cmd = 2;
    else if (command.kind == MEDIA_COMMAND_VIEW_CYCLE) view_cmd = 3;
    else if (command.kind == MEDIA_COMMAND_VIEW_PAGE_NEXT) view_cmd = 4;
    else if (command.kind == MEDIA_COMMAND_VIEW_PAGE_PREV) view_cmd = 5;
    else if (command.kind == MEDIA_COMMAND_VIEW_PLAY) view_cmd = 6;
    else if (command.kind == MEDIA_COMMAND_VIEW_DELETE) take_view_delete();
    if (view_cmd != 0) take_view_cmd(view_cmd, command.view_epoch);
}

/* The UI reports the frame it is scanning out. Overwriting that buffer would
   tear the picture, so wait for the UI to rebind (every 200 ms) or leave the
   page. A pending command aborts the wait; past one second the frame is written
   anyway, so the media task can never be parked by a stale bound id. */
static bool wait_frame_buffer(int back)
{
    int serial = __atomic_load_n(&frame_buf_id[back], __ATOMIC_ACQUIRE);
    if (serial < 0) return true;
    int64_t started = esp_timer_get_time();
    static int64_t last_warn = -10000000;
    while (serial == __atomic_load_n(&ui_bound_frame, __ATOMIC_ACQUIRE)) {
        if (media_should_yield()) return false;
        int64_t now = esp_timer_get_time();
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

/* What each frame buffer holds, plus one decoded frame fetched ahead. A
   1672x941 PNG costs ~8.5 s to decode on this chip, so a picture the user has
   already seen must not be decoded twice: stepping to the next one publishes
   what the media task fetched while the user was looking at this one, and
   stepping back publishes the buffer the previous picture is still sitting in.
   Only the media task touches these. */
typedef struct {
    int mode; /* -1 when the buffer holds nothing that can be republished */
    int index;
    int box_w;
    int box_h;
    int w, h;
    char info[48];
} frame_content_t;

static frame_content_t frame_content[2] = {{.mode = -1}, {.mode = -1}};

/* A video writes both frame buffers straight through video_target_t, and a new
   card means different files, so anything remembered about them is stale. */
static void forget_frames(void)
{
    frame_content[0].mode = -1;
    frame_content[1].mode = -1;
    prefetch_index = -1;
    prefetch_failed_index = -1;
}

/* The two rendering buffers are required. Prefetch is optional. On success,
   the caller takes ownership of all three pointers; on failure all out-params
   are NULL. */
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

/* The media task is the sole allocator. The UI owns a published Gallery
   frame until it explicitly releases its lease after deleting the image. */
static void release_gallery_if_idle(void)
{
    uint16_t *old[3] = {0};
    portENTER_CRITICAL(&command_mux);
    bool idle = !(__atomic_load_n(&view_armed, __ATOMIC_ACQUIRE) ||
                  __atomic_load_n(&video_active, __ATOMIC_ACQUIRE) ||
                  __atomic_load_n(&ui_bound_frame, __ATOMIC_ACQUIRE) >= 0);
    if (idle) {
        portENTER_CRITICAL(&frame_mux);
        old[0] = frames[0]; old[1] = frames[1]; old[2] = prefetch_buf;
        frames[0] = frames[1] = prefetch_buf = NULL;
        frame_w = frame_h = 0;
        portEXIT_CRITICAL(&frame_mux);
    }
    portEXIT_CRITICAL(&command_mux);
    if (!idle) return;
    for (int i = 0; i < 3; ++i) heap_caps_free(old[i]);
    if (old[0] || old[1] || old[2]) {
        forget_frames(); decoded_serial = -1;
        image_release_resources();
        text_release_resources();
    }
}

static void prepare_gallery_resources(void)
{
    static int64_t retry_after;
    if (!__atomic_load_n(&view_armed, __ATOMIC_ACQUIRE) || frames[0]) return;
    int64_t now = esp_timer_get_time();
    if (now < retry_after) return;
    const size_t bytes = MEDIA_MAX_W * MEDIA_MAX_H * sizeof(uint16_t);
    uint16_t *first = NULL;
    uint16_t *second = NULL;
    uint16_t *prefetch = NULL;
    if (!alloc_gallery_buffers(bytes, &first, &second, &prefetch)) {
        snprintf(view_detail, sizeof(view_detail), "Gallery low memory - retry");
        retry_after = now + 2000000;
        return;
    }
    portENTER_CRITICAL(&frame_mux);
    frames[0] = first; frames[1] = second;
    portEXIT_CRITICAL(&frame_mux);
    /* Prefetch is optional; a missing cache must not disable the Gallery. */
    prefetch_buf = prefetch;
    retry_after = 0;
    forget_frames(); decoded_serial = -1;
}

static void update_title_resources(void)
{
    if (!__atomic_load_n(&audio_visible, __ATOMIC_ACQUIRE)) {
        xSemaphoreTake(title_mutex, portMAX_DELAY);
        uint16_t *first = audio_title[0], *second = audio_title[1];
        audio_title[0] = audio_title[1] = NULL;
        audio_title_front_w = 0;
        xSemaphoreGive(title_mutex);
        heap_caps_free(first); heap_caps_free(second);
        if (audio_title_line) {
            text_title_free(audio_title_line); audio_title_line = NULL;
            audio_title_source[0] = 0;
        }
        if ((first || second) && !__atomic_load_n(&view_armed, __ATOMIC_ACQUIRE)) text_release_resources();
        return;
    }
    if (audio_title[0]) return;
    static int64_t retry_after;
    int64_t now = esp_timer_get_time();
    if (now < retry_after) return;
    size_t bytes = (size_t)TITLE_MAX_W * TITLE_MAX_H * 2;
    uint16_t *first = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    uint16_t *second = first ? heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : NULL;
    if (!first || !second) {
        heap_caps_free(first); heap_caps_free(second); retry_after = now + 2000000; return;
    }
    xSemaphoreTake(title_mutex, portMAX_DELAY);
    audio_title[0] = first; audio_title[1] = second;
    audio_title_front_w = 0;
    xSemaphoreGive(title_mutex);
    retry_after = 0;
    __atomic_store_n(&audio_title_dirty, 1, __ATOMIC_RELEASE);
}

static void publish_frame(int back, int out_w, int out_h)
{
    portENTER_CRITICAL(&frame_mux);
    __atomic_store_n(&frame_w, out_w, __ATOMIC_RELEASE);
    __atomic_store_n(&frame_h, out_h, __ATOMIC_RELEASE);
    __atomic_store_n(&frame_front, back, __ATOMIC_RELEASE);
    int id = __atomic_add_fetch(&frame_id, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&frame_buf_id[back], id, __ATOMIC_RELEASE);
    portEXIT_CRITICAL(&frame_mux);
}

static void show_view(void)
{
    if (!frames[0] || !frames[1]) return;
    if (!__atomic_load_n(&view_armed, __ATOMIC_ACQUIRE) || __atomic_load_n(&video_active, __ATOMIC_ACQUIRE)) return;
    int serial = __atomic_load_n(&box_serial, __ATOMIC_ACQUIRE);
    if (serial == decoded_serial) return;
    int width = __atomic_load_n(&box_w, __ATOMIC_ACQUIRE);
    int height = __atomic_load_n(&box_h, __ATOMIC_ACQUIRE);
    int front = __atomic_load_n(&frame_front, __ATOMIC_ACQUIRE);
    int back = 1 - front;
    if (!sd_ready) {
        snprintf(view_detail, sizeof(view_detail), "No SD card");
        decoded_serial = serial;
        return;
    }
    const media_view_t selected = media_view_get();
    int kind = view_kind(selected);
    if (counts[kind] <= 0) {
        snprintf(view_detail, sizeof(view_detail), "%s", view_empty_detail(selected));
        decoded_serial = serial;
        return;
    }
    if (selected == MEDIA_VIEW_VIDEO) {
        /* Playback writes its own progress; sitting in the mode without one must
           not leave the previous picture or text detail on screen. */
        snprintf(view_detail, sizeof(view_detail), "%d/%d Video", indexes[KIND_VIDEO] + 1, counts[KIND_VIDEO]);
        decoded_serial = serial;
        return;
    }
    const char *path = list_of(kind)[indexes[kind]].path;
    int out_w = 0, out_h = 0;
    char info[48] = {0};

    /* This picture may still be in the buffer the panel is not showing, or the
       media task may have fetched it while the user was looking at the previous
       one. Both cases are a rebind, not a decode. */
    frame_content_t *current = &frame_content[front];
    if (selected == MEDIA_VIEW_PICTURE && current->mode == selected && current->index == indexes[kind] &&
        current->box_w == width && current->box_h == height) {
        /* Re-entering the Gallery needs no new pixels or buffer publication. */
        snprintf(view_detail, sizeof(view_detail), "%d/%d %s", indexes[kind] + 1, counts[kind], current->info);
        decoded_serial = serial;
        ESP_LOGI(TAG, "view %d/%d from the current frame buffer", indexes[kind] + 1, counts[kind]);
        return;
    }
    frame_content_t *cached = &frame_content[front == 0 ? 1 : 0];
    if (cached->mode == selected && cached->index == indexes[kind] && cached->box_w == width && cached->box_h == height) {
        /* Nothing to write: the panel is showing the other buffer, and this one
           already holds exactly this picture. */
        snprintf(view_detail, sizeof(view_detail), "%d/%d %s", indexes[kind] + 1, counts[kind], cached->info);
        publish_frame(front == 0 ? 1 : 0, cached->w, cached->h);
        decoded_serial = serial;
        ESP_LOGI(TAG, "view %d/%d from the other frame buffer", indexes[kind] + 1, counts[kind]);
        return;
    }
    const bool prefetched = selected == MEDIA_VIEW_PICTURE && prefetch_index == indexes[kind] &&
                            prefetch_box_w == width && prefetch_box_h == height;
    /* Do not decode over the buffer the UI still shows; a command that arrives
       while waiting aborts this pass and the next one retries. */
    if (!wait_frame_buffer(back)) return;
    /* A failed or interrupted decode can still overwrite pixels. The previous
       cache entry stops being valid before the first write, not after success. */
    frame_content[back].mode = -1;
    bool ok = false;
    if (prefetched) {
        memcpy(frames[back], prefetch_buf, (size_t)prefetch_w * prefetch_h * sizeof(uint16_t));
        out_w = prefetch_w;
        out_h = prefetch_h;
        snprintf(info, sizeof(info), "%s", prefetch_info);
        prefetch_index = -1; /* consumed */
        ok = true;
        ESP_LOGI(TAG, "view %d/%d from the prefetch", indexes[kind] + 1, counts[kind]);
    } else if (selected == MEDIA_VIEW_PICTURE) {
        publish_media_status();
        __atomic_store_n(&decode_progress, 0, __ATOMIC_RELEASE);
        ok = image_decode_file(path, frames[back], width, height, &out_w, &out_h, info, sizeof(info));
        __atomic_store_n(&decode_progress, -1, __ATOMIC_RELEASE);
    } else if (selected == MEDIA_VIEW_TEXT) {
        int pages = 1;
        int page = __atomic_load_n(&text_page, __ATOMIC_RELAXED);
        publish_media_status();
        ok = text_render_file(path, page, frames[back], width, height, &pages, info, sizeof(info));
        out_w = width;
        out_h = height;
        portENTER_CRITICAL(&command_mux);
        if (serial == __atomic_load_n(&box_serial, __ATOMIC_RELAXED)) {
            text_pages = pages;
            if (page >= pages) page = pages - 1;
            if (page < 0) page = 0;
            __atomic_store_n(&text_page, page, __ATOMIC_RELAXED);
        }
        portEXIT_CRITICAL(&command_mux);
    }
    if (media_should_yield()) return;
    if (!ok) {
        snprintf(view_detail, sizeof(view_detail), "%s", info[0] ? info : "Cannot decode");
        decoded_serial = serial;
        return;
    }
    snprintf(view_detail, sizeof(view_detail), "%d/%d %s", indexes[kind] + 1, counts[kind], info);
    frame_content_t *now = &frame_content[back];
    now->mode = selected;
    now->index = indexes[kind];
    now->box_w = width;
    now->box_h = height;
    now->w = out_w;
    now->h = out_h;
    snprintf(now->info, sizeof(now->info), "%s", info);
    publish_frame(back, out_w, out_h);
    decoded_serial = serial;
}

/* Fetch the picture after the one on screen while the user looks at this one.
   One decode of a camera-sized PNG is several seconds here, so doing it after
   the Next press is what made browsing feel broken. Gated on nothing else
   needing the CPU, and every decoder polls media_should_yield(), so a command
   abandons it immediately and the foreground decode runs instead. */
static void prefetch_next_picture(void)
{
    if (!__atomic_load_n(&view_armed, __ATOMIC_ACQUIRE) || media_view_get() != MEDIA_VIEW_PICTURE) return;
    if (!prefetch_buf || !sd_ready || counts[KIND_PICTURE] < 2) return;
    if (__atomic_load_n(&video_active, __ATOMIC_ACQUIRE) || audio_state == 1) return;
    int width = __atomic_load_n(&box_w, __ATOMIC_ACQUIRE);
    int height = __atomic_load_n(&box_h, __ATOMIC_ACQUIRE);
    if (prefetch_box_w != width || prefetch_box_h != height) {
        prefetch_index = -1;
        prefetch_failed_index = -1;
        prefetch_box_w = width;
        prefetch_box_h = height;
    }
    int next = (indexes[KIND_PICTURE] + 1) % counts[KIND_PICTURE];
    if (prefetch_index == next) return; /* already in hand */
    if (prefetch_failed_index == next) return; /* explicit navigation can still retry */
    for (int i = 0; i < 2; ++i) {
        const frame_content_t *cached = &frame_content[i];
        if (cached->mode == MEDIA_VIEW_PICTURE && cached->index == next &&
            cached->box_w == width && cached->box_h == height) return;
    }
    int out_w = 0, out_h = 0;
    char info[48] = {0};
    prefetch_target = next;
    prefetch_running = true;
    prefetch_serving_cmd = false;
    /* Failed/cancelled decodes can overwrite this buffer too. Retire its old
       cache key before the first write so partial pixels are never reused. */
    prefetch_index = -1;
    int64_t started = esp_timer_get_time();
    bool ok = image_decode_file(list_of(KIND_PICTURE)[next].path, prefetch_buf, width, height, &out_w, &out_h, info,
                                sizeof(info));
    /* A prefetch serving Next may publish progress; every decode exit is idle. */
    __atomic_store_n(&decode_progress, -1, __ATOMIC_RELEASE);
    prefetch_running = false;
    prefetch_target = -1;
    int elapsed_ms = (int)((esp_timer_get_time() - started) / 1000);
    if (!ok) {
        if (!media_should_yield()) prefetch_failed_index = next;
        /* Interrupted by a command the prefetch was not going to satisfy, or a
           file that will not decode: either way the next press pays for it, so
           say which one it was. */
        ESP_LOGI(TAG, "prefetch %d/%d abandoned after %d ms (%s)", next + 1, counts[KIND_PICTURE], elapsed_ms, info);
        prefetch_serving_cmd = false;
        return;
    }
    prefetch_w = out_w;
    prefetch_h = out_h;
    snprintf(prefetch_info, sizeof(prefetch_info), "%s", info);
    prefetch_index = next;
    ESP_LOGI(TAG, "prefetch %d/%d ready in %d ms%s", next + 1, counts[KIND_PICTURE], elapsed_ms,
             prefetch_serving_cmd ? " (serving a pending step)" : "");
}

static void mount_card(void)
{
    esp_err_t err = board_sd_mount();
    if (err != ESP_OK) {
        __atomic_store_n(&sd_ready, false, __ATOMIC_RELEASE);
        snprintf(audio_detail, sizeof(audio_detail), "No SD card");
        snprintf(view_detail, sizeof(view_detail), "No SD card");
        int64_t now = esp_timer_get_time();
        /* Negative start so a cold-boot failure is logged at once instead of
           being swallowed by the 5 s rate limit. */
        static int64_t last_log = -10000000;
        if (now - last_log > 5000000) {
            last_log = now;
            ESP_LOGW(TAG, "SD mount failed: %s", esp_err_to_name(err));
        }
        return;
    }
    /* Camera captures land in DCIM; create it on first mount so media_capture_save
       and the Gallery scan both see a real directory (EEXIST is fine). */
    if (mkdir("/sdcard/DCIM", 0775) != 0 && errno != EEXIST) {
        ESP_LOGW(TAG, "mkdir /sdcard/DCIM failed: errno=%d", errno);
    }
    scan_card();
    __atomic_store_n(&sd_ready, true, __ATOMIC_RELEASE);
    /* A different card means different files: drop any decoded picture that is
       still sitting in a frame buffer or in the prefetch slot. */
    forget_frames();
    paint_audio_title(audio_title_text());
    if (counts[KIND_AUDIO] > 0) snprintf(audio_detail, sizeof(audio_detail), "Ready %d/%d", audio_index + 1, counts[KIND_AUDIO]);
    else snprintf(audio_detail, sizeof(audio_detail), "No music");
    decoded_serial = -1;
    ESP_LOGI(TAG, "SD card mounted");
}


void media_camera_control_init(void);
void media_camera_control_poll(bool sd_ready);

void media_capture_catalog_changed(const char *path)
{
    /* Append on the owning task: existing catalog indices remain valid. */
    const char *name = strrchr(path, '/');
    if (name) add_file(KIND_PICTURE, "/sdcard/DCIM", name + 1);
    forget_frames();
    decoded_serial = -1;
}

bool media_import_file(const char *path)
{
    if (!path || strlen(path) >= sizeof(pending_import) || !media_ready()) return false;
    int kind = classify(base_name(path));
    if (kind < 0 || __atomic_load_n(&counts[kind], __ATOMIC_ACQUIRE) >= MEDIA_MAX_ITEMS) return false;
    portENTER_CRITICAL(&command_mux);
    bool available = pending_import[0] == 0;
    if (available) strcpy(pending_import, path);
    portEXIT_CRITICAL(&command_mux);
    return available;
}

static void import_pending_file(void)
{
    char path[sizeof(pending_import)];
    portENTER_CRITICAL(&command_mux);
    memcpy(path, pending_import, sizeof(path));
    pending_import[0] = 0;
    portEXIT_CRITICAL(&command_mux);
    char *name = strrchr(path, '/');
    if (!name || !sd_ready) return;
    *name++ = 0;
    int kind = classify(name);
    if (kind < 0) return;
    add_file(kind, path, name);
    if (kind == KIND_PICTURE) {
        forget_frames();
        decoded_serial = -1;
    }
}

static void media_task(void *arg)
{
    media_start_t *start = arg;
    codec_ready = audio_hw_init(start->bus, start->aw);
    /* Bounded retry state: a codec that failed once at boot used to stay offline
       for the whole session. At most three attempts (this one included), one per
       two seconds, so a dead codec never keeps the loop from running. */
    int codec_tries = 1;
    int64_t codec_last_try = esp_timer_get_time();
    if (codec_ready) audio_hw_set_volume(media_audio_volume());
    else snprintf(audio_detail, sizeof(audio_detail), "Speaker offline");
    while (true) {
        release_gallery_if_idle();
        media_camera_control_poll(sd_ready);
        import_pending_file();
        prepare_gallery_resources();
        update_title_resources();
        /* Kept above the SD branch: a width retune must still take effect while
           the card is missing, which is when the title is on screen most. */
        tick_audio_title();
        /* Halt already published armed=false, a new epoch and this latch, and
           dropped view commands from the old epoch. Apply it only while that
           epoch is still current. A request in between leaves the latch set
           with the old epoch; consuming that obsolete halt must not disarm the
           page or drop commands queued for the new epoch. */
        portENTER_CRITICAL(&command_mux);
        if (view_cancel) {
            if (view_cancel_epoch == view_epoch) {
                want_video = false;
                __atomic_store_n(&video_pause, 0, __ATOMIC_RELEASE);
            }
            view_cancel = 0;
        }
        portEXIT_CRITICAL(&command_mux);
        /* The volume slider only records its target from the UI task: applying
           it here keeps the I2C write on the task that owns the codec. */
        media_apply_pending_volume();
        /* Retry a failed codec bring-up before commands are consumed, so a play
           request landing in the retry pass already sees a live speaker. */
        if (!codec_ready && codec_tries < 3 && esp_timer_get_time() - codec_last_try >= 2000000) {
            codec_last_try = esp_timer_get_time();
            ++codec_tries;
            codec_ready = audio_hw_init(start->bus, start->aw);
            if (codec_ready) {
                audio_hw_set_volume(media_audio_volume());
                if (sd_ready && counts[KIND_AUDIO] > 0) {
                    snprintf(audio_detail, sizeof(audio_detail), "Ready %d/%d", audio_index + 1, counts[KIND_AUDIO]);
                } else {
                    snprintf(audio_detail, sizeof(audio_detail), "No music");
                }
                ESP_LOGI(TAG, "Speaker ready after retry %d/3", codec_tries);
            }
        }
        /* One command per pass, card or not. Leaving it queued would replay it
           on the card that eventually shows up, and emptying the FIFO here would
           open a file for every slot before the speaker is fed. */
        dispatch_one_command();
        publish_audio_progress();
        publish_media_status();
        if (!sd_ready) {
            mount_card();
            if (!sd_ready) {
                publish_media_status();
                vTaskDelay(pdMS_TO_TICKS(2000));
                continue;
            }
        }
        /* Playback starts only for a still-current epoch and an idle FIFO.
           Pending commands stay queued, so this pass cannot open one file per
           slot. video_active is published under command_mux; a producer that
           queues after that sets video_stop there and playback yields. */
        bool run_video = false;
        portENTER_CRITICAL(&command_mux);
        {
            const bool ready = want_video && want_video_epoch == view_epoch &&
                               __atomic_load_n(&view_armed, __ATOMIC_ACQUIRE) && media_view_get() == MEDIA_VIEW_VIDEO &&
                               counts[KIND_VIDEO] > 0 && frames[0] && frames[1];
            if (!ready) {
                want_video = false;
            } else if (media_command_queue_pending(&command_queue)) {
                __atomic_store_n(&video_stop, 1, __ATOMIC_RELEASE);
            } else {
                __atomic_store_n(&video_stop, 0, __ATOMIC_RELEASE);
                __atomic_store_n(&video_active, 1, __ATOMIC_RELEASE);
                want_video = false;
                run_video = true;
            }
        }
        portEXIT_CRITICAL(&command_mux);
        if (run_video) {
            if (audio_state == 1) set_audio_state(2);
            publish_media_status();
            video_target_t target = {
                .bufs = {frames[0], frames[1]},
                .front = &frame_front,
                .publish = publish_frame,
                .bound = &ui_bound_frame,
                .buf_serial = frame_buf_id,
                .box_w = &box_w,
                .box_h = &box_h,
                .stop = &video_stop,
                .pause = &video_pause,
                .info = view_detail,
                .info_len = sizeof(view_detail),
                .publish_status = publish_media_status,
            };
            /* Playback writes both frame buffers directly, so nothing that was
               remembered about their contents survives it. */
            forget_frames();
            video_play_file(list_of(KIND_VIDEO)[indexes[KIND_VIDEO]].path, &target);
            portENTER_CRITICAL(&command_mux);
            __atomic_store_n(&video_active, 0, __ATOMIC_RELEASE);
            __atomic_store_n(&video_pause, 0, __ATOMIC_RELEASE);
            portEXIT_CRITICAL(&command_mux);
            publish_media_status();
            continue;
        }
        /* No video is playing on this path, so a stop request has nothing left to
           stop. video_stop doubles as the "abort the decode in progress" signal for
           picture.c and show_view(), so leaving it set would abort every later
           decode and freeze the Gallery for good. */
        __atomic_store_n(&video_stop, 0, __ATOMIC_RELEASE);
        if (audio_state == 1) audio_slice();
        show_view();
        publish_media_status();
        prefetch_next_picture();
        vTaskDelay(pdMS_TO_TICKS(audio_state == 1 ? 1 : 20));
    }
}

/* Free every buffer media_start() may have partially allocated. Safe on NULL. */
static void media_start_free_buffers(void)
{
    heap_caps_free(catalog);
    catalog = NULL;
    heap_caps_free(frames[0]);
    frames[0] = NULL;
    heap_caps_free(frames[1]);
    frames[1] = NULL;
    heap_caps_free(audio_title[0]);
    audio_title[0] = NULL;
    heap_caps_free(audio_title[1]);
    audio_title[1] = NULL;
    heap_caps_free(prefetch_buf);
    prefetch_buf = NULL;
}

void media_start(i2c_master_bus_handle_t bus, i2c_master_dev_handle_t aw, bool audio_enabled)
{
    audio_module_enabled = audio_enabled;
    media_camera_control_init();
    title_mutex = xSemaphoreCreateMutexStatic(&title_mutex_storage);
    catalog = heap_caps_calloc(4 * MEDIA_MAX_ITEMS, sizeof(item_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    /* Page-owned image/title buffers are allocated on first use by media_task. */
    if (!catalog) {
        ESP_LOGE(TAG, "Media buffers were not allocated");
        /* Leave media_ok clear and publish a detail the UI already surfaces:
           Home's SD card (via media_sd_summary) and Audio/Gallery detail lines.
           Free whatever did allocate so an OOM mid-list does not leak PSRAM. */
        snprintf(audio_detail, sizeof(audio_detail), "Media OOM");
        snprintf(view_detail, sizeof(view_detail), "Media OOM");
        publish_media_status();
        media_start_free_buffers();
        return;
    }
    portENTER_CRITICAL(&command_mux);
    media_command_queue_init(&command_queue);
    portEXIT_CRITICAL(&command_mux);
    start_args.bus = bus;
    start_args.aw = aw;
    /* wifi_init() has already started the SoftAP, so internal RAM no longer has a
       contiguous 32 KB block and xTaskCreate fails before mount_card() can run.
       The stack comes from PSRAM; the TCB stays internal (xTaskCreateStatic
       rejects an external TCB). StackType_t is uint8_t, so 32768 is bytes.
       media_start() itself cannot report failure, so a task that never ran has
       to be visible here in the log. */
    StackType_t *media_stack = heap_caps_malloc(32768, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    StaticTask_t *media_tcb = heap_caps_malloc(sizeof(StaticTask_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    TaskHandle_t media_task_handle = NULL;
    if (!media_stack || !media_tcb) {
        ESP_LOGE(TAG, "media task alloc failed; largest internal %u spiram %u",
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
    } else {
        media_task_handle = xTaskCreateStaticPinnedToCore(media_task, "media", 32768, &start_args, 4, media_stack, media_tcb, 1);
    }
    if (media_task_handle == NULL) {
        heap_caps_free(media_stack);
        heap_caps_free(media_tcb);
        ESP_LOGE(TAG, "media task not started");
        snprintf(audio_detail, sizeof(audio_detail), "Media task fail");
        snprintf(view_detail, sizeof(view_detail), "Media task fail");
        publish_media_status();
        media_start_free_buffers();
        return;
    }
    __atomic_store_n(&media_ok, 1, __ATOMIC_RELEASE);
}

/* Media task/controller ready: every buffer was allocated and the media task was
   created. Deliberately not media_sd_ready() — with no card the preview must
   still run, and only the save step reports the missing card. The camera
   controller (components/media/src/camera_control.c, from #5) gates its capture
   request on this. */
bool media_ready(void) { return __atomic_load_n(&media_ok, __ATOMIC_ACQUIRE) != 0; }

bool media_sd_ready(void) { return __atomic_load_n(&sd_ready, __ATOMIC_ACQUIRE); }

void media_sd_summary(char *buffer, size_t length)
{
    if (!buffer || length == 0) return;
    if (!__atomic_load_n(&media_ok, __ATOMIC_ACQUIRE)) {
        snprintf(buffer, length, "media fail");
        return;
    }
    if (!__atomic_load_n(&sd_ready, __ATOMIC_ACQUIRE)) {
        snprintf(buffer, length, "no card");
        return;
    }
    snprintf(buffer, length, "%da %dp %dv %dt", __atomic_load_n(&counts[KIND_AUDIO], __ATOMIC_ACQUIRE),
             __atomic_load_n(&counts[KIND_PICTURE], __ATOMIC_ACQUIRE), __atomic_load_n(&counts[KIND_VIDEO], __ATOMIC_ACQUIRE),
             __atomic_load_n(&counts[KIND_TEXT], __ATOMIC_ACQUIRE));
}

void media_audio_info(media_audio_info_t *out)
{
    if (!out) return;
    portENTER_CRITICAL(&status_mux);
    *out = audio_status;
    portEXIT_CRITICAL(&status_mux);
}

bool media_audio_title_copy(int last_id, uint16_t *dst, int dst_cap_w, int dst_cap_h, int *out_w, int *out_h, int *out_id)
{
    if (!title_mutex) return false;
    xSemaphoreTake(title_mutex, portMAX_DELAY);
    const int id = __atomic_load_n(&audio_title_id, __ATOMIC_ACQUIRE);
    const int width = __atomic_load_n(&audio_title_front_w, __ATOMIC_ACQUIRE);
    const uint16_t *pixels = audio_title[__atomic_load_n(&audio_title_front, __ATOMIC_ACQUIRE)];
    bool ok = false;
    if (last_id != id && pixels && dst && width >= 1 && width <= dst_cap_w && TEXT_TITLE_LINE_H <= dst_cap_h) {
        memcpy(dst, pixels, (size_t)width * TEXT_TITLE_LINE_H * sizeof(uint16_t));
        if (out_w) *out_w = width;
        if (out_h) *out_h = TEXT_TITLE_LINE_H;
        if (out_id) *out_id = id;
        ok = true;
    }
    xSemaphoreGive(title_mutex);
    return ok;
}
static void note_command_dropped(uint32_t dropped)
{
    static uint32_t seen;
    static int64_t last_warn = -10000000;
    int64_t now;

    bool warn = false;
    now = esp_timer_get_time();
    portENTER_CRITICAL(&command_mux);
    if (dropped != 0 && dropped != seen && now - last_warn >= 5000000) {
        last_warn = now;
        seen = dropped;
        warn = true;
    }
    portEXIT_CRITICAL(&command_mux);
    if (warn) ESP_LOGW(TAG, "command queue full, dropped %u", (unsigned)dropped);
}

static bool submit_command(media_command_kind_t kind, bool stop_if_video)
{
    if (!__atomic_load_n(&media_ok, __ATOMIC_ACQUIRE)) return false;
    /* Known absent card: do not queue. A later mount must not replay the press. */
    if (!media_sd_ready()) return false;
    portENTER_CRITICAL(&command_mux);
    const media_command_t command = {.kind = kind, .view_epoch = view_epoch};
    const media_command_submission_t result =
        media_command_queue_submit(&command_queue, command, audio_module_enabled, view_armed != 0);
    if (result == MEDIA_COMMAND_QUEUED && stop_if_video && __atomic_load_n(&video_active, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&video_stop, 1, __ATOMIC_RELEASE);
    }
    const uint32_t dropped = command_queue.dropped;
    portEXIT_CRITICAL(&command_mux);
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
    return (media_view_t)__atomic_load_n(&view_mode, __ATOMIC_ACQUIRE);
}

void media_view_set_mode(media_view_t want)
{
    if (!__atomic_load_n(&media_ok, __ATOMIC_ACQUIRE)) return;
    portENTER_CRITICAL(&command_mux);
    const bool changed = media_view_get() != want;
    if (changed) {
        __atomic_store_n(&view_mode, want, __ATOMIC_RELEASE);
        __atomic_store_n(&text_page, 0, __ATOMIC_RELAXED);
        /* The frame buffers still hold the previous mode's pixels and decoded_serial
           is owned by the media task, so invalidate the render through box_serial. */
        __atomic_fetch_add(&box_serial, 1, __ATOMIC_RELEASE);
    }
    const bool card_ready = __atomic_load_n(&sd_ready, __ATOMIC_ACQUIRE);
    /* Standing in the video view plays the selected file, exactly like a step. */
    want_video = card_ready && want == MEDIA_VIEW_VIDEO && counts[KIND_VIDEO] > 0;
    if (want_video) want_video_epoch = view_epoch;

    media_view_info_t view_info = {0};
    fill_view_snapshot_locked(&view_info, want);
    const bool replace_detail = !card_ready || view_info.count <= 0 || changed;
    if (!card_ready) snprintf(view_info.detail, sizeof(view_info.detail), "No SD card");
    else if (view_info.count <= 0) snprintf(view_info.detail, sizeof(view_info.detail), "%s", view_empty_detail(want));
    else if (changed && want == MEDIA_VIEW_VIDEO) {
        snprintf(view_info.detail, sizeof(view_info.detail), "%d/%d Video", view_info.index + 1, view_info.count);
    }
    portENTER_CRITICAL(&status_mux);
    view_status.mode = view_info.mode;
    view_status.index = view_info.index;
    view_status.count = view_info.count;
    view_status.page = view_info.page;
    memcpy(view_status.name, view_info.name, sizeof(view_status.name));
    if (changed) view_status.pages = 1;
    if (replace_detail) memcpy(view_status.detail, view_info.detail, sizeof(view_status.detail));
    portEXIT_CRITICAL(&status_mux);
    portEXIT_CRITICAL(&command_mux);
}

void media_view_info(media_view_info_t *out)
{
    if (!out) return;
    portENTER_CRITICAL(&status_mux);
    *out = view_status;
    portEXIT_CRITICAL(&status_mux);
    if (!media_ready()) {
        out->progress = -1;
        return;
    }
    out->playing = __atomic_load_n(&video_active, __ATOMIC_ACQUIRE) != 0;
    out->paused = __atomic_load_n(&video_pause, __ATOMIC_ACQUIRE) != 0;
    portENTER_CRITICAL(&frame_mux);
    out->frame_id = __atomic_load_n(&frame_id, __ATOMIC_ACQUIRE);
    int front = __atomic_load_n(&frame_front, __ATOMIC_ACQUIRE);
    out->width = __atomic_load_n(&frame_w, __ATOMIC_ACQUIRE);
    out->height = __atomic_load_n(&frame_h, __ATOMIC_ACQUIRE);
    out->pixels = frames[front];
    portEXIT_CRITICAL(&frame_mux);
    out->progress = __atomic_load_n(&decode_progress, __ATOMIC_ACQUIRE);
}

void media_view_request(int width, int height)
{
    if (width < 16) width = 16;
    if (height < 16) height = 16;
    if (width > MEDIA_MAX_W) width = MEDIA_MAX_W;
    if (height > MEDIA_MAX_H) height = MEDIA_MAX_H;
    /* Dimensions, armed and the new epoch are one publish. The epoch bump drops
       view commands from the previous generation and leaves audio queued. The
       halt latch is left for the worker: its epoch no longer matches, so that
       consume cannot disarm this page. */
    portENTER_CRITICAL(&command_mux);
    __atomic_store_n(&box_w, width, __ATOMIC_RELEASE);
    __atomic_store_n(&box_h, height, __ATOMIC_RELEASE);
    __atomic_store_n(&view_armed, 1, __ATOMIC_RELEASE);
    view_epoch++;
    media_command_queue_discard_stale_view(&command_queue, view_epoch);
    __atomic_fetch_add(&box_serial, 1, __ATOMIC_RELEASE);
    portEXIT_CRITICAL(&command_mux);
}

void media_view_step(int delta)
{
    submit_command(delta >= 0 ? MEDIA_COMMAND_VIEW_NEXT : MEDIA_COMMAND_VIEW_PREV, true);
}

bool media_view_delete(void)
{
    bool rejected = false;
    uint32_t dropped = 0;
    int index;
    int count;

    if (!__atomic_load_n(&media_ok, __ATOMIC_ACQUIRE) || !media_sd_ready()) return false;
    portENTER_CRITICAL(&command_mux);
    index = indexes[KIND_PICTURE];
    count = counts[KIND_PICTURE];
    if (view_armed == 0 || media_view_get() != MEDIA_VIEW_PICTURE || pending_delete || count <= 0 || index < 0 || index >= count ||
        !path_on_card(list_of(KIND_PICTURE)[index].path)) {
        portEXIT_CRITICAL(&command_mux);
        return false;
    }
    memcpy(pending_delete_path, list_of(KIND_PICTURE)[index].path, sizeof(pending_delete_path));
    pending_delete_path[sizeof(pending_delete_path) - 1] = '\0';
    pending_delete = 1;
    const media_command_t command = {.kind = MEDIA_COMMAND_VIEW_DELETE, .view_epoch = view_epoch};
    if (!media_command_queue_push(&command_queue, command)) {
        pending_delete = 0;
        rejected = true;
        dropped = command_queue.dropped;
    } else if (__atomic_load_n(&video_active, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&video_stop, 1, __ATOMIC_RELEASE);
    }
    portEXIT_CRITICAL(&command_mux);
    if (rejected) note_command_dropped(dropped);
    return !rejected;
}

void media_view_page(int delta)
{
    submit_command(delta >= 0 ? MEDIA_COMMAND_VIEW_PAGE_NEXT : MEDIA_COMMAND_VIEW_PAGE_PREV, false);
}

void media_view_play_toggle(void)
{
    bool rejected = false;
    uint32_t dropped = 0;

    if (!__atomic_load_n(&media_ok, __ATOMIC_ACQUIRE)) return;
    /* Active video pauses or resumes immediately. Queueing that press would sit
       behind playback until the player yielded. */
    portENTER_CRITICAL(&command_mux);
    if (!media_sd_ready() || __atomic_load_n(&view_armed, __ATOMIC_RELAXED) == 0) {
        portEXIT_CRITICAL(&command_mux);
        return;
    }
    if (__atomic_load_n(&video_active, __ATOMIC_ACQUIRE)) {
        int paused = __atomic_load_n(&video_pause, __ATOMIC_ACQUIRE);
        __atomic_store_n(&video_pause, paused ? 0 : 1, __ATOMIC_RELEASE);
    } else {
        const media_command_t command = {.kind = MEDIA_COMMAND_VIEW_PLAY, .view_epoch = view_epoch};
        if (!media_command_queue_push(&command_queue, command)) {
            rejected = true;
            dropped = command_queue.dropped;
        }
    }
    portEXIT_CRITICAL(&command_mux);
    if (rejected) note_command_dropped(dropped);
}

void media_view_halt(void)
{
    if (!__atomic_load_n(&media_ok, __ATOMIC_ACQUIRE)) return;
    portENTER_CRITICAL(&command_mux);
    if (__atomic_load_n(&video_active, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&video_stop, 1, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&video_pause, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&view_armed, 0, __ATOMIC_RELEASE);
    view_epoch++;
    view_cancel = 1;
    view_cancel_epoch = view_epoch;
    media_command_queue_discard_stale_view(&command_queue, view_epoch);
    portEXIT_CRITICAL(&command_mux);
}

void media_view_bound(int frame_id)
{
    /* Pure release: the media task re-reads this on every wait iteration, so a
       rebind (or -1 from a page teardown) lets a waiting decode proceed. */
    __atomic_store_n(&ui_bound_frame, frame_id, __ATOMIC_RELEASE);
}

/* Called from the decoders in picture.c, which run on the media task. The value
   only ever moves forward inside one decode; completion restores -1. */
void media_decode_progress(int percent)
{
    /* A prefetch runs while the user is looking at a finished picture, so its
       progress must not take over the status line. The exception is a prefetch
       that is finishing a step the user has already asked for: then the number
       is exactly what they are waiting on. */
    if (prefetch_running && !prefetch_serving_cmd) return;
    if (percent < 0) percent = 0;
    if (percent > 99) percent = 99;
    __atomic_store_n(&decode_progress, percent, __ATOMIC_RELEASE);
}

/* Called from the UI task, concurrently with the media task. It only publishes
   the box and raises a flag: rendering from here would race the media task into
   the same back buffer. The media task picks the change up in tick_audio_title(),
   an exchange rather than a load, so a retune landing right there is not lost.
   The height is normalised to the single line the Audio title draws at, whatever
   the page passes, so a portrait/landscape switch cannot ask for two heights. */
void media_title_area(int width, int height)
{
    (void)height; /* Public compatibility parameter; titles have one fixed height. */
    if (width < TITLE_MIN_W) width = TITLE_MIN_W;
    if (width > TITLE_MAX_W) width = TITLE_MAX_W;
    if (width == __atomic_load_n(&title_w, __ATOMIC_ACQUIRE)) {
        return;
    }
    __atomic_store_n(&title_w, width, __ATOMIC_RELEASE);
    __atomic_store_n(&audio_title_dirty, 1, __ATOMIC_RELEASE);
}

bool media_audio_page_requested(void)
{
    return __atomic_load_n(&audio_page_request, __ATOMIC_ACQUIRE) != 0;
}

void media_audio_visible(bool visible)
{
    if (visible) {
        /* Re-arm the repaint as well: the box may not have changed since the last
           visit, and media_title_area() only marks dirty on a change. The media
           task also restarts the line on this transition, so the title is readable
           from the first frame rather than resuming mid-scroll. */
        __atomic_store_n(&audio_visible, 1, __ATOMIC_RELEASE);
        __atomic_store_n(&audio_page_request, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&audio_title_dirty, 1, __ATOMIC_RELEASE);
    } else {
        __atomic_store_n(&audio_visible, 0, __ATOMIC_RELEASE);
    }
}
