#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "driver/i2c_master.h"
#include "freertos/FreeRTOS.h"

#define TEXT_TITLE_LINE_H 16

#define MEDIA_MAX_W 320
#define MEDIA_MAX_H 240
/* Source picture/video frame side length above which map_x/map_y (and BMP
   row buffers) are refused. Matches the long-standing BMP gate. */
#define MEDIA_SRC_MAX 8000
#define MEDIA_OUT_HZ 44100
#define MEDIA_AUDIO_MIN_HZ 8000
#define MEDIA_AUDIO_MAX_HZ 96000
#define MP3_MAX_FRAME_SAMPLES 1152  /* Per channel, up to two channels. */

#define MEDIA_CATALOG_MAX_ITEMS 40
#define MEDIA_PATH_MAX 288

typedef enum {
    MEDIA_KIND_AUDIO = 0,
    MEDIA_KIND_PICTURE = 1,
    MEDIA_KIND_VIDEO = 2,
    MEDIA_KIND_COUNT = 3,
} media_kind_t;

static inline bool media_audio_rate_supported(uint32_t hz)
{
    return hz >= MEDIA_AUDIO_MIN_HZ && hz <= MEDIA_AUDIO_MAX_HZ;
}

bool audio_hw_init(i2c_master_bus_handle_t bus, i2c_master_dev_handle_t aw);
void audio_hw_set_volume(int percent);
/* Resampler state only. Safe while audio for the previous stream is still queued,
   which is what lets a track that simply ended run into the next one seamlessly. */
void audio_hw_reset_stream(void);
/* Drop audio already buffered for the speaker. Only for explicit jumps: a track the
   user picked, or a video taking the speaker over. On failure do not enqueue
   new PCM: the output task may still reset the ring. */
bool audio_hw_flush_output(void);
/* False pauses the speaker: the output task stops consuming, the DMA ring drains and
   the speaker goes quiet, while the buffered PCM is kept so resuming is seamless. */
void audio_hw_set_active(bool on);
bool audio_hw_write(const int16_t *pcm, int frames, int channels, int sample_hz);
/* Audio buffered for the speaker, in milliseconds of playback. The video walk uses it
   as its clock: it may only decode ahead while the ring holds enough to survive the
   next decode (see VIDEO_AUDIO_TARGET_MS in video.c). */
uint32_t audio_out_fill_ms(void);

typedef struct audio_file audio_file_t;
audio_file_t *audio_file_open(const char *path);
void audio_file_close(audio_file_t *file);
int audio_file_duration_ms(audio_file_t *file);
int audio_file_position_ms(audio_file_t *file);
int audio_file_pull(audio_file_t *file, int16_t *dst, int max_frames, int *channels, int *sample_hz);
/* True only once the file has been read to its end. Distinguishes a finished track
   from one whose decoder stalled partway through. */
bool audio_file_finished(audio_file_t *file);

typedef struct mp3_stream mp3_stream_t;
/* Video audio track gets its own instance, so video resets cannot flush music. */
mp3_stream_t *mp3_stream_video(void);
void mp3_stream_reset(mp3_stream_t *stream);
/* One frame per call. Reserve MP3_MAX_FRAME_SAMPLES * 2 samples for stereo. */
int mp3_stream_feed(mp3_stream_t *stream, const uint8_t *data, int length, int16_t *pcm, int max_frames,
                    int *channels, int *sample_hz);
/* Bytes currently buffered for the decoder. */
int mp3_stream_buffered(mp3_stream_t *stream);
/* Compressed bytes handed to the decoder since the last reset. */
int64_t mp3_stream_bytes_consumed(mp3_stream_t *stream);

bool image_decode_file(const char *path, uint16_t *dst, int box_w, int box_h, int *out_w, int *out_h,
                       char *info, size_t info_len);
/* average == true accumulates and area-averages the downscale (still pictures);
   false samples straight into dst and never touches the shared accumulator
   (every MJPEG frame: the zeroing and the per-pixel summing are not affordable
   at video rates). */
bool jpeg_decode_span(FILE *fp, long end_pos, uint16_t *dst, int box_w, int box_h, int *out_w, int *out_h,
                      bool average);
/* How far the picture decode in progress has got, 0..99. The Gallery shows it
   instead of the status line while it works: a 1672x941 PNG is several seconds
   of work on this chip, and a screen that looks frozen is what makes people
   hammer Next (which aborts the decode) and conclude the card cannot be read. */
void media_decode_progress(int percent);

/* ---- Scrolling Audio title line -------------------------------------------
   One title is measured and pre-decoded into a cell table, then drawn a viewport
   at a time at a horizontal offset. Latin is an 8x16 cell, Japanese comes from the
   embedded repo JP16, and GBK-only characters are converted from the card's
   column-major bitmap. The Gallery bar does not use this path. The caller owns
   the viewport buffer only: no strip as wide as the whole name is ever allocated,
   and rendering reads no glyph from the card (all of them were resolved by
   text_title_prepare()).

   Contract: the media task prepares a line when the name changes, keeps it, and
   renders the viewport on every marquee step. text_title_render() never draws
   outside width x TEXT_TITLE_LINE_H and fills the background first, so the
   caller's buffer holds a complete frame after each call. */
typedef struct title_line title_line_t;
/* NULL on allocation failure or an empty name. Frees no previous line. */
title_line_t *text_title_prepare(const char *utf8);
void text_title_free(title_line_t *line);
/* Natural width in pixels, the sum of the cell advances. */
int text_title_width(const title_line_t *line);
/* Draw the width x TEXT_TITLE_LINE_H viewport at horizontal offset >= 0 px. A
   glyph straddling either edge is clipped by the pixel writer. Safe on NULL. */
void text_title_render(const title_line_t *line, uint16_t *dst, int width, int height, int offset);

/* ---- Audio title marquee subsystem (media_title.c) ------------------------ */
void media_title_init(void);
void media_title_mark_dirty(void);
void media_title_set_visible(bool visible);
bool media_title_is_visible(void);
void media_title_update_resources(void);
void media_title_tick(const char *title_text);

/* ---- SD catalog & delete/import subsystem (media_catalog.c) --------------- */
bool media_catalog_init(void);
void media_catalog_free(void);
const char *media_catalog_base_name(const char *path);
void media_catalog_scan(portMUX_TYPE *lock);
void media_catalog_add_file(portMUX_TYPE *lock, media_kind_t kind, const char *dir, const char *name);
/* Count is atomic. Only media_task may read live indexes and borrowed paths. */
int media_catalog_count(media_kind_t kind);
int media_catalog_index(media_kind_t kind);
void media_catalog_set_index(media_kind_t kind, int index);
const char *media_catalog_path(media_kind_t kind, int index);
/* All _locked functions require s_ctrl.mux. UI reads a copy under that lock. */
int media_catalog_count_locked(media_kind_t kind);
int media_catalog_step_locked(media_kind_t kind, int delta);
void media_catalog_copy_view_locked(media_kind_t kind, bool card_ready, int *out_index, int *out_count,
                                    char *name_out, size_t name_len);
bool media_catalog_stage_import(portMUX_TYPE *lock, const char *path);
bool media_catalog_consume_import(portMUX_TYPE *lock, bool sd_ready, media_kind_t *out_kind);
bool media_catalog_stage_delete_locked(void);
void media_catalog_abort_delete_locked(void);
bool media_catalog_execute_delete(portMUX_TYPE *lock, char *detail_out, size_t detail_len);

/* ---- Camera control handoff (camera_control.c <-> media.c) ---------------- */
void media_camera_control_poll(bool sd_ready);
void media_capture_catalog_changed(const char *path);

typedef struct {
    uint16_t *bufs[2];
    volatile int *front;
    /* Shared publisher commits buffer, dimensions and id as one snapshot. */
    void (*publish)(int back, int width, int height);
    /* UI-side frame handshake: bound is ui_bound_frame in media.c, buf_serial is
       frame_buf_id[2] there. Before decoding over bufs[back], video.c waits while
       buf_serial[back] equals the id the UI is still displaying. */
    volatile int *bound;
    volatile int *buf_serial;
    volatile int *box_w;
    volatile int *box_h;
    volatile int *stop;
    volatile int *pause;
    char *info;
    size_t info_len;
    void (*publish_status)(void);
} video_target_t;

bool media_video_wait_pause(video_target_t *target, int64_t *origin);
bool video_play_file(const char *path, video_target_t *target);
/* Media-task only: also called inside video playback/pause loops. */
void media_apply_pending_volume(void);

bool media_should_yield(void);
void media_idle_slice(void);

/* Owning media task only, outside active decode/render calls. */
void image_release_resources(void);
void text_release_resources(void);

void mp3_stream_video_release(void);
