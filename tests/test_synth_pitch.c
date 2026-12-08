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
    puts("synth_pitch tests passed");
    return 0;
}
