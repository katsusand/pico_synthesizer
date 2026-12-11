#ifndef SYNTH_PITCH_H
#define SYNTH_PITCH_H

#include <stdint.h>

#define SYNTH_MIDI_NOTE_COUNT 128u
#define SYNTH_MIDI_PITCH_BEND_CENTER 0
#define SYNTH_MIDI_PITCH_BEND_MIN    (-8192)
#define SYNTH_MIDI_PITCH_BEND_MAX    8191

uint32_t synth_midi_note_to_phase_increment(uint8_t midi_note);
uint32_t synth_midi_note_to_phase_increment_bent(uint8_t midi_note,
                                                 int16_t pitch_bend,
                                                 uint8_t bend_range_semitones);

// Phase increment for a pitch in 1/256 semitone (MIDI note x 256), linearly
// interpolated in frequency between the note table entries. Clamped to notes
// 0..127. Used by sound effects.
uint32_t synth_pitch_q8_to_phase_increment(int32_t pitch_q8);

#endif
