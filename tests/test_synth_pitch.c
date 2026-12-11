#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#include "synth_pitch.h"

int main(void) {
    const uint32_t a4 = synth_midi_note_to_phase_increment(69u);
    assert(a4 == 59055800u);
    assert(synth_midi_note_to_phase_increment_bent(69u, 0, 2u) == a4);
    assert(synth_midi_note_to_phase_increment_bent(69u, -8192, 2u) < a4);
    assert(synth_midi_note_to_phase_increment_bent(69u, 8191, 2u) > a4);
    assert(synth_midi_note_to_phase_increment_bent(0u, -8192, 2u) ==
           synth_midi_note_to_phase_increment(0u));
    assert(synth_midi_note_to_phase_increment_bent(127u, 8191, 2u) ==
           synth_midi_note_to_phase_increment(127u));

    // Pitch in 1/256 semitone: exact at whole notes, interpolated between,
    // clamped to notes 0..127.
    for (uint32_t note = 0u; note < 128u; ++note) {
        assert(synth_pitch_q8_to_phase_increment((int32_t)(note * 256u)) ==
               synth_midi_note_to_phase_increment((uint8_t)note));
    }
    const uint32_t c4 = synth_midi_note_to_phase_increment(60u);
    const uint32_t c4s = synth_midi_note_to_phase_increment(61u);
    const uint32_t half = synth_pitch_q8_to_phase_increment(60 * 256 + 128);
    assert(half > c4 && half < c4s);
    assert(half == c4 + (c4s - c4) / 2u || half + 1u == c4 + (c4s - c4) / 2u);
    assert(synth_pitch_q8_to_phase_increment(-1000) ==
           synth_midi_note_to_phase_increment(0u));
    assert(synth_pitch_q8_to_phase_increment(200 * 256) ==
           synth_midi_note_to_phase_increment(127u));
    assert(synth_pitch_q8_to_phase_increment(127 * 256 + 255) ==
           synth_midi_note_to_phase_increment(127u));
    puts("synth_pitch tests passed");
    return 0;
}
