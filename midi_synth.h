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
#include "synth_engine.h"

#define MIDI_CHANNEL_COUNT 16u
#define MIDI_DEFAULT_PITCH_BEND_RANGE_SEMITONES \
    SYNTH_DEFAULT_PITCH_BEND_RANGE_SEMITONES
// GM starts channel volume at 100; this synth starts at 127 so that a sender
// that never sends CC 7 plays at the level the synth had before CC 7 existed.
#define MIDI_DEFAULT_CHANNEL_VOLUME 127u
#define MIDI_DEFAULT_EXPRESSION 127u

typedef struct {
    uint32_t received_bytes;
    uint32_t received_messages;
    // UART input (filled by midi.c)
    uint32_t uart_errors;    // framing, parity, break and FIFO overrun
    uint32_t rx_overflows;   // bytes lost because the ring buffer was full
    uint32_t packets;        // CYD packets accepted
    uint32_t packet_errors;  // CYD packets with a bad SUM, LEN or command
    uint32_t note_on_count;
    uint32_t note_off_count;
    uint32_t pitch_bend_count;
    uint32_t program_change_count;
    uint8_t active_note_count;
} midi_status_t;

typedef struct {
    void *context;
    void (*note_on)(void *context,
                    uint8_t voice_index,
                    uint8_t midi_note,
                    uint8_t velocity,
                    uint8_t pan,
                    const synth_patch_t *patch,
                    uint16_t gain_q15,
                    int16_t pitch_bend,
                    uint8_t bend_range_semitones);
    void (*note_off)(void *context, uint8_t voice_index);
    void (*set_gain)(void *context, uint8_t voice_index, uint16_t gain_q15);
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
    uint8_t channel_program[MIDI_CHANNEL_COUNT];
    uint8_t channel_volume[MIDI_CHANNEL_COUNT];     // CC 7
    uint8_t channel_expression[MIDI_CHANNEL_COUNT]; // CC 11
    uint32_t voice_age;
    midi_status_t status;
} midi_synth_t;

void midi_synth_init(midi_synth_t *synth, const midi_synth_output_t *output);

// Handles one complete channel message. Returns false for messages this
// instrument ignores.
bool midi_synth_dispatch(midi_synth_t *synth, const midi_message_t *message);

// Releases every allocated voice and stops the percussion voices.
void midi_synth_all_notes_off(midi_synth_t *synth);

// all_notes_off(), then every channel setting back to its power-on value.
// The status counters are kept.
void midi_synth_reset(midi_synth_t *synth);

#endif
