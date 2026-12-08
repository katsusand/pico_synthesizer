#ifndef MIDI_SYNTH_H
#define MIDI_SYNTH_H

// Hardware-independent MIDI handling: turns channel messages into voice
// commands (voice allocation, per-channel pitch bend, drums on channel 10).
// Plain C with no Pico SDK headers so that it runs in host tests.
//
// The voice commands go through midi_synth_output_t, so the same code drives
// the locked audio_i2s API on the device and synth_engine (or a recorder)
// directly in tests.

#include <stdbool.h>
#include <stdint.h>

#include "midi_parser.h"
#include "percussion_samples.h"
#include "synth_config.h"

#define MIDI_CHANNEL_COUNT 16u
#define MIDI_DEFAULT_PITCH_BEND_RANGE_SEMITONES \
    SYNTH_DEFAULT_PITCH_BEND_RANGE_SEMITONES

typedef struct {
    uint32_t received_bytes;
    uint32_t received_messages;
    uint32_t note_on_count;
    uint32_t note_off_count;
    uint32_t pitch_bend_count;
    uint8_t active_note_count;
} midi_status_t;

typedef struct {
    void *context;
    void (*note_on)(void *context,
                    uint8_t voice_index,
                    uint8_t midi_note,
                    uint8_t velocity,
                    uint8_t pan,
                    uint8_t waveform,
                    int16_t pitch_bend,
                    uint8_t bend_range_semitones);
    void (*note_off)(void *context, uint8_t voice_index);
    void (*set_pitch_bend)(void *context,
                           uint8_t voice_index,
                           int16_t pitch_bend,
                           uint8_t bend_range_semitones);
    void (*percussion_trigger)(void *context,
                               percussion_sound_t sound,
                               uint8_t velocity,
                               uint8_t pan);
    void (*percussion_all_off)(void *context);
} midi_synth_output_t;

typedef struct {
    bool allocated;
    bool key_down;
    uint8_t channel;
    uint8_t note;
    uint32_t age;
} midi_synth_voice_t;

typedef struct {
    midi_synth_output_t output;
    midi_synth_voice_t voices[SYNTH_VOICE_COUNT];
    int16_t channel_pitch_bend[MIDI_CHANNEL_COUNT];
    uint8_t channel_pitch_bend_range[MIDI_CHANNEL_COUNT];
    uint32_t voice_age;
    midi_status_t status;
} midi_synth_t;

void midi_synth_init(midi_synth_t *synth, const midi_synth_output_t *output);

// Handles one complete channel message. Returns false for messages this
// instrument ignores.
bool midi_synth_dispatch(midi_synth_t *synth, const midi_message_t *message);

// Releases every allocated voice and stops the percussion voices.
void midi_synth_all_notes_off(midi_synth_t *synth);

#endif
