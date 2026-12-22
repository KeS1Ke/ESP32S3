#include "voice_pcm.h"
/* 63-tap Hamming-windowed sinc, cutoff 6500 Hz, Fs=44100 Hz, normalized DC.
   Filter before downsampling, then interpolate at exact 441:160 time steps.
   State survives I2S read boundaries and is zeroed for each listening session. */
static const float fir[VOICE_FIR_TAPS] = {
    -0.0003454667f, 0.0004120184f, 0.0009689392f, 0.0008218643f, -0.0001766213f,
    -0.0014654534f, -0.0018952536f, -0.0005893409f, 0.0019654829f, 0.0037312021f,
    0.0025305291f, -0.0017266318f, -0.0060464182f, -0.0061532824f, -0.0003132908f,
    0.0079825131f, 0.0115821446f, 0.0053785806f, -0.0080635720f, -0.0184142151f,
    -0.0148230343f, 0.0040628194f, 0.0257348104f, 0.0307394609f, 0.0080019451f,
    -0.0323049936f, -0.0597181038f, -0.0408318248f, 0.0368719313f, 0.1512961295f,
    0.2535501784f, 0.2944739069f, 0.2535501784f, 0.1512961295f, 0.0368719313f,
    -0.0408318248f, -0.0597181038f, -0.0323049936f, 0.0080019451f, 0.0307394609f,
    0.0257348104f, 0.0040628194f, -0.0148230343f, -0.0184142151f, -0.0080635720f,
    0.0053785806f, 0.0115821446f, 0.0079825131f, -0.0003132908f, -0.0061532824f,
    -0.0060464182f, -0.0017266318f, 0.0025305291f, 0.0037312021f, 0.0019654829f,
    -0.0005893409f, -0.0018952536f, -0.0014654534f, -0.0001766213f, 0.0008218643f,
    0.0009689392f, 0.0004120184f, -0.0003454667f
};
static inline float fir_eval(const float *h)
{
    /* Symmetric 63-tap FIR: fold pairs around tap 31 (32 multiplies, branch-free). */
    const unsigned half = VOICE_FIR_TAPS / 2;
    float sum = h[-(int)half] * fir[half];
    for (unsigned i = 0; i < half; ++i) {
        sum += (h[-(int)i] + h[-(int)(VOICE_FIR_TAPS - 1U - i)]) * fir[i];
    }
    return sum;
}

bool voice_pcm_push(voice_pcm_t *s, int16_t sample, int16_t *out)
{
    const unsigned pos = s->position;
    const float f = (float)sample;
    s->history[pos] = f;
    s->history[pos + VOICE_PCM_RING] = f;
    s->position = (pos + 1U) & (VOICE_PCM_RING - 1U);
    s->phase += 160U;
    if (s->phase < 441U) return false;
    s->phase -= 441U;
    const unsigned prev_pos = (pos - 1U) & (VOICE_PCM_RING - 1U);
    const float prev = fir_eval(&s->history[prev_pos + VOICE_PCM_RING]);
    const float curr = fir_eval(&s->history[pos + VOICE_PCM_RING]);
    const float fraction = (160.0f - (float)s->phase) * (1.0f / 160.0f);
    float value = prev + (curr - prev) * fraction;
    if (value > 32767.0f) value = 32767.0f;
    if (value < -32768.0f) value = -32768.0f;
    *out = (int16_t)value;
    return true;
}
