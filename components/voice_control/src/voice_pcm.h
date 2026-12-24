#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VOICE_FIR_TAPS 63
#define VOICE_PCM_RING 64
typedef struct {
    /* Mirrored power-of-two ring eliminates modulo/branching in FIR inner loop. */
    float history[VOICE_PCM_RING * 2];
    unsigned position;
    unsigned phase;
} voice_pcm_t;
/* One MIC1/left sample at 44100 Hz; true yields one filtered 16000 Hz sample. */
bool voice_pcm_push(voice_pcm_t *s, int16_t sample, int16_t *out);

#ifdef __cplusplus
}
#endif
