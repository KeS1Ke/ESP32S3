#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VOICE_MIN_PROBABILITY 0.80f
#define VOICE_COOLDOWN_US 1200000

/* Canonical voice command IDs shared by MultiNet registration, policy and dispatch. */
typedef enum {
    VOICE_CMD_NONE = 0,
    VOICE_CMD_PLAY = 1,
    VOICE_CMD_PAUSE = 2,
    VOICE_CMD_NEXT = 3,
    VOICE_CMD_PREV = 4,
} voice_command_id_t;

typedef struct {
    voice_command_id_t id;
    const char *phrase; /* MultiNet6 Chinese pinyin: space-separated, no tones */
} voice_command_def_t;

extern const voice_command_def_t k_voice_commands[];
extern const size_t k_voice_command_count;

/* Command IDs are shared with MultiNet registration. No toggle command. */
bool voice_candidate_valid(int id, float probability, int64_t now, int64_t last);

#ifdef __cplusplus
}
#endif
