#include "media_audio_policy.h"
#include <assert.h>
#include <stdio.h>

static media_audio_decision_t decide(media_command_kind_t kind, media_player_state_t state,
                                     int track, bool shown)
{
    return media_audio_decide_command(kind, true, true, 3, track, state, shown);
}

static void test_transport(void)
{
    media_audio_decision_t action = decide(MEDIA_COMMAND_AUDIO_PAUSE, MEDIA_PLAYER_STOPPED, 0, false);
    assert(action.effect == MEDIA_AUDIO_KEEP && action.page == MEDIA_AUDIO_PAGE_DISMISS);
    action = decide(MEDIA_COMMAND_AUDIO_PLAY, MEDIA_PLAYER_STOPPED, 0, false);
    assert(action.effect == MEDIA_AUDIO_START && action.page == MEDIA_AUDIO_PAGE_REQUEST);
    action = decide(MEDIA_COMMAND_AUDIO_PLAY, MEDIA_PLAYER_PLAYING, 0, true);
    assert(action.effect == MEDIA_AUDIO_KEEP && action.page == MEDIA_AUDIO_PAGE_KEEP);
    action = decide(MEDIA_COMMAND_AUDIO_PAUSE, MEDIA_PLAYER_PLAYING, 0, true);
    assert(action.effect == MEDIA_AUDIO_STOP_FEEDING && action.page == MEDIA_AUDIO_PAGE_DISMISS);
    action = decide(MEDIA_COMMAND_AUDIO_PAUSE, MEDIA_PLAYER_PAUSED, 0, true);
    assert(action.effect == MEDIA_AUDIO_KEEP && action.page == MEDIA_AUDIO_PAGE_DISMISS);
    action = decide(MEDIA_COMMAND_AUDIO_PLAY, MEDIA_PLAYER_PAUSED, 0, true);
    assert(action.effect == MEDIA_AUDIO_START && action.page == MEDIA_AUDIO_PAGE_KEEP);
    action = decide(MEDIA_COMMAND_AUDIO_TOGGLE, MEDIA_PLAYER_PLAYING, 0, true);
    assert(action.effect == MEDIA_AUDIO_STOP_FEEDING && action.page == MEDIA_AUDIO_PAGE_DISMISS);
    action = decide(MEDIA_COMMAND_AUDIO_TOGGLE, MEDIA_PLAYER_PAUSED, 0, true);
    assert(action.effect == MEDIA_AUDIO_START && action.page == MEDIA_AUDIO_PAGE_DISMISS);
}

static void test_selection_and_admission(void)
{
    media_audio_decision_t action = decide(MEDIA_COMMAND_AUDIO_NEXT, MEDIA_PLAYER_PLAYING, 2, true);
    assert(action.effect == MEDIA_AUDIO_SELECT && action.track == 0 && action.page == MEDIA_AUDIO_PAGE_KEEP);
    action = decide(MEDIA_COMMAND_AUDIO_PREV, MEDIA_PLAYER_PAUSED, 0, true);
    assert(action.effect == MEDIA_AUDIO_SELECT && action.track == 2);
    assert(media_audio_selected_state(MEDIA_PLAYER_PLAYING, true) == MEDIA_PLAYER_PLAYING);
    assert(media_audio_selected_state(MEDIA_PLAYER_PLAYING, false) == MEDIA_PLAYER_STOPPED);
    assert(media_audio_selected_state(MEDIA_PLAYER_PAUSED, true) == MEDIA_PLAYER_STOPPED);

    const media_command_kind_t pause = MEDIA_COMMAND_AUDIO_PAUSE;
    assert(media_audio_decide_command(pause, false, true, 3, 0, MEDIA_PLAYER_PLAYING, true).effect ==
           MEDIA_AUDIO_NO_CARD);
    assert(media_audio_decide_command(pause, true, false, 3, 0, MEDIA_PLAYER_PLAYING, true).effect ==
           MEDIA_AUDIO_NO_CODEC);
    assert(media_audio_decide_command(pause, true, true, 0, 0, MEDIA_PLAYER_PLAYING, true).effect ==
           MEDIA_AUDIO_NO_TRACK);
}

static void test_page(void)
{
    assert(MEDIA_PLAYER_STOPPED == 0 && MEDIA_PLAYER_PLAYING == 1 && MEDIA_PLAYER_PAUSED == 2);
    media_audio_info_t info = {.state = MEDIA_PLAYER_PAUSED};
    assert(info.state == MEDIA_PLAYER_PAUSED);
    assert(media_audio_decide_slice(MEDIA_PLAYER_PLAYING, false, true) == MEDIA_AUDIO_SKIP_SLICE);
    assert(media_audio_decide_slice(MEDIA_PLAYER_PLAYING, true, false) == MEDIA_AUDIO_DECODE_SLICE);
    assert(media_audio_decide_slice(MEDIA_PLAYER_PLAYING, false, false) == MEDIA_AUDIO_PAUSE_SLICE);
    assert(media_audio_decide_slice(MEDIA_PLAYER_PAUSED, true, false) == MEDIA_AUDIO_SKIP_SLICE);
    assert(media_audio_decide_slice(MEDIA_PLAYER_STOPPED, false, false) == MEDIA_AUDIO_SKIP_SLICE);
}

int main(void)
{
    test_transport();
    test_selection_and_admission();
    test_page();
    puts("PASS audio policy: page acknowledgement, play/pause, selection, and media availability");
}
