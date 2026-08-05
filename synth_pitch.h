#ifndef SYNTH_PITCH_H
#define SYNTH_PITCH_H

#include <stdint.h>

#define SYNTH_MIDI_NOTE_COUNT 128u

uint32_t synth_midi_note_to_phase_increment(uint8_t midi_note);

#endif
