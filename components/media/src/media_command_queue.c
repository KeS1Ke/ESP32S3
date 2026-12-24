#include "media_command_queue.h"

bool media_command_is_audio(media_command_kind_t kind)
{
    switch (kind) {
    case MEDIA_COMMAND_AUDIO_TOGGLE:
    case MEDIA_COMMAND_AUDIO_NEXT:
    case MEDIA_COMMAND_AUDIO_PREV:
    case MEDIA_COMMAND_AUDIO_PLAY:
    case MEDIA_COMMAND_AUDIO_PAUSE:
        return true;
    case MEDIA_COMMAND_VIEW_NEXT:
    case MEDIA_COMMAND_VIEW_PREV:
    case MEDIA_COMMAND_VIEW_PLAY:
    case MEDIA_COMMAND_VIEW_DELETE:
        return false;
    }
    return false;
}

static bool is_view_command(media_command_kind_t kind)
{
    switch (kind) {
    case MEDIA_COMMAND_VIEW_NEXT:
    case MEDIA_COMMAND_VIEW_PREV:
    case MEDIA_COMMAND_VIEW_PLAY:
        return true;
    case MEDIA_COMMAND_VIEW_DELETE: /* kept: names a file already chosen */
    case MEDIA_COMMAND_AUDIO_TOGGLE:
    case MEDIA_COMMAND_AUDIO_NEXT:
    case MEDIA_COMMAND_AUDIO_PREV:
    case MEDIA_COMMAND_AUDIO_PLAY:
    case MEDIA_COMMAND_AUDIO_PAUSE:
        return false;
    }
    return false;
}

void media_command_queue_init(media_command_queue_t *queue)
{
    queue->head = 0;
    queue->tail = 0;
    queue->count = 0;
    queue->dropped = 0;
}

bool media_command_queue_push(media_command_queue_t *queue, media_command_t command)
{
    if (queue->count == MEDIA_COMMAND_QUEUE_CAPACITY) {
        queue->dropped++;
        return false;
    }

    queue->slots[queue->tail] = command;
    queue->tail++;
    if (queue->tail == MEDIA_COMMAND_QUEUE_CAPACITY) {
        queue->tail = 0;
    }
    queue->count++;
    return true;
}

media_command_submission_t media_command_queue_submit(media_command_queue_t *queue, media_command_t command,
                                                       bool audio_enabled, bool view_armed)
{
    const bool audio = media_command_is_audio(command.kind);
    if (audio ? !audio_enabled : !view_armed) return MEDIA_COMMAND_BLOCKED;
    return media_command_queue_push(queue, command) ? MEDIA_COMMAND_QUEUED : MEDIA_COMMAND_FULL;
}

bool media_command_queue_peek(const media_command_queue_t *queue, media_command_t *out)
{
    if (queue->count == 0) {
        return false;
    }
    *out = queue->slots[queue->head];
    return true;
}

bool media_command_queue_pop(media_command_queue_t *queue, media_command_t *out)
{
    if (queue->count == 0) {
        return false;
    }
    *out = queue->slots[queue->head];
    queue->head++;
    if (queue->head == MEDIA_COMMAND_QUEUE_CAPACITY) {
        queue->head = 0;
    }
    queue->count--;
    return true;
}

bool media_command_queue_pending(const media_command_queue_t *queue)
{
    return queue->count > 0;
}

void media_command_queue_discard_stale_view(media_command_queue_t *queue, uint32_t epoch)
{
    media_command_t kept[MEDIA_COMMAND_QUEUE_CAPACITY];
    size_t n = 0;
    size_t i;

    for (i = 0; i < queue->count; i++) {
        size_t index = queue->head + i;
        const media_command_t *command;

        if (index >= MEDIA_COMMAND_QUEUE_CAPACITY) {
            index -= MEDIA_COMMAND_QUEUE_CAPACITY;
        }
        command = &queue->slots[index];
        if (is_view_command(command->kind) && command->view_epoch != epoch) {
            continue;
        }
        kept[n++] = *command;
    }

    for (i = 0; i < n; i++) {
        queue->slots[i] = kept[i];
    }
    queue->head = 0;
    queue->count = n;
    queue->tail = (n == MEDIA_COMMAND_QUEUE_CAPACITY) ? 0 : n;
}

void media_command_queue_clear(media_command_queue_t *queue)
{
    queue->head = 0;
    queue->tail = 0;
    queue->count = 0;
}
