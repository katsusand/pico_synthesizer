#include "synth_patches.h"

#define SUSTAINED(waveform_number)                \
    {                                             \
        .waveform = (waveform_number),            \
        .attack_ms = SYNTH_ADSR_ATTACK_MS,        \
        .decay_ms = SYNTH_ADSR_DECAY_MS,          \
        .sustain_q15 = SYNTH_ADSR_SUSTAIN_Q15,    \
        .release_ms = SYNTH_ADSR_RELEASE_MS,      \
    }

#define PLUCKED(waveform_number)                  \
    {                                             \
        .waveform = (waveform_number),            \
        .attack_ms = 2u,                          \
        .decay_ms = 250u,                         \
        .sustain_q15 = 0u,                        \
        .release_ms = 80u,                        \
    }

static const synth_patch_t patches[SYNTH_PATCH_COUNT] = {
    SUSTAINED(0u), SUSTAINED(1u), SUSTAINED(2u), SUSTAINED(3u),
    SUSTAINED(4u), SUSTAINED(5u), SUSTAINED(6u), SUSTAINED(7u),
    SUSTAINED(8u), SUSTAINED(9u),
    PLUCKED(0u),   PLUCKED(1u),   PLUCKED(2u),   PLUCKED(3u),
    PLUCKED(4u),   PLUCKED(5u),   PLUCKED(6u),   PLUCKED(7u),
    PLUCKED(8u),   PLUCKED(9u),
    // Appended so that the program numbers above never move.
    SUSTAINED(10u), PLUCKED(10u),
};

_Static_assert(SYNTH_WAVEFORM_COUNT == 11u,
               "The patch table lists waveforms 0..9 twice, then wave 10 twice");

const synth_patch_t *synth_patch_get(uint8_t program) {
    return &patches[program < SYNTH_PATCH_COUNT ? program : 0u];
}
