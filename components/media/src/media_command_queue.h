#ifndef MEDIA_COMMAND_QUEUE_H
#define MEDIA_COMMAND_QUEUE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Internal media-command FIFO shared by firmware and host tests.
 *
 * Capacity is fixed at MEDIA_COMMAND_QUEUE_CAPACITY (32) slots stored
 * inside the queue object. This module does not allocate, lock, or
 * perform I/O. Callers must serialize every call on a given queue.
 * Concurrent access is undefined.
 *
 * A full queue rejects the new command. push returns false, increments
 * dropped, and does not overwrite an occupied slot. head, tail, and
 * count stay unchanged when a push is rejected.
 *
 * discard_stale_view drops view commands whose view_epoch is not equal
 * to epoch. Audio commands stay even when their stored epoch differs.
 * MEDIA_COMMAND_VIEW_DELETE stays as well: it is not a view command for
 * this purpose.
 * Comparison is equality only, so a wrapped uint32_t value is not
 * treated as newer by greater-than. Retained commands keep their
 * relative order.
 *
 * clear drops every pending command and zeroes head, tail, and count.
 * dropped is left as-is. init zeroes head, tail, count, and dropped.
 */

#define MEDIA_COMMAND_QUEUE_CAPACITY 32

typedef enum media_command_kind {
    MEDIA_COMMAND_AUDIO_TOGGLE = 0,
    MEDIA_COMMAND_AUDIO_NEXT,
    MEDIA_COMMAND_AUDIO_PREV,
    MEDIA_COMMAND_AUDIO_PLAY,
    MEDIA_COMMAND_AUDIO_PAUSE,
    MEDIA_COMMAND_VIEW_NEXT,
    MEDIA_COMMAND_VIEW_PREV,
    MEDIA_COMMAND_VIEW_PLAY,
    /* Kept across a page-epoch change. The path was chosen when the command
       was queued, so leaving the Gallery must not drop a delete already confirmed. */
    MEDIA_COMMAND_VIEW_DELETE
} media_command_kind_t;

typedef struct media_command {
    media_command_kind_t kind;
    uint32_t view_epoch;
} media_command_t;

typedef struct media_command_queue {
    media_command_t slots[MEDIA_COMMAND_QUEUE_CAPACITY];
    size_t head;
    size_t tail;
    size_t count;
    uint32_t dropped;
} media_command_queue_t;

typedef enum {
    MEDIA_COMMAND_BLOCKED,
    MEDIA_COMMAND_QUEUED,
    MEDIA_COMMAND_FULL,
} media_command_submission_t;

bool media_command_is_audio(media_command_kind_t kind);

void media_command_queue_init(media_command_queue_t *queue);

bool media_command_queue_push(media_command_queue_t *queue, media_command_t command);
/* Module and view admission. Caller holds the queue lock and checks the card. */
media_command_submission_t media_command_queue_submit(media_command_queue_t *queue, media_command_t command,
                                                       bool audio_enabled, bool view_armed);

bool media_command_queue_peek(const media_command_queue_t *queue, media_command_t *out);

bool media_command_queue_pop(media_command_queue_t *queue, media_command_t *out);

bool media_command_queue_pending(const media_command_queue_t *queue);

void media_command_queue_discard_stale_view(media_command_queue_t *queue, uint32_t epoch);

void media_command_queue_clear(media_command_queue_t *queue);

#endif
