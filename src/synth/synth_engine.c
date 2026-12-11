#include "synth_engine.h"

#include <assert.h>

#include "synth_lpf.h"
#include "synth_pitch.h"
#include "waveforms.h"

static_assert(SYNTH_WAVETABLE_SIZE == 1024u,
              "The initial renderer requires a 1024-sample wavetable");
static_assert(SYNTH_DRUM_VOICE_COUNT + 1u == SYNTH_PERCUSSION_VOICE_COUNT &&
                  SYNTH_PCM_SE_VOICE == SYNTH_DRUM_VOICE_COUNT,
              "7 drum voices plus 1 dedicated sound effect PCM voice");
static_assert(SYNTH_SAMPLE_RATE_HZ == PCM_SAMPLE_RATE_HZ * 2u,
              "The percussion renderer expects a 2x 16 kHz to 32 kHz rate");

// Wave 10 at the default duty, in wavetable entries.
#define SYNTH_VARIABLE_PULSE_DEFAULT_HIGH_LENGTH \
    (SYNTH_VARIABLE_PULSE_DEFAULT_DUTY * (SYNTH_WAVETABLE_SIZE / 256u))

static_assert(SYNTH_MASTER_GAIN_Q15 <= 32768u,
              "The master gain only attenuates (Q1.15, at most 1.0)");

#define SYNTH_LIMITER_UNITY_Q15 32768u
// The mix times 8 (16-bit scale) and the master gain stay within int32: the
// mixer's largest sum is far below 2^15 before the scale, 2^18 after it.
#define SYNTH_MIX_SCALE_SHIFT 12u // x8 with the master gain's Q15 (2^15 / 2^12)

static uint32_t integer_sqrt_u64(uint64_t value) {
    uint64_t result = 0u;
    uint64_t bit = UINT64_C(1) << 62;
    while (bit > value) {
        bit >>= 2;
    }
    while (bit != 0u) {
        if (value >= result + bit) {
            value -= result + bit;
            result = (result >> 1) + bit;
        } else {
            result >>= 1;
        }
        bit >>= 2;
    }
    return (uint32_t)result;
}

static uint16_t pan_gain_q15(uint8_t amount) {
    const uint64_t numerator =
        (uint64_t)amount * SYNTH_ADSR_LEVEL_MAX_Q15 *
        SYNTH_ADSR_LEVEL_MAX_Q15;
    return (uint16_t)integer_sqrt_u64((numerator + 63u) / 127u);
}

static uint16_t velocity_gain_q15(uint8_t velocity) {
    return (uint16_t)(((uint32_t)velocity * SYNTH_ADSR_LEVEL_MAX_Q15 + 63u) /
                      127u);
}

// Velocity gain scaled by the channel gain. Unity gain leaves the velocity
// gain exactly as it was (so default MIDI levels are unchanged).
static uint16_t voice_gain_q15(uint8_t velocity, uint16_t gain_q15) {
    const uint32_t velocity_gain = velocity_gain_q15(velocity);
    if (gain_q15 >= SYNTH_ADSR_LEVEL_MAX_Q15) {
        return (uint16_t)velocity_gain;
    }
    return (uint16_t)((velocity_gain * gain_q15 + 16384u) >> 15);
}

static void envelope_init(synth_adsr_t *envelope) {
    synth_adsr_init(envelope,
                    SYNTH_SAMPLE_RATE_HZ,
                    SYNTH_ADSR_ATTACK_MS,
                    SYNTH_ADSR_DECAY_MS,
                    SYNTH_ADSR_SUSTAIN_Q15,
                    SYNTH_ADSR_RELEASE_MS);
}

// Loads the patch's ADSR times. keep_state keeps the current level and stage
// (a retrigger of a sounding voice continues from where it is).
static void envelope_configure(synth_adsr_t *envelope,
                               const synth_patch_t *patch,
                               bool keep_state) {
    const uint32_t level = envelope->level_q16_16;
    const synth_adsr_stage_t stage = envelope->stage;
    const uint32_t release_step = envelope->release_step_q16_16;
    synth_adsr_init(envelope,
                    SYNTH_SAMPLE_RATE_HZ,
                    patch->attack_ms,
                    patch->decay_ms,
                    patch->sustain_q15,
                    patch->release_ms);
    if (keep_state) {
        envelope->level_q16_16 = level;
        envelope->stage = stage;
        envelope->release_step_q16_16 = release_step;
    }
}

static int16_t render_white_noise_sample(synth_voice_t *voice) {
    uint32_t state = voice->noise_state;
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    voice->noise_state = state;
    return (int16_t)((state >> 20) & 0x0fffu) - 2048;
}

// PSG-style noise: a 15-bit LFSR clocked at 16x the note frequency. The
// phase accumulator counts clocks: each 2^28 step of the 32-bit phase is one.
// Long mode feeds back bit 0 ^ bit 1 (period 32767, hiss); short mode feeds
// back bit 0 ^ bit 6 (a short loop with a metallic, pitched tone).
static int16_t render_psg_noise_sample(synth_voice_t *voice, bool short_mode) {
    const uint32_t old_phase = voice->phase;
    const uint32_t clocks =
        (uint32_t)(((uint64_t)old_phase + voice->phase_increment) >> 28) -
        (old_phase >> 28);
    voice->phase = old_phase + voice->phase_increment;

    uint32_t state = voice->lfsr_state;
    const unsigned tap = short_mode ? 6u : 1u;
    for (uint32_t i = 0u; i < clocks; ++i) {
        const uint32_t feedback = (state ^ (state >> tap)) & 1u;
        state = (state >> 1) | (feedback << 14);
    }
    voice->lfsr_state = (uint16_t)state;
    return (state & 1u) != 0u ? (int16_t)SYNTH_PULSE_PEAK_LEVEL
                              : (int16_t)-(int16_t)SYNTH_PULSE_PEAK_LEVEL;
}

// Resolves a waveform number (invalid -> 0) to the voice's waveform and, for a
// table waveform, its table pointer, so that the render loop does not look it
// up per sample.
static void voice_set_waveform(synth_voice_t *voice, uint8_t waveform) {
    const synth_waveform_t *entry = synth_waveform_get(waveform);
    voice->waveform = waveform < SYNTH_WAVEFORM_COUNT ? waveform : 0u;
    voice->table = entry->table;
}

static int16_t render_voice_sample(synth_voice_t *voice) {
    if (voice->waveform == SYNTH_WAVEFORM_WHITE_NOISE) {
        return render_white_noise_sample(voice);
    }
    if (voice->waveform == SYNTH_WAVEFORM_PSG_NOISE) {
        return render_psg_noise_sample(voice, false);
    }
    if (voice->waveform == SYNTH_WAVEFORM_PSG_NOISE_SHORT) {
        return render_psg_noise_sample(voice, true);
    }

    const uint32_t index = voice->phase >> SYNTH_PHASE_FRACTION_BITS;
    const uint32_t next_index = (index + 1u) & SYNTH_WAVETABLE_INDEX_MASK;

    // Use the upper 15 fractional bits for Q1.15 interpolation. The wavetable
    // remains 12-bit, and the intermediate product fits comfortably in int32_t.
    const uint32_t fraction =
        (voice->phase >> (SYNTH_PHASE_FRACTION_BITS - 15u)) & 0x7fffu;
    int32_t sample0;
    int32_t next_sample;
    if (voice->table != NULL) {
        sample0 = voice->table[index];
        next_sample = voice->table[next_index];
    } else {
        // Variable pulse (the only computed waveform left here). Linear
        // interpolation limits each edge to one output sample.
        const int32_t peak = (int32_t)SYNTH_PULSE_PEAK_LEVEL;
        sample0 = index < voice->duty_high_length ? peak : -peak;
        next_sample = next_index < voice->duty_high_length ? peak : -peak;
    }
    const int32_t delta = next_sample - sample0;
    const int32_t interpolated = sample0 + ((delta * (int32_t)fraction) >> 15);

    voice->phase += voice->phase_increment;
    return (int16_t)interpolated;
}

static int16_t render_percussion_sample(synth_percussion_voice_t *voice) {
    const int32_t current = voice->current_sample;
    const int32_t next = voice->next_sample;
    const int16_t output = voice->subframe == 0u || !voice->has_next_sample
                               ? (int16_t)current
                               : (int16_t)((current + next) / 2);

    if (voice->subframe == 0u) {
        voice->subframe = 1u;
        return output;
    }

    voice->subframe = 0u;
    if (!voice->has_next_sample) {
        voice->active = false;
        return output;
    }

    voice->current_sample = voice->next_sample;
    voice->has_next_sample = ima_adpcm_decoder_next(&voice->decoder,
                                                    &voice->next_sample);
    return output;
}

static void voice_set_pitch_bend(synth_voice_t *voice,
                                 int16_t pitch_bend,
                                 uint8_t bend_range_semitones) {
    voice->pitch_bend = pitch_bend;
    voice->bend_range_semitones = bend_range_semitones;
    voice->phase_increment = synth_midi_note_to_phase_increment_bent(
        voice->note, pitch_bend, bend_range_semitones);
}

static void voice_note_on(synth_voice_t *voice,
                          uint8_t midi_note,
                          uint8_t velocity,
                          uint8_t pan,
                          const synth_patch_t *patch,
                          uint16_t gain_q15) {
    const uint8_t waveform = patch->waveform;
    const bool was_active =
        voice->active && voice->envelope.stage != SYNTH_ADSR_IDLE;
    voice->note_off_pending = false;
    voice->fade_remaining = 0u;
    voice->se = false;
    voice->duty_high_length = SYNTH_VARIABLE_PULSE_DEFAULT_HIGH_LENGTH;
    if (!was_active) {
        voice->phase = 0u;
        voice->lfsr_state = 1u;
    }
    envelope_configure(&voice->envelope, patch, was_active);

    voice->velocity = velocity;
    voice->gain_q15 = gain_q15;
    voice->velocity_gain_q15 = voice_gain_q15(velocity, gain_q15);
    voice->pan_left_gain_q15 = pan_gain_q15(127u - pan);
    voice->pan_right_gain_q15 = pan_gain_q15(pan);
    voice->note = midi_note;
    voice_set_waveform(voice, waveform);
    voice_set_pitch_bend(voice,
                         SYNTH_MIDI_PITCH_BEND_CENTER,
                         SYNTH_DEFAULT_PITCH_BEND_RANGE_SEMITONES);

    // A retrigger of a sounding voice keeps its envelope level and phase, so
    // it does not click; gate_on() starts a new attack from there.
    synth_adsr_gate_on(&voice->envelope);
    voice->active = true;
}

static void voice_apply_note_off(synth_voice_t *voice) {
    if (!voice->active) {
        return;
    }
    synth_adsr_gate_off(&voice->envelope);
    if (voice->envelope.stage == SYNTH_ADSR_IDLE) {
        voice->active = false;
    }
}

// --- Sound effect voices ------------------------------------------------------

// Vibrato LFO phase per control step for vib_rate = 1 (0.25 Hz):
// 2^32 * 0.25 Hz * 2 ms = 2^32 / 2000 = 2147483.6.
#define SE_LFO_PHASE_PER_RATE_UNIT 2147484u
#define SE_ATTACK_FRAMES_PER_UNIT  (SYNTH_SAMPLE_RATE_HZ / 1000u)      // 1 ms
#define SE_HOLD_FRAMES_PER_UNIT    (SYNTH_SAMPLE_RATE_HZ * 4u / 1000u) // 4 ms
#define SE_DECAY_FRAMES_PER_UNIT   (SYNTH_SAMPLE_RATE_HZ * 8u / 1000u) // 8 ms
// Arpeggio and repeat units are 4 ms, in control steps.
#define SE_STEPS_PER_4MS           (4u / SYNTH_CONTROL_PERIOD_MS)

static_assert(SYNTH_CONTROL_PERIOD_MS * SYNTH_SAMPLE_RATE_HZ / 1000u ==
                  SYNTH_CONTROL_FRAMES,
              "SYNTH_CONTROL_FRAMES must last SYNTH_CONTROL_PERIOD_MS");
static_assert(4u % SYNTH_CONTROL_PERIOD_MS == 0u,
              "Arpeggio and repeat units are whole control steps");

static int32_t clamp_i32(int32_t value, int32_t low, int32_t high) {
    return value < low ? low : (value > high ? high : value);
}

// Enters the first non-empty envelope stage from `stage` on (attack, hold,
// decay); DONE if there is none.
static void se_env_enter(synth_se_voice_t *se, synth_se_env_stage_t stage) {
    if (stage == SYNTH_SE_ENV_ATTACK) {
        if (se->attack_frames != 0u) {
            se->env_stage = SYNTH_SE_ENV_ATTACK;
            se->env_left = se->attack_frames;
            se->level_q16_16 = 0u;
            se->env_step_q16_16 = se->attack_step_q16_16;
            return;
        }
        stage = SYNTH_SE_ENV_HOLD;
    }
    if (stage == SYNTH_SE_ENV_HOLD) {
        if (se->hold_frames != 0u) {
            se->env_stage = SYNTH_SE_ENV_HOLD;
            se->env_left = se->hold_frames;
            se->level_q16_16 = SYNTH_ADSR_LEVEL_MAX_Q16_16;
            return;
        }
        stage = SYNTH_SE_ENV_DECAY;
    }
    if (stage == SYNTH_SE_ENV_DECAY && se->decay_frames != 0u) {
        se->env_stage = SYNTH_SE_ENV_DECAY;
        se->env_left = se->decay_frames;
        se->level_q16_16 = SYNTH_ADSR_LEVEL_MAX_Q16_16;
        se->env_step_q16_16 = se->decay_step_q16_16;
        return;
    }
    se->env_stage = SYNTH_SE_ENV_DONE;
    se->env_left = 0u;
    se->level_q16_16 = 0u;
}

// Returns this frame's envelope level (Q1.15, up to 1 + 255/256 with punch)
// and advances by one frame. The stage becomes DONE after the last frame.
static uint32_t se_env_process(synth_se_voice_t *se) {
    uint32_t level = se->level_q16_16;
    switch (se->env_stage) {
        case SYNTH_SE_ENV_ATTACK:
            se->level_q16_16 = level + se->env_step_q16_16;
            break;
        case SYNTH_SE_ENV_HOLD:
            level += se->punch_q16_16;
            se->punch_q16_16 = se->punch_q16_16 > se->punch_step_q16_16
                                   ? se->punch_q16_16 - se->punch_step_q16_16
                                   : 0u;
            break;
        case SYNTH_SE_ENV_DECAY:
            se->level_q16_16 = level > se->env_step_q16_16
                                   ? level - se->env_step_q16_16
                                   : 0u;
            break;
        default:
            return 0u;
    }
    if (--se->env_left == 0u) {
        se_env_enter(se, (synth_se_env_stage_t)(se->env_stage + 1));
    }
    return level >> SYNTH_ADSR_FRACTION_BITS;
}

static void se_update_pitch(synth_voice_t *voice) {
    const synth_se_voice_t *se = &voice->se_state;
    int32_t vibrato_q8 = 0;
    if (se->vib_depth != 0u) {
        const uint32_t index = se->vib_phase >> (32u - SYNTH_WAVETABLE_BITS);
        // depth is 1/16 semitone = 16/256; the sine peaks at 2047 (~2^11).
        vibrato_q8 = ((int32_t)synth_wavetables[0][index] * (int32_t)se->vib_depth *
                      16) >> 11;
    }
    voice->phase_increment = synth_pitch_q8_to_phase_increment(
        se->pitch_q8 + se->arp_offset_q8 + vibrato_q8);
}

// One control step (SYNTH_CONTROL_FRAMES frames) of a sound effect voice.
static void se_control_step(synth_voice_t *voice) {
    synth_se_voice_t *se = &voice->se_state;
    if (se->step_count < UINT16_MAX) {
        ++se->step_count;
    }
    if (se->repeat_steps != 0u && ++se->repeat_count >= se->repeat_steps) {
        // Repeat: pitch, slide and the arpeggio start over.
        se->pitch_q8 = se->base_pitch_q8;
        se->slide = se->slide_start;
        se->arp_offset_q8 = 0;
        se->step_count = 0u;
        se->repeat_count = 0u;
    } else {
        se->pitch_q8 = clamp_i32(
            se->pitch_q8 + se->slide * (int32_t)SYNTH_CONTROL_PERIOD_MS,
            0, 65535);
        se->slide = clamp_i32(se->slide + se->slide_accel, -32768, 32767);
    }
    if (se->arp_steps != 0u && se->step_count == se->arp_steps) {
        se->arp_offset_q8 = (int32_t)se->arp_step * 256;
    }
    se->vib_phase += se->vib_phase_step;
    se->duty = (uint8_t)clamp_i32((int32_t)se->duty + se->duty_sweep, 1, 255);
    voice->duty_high_length = (uint16_t)((uint32_t)se->duty *
                                         (SYNTH_WAVETABLE_SIZE / 256u));
    if (se->lpf_on) {
        se->lpf_index = (uint8_t)clamp_i32(
            (int32_t)se->lpf_index + se->lpf_sweep, 1, 255);
        se->lpf_k_q15 = synth_lpf_k_q15[se->lpf_index];
    }
    se_update_pitch(voice);
}

// One frame of a sound effect voice. The voice ends (becomes inactive) right
// after the frame that is the last of its envelope.
static int32_t render_se_voice_sample(synth_voice_t *voice) {
    synth_se_voice_t *se = &voice->se_state;
    const uint32_t level_q15 = se_env_process(se);
    int32_t sample = render_voice_sample(voice);
    if (se->lpf_on) {
        se->lpf_y += ((sample - se->lpf_y) * (int32_t)se->lpf_k_q15) >> 15;
        sample = se->lpf_y;
    }
    // level_q15 is at most 65407 (punch), so |sample| * level stays well
    // inside int32 for the 12-bit waveforms.
    sample = (sample * (int32_t)level_q15) >> 15;
    if (se->env_stage == SYNTH_SE_ENV_DONE) {
        voice->active = false;
    }
    return sample;
}

static int find_percussion_voice(const synth_engine_t *engine) {
    int selected = -1;
    uint32_t oldest_age = UINT32_MAX;
    for (unsigned voice_index = 0u;
         voice_index < SYNTH_DRUM_VOICE_COUNT;
         ++voice_index) {
        const synth_percussion_voice_t *voice =
            &engine->percussion[voice_index];
        if (!voice->active) {
            return (int)voice_index;
        }
        if (selected < 0 || voice->age < oldest_age) {
            selected = (int)voice_index;
            oldest_age = voice->age;
        }
    }
    return selected;
}

static void percussion_voice_stop(synth_percussion_voice_t *voice) {
    voice->active = false;
    voice->has_next_sample = false;
}

static void percussion_voice_start(synth_engine_t *engine,
                                   synth_percussion_voice_t *voice,
                                   const ima_adpcm_clip_t *clip,
                                   uint16_t gain_q15,
                                   uint8_t pan) {
    ima_adpcm_decoder_init(&voice->decoder, clip);
    if (!ima_adpcm_decoder_next(&voice->decoder, &voice->current_sample)) {
        percussion_voice_stop(voice);
        return;
    }

    voice->has_next_sample =
        ima_adpcm_decoder_next(&voice->decoder, &voice->next_sample);
    voice->subframe = 0u;
    voice->age = ++engine->percussion_age;
    voice->velocity_gain_q15 = gain_q15;
    voice->pan_left_gain_q15 = pan_gain_q15(127u - pan);
    voice->pan_right_gain_q15 = pan_gain_q15(pan);
    voice->active = true;
}

void synth_engine_init(synth_engine_t *engine) {
    for (unsigned voice_index = 0u;
         voice_index < SYNTH_VOICE_COUNT;
         ++voice_index) {
        synth_voice_t *voice = &engine->voices[voice_index];
        *voice = (synth_voice_t){0};
        voice->noise_state = 0x9e3779b9u * (voice_index + 1u);
        voice->lfsr_state = 1u;
        voice->gain_q15 = SYNTH_ADSR_LEVEL_MAX_Q15;
        voice->duty_high_length = SYNTH_VARIABLE_PULSE_DEFAULT_HIGH_LENGTH;
        envelope_init(&voice->envelope);
    }
    for (unsigned voice_index = 0u;
         voice_index < SYNTH_PERCUSSION_VOICE_COUNT;
         ++voice_index) {
        engine->percussion[voice_index] = (synth_percussion_voice_t){0};
    }
    engine->percussion_age = 0u;
    engine->clipped_frame_count = 0u;
    engine->limited_block_count = 0u;
    engine->limiter_gain_q15 = SYNTH_LIMITER_UNITY_Q15;
    engine->control_counter = 0u;
}

void synth_engine_note_on_patch(synth_engine_t *engine,
                                uint8_t voice_index,
                                uint8_t midi_note,
                                uint8_t velocity,
                                uint8_t pan,
                                const synth_patch_t *patch,
                                uint16_t gain_q15,
                                int16_t pitch_bend,
                                uint8_t bend_range_semitones) {
    if (voice_index >= SYNTH_VOICE_COUNT) {
        return;
    }
    synth_voice_t *voice = &engine->voices[voice_index];
    voice_note_on(voice, midi_note, velocity, pan, patch, gain_q15);
    voice_set_pitch_bend(voice, pitch_bend, bend_range_semitones);
}

void synth_engine_resume_patch(synth_engine_t *engine,
                               uint8_t voice_index,
                               uint8_t midi_note,
                               uint8_t velocity,
                               uint8_t pan,
                               const synth_patch_t *patch,
                               uint16_t gain_q15,
                               int16_t pitch_bend,
                               uint8_t bend_range_semitones,
                               const synth_adsr_t *envelope_state) {
    if (voice_index >= SYNTH_VOICE_COUNT ||
        envelope_state->stage == SYNTH_ADSR_IDLE) {
        return;
    }
    synth_voice_t *voice = &engine->voices[voice_index];
    voice->note_off_pending = false;
    voice->se = false;
    voice->duty_high_length = SYNTH_VARIABLE_PULSE_DEFAULT_HIGH_LENGTH;
    voice->phase = 0u;
    voice->lfsr_state = 1u;
    voice->envelope = *envelope_state;
    voice->velocity = velocity;
    voice->gain_q15 = gain_q15;
    voice->velocity_gain_q15 = voice_gain_q15(velocity, gain_q15);
    voice->pan_left_gain_q15 = pan_gain_q15(127u - pan);
    voice->pan_right_gain_q15 = pan_gain_q15(pan);
    voice->note = midi_note;
    voice_set_waveform(voice, patch->waveform);
    voice_set_pitch_bend(voice, pitch_bend, bend_range_semitones);
    voice->fade_remaining = (uint8_t)SYNTH_RESUME_FADE_FRAMES;
    voice->active = true;
}

void synth_engine_voice_cut(synth_engine_t *engine, uint8_t voice_index) {
    if (voice_index >= SYNTH_VOICE_COUNT) {
        return;
    }
    synth_voice_t *voice = &engine->voices[voice_index];
    voice->note_off_pending = false;
    voice->active = false;
    voice->se = false;
    voice->fade_remaining = 0u;
    voice->envelope.level_q16_16 = 0u;
    voice->envelope.stage = SYNTH_ADSR_IDLE;
}

void synth_engine_se_start(synth_engine_t *engine,
                           uint8_t voice_index,
                           const synth_se_layer_t *layer,
                           int16_t pitch_offset_q8,
                           uint16_t gain_q15,
                           uint8_t pan) {
    if (voice_index >= SYNTH_VOICE_COUNT || layer == NULL) {
        return;
    }
    if (pan > 127u) {
        pan = 127u;
    }
    synth_voice_t *voice = &engine->voices[voice_index];
    synth_se_voice_t *se = &voice->se_state;
    *se = (synth_se_voice_t){0};

    voice->note_off_pending = false;
    voice->fade_remaining = 0u;
    voice->se = true;
    voice->phase = 0u;
    voice->lfsr_state = 1u;
    voice->envelope.level_q16_16 = 0u;
    voice->envelope.stage = SYNTH_ADSR_IDLE;
    voice->velocity = 127u;
    voice->gain_q15 = gain_q15;
    voice->velocity_gain_q15 =
        gain_q15 > SYNTH_ADSR_LEVEL_MAX_Q15 ? SYNTH_ADSR_LEVEL_MAX_Q15
                                            : gain_q15;
    voice->pan_left_gain_q15 = pan_gain_q15(127u - pan);
    voice->pan_right_gain_q15 = pan_gain_q15(pan);
    voice_set_waveform(voice, layer->wave);
    voice->pitch_bend = SYNTH_MIDI_PITCH_BEND_CENTER;
    voice->bend_range_semitones = SYNTH_DEFAULT_PITCH_BEND_RANGE_SEMITONES;

    se->base_pitch_q8 =
        clamp_i32((int32_t)layer->pitch + pitch_offset_q8, 0, 65535);
    se->pitch_q8 = se->base_pitch_q8;
    se->slide_start = layer->slide;
    se->slide = layer->slide;
    se->slide_accel = layer->slide_accel;
    se->arp_step = layer->arp_step;
    se->arp_steps = (uint16_t)(layer->arp_time * SE_STEPS_PER_4MS);
    se->repeat_steps = (uint16_t)(layer->repeat * SE_STEPS_PER_4MS);
    se->vib_depth = layer->vib_depth;
    se->vib_phase_step = (uint32_t)layer->vib_rate * SE_LFO_PHASE_PER_RATE_UNIT;
    se->duty = layer->duty;
    se->duty_sweep = layer->duty_sweep;
    voice->duty_high_length =
        (uint16_t)((uint32_t)layer->duty * (SYNTH_WAVETABLE_SIZE / 256u));
    se->lpf_on = layer->lpf != 0u;
    se->lpf_index = layer->lpf;
    se->lpf_sweep = layer->lpf_sweep;
    se->lpf_k_q15 = synth_lpf_k_q15[layer->lpf];

    se->attack_frames = (uint32_t)layer->attack * SE_ATTACK_FRAMES_PER_UNIT;
    se->hold_frames = (uint32_t)layer->hold * SE_HOLD_FRAMES_PER_UNIT;
    se->decay_frames = (uint32_t)layer->decay * SE_DECAY_FRAMES_PER_UNIT;
    // Punch: extra level of punch/256 of full scale, Q16.16.
    se->punch_q16_16 = se->hold_frames == 0u
                           ? 0u
                           : ((uint32_t)layer->punch *
                              SYNTH_ADSR_LEVEL_MAX_Q15 / 256u)
                                 << SYNTH_ADSR_FRACTION_BITS;
    // Steps are computed here, once, so that stage changes in the render path
    // need no division.
    se->attack_step_q16_16 = se->attack_frames == 0u
        ? 0u : SYNTH_ADSR_LEVEL_MAX_Q16_16 / se->attack_frames;
    se->decay_step_q16_16 = se->decay_frames == 0u
        ? 0u : SYNTH_ADSR_LEVEL_MAX_Q16_16 / se->decay_frames;
    se->punch_step_q16_16 = se->hold_frames == 0u
        ? 0u : se->punch_q16_16 / se->hold_frames;
    se_env_enter(se, SYNTH_SE_ENV_ATTACK);

    se_update_pitch(voice);
    voice->active = se->env_stage != SYNTH_SE_ENV_DONE;
}

bool synth_engine_voice_active(const synth_engine_t *engine,
                               uint8_t voice_index) {
    return voice_index < SYNTH_VOICE_COUNT &&
           engine->voices[voice_index].active;
}

void synth_engine_set_voice_gain(synth_engine_t *engine,
                                 uint8_t voice_index,
                                 uint16_t gain_q15) {
    if (voice_index >= SYNTH_VOICE_COUNT) {
        return;
    }
    synth_voice_t *voice = &engine->voices[voice_index];
    if (voice->se) {
        return; // a sound effect keeps the gain it started with
    }
    voice->gain_q15 = gain_q15;
    voice->velocity_gain_q15 = voice_gain_q15(voice->velocity, gain_q15);
}

void synth_engine_note_off(synth_engine_t *engine, uint8_t voice_index) {
    if (voice_index >= SYNTH_VOICE_COUNT) {
        return;
    }
    synth_voice_t *voice = &engine->voices[voice_index];
    if (voice->active && !voice->se) {
        // Defer the actual release until the renderer sees it. A Note On
        // before that cancels the pending gate-off. The delay is at most one
        // render call (one 64-frame DMA block, 2 ms at 32 kHz, on the device).
        voice->note_off_pending = true;
    }
}

void synth_engine_set_pitch_bend(synth_engine_t *engine,
                                 uint8_t voice_index,
                                 int16_t pitch_bend,
                                 uint8_t bend_range_semitones) {
    if (voice_index >= SYNTH_VOICE_COUNT) {
        return;
    }
    if (engine->voices[voice_index].se) {
        return; // a sound effect owns its pitch
    }
    voice_set_pitch_bend(&engine->voices[voice_index],
                         pitch_bend,
                         bend_range_semitones);
}

void synth_engine_all_notes_off(synth_engine_t *engine) {
    for (unsigned voice_index = 0u;
         voice_index < SYNTH_VOICE_COUNT;
         ++voice_index) {
        if (engine->voices[voice_index].se) {
            continue; // sound effects end by themselves
        }
        engine->voices[voice_index].note_off_pending = false;
        voice_apply_note_off(&engine->voices[voice_index]);
    }
    synth_engine_percussion_all_off(engine);
}

void synth_engine_percussion_trigger(synth_engine_t *engine,
                                     uint8_t pcm_id,
                                     uint8_t velocity,
                                     uint8_t pan) {
    if (velocity == 0u) {
        return;
    }
    const ima_adpcm_clip_t *clip = pcm_sample_get(pcm_id);
    if (clip == NULL) {
        return;
    }

    const int voice_index = find_percussion_voice(engine);
    if (voice_index >= 0) {
        percussion_voice_start(engine,
                               &engine->percussion[voice_index],
                               clip,
                               velocity_gain_q15(velocity),
                               pan > 127u ? 127u : pan);
    }
}

void synth_engine_percussion_all_off(synth_engine_t *engine) {
    for (unsigned voice_index = 0u;
         voice_index < SYNTH_DRUM_VOICE_COUNT;
         ++voice_index) {
        percussion_voice_stop(&engine->percussion[voice_index]);
    }
}

void synth_engine_pcm_se_start(synth_engine_t *engine,
                               uint8_t pcm_id,
                               uint16_t gain_q15,
                               uint8_t pan) {
    const ima_adpcm_clip_t *clip = pcm_sample_get(pcm_id);
    if (clip == NULL) {
        return;
    }
    percussion_voice_start(engine,
                           &engine->percussion[SYNTH_PCM_SE_VOICE],
                           clip,
                           gain_q15,
                           pan > 127u ? 127u : pan);
}

void synth_engine_pcm_se_stop(synth_engine_t *engine) {
    percussion_voice_stop(&engine->percussion[SYNTH_PCM_SE_VOICE]);
}

bool synth_engine_pcm_se_active(const synth_engine_t *engine) {
    return engine->percussion[SYNTH_PCM_SE_VOICE].active;
}

// The gain for the next block from its peak (the mix at 16-bit scale, both
// channels) and the previous gain. A block over the threshold takes the gain
// that brings it exactly to the threshold, at once; otherwise the gain climbs
// back to unity by 1/2^SYNTH_LIMITER_RELEASE_SHIFT of the way per block. One
// division per block, and only when the block is over the threshold.
static uint32_t limiter_next_gain(uint32_t gain_q15, uint32_t peak) {
    uint32_t release = gain_q15 + ((SYNTH_LIMITER_UNITY_Q15 - gain_q15) >>
                                   SYNTH_LIMITER_RELEASE_SHIFT);
    if (SYNTH_LIMITER_UNITY_Q15 - release <
        (1u << SYNTH_LIMITER_RELEASE_SHIFT)) {
        release = SYNTH_LIMITER_UNITY_Q15; // the shift would stall just below
    }
    if (peak <= (uint32_t)SYNTH_LIMITER_THRESHOLD) {
        return release;
    }
    // peak < 2^20, so the numerator fits in 32 bits (2^15 * 2^15 = 2^30).
    const uint32_t needed =
        ((uint32_t)SYNTH_LIMITER_THRESHOLD << 15) / peak;
    return needed < release ? needed : release;
}

// Renders in blocks of at most SYNTH_LIMITER_BLOCK_FRAMES frames: the voices
// are mixed into a block buffer, then the block is scaled by the limiter gain.
void synth_engine_render(synth_engine_t *engine,
                         uint32_t *frames,
                         size_t frame_count) {
    int32_t block_left[SYNTH_LIMITER_BLOCK_FRAMES];
    int32_t block_right[SYNTH_LIMITER_BLOCK_FRAMES];
    size_t done = 0u;
    while (done < frame_count) {
        size_t block = frame_count - done;
        if (block > SYNTH_LIMITER_BLOCK_FRAMES) {
            block = SYNTH_LIMITER_BLOCK_FRAMES;
        }
        uint32_t peak = 0u;
        for (size_t frame = 0; frame < block; ++frame) {
            int32_t mix_left = 0;
            int32_t mix_right = 0;
            for (unsigned voice_index = 0u;
                 voice_index < SYNTH_VOICE_COUNT;
                 ++voice_index) {
                synth_voice_t *voice = &engine->voices[voice_index];
                if (!voice->active) {
                    continue;
                }

                if (voice->note_off_pending) {
                    voice_apply_note_off(voice);
                    voice->note_off_pending = false;
                    if (!voice->active) {
                        continue;
                    }
                }

                int32_t sample;
                if (voice->se) {
                    sample = render_se_voice_sample(voice);
                } else {
                    const uint32_t envelope_q15 =
                        synth_adsr_process(&voice->envelope);
                    if (voice->envelope.stage == SYNTH_ADSR_IDLE) {
                        voice->active = false;
                        continue;
                    }

                    sample = render_voice_sample(voice);
                    sample = (sample * (int32_t)envelope_q15) >> 15;
                    if (voice->fade_remaining != 0u) {
                        // Linear fade-in: 1/128 of full scale on the first
                        // frame up to full scale on the last one.
                        const int32_t fade_q15 =
                            (int32_t)(SYNTH_RESUME_FADE_FRAMES + 1u -
                                      voice->fade_remaining)
                            << (15u - SYNTH_RESUME_FADE_SHIFT);
                        sample = (sample * fade_q15) >> 15;
                        --voice->fade_remaining;
                    }
                }
                sample = (sample * (int32_t)voice->velocity_gain_q15) >> 15;
                sample = (sample * (int32_t)SYNTH_VOICE_MIX_GAIN_Q15) >> 15;
                mix_left +=
                    (sample * (int32_t)voice->pan_left_gain_q15) >> 15;
                mix_right +=
                    (sample * (int32_t)voice->pan_right_gain_q15) >> 15;
            }

            for (unsigned voice_index = 0u;
                 voice_index < SYNTH_PERCUSSION_VOICE_COUNT;
                 ++voice_index) {
                synth_percussion_voice_t *voice =
                    &engine->percussion[voice_index];
                if (!voice->active) {
                    continue;
                }

                int32_t sample = render_percussion_sample(voice);
                sample = (sample * (int32_t)voice->velocity_gain_q15) >> 15;
                sample =
                    (sample * (int32_t)SYNTH_PERCUSSION_MIX_GAIN_Q15) >> 15;
                mix_left +=
                    (sample * (int32_t)voice->pan_left_gain_q15) >> 15;
                mix_right +=
                    (sample * (int32_t)voice->pan_right_gain_q15) >> 15;
            }

            // 16-bit scale and master gain in one multiply.
            mix_left =
                (mix_left * (int32_t)SYNTH_MASTER_GAIN_Q15) >>
                SYNTH_MIX_SCALE_SHIFT;
            mix_right =
                (mix_right * (int32_t)SYNTH_MASTER_GAIN_Q15) >>
                SYNTH_MIX_SCALE_SHIFT;
            block_left[frame] = mix_left;
            block_right[frame] = mix_right;
            const uint32_t abs_left =
                (uint32_t)(mix_left < 0 ? -mix_left : mix_left);
            const uint32_t abs_right =
                (uint32_t)(mix_right < 0 ? -mix_right : mix_right);
            peak = abs_left > peak ? abs_left : peak;
            peak = abs_right > peak ? abs_right : peak;

            // Every SYNTH_CONTROL_FRAMES frames, wherever the render calls
            // split them, the sound effect modulators advance by one step.
            if (++engine->control_counter >= SYNTH_CONTROL_FRAMES) {
                engine->control_counter = 0u;
                for (unsigned voice_index = 0u;
                     voice_index < SYNTH_VOICE_COUNT;
                     ++voice_index) {
                    synth_voice_t *voice = &engine->voices[voice_index];
                    if (voice->active && voice->se) {
                        se_control_step(voice);
                    }
                }
            }
        }

        const uint32_t gain =
            limiter_next_gain(engine->limiter_gain_q15, peak);
        engine->limiter_gain_q15 = (uint16_t)gain;
        if (gain < SYNTH_LIMITER_UNITY_Q15) {
            ++engine->limited_block_count;
            // Q11 gain: a block sample is below 2^19, so the product is below
            // 2^30. Rounding the gain down only lowers the output.
            const int32_t gain_q11 = (int32_t)(gain >> 4);
            for (size_t frame = 0; frame < block; ++frame) {
                block_left[frame] = (block_left[frame] * gain_q11) >> 11;
                block_right[frame] = (block_right[frame] * gain_q11) >> 11;
            }
        }

        for (size_t frame = 0; frame < block; ++frame) {
            int32_t output_left = block_left[frame];
            int32_t output_right = block_right[frame];
            // The limiter keeps the block within the 16-bit range; this is
            // only the last safety (and counts if it ever acts).
            if (output_left > INT16_MAX || output_left < INT16_MIN ||
                output_right > INT16_MAX || output_right < INT16_MIN) {
                ++engine->clipped_frame_count;
                output_left = output_left > INT16_MAX   ? INT16_MAX
                              : output_left < INT16_MIN ? INT16_MIN
                                                        : output_left;
                output_right = output_right > INT16_MAX   ? INT16_MAX
                               : output_right < INT16_MIN ? INT16_MIN
                                                          : output_right;
            }
            frames[done + frame] =
                ((uint32_t)(uint16_t)(int16_t)output_left << 16) |
                (uint32_t)(uint16_t)(int16_t)output_right;
        }
        done += block;
    }
}

uint8_t synth_engine_active_voice_count(const synth_engine_t *engine) {
    uint8_t count = 0u;
    for (unsigned voice_index = 0u;
         voice_index < SYNTH_VOICE_COUNT;
         ++voice_index) {
        if (engine->voices[voice_index].active) {
            ++count;
        }
    }
    return count;
}

uint8_t synth_engine_active_percussion_count(const synth_engine_t *engine) {
    uint8_t count = 0u;
    for (unsigned voice_index = 0u;
         voice_index < SYNTH_PERCUSSION_VOICE_COUNT;
         ++voice_index) {
        if (engine->percussion[voice_index].active) {
            ++count;
        }
    }
    return count;
}
