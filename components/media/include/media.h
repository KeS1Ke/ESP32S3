#pragma once

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

#include "camera.h"
#include "driver/i2c_master.h"
#include "esp_err.h"

/* Audio-page commands are rejected when Audio was disabled at boot.
   Video/camera still share the media task and audio hardware. */
void media_start(i2c_master_bus_handle_t bus, i2c_master_dev_handle_t aw, bool audio_enabled);

/* Media task/controller ready (buffers allocated, task created). Not the same
   check as media_sd_ready(): no card still previews, only saving fails. */
bool media_ready(void);
bool media_sd_ready(void);
/* Queue a completed upload for append on the media task (no index reordering).
   false: pending slot unavailable; the saved file remains discoverable on boot. */
bool media_import_file(const char *path);
void media_sd_summary(char *buffer, size_t length);

typedef enum {
    MEDIA_PLAYER_STOPPED = 0,
    MEDIA_PLAYER_PLAYING = 1,
    MEDIA_PLAYER_PAUSED = 2,
} media_player_state_t;

typedef struct {
    media_player_state_t state;
    int index;
    int count;
    int position_ms;
    int duration_ms;
    char detail[64];
} media_audio_info_t;

void media_audio_info(media_audio_info_t *out);
/* Copy the published track title into a buffer the caller owns. The media task
   keeps drawing that line (a long name scrolls), so binding its buffers directly
   would let the panel fetch pixels that are being overwritten. The copy runs
   under the same lock the media task commits under, so the pixels, their
   box and the id always belong together. Returns false when nothing usable is
   published, when last_id matches the published id, or when the published box
   does not fit the caller's buffer, before touching it or the output parameters.
   Use last_id = -1 to force the first copy.
   On success *out_w / *out_h / *out_id describe the pixels copied:
   the box the draw used, never a request that has not been rendered yet. */
bool media_audio_title_copy(int last_id, uint16_t *dst, int dst_cap_w, int dst_cap_h, int *out_w, int *out_h, int *out_id);
/* Explicit idempotent actions are evaluated by the media task, not from a
   potentially stale UI/recognizer state snapshot. Explicit play requests the
   Audio page when it is hidden (leaving pauses playback); pause or a physical
   toggle dismisses a pending page request. false means not queued. */
typedef enum { MEDIA_AUDIO_PLAY, MEDIA_AUDIO_PAUSE, MEDIA_AUDIO_NEXT, MEDIA_AUDIO_PREV } media_audio_action_t;
bool media_audio_control(media_audio_action_t action);
void media_audio_toggle(void);
void media_audio_next(void);
void media_audio_prev(void);
void media_audio_set_volume(int percent);
int media_audio_volume(void);
/* Box the UI can show for the track title. The media task draws one fixed 16 px
   line in it and scrolls the name horizontally when it is wider; the height is
   normalised to that line. A width change restarts the line at the first
   character. */
void media_title_area(int width, int height);
/* Explicit play from voice/phone requests Audio; LVGL acknowledges by showing it.
   Leaving pauses playback and releases title resources, preserving resume position. */
bool media_audio_page_requested(void);
void media_audio_visible(bool visible);

typedef enum { MEDIA_VIEW_PICTURE = 0, MEDIA_VIEW_VIDEO = 1 } media_view_t;

typedef struct {
    media_view_t mode;
    int index;
    int count;
    bool playing;
    bool paused;
    int frame_id;
    const uint16_t *pixels;
    int width;
    int height;
    /* 0..99 while a picture is being decoded, -1 when nothing is running. */
    int progress;
    char detail[72];
    /* Basename of the item the view is on, "" when the catalog has none. Longer
       FAT names are cut to fit: the status line shows it on one 320 px row. */
    char name[64];
} media_view_info_t;

media_view_t media_view_get(void);
/* The page that is open sets the mode it shows. media_view_request() only arms
   the box; a page showing video must call this after requesting, so the media
   task starts the file the index points at. Gallery keeps PICTURE. */
void media_view_set_mode(media_view_t mode);
void media_view_info(media_view_info_t *out);
void media_view_request(int box_w, int box_h);
void media_view_step(int delta);
/* Reject a stale confirmation unless frame_id still matches both the displayed
   picture and the catalog selection. The path is
   copied here, before the command is queued, so a later step cannot make the
   delete land on a different file. The media task does the unlink. Returns
   false when the Gallery is not open, the card has no picture, a delete is
   already waiting, or the queue rejects it. Leaving the page does not cancel
   a delete that was accepted. */
bool media_view_delete(int frame_id);
void media_view_play_toggle(void);
void media_view_halt(void);
/* UI reports which frame id it currently displays, or -1 when none. The media
   task will not overwrite the buffer holding that id. */
void media_view_bound(int frame_id);

/* ---- Camera capture -> /sdcard/DCIM --------------------------------------
   Always writes IMG_NNNN.JPG: a JPEG still is passed through, an RGB565 still
   is encoded to JPEG (quality 80). NNNN is the highest existing IMG_* number
   in DCIM plus one. Gallery scans DCIM as a second picture root. Prefer calling
   from the media task, not the LVGL thread. */
esp_err_t media_capture_save(const camera_still_t *still, char *path_out, size_t path_out_len);
int media_capture_count(void);

/* UI-safe commands; the media task owns camera lifecycle, JPEG and SD access.
   Capture accepts one request at a time. Poll seq for completion; no LVGL from
   the worker. Pixel ownership remains camera.h's grab/release contract. */
typedef struct {
    uint32_t seq;
    bool busy;
    esp_err_t error;
    int count;
} media_camera_info_t;
void media_camera_visible(bool visible);
esp_err_t media_camera_capture(void);
void media_camera_info(media_camera_info_t *out);
