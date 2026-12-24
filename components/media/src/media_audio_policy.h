#pragma once
#include "media.h"
#include "media_command_queue.h"

typedef enum {
    MEDIA_AUDIO_KEEP,
    MEDIA_AUDIO_NO_CARD,
    MEDIA_AUDIO_NO_CODEC,
    MEDIA_AUDIO_NO_TRACK,
    MEDIA_AUDIO_SELECT,
    MEDIA_AUDIO_START,
    MEDIA_AUDIO_STOP_FEEDING,
} media_audio_effect_t;

typedef enum {
    MEDIA_AUDIO_PAGE_KEEP,
    MEDIA_AUDIO_PAGE_REQUEST,
    MEDIA_AUDIO_PAGE_DISMISS,
} media_audio_page_effect_t;

typedef struct {
    media_audio_effect_t effect;
    media_audio_page_effect_t page;
    int track;
} media_audio_decision_t;

typedef enum {
    MEDIA_AUDIO_SKIP_SLICE,
    MEDIA_AUDIO_PAUSE_SLICE,
    MEDIA_AUDIO_DECODE_SLICE,
} media_audio_slice_t;

media_audio_decision_t media_audio_decide_command(media_command_kind_t command, bool sd_ready,
                                                  bool codec_ready, int tracks, int index,
                                                  media_player_state_t state, bool visible);
media_audio_slice_t media_audio_decide_slice(media_player_state_t state, bool visible, bool page_requested);
media_player_state_t media_audio_selected_state(media_player_state_t previous, bool track_open);
