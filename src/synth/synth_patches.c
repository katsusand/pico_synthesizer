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

static const synth_patch_t patches[] = {
    SUSTAINED(0u), SUSTAINED(1u), SUSTAINED(2u), SUSTAINED(3u),
    SUSTAINED(4u), SUSTAINED(5u), SUSTAINED(6u), SUSTAINED(7u),
    SUSTAINED(8u), SUSTAINED(9u),
    PLUCKED(0u),   PLUCKED(1u),   PLUCKED(2u),   PLUCKED(3u),
    PLUCKED(4u),   PLUCKED(5u),   PLUCKED(6u),   PLUCKED(7u),
    PLUCKED(8u),   PLUCKED(9u),
    // Appended so that the program numbers above never move.
    SUSTAINED(10u), PLUCKED(10u),
    // One sustained and one plucked Program per generated wavetable, in
    // waveform order (waveform 11 first).
    SUSTAINED(11u), PLUCKED(11u),
    SUSTAINED(12u), PLUCKED(12u),
    SUSTAINED(13u), PLUCKED(13u),
    SUSTAINED(14u), PLUCKED(14u),
    SUSTAINED(15u), PLUCKED(15u),
};

// Adding a table to the generator spec without appending its two Programs here
// fails the build (see docs/wavetables.md).
_Static_assert(sizeof(patches) / sizeof(patches[0]) == SYNTH_PATCH_COUNT,
               "Append a sustained and a plucked Program per new waveform");

const synth_patch_t *synth_patch_get(uint8_t program) {
    return &patches[program < SYNTH_PATCH_COUNT ? program : 0u];
}
