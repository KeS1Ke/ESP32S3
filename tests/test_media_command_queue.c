#include "media_command_queue.h"

#include <assert.h>
#include <stdint.h>

static media_command_t make_cmd(media_command_kind_t kind, uint32_t view_epoch)
{
    return (media_command_t){.kind = kind, .view_epoch = view_epoch};
}

static void assert_pop(media_command_queue_t *queue, media_command_kind_t kind, uint32_t view_epoch)
{
    media_command_t out;

    assert(media_command_queue_pop(queue, &out));
    assert(out.kind == kind);
    assert(out.view_epoch == view_epoch);
}

static void test_ordered_three_next(void)
{
    media_command_queue_t queue;

    media_command_queue_init(&queue);
    assert(media_command_queue_push(&queue, make_cmd(MEDIA_COMMAND_AUDIO_NEXT, 7)));
    assert(media_command_queue_push(&queue, make_cmd(MEDIA_COMMAND_AUDIO_NEXT, 8)));
    assert(media_command_queue_push(&queue, make_cmd(MEDIA_COMMAND_AUDIO_NEXT, 9)));
    assert(media_command_queue_pending(&queue));
    assert_pop(&queue, MEDIA_COMMAND_AUDIO_NEXT, 7);
    assert_pop(&queue, MEDIA_COMMAND_AUDIO_NEXT, 8);
    assert_pop(&queue, MEDIA_COMMAND_AUDIO_NEXT, 9);
    assert(!media_command_queue_pending(&queue));
}

static void test_mixed_commands(void)
{
    media_command_queue_t queue;
    media_command_t out;

    media_command_queue_init(&queue);
    assert(media_command_queue_push(&queue, make_cmd(MEDIA_COMMAND_AUDIO_TOGGLE, 1)));
    assert(media_command_queue_push(&queue, make_cmd(MEDIA_COMMAND_VIEW_NEXT, 2)));
    assert(media_command_queue_push(&queue, make_cmd(MEDIA_COMMAND_AUDIO_PREV, 3)));
    assert(media_command_queue_push(&queue, make_cmd(MEDIA_COMMAND_VIEW_PREV, 4)));
    assert(media_command_queue_push(&queue, make_cmd(MEDIA_COMMAND_VIEW_PLAY, 5)));
    assert(media_command_queue_push(&queue, make_cmd(MEDIA_COMMAND_VIEW_DELETE, 6)));
    assert_pop(&queue, MEDIA_COMMAND_AUDIO_TOGGLE, 1);
    assert_pop(&queue, MEDIA_COMMAND_VIEW_NEXT, 2);
    assert_pop(&queue, MEDIA_COMMAND_AUDIO_PREV, 3);
    assert_pop(&queue, MEDIA_COMMAND_VIEW_PREV, 4);
    assert_pop(&queue, MEDIA_COMMAND_VIEW_PLAY, 5);
    assert_pop(&queue, MEDIA_COMMAND_VIEW_DELETE, 6);
    assert(!media_command_queue_pop(&queue, &out));
}

static void test_full_rejects_new_command(void)
{
    media_command_queue_t queue;
    size_t head;
    size_t tail;
    size_t count;
    int i;

    media_command_queue_init(&queue);
    for (i = 0; i < (int)MEDIA_COMMAND_QUEUE_CAPACITY; i++) {
        assert(media_command_queue_push(&queue, make_cmd(MEDIA_COMMAND_VIEW_NEXT, (uint32_t)(i + 1))));
    }
    assert(queue.count == MEDIA_COMMAND_QUEUE_CAPACITY);
    assert(queue.dropped == 0);

    head = queue.head;
    tail = queue.tail;
    count = queue.count;
    assert(!media_command_queue_push(&queue, make_cmd(MEDIA_COMMAND_AUDIO_TOGGLE, 42)));
    assert(!media_command_queue_push(&queue, make_cmd(MEDIA_COMMAND_AUDIO_PREV, 43)));
    assert(queue.dropped == 2);
    assert(queue.head == head);
    assert(queue.tail == tail);
    assert(queue.count == count);

    for (i = 0; i < (int)MEDIA_COMMAND_QUEUE_CAPACITY; i++) {
        assert_pop(&queue, MEDIA_COMMAND_VIEW_NEXT, (uint32_t)(i + 1));
    }
    assert(!media_command_queue_pending(&queue));
}

static void test_wrap_around(void)
{
    media_command_queue_t queue;
    size_t head;
    size_t tail;
    size_t count;
    int i;

    media_command_queue_init(&queue);
    for (i = 0; i < (int)MEDIA_COMMAND_QUEUE_CAPACITY; i++) {
        assert(media_command_queue_push(&queue, make_cmd(MEDIA_COMMAND_AUDIO_NEXT, (uint32_t)(10 + i))));
    }
    for (i = 0; i < 20; i++) {
        assert_pop(&queue, MEDIA_COMMAND_AUDIO_NEXT, (uint32_t)(10 + i));
    }
    for (i = 0; i < 20; i++) {
        assert(media_command_queue_push(&queue, make_cmd(MEDIA_COMMAND_VIEW_PREV, (uint32_t)(100 + i))));
    }
    assert(queue.count == MEDIA_COMMAND_QUEUE_CAPACITY);
    assert(queue.head == 20);
    assert(queue.tail == 20);

    head = queue.head;
    tail = queue.tail;
    count = queue.count;
    assert(!media_command_queue_push(&queue, make_cmd(MEDIA_COMMAND_VIEW_PLAY, 9)));
    assert(queue.dropped == 1);
    assert(queue.head == head);
    assert(queue.tail == tail);
    assert(queue.count == count);

    for (i = 20; i < (int)MEDIA_COMMAND_QUEUE_CAPACITY; i++) {
        assert_pop(&queue, MEDIA_COMMAND_AUDIO_NEXT, (uint32_t)(10 + i));
    }
    for (i = 0; i < 20; i++) {
        assert_pop(&queue, MEDIA_COMMAND_VIEW_PREV, (uint32_t)(100 + i));
    }
    assert(!media_command_queue_pending(&queue));
}

static void test_peek_does_not_consume(void)
{
    media_command_queue_t queue;
    media_command_t out;

    media_command_queue_init(&queue);
    assert(!media_command_queue_peek(&queue, &out));
    assert(media_command_queue_push(&queue, make_cmd(MEDIA_COMMAND_VIEW_NEXT, 3)));
    assert(media_command_queue_push(&queue, make_cmd(MEDIA_COMMAND_VIEW_PREV, 4)));

    assert(media_command_queue_peek(&queue, &out));
    assert(out.kind == MEDIA_COMMAND_VIEW_NEXT);
    assert(out.view_epoch == 3);
    assert(queue.count == 2);
    assert(media_command_queue_peek(&queue, &out));
    assert(out.view_epoch == 3);
    assert(queue.count == 2);

    assert_pop(&queue, MEDIA_COMMAND_VIEW_NEXT, 3);
    assert(media_command_queue_peek(&queue, &out));
    assert(out.kind == MEDIA_COMMAND_VIEW_PREV);
    assert(out.view_epoch == 4);
    assert(queue.count == 1);
    assert_pop(&queue, MEDIA_COMMAND_VIEW_PREV, 4);
    assert(!media_command_queue_peek(&queue, &out));
    assert(!media_command_queue_pending(&queue));
}

static void test_discard_stale_view_keeps_audio_and_current(void)
{
    media_command_queue_t queue;

    media_command_queue_init(&queue);
    assert(media_command_queue_push(&queue, make_cmd(MEDIA_COMMAND_AUDIO_TOGGLE, 99)));
    assert(media_command_queue_push(&queue, make_cmd(MEDIA_COMMAND_VIEW_NEXT, 5)));
    assert(media_command_queue_push(&queue, make_cmd(MEDIA_COMMAND_VIEW_PREV, 4)));
    assert(media_command_queue_push(&queue, make_cmd(MEDIA_COMMAND_VIEW_DELETE, 4)));
    assert(media_command_queue_push(&queue, make_cmd(MEDIA_COMMAND_AUDIO_PREV, 4)));
    assert(media_command_queue_push(&queue, make_cmd(MEDIA_COMMAND_VIEW_PLAY, 5)));
    assert(media_command_queue_push(&queue, make_cmd(MEDIA_COMMAND_VIEW_PLAY, 6)));
    assert(media_command_queue_push(&queue, make_cmd(MEDIA_COMMAND_AUDIO_NEXT, 5)));

    media_command_queue_discard_stale_view(&queue, 5);
    assert(queue.count == 6);
    assert_pop(&queue, MEDIA_COMMAND_AUDIO_TOGGLE, 99);
    assert_pop(&queue, MEDIA_COMMAND_VIEW_NEXT, 5);
    assert_pop(&queue, MEDIA_COMMAND_VIEW_DELETE, 4);
    assert_pop(&queue, MEDIA_COMMAND_AUDIO_PREV, 4);
    assert_pop(&queue, MEDIA_COMMAND_VIEW_PLAY, 5);
    assert_pop(&queue, MEDIA_COMMAND_AUDIO_NEXT, 5);
    assert(!media_command_queue_pending(&queue));
}

static void test_discard_preserves_order_across_wrap(void)
{
    media_command_queue_t queue;
    media_command_t ignored;
    int i;

    media_command_queue_init(&queue);
    for (i = 0; i < (int)MEDIA_COMMAND_QUEUE_CAPACITY; i++) {
        assert(media_command_queue_push(&queue, make_cmd(MEDIA_COMMAND_AUDIO_NEXT, 1)));
    }
    for (i = 0; i < 4; i++) {
        assert(media_command_queue_pop(&queue, &ignored));
    }
    assert(media_command_queue_push(&queue, make_cmd(MEDIA_COMMAND_VIEW_NEXT, 2)));
    assert(media_command_queue_push(&queue, make_cmd(MEDIA_COMMAND_AUDIO_PREV, 9)));
    assert(media_command_queue_push(&queue, make_cmd(MEDIA_COMMAND_VIEW_PREV, 3)));
    assert(media_command_queue_push(&queue, make_cmd(MEDIA_COMMAND_VIEW_PLAY, 2)));

    media_command_queue_discard_stale_view(&queue, 2);
    for (i = 4; i < (int)MEDIA_COMMAND_QUEUE_CAPACITY; i++) {
        assert_pop(&queue, MEDIA_COMMAND_AUDIO_NEXT, 1);
    }
    assert_pop(&queue, MEDIA_COMMAND_VIEW_NEXT, 2);
    assert_pop(&queue, MEDIA_COMMAND_AUDIO_PREV, 9);
    assert_pop(&queue, MEDIA_COMMAND_VIEW_PLAY, 2);
    assert(!media_command_queue_pending(&queue));
}

static void test_epoch_wrap_uses_equality(void)
{
    media_command_queue_t queue;
    const uint32_t wrapped = UINT32_MAX;

    media_command_queue_init(&queue);
    assert(media_command_queue_push(&queue, make_cmd(MEDIA_COMMAND_AUDIO_TOGGLE, 0)));
    assert(media_command_queue_push(&queue, make_cmd(MEDIA_COMMAND_VIEW_NEXT, 0)));
    assert(media_command_queue_push(&queue, make_cmd(MEDIA_COMMAND_VIEW_PREV, wrapped)));
    assert(media_command_queue_push(&queue, make_cmd(MEDIA_COMMAND_VIEW_PLAY, 1)));
    media_command_queue_discard_stale_view(&queue, 0);
    assert(queue.count == 2);
    assert_pop(&queue, MEDIA_COMMAND_AUDIO_TOGGLE, 0);
    assert_pop(&queue, MEDIA_COMMAND_VIEW_NEXT, 0);

    assert(media_command_queue_push(&queue, make_cmd(MEDIA_COMMAND_AUDIO_NEXT, 0)));
    assert(media_command_queue_push(&queue, make_cmd(MEDIA_COMMAND_VIEW_PLAY, wrapped)));
    assert(media_command_queue_push(&queue, make_cmd(MEDIA_COMMAND_VIEW_NEXT, 0)));
    media_command_queue_discard_stale_view(&queue, wrapped);
    assert(queue.count == 2);
    assert_pop(&queue, MEDIA_COMMAND_AUDIO_NEXT, 0);
    assert_pop(&queue, MEDIA_COMMAND_VIEW_PLAY, wrapped);
    assert(!media_command_queue_pending(&queue));
}

static void test_clear_and_init(void)
{
    media_command_queue_t queue;
    media_command_t out;
    int i;

    media_command_queue_init(&queue);
    assert(!media_command_queue_pending(&queue));
    assert(queue.dropped == 0);
    assert(queue.head == 0);
    assert(queue.tail == 0);
    assert(queue.count == 0);

    assert(media_command_queue_push(&queue, make_cmd(MEDIA_COMMAND_VIEW_PLAY, 4)));
    assert(media_command_queue_push(&queue, make_cmd(MEDIA_COMMAND_AUDIO_TOGGLE, 4)));
    media_command_queue_clear(&queue);
    assert(!media_command_queue_pending(&queue));
    assert(!media_command_queue_pop(&queue, &out));
    assert(!media_command_queue_peek(&queue, &out));
    assert(queue.count == 0);
    assert(queue.head == 0);
    assert(queue.tail == 0);
    assert(queue.dropped == 0);

    assert(media_command_queue_push(&queue, make_cmd(MEDIA_COMMAND_AUDIO_NEXT, 1)));
    for (i = 0; i < (int)MEDIA_COMMAND_QUEUE_CAPACITY - 1; i++) {
        assert(media_command_queue_push(&queue, make_cmd(MEDIA_COMMAND_VIEW_NEXT, 1)));
    }
    assert(!media_command_queue_push(&queue, make_cmd(MEDIA_COMMAND_VIEW_PREV, 1)));
    assert(queue.dropped == 1);
    media_command_queue_clear(&queue);
    assert(!media_command_queue_pending(&queue));
    assert(queue.count == 0);
    assert(queue.dropped == 1);
    assert(media_command_queue_push(&queue, make_cmd(MEDIA_COMMAND_AUDIO_PREV, 2)));
    assert(media_command_queue_pending(&queue));

    media_command_queue_init(&queue);
    assert(queue.dropped == 0);
    assert(queue.count == 0);
    assert(queue.head == 0);
    assert(queue.tail == 0);
    assert(!media_command_queue_pending(&queue));
    assert(!media_command_queue_pop(&queue, &out));
}

static void test_command_classification_and_submit(void)
{
    media_command_queue_t queue;

    assert(media_command_is_audio(MEDIA_COMMAND_AUDIO_TOGGLE));
    assert(media_command_is_audio(MEDIA_COMMAND_AUDIO_NEXT));
    assert(media_command_is_audio(MEDIA_COMMAND_AUDIO_PREV));
    assert(media_command_is_audio(MEDIA_COMMAND_AUDIO_PLAY));
    assert(media_command_is_audio(MEDIA_COMMAND_AUDIO_PAUSE));
    assert(!media_command_is_audio(MEDIA_COMMAND_VIEW_NEXT));
    assert(!media_command_is_audio(MEDIA_COMMAND_VIEW_PREV));
    assert(!media_command_is_audio(MEDIA_COMMAND_VIEW_PLAY));
    assert(!media_command_is_audio(MEDIA_COMMAND_VIEW_DELETE));

    media_command_queue_init(&queue);
    assert(media_command_queue_submit(&queue, make_cmd(MEDIA_COMMAND_AUDIO_PLAY, 1), false, true) ==
           MEDIA_COMMAND_BLOCKED);
    assert(media_command_queue_submit(&queue, make_cmd(MEDIA_COMMAND_AUDIO_PLAY, 1), true, false) ==
           MEDIA_COMMAND_QUEUED);
    assert(media_command_queue_submit(&queue, make_cmd(MEDIA_COMMAND_VIEW_NEXT, 1), true, false) ==
           MEDIA_COMMAND_BLOCKED);
    assert(media_command_queue_submit(&queue, make_cmd(MEDIA_COMMAND_VIEW_DELETE, 1), false, true) ==
           MEDIA_COMMAND_QUEUED);
    assert_pop(&queue, MEDIA_COMMAND_AUDIO_PLAY, 1);
    assert_pop(&queue, MEDIA_COMMAND_VIEW_DELETE, 1);
    assert(!media_command_queue_pending(&queue));
}

int main(void)
{
    test_ordered_three_next();
    test_mixed_commands();
    test_full_rejects_new_command();
    test_wrap_around();
    test_peek_does_not_consume();
    test_discard_stale_view_keeps_audio_and_current();
    test_discard_preserves_order_across_wrap();
    test_epoch_wrap_uses_equality();
    test_clear_and_init();
    test_command_classification_and_submit();
    return 0;
}
