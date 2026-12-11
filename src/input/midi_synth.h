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
// Notes tracked from Note On until their envelope has finished releasing.
// This is more than the real voices; the surplus runs silently.
#define MIDI_SYNTH_LOGICAL_NOTE_COUNT 24u
// CC 80: a channel whose value is at least this lets sound effects take its
// voices.
#define MIDI_YIELD_CC 80u
#define MIDI_YIELD_THRESHOLD 64u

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
    uint8_t active_note_count;   // logical notes with the key down
    uint8_t logical_note_count;  // all logical notes (held and releasing)
    uint8_t stolen_note_count;   // logical notes without a voice (silent)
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
    // Resumes a stolen note from its envelope position (see
    // synth_engine_resume_patch()).
    void (*resume)(void *context,
                   uint8_t voice_index,
                   uint8_t midi_note,
                   uint8_t velocity,
                   uint8_t pan,
                   const synth_patch_t *patch,
                   uint16_t gain_q15,
                   int16_t pitch_bend,
                   uint8_t bend_range_semitones,
                   const synth_adsr_t *envelope_state);
    // Stops a voice at once, without a release.
    void (*voice_cut)(void *context, uint8_t voice_index);
    void (*percussion_trigger)(void *context,
                               percussion_sound_t sound,
                               uint8_t velocity,
                               uint8_t pan);
    void (*percussion_all_off)(void *context);
} midi_synth_output_t;

// A BGM note from Note On until its shadow envelope is idle. The shadow is the
// note's own envelope, advanced by midi_synth_advance(), so it stays in step
// with the real voice (within rounding) and carries on while the note has no
// voice.
typedef struct {
    bool used;
    bool key_down;
    uint8_t channel;
    uint8_t note;
    uint8_t velocity;
    int8_t voice;  // real voice index, or -1 when stolen (silent)
    uint32_t age;
    const synth_patch_t *patch;
    synth_adsr_t envelope;
} midi_synth_note_t;

typedef enum {
    MIDI_VOICE_FREE,
    MIDI_VOICE_NOTE,      // plays logical note `note`
    MIDI_VOICE_RESERVED,  // taken by a sound effect
} midi_voice_owner_t;

typedef struct {
    midi_voice_owner_t owner;
    uint8_t note;  // index into notes[] when owner is MIDI_VOICE_NOTE
} midi_synth_voice_t;

typedef struct {
    midi_synth_output_t output;
    midi_synth_note_t notes[MIDI_SYNTH_LOGICAL_NOTE_COUNT];
    midi_synth_voice_t voices[SYNTH_VOICE_COUNT];
    bool channel_yieldable[MIDI_CHANNEL_COUNT];     // CC 80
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

// Advances the shadow envelope of every logical note by `frames` rendered
// sample frames (the device passes the frames rendered since the last call).
// Then removes the notes whose release has finished (their voices become
// free) and resumes the best silent notes that are still audible on free
// voices, with a short fade-in and from the envelope's current position.
void midi_synth_advance(midi_synth_t *synth, uint32_t frames);

// Takes a voice for a sound effect: a free voice first, else the voice of the
// lowest-priority note on a yieldable channel (CC 80), which keeps running
// silently and may be resumed later. A voice taken from a sounding note is
// cut at once. Voices of other channels and reserved voices are never taken.
// Returns the voice index, or -1 if none can be taken. The caller owns the
// voice until midi_synth_release_voice() and starts its sound with its own
// voice commands.
int midi_synth_reserve_voice(midi_synth_t *synth);

// Gives a reserved voice back. The best waiting silent note is resumed on it
// immediately (not at the next advance). Ignored if the voice is not
// reserved.
void midi_synth_release_voice(midi_synth_t *synth, uint8_t voice);

// Releases every logical note (the voices are free at once) and stops the
// percussion voices. Reserved voices are left to their owner.
void midi_synth_all_notes_off(midi_synth_t *synth);

// all_notes_off(), then every channel setting back to its power-on value.
// The status counters are kept; reserved voices stay reserved.
void midi_synth_reset(midi_synth_t *synth);

#endif
