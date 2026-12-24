#include "voice_policy.h"

const voice_command_def_t k_voice_commands[] = {
    {VOICE_CMD_PLAY, "bo fang"},
    {VOICE_CMD_PAUSE, "zan ting"},
    {VOICE_CMD_NEXT, "xia yi shou"},
    {VOICE_CMD_PREV, "shang yi shou"},
};
const size_t k_voice_command_count = sizeof(k_voice_commands) / sizeof(k_voice_commands[0]);

bool voice_candidate_valid(int id, float probability, int64_t now, int64_t last)
{
    bool known = false;
    for (size_t i = 0; i < k_voice_command_count; ++i) {
        if (id == (int)k_voice_commands[i].id) {
            known = true;
            break;
        }
    }
    return known && probability >= VOICE_MIN_PROBABILITY &&
           probability <= 1.0f && now >= 0 &&
           (last < 0 || (now >= last && now - last >= VOICE_COOLDOWN_US));
}
