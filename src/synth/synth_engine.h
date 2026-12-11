#ifndef SYNTH_ENGINE_H
#define SYNTH_ENGINE_H

// Hardware-independent synthesizer core: voices, percussion voices and the
// stereo mixer. Plain C with no Pico SDK headers so that it runs in host tests
// (and later in other simulators).
//
// Not thread-safe. On the device audio_i2s.c renders from the DMA interrupt
// and wraps every other call in save_and_disable_interrupts().

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "percussion_samples.h"
#include "synth_adsr.h"
#include "synth_config.h"

// A sound for one voice: waveform and ADSR. MIDI programs map to patches
// (synth_patches.h).
typedef struct {
    uint8_t waveform;
    uint16_t attack_ms;
    uint16_t decay_ms;
    uint16_t sustain_q15;
    uint16_t release_ms;
} synth_patch_t;

typedef struct {
    uint32_t phase;
    uint32_t phase_increment;
    synth_adsr_t envelope;
    uint16_t velocity_gain_q15;
    uint16_t pan_left_gain_q15;
    uint16_t pan_right_gain_q15;
    uint8_t note;
    uint8_t waveform;
    int16_t pitch_bend;
    uint8_t bend_range_semitones;
    uint32_t noise_state;  // white noise (xorshift)
    uint16_t lfsr_state;   // PSG noise (15-bit LFSR)
    uint8_t velocity;
    uint16_t gain_q15;     // channel volume x expression (MIDI)
    uint8_t fade_remaining; // frames left of the resume fade-in (0 = none)
    bool note_off_pending;
    bool active;
} synth_voice_t;

typedef struct {
    ima_adpcm_decoder_t decoder;
    int16_t current_sample;
    int16_t next_sample;
    uint32_t age;
    uint16_t velocity_gain_q15;
    uint16_t pan_left_gain_q15;
    uint16_t pan_right_gain_q15;
    uint8_t subframe;
    bool has_next_sample;
    bool active;
} synth_percussion_voice_t;

typedef struct {
    synth_voice_t voices[SYNTH_VOICE_COUNT];
    synth_percussion_voice_t percussion[SYNTH_PERCUSSION_VOICE_COUNT];
    uint32_t percussion_age;
    uint32_t clipped_frame_count;
} synth_engine_t;

void synth_engine_init(synth_engine_t *engine);

// Starts or retriggers a voice with a patch, a gain (Q1.15, 32767 = unity)
// and an initial pitch bend, for MIDI. A Note On always strikes the note
// again (attack from the current level), even right after a Note Off of the
// same note: MIDI senders re-strike a note with Note Off + Note On.
void synth_engine_note_on_patch(synth_engine_t *engine,
                                uint8_t voice_index,
                                uint8_t midi_note,
                                uint8_t velocity,
                                uint8_t pan,
                                const synth_patch_t *patch,
                                uint16_t gain_q15,
                                int16_t pitch_bend,
                                uint8_t bend_range_semitones);

// Starts a voice that was stolen and kept running silently: the envelope
// continues from *envelope_state (stage, level and release step; never idle)
// instead of attacking, and the output fades in over SYNTH_RESUME_FADE_FRAMES
// frames to avoid a click. The oscillator phase starts from zero.
void synth_engine_resume_patch(synth_engine_t *engine,
                               uint8_t voice_index,
                               uint8_t midi_note,
                               uint8_t velocity,
                               uint8_t pan,
                               const synth_patch_t *patch,
                               uint16_t gain_q15,
                               int16_t pitch_bend,
                               uint8_t bend_range_semitones,
                               const synth_adsr_t *envelope_state);

// Stops a voice at once, without a release (a sound effect takes the voice
// next). Clicks if the voice is loud; use synth_engine_note_off() otherwise.
void synth_engine_voice_cut(synth_engine_t *engine, uint8_t voice_index);

// Changes the gain of a sounding voice (MIDI channel volume / expression).
void synth_engine_set_voice_gain(synth_engine_t *engine,
                                 uint8_t voice_index,
                                 uint16_t gain_q15);

// Releases at the next rendered frame (see note_on for legato).
void synth_engine_note_off(synth_engine_t *engine, uint8_t voice_index);

void synth_engine_set_pitch_bend(synth_engine_t *engine,
                                 uint8_t voice_index,
                                 int16_t pitch_bend,
                                 uint8_t bend_range_semitones);

// Releases every voice now and stops every percussion voice.
void synth_engine_all_notes_off(synth_engine_t *engine);

void synth_engine_percussion_trigger(synth_engine_t *engine,
                                     percussion_sound_t sound,
                                     uint8_t velocity,
                                     uint8_t pan);
void synth_engine_percussion_all_off(synth_engine_t *engine);

// Renders frame_count stereo frames. Each frame is the left sample in bits
// 31..16 and the right sample in bits 15..0 (signed 16-bit), as the I2S PIO
// program expects.
void synth_engine_render(synth_engine_t *engine,
                         uint32_t *frames,
                         size_t frame_count);

uint8_t synth_engine_active_voice_count(const synth_engine_t *engine);
uint8_t synth_engine_active_percussion_count(const synth_engine_t *engine);

#endif
