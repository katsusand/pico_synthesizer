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

#include "pcm_samples.h"
#include "synth_adsr.h"
#include "synth_config.h"
#include "synth_se.h"

// A sound for one voice: waveform and ADSR. MIDI programs map to patches
// (synth_patches.h).
typedef struct {
    uint8_t waveform;
    uint16_t attack_ms;
    uint16_t decay_ms;
    uint16_t sustain_q15;
    uint16_t release_ms;
} synth_patch_t;

typedef enum {
    SYNTH_SE_ENV_ATTACK,
    SYNTH_SE_ENV_HOLD,
    SYNTH_SE_ENV_DECAY,
    SYNTH_SE_ENV_DONE,
} synth_se_env_stage_t;

// State of a sound effect layer on a voice. The modulators advance every
// SYNTH_CONTROL_FRAMES frames (a "control step"); the envelope advances per
// frame. Fixed-point units are documented in docs/game-sound.md section 5.
typedef struct {
    // Copied from the layer at start
    int32_t base_pitch_q8;      // pitch + offset, 1/256 semitone
    int16_t slide_start;        // 1/256 semitone per ms
    int8_t slide_accel;
    int8_t arp_step;
    int8_t duty_sweep;
    int8_t lpf_sweep;
    uint8_t vib_depth;
    uint32_t vib_phase_step;    // LFO phase added per control step
    uint16_t arp_steps;         // control steps until the arpeggio jump (0 = off)
    uint16_t repeat_steps;      // control steps between resets (0 = off)
    // Modulator state
    int32_t pitch_q8;
    int32_t slide;              // 1/256 semitone per ms, widened
    int32_t arp_offset_q8;
    uint32_t vib_phase;
    uint16_t step_count;        // control steps since start or the last repeat
    uint16_t repeat_count;
    uint8_t duty;
    uint8_t lpf_index;
    bool lpf_on;
    uint16_t lpf_k_q15;
    int32_t lpf_y;
    // Envelope (attack - hold - decay)
    synth_se_env_stage_t env_stage;
    uint32_t attack_frames;     // stage lengths in frames
    uint32_t hold_frames;
    uint32_t decay_frames;
    uint32_t attack_step_q16_16; // level added per frame (computed at start,
    uint32_t decay_step_q16_16;  // so that the render path has no division)
    uint32_t punch_step_q16_16;  // punch removed per frame of the hold
    uint32_t env_left;          // frames left in the stage
    uint32_t level_q16_16;
    uint32_t env_step_q16_16;   // step of the current stage (attack or decay)
    uint32_t punch_q16_16;      // extra level during hold, falls to 0
} synth_se_voice_t;

typedef struct {
    uint32_t phase;
    uint32_t phase_increment;
    synth_adsr_t envelope;
    uint16_t velocity_gain_q15;
    uint16_t pan_left_gain_q15;
    uint16_t pan_right_gain_q15;
    uint8_t note;
    uint8_t waveform;
    const int16_t *table;  // wavetable of a TABLE waveform (else NULL)
    int16_t pitch_bend;
    uint8_t bend_range_semitones;
    uint32_t noise_state;  // white noise (xorshift)
    uint16_t lfsr_state;   // PSG noise (15-bit LFSR)
    uint8_t velocity;
    uint16_t gain_q15;     // channel volume x expression (MIDI)
    uint8_t fade_remaining; // frames left of the resume fade-in (0 = none)
    uint16_t duty_high_length; // wave 10: wavetable entries at the high level
    bool se;               // sound effect voice (own AHD envelope)
    synth_se_voice_t se_state;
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
    uint32_t clipped_frame_count; // frames that reached the final safety clamp
    uint32_t limited_block_count; // blocks the limiter played with gain < 1
    uint16_t limiter_gain_q15;    // current limiter gain (32768 = unity)
    uint32_t control_counter; // frames since the last control step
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

// Starts a sound effect layer on a voice (replacing whatever it played). The
// voice uses the layer's own attack-hold-decay envelope instead of ADSR, is
// not touched by Note Off, and becomes inactive when the envelope has ended.
// pitch_offset_q8 is added to layer->pitch (1/256 semitone); gain_q15 is the
// final volume (header x layer x velocity x channel, Q1.15); pan is 0..127.
// The layer is copied, so the caller may change its definition afterwards.
void synth_engine_se_start(synth_engine_t *engine,
                           uint8_t voice_index,
                           const synth_se_layer_t *layer,
                           int16_t pitch_offset_q8,
                           uint16_t gain_q15,
                           uint8_t pan);

// True while the voice sounds (a finished sound effect voice is inactive).
bool synth_engine_voice_active(const synth_engine_t *engine,
                               uint8_t voice_index);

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

// Plays sample pcm_id on a drum voice (0..SYNTH_DRUM_VOICE_COUNT-1); the
// oldest drum voice is stolen when all are busy. Never touches the sound
// effect PCM voice. Ignored for velocity 0 or an unknown pcm_id.
void synth_engine_percussion_trigger(synth_engine_t *engine,
                                     uint8_t pcm_id,
                                     uint8_t velocity,
                                     uint8_t pan);
// Stops the drum voices (the sound effect PCM voice is left to its owner).
void synth_engine_percussion_all_off(synth_engine_t *engine);

// Sound effect PCM: plays sample pcm_id on the dedicated voice, restarting it
// if it is busy. gain_q15 is the final volume (Q1.15, unity = 32767). Ignored
// for an unknown pcm_id.
void synth_engine_pcm_se_start(synth_engine_t *engine,
                               uint8_t pcm_id,
                               uint16_t gain_q15,
                               uint8_t pan);
void synth_engine_pcm_se_stop(synth_engine_t *engine);
// True while the sound effect PCM voice sounds.
bool synth_engine_pcm_se_active(const synth_engine_t *engine);

// Renders frame_count stereo frames. Each frame is the left sample in bits
// 31..16 and the right sample in bits 15..0 (signed 16-bit), as the I2S PIO
// program expects.
void synth_engine_render(synth_engine_t *engine,
                         uint32_t *frames,
                         size_t frame_count);

uint8_t synth_engine_active_voice_count(const synth_engine_t *engine);
uint8_t synth_engine_active_percussion_count(const synth_engine_t *engine);

#endif
