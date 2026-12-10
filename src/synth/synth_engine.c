#include "synth_engine.h"

#include <assert.h>

#include "synth_pitch.h"
#include "waveforms.h"

static_assert(SYNTH_WAVETABLE_SIZE == 1024u,
              "The initial renderer requires a 1024-sample wavetable");
static_assert(SYNTH_SAMPLE_RATE_HZ == PERCUSSION_SAMPLE_RATE_HZ * 2u,
              "The percussion renderer expects a 2x 16 kHz to 32 kHz rate");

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
// gain exactly as it was (so MML and default MIDI levels are unchanged).
static uint16_t voice_gain_q15(uint8_t velocity, uint16_t gain_q15) {
    const uint32_t velocity_gain = velocity_gain_q15(velocity);
    if (gain_q15 >= SYNTH_ADSR_LEVEL_MAX_Q15) {
        return (uint16_t)velocity_gain;
    }
    return (uint16_t)((velocity_gain * gain_q15 + 16384u) >> 15);
}

static synth_patch_t default_patch(uint8_t waveform) {
    return (synth_patch_t){
        .waveform = waveform,
        .attack_ms = SYNTH_ADSR_ATTACK_MS,
        .decay_ms = SYNTH_ADSR_DECAY_MS,
        .sustain_q15 = SYNTH_ADSR_SUSTAIN_Q15,
        .release_ms = SYNTH_ADSR_RELEASE_MS,
    };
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

static int32_t render_waveform_value(uint8_t waveform, uint32_t index) {
    if (waveform == 0u) {
        return waveform_sine[index];
    }

    if (waveform <= 3u) {
        // A bipolar pulse's RMS equals its peak, while a sine's RMS is
        // peak/sqrt(2). Use a lower pulse peak so both families have
        // comparable loudness. Linear interpolation below limits the edge
        // discontinuity to one output sample.
        const uint32_t high_length = SYNTH_WAVETABLE_SIZE >> waveform;
        return index < high_length ? (int32_t)SYNTH_PULSE_PEAK_LEVEL
                                   : -(int32_t)SYNTH_PULSE_PEAK_LEVEL;
    }

    if (waveform == 4u) {
        // Triangle: four linear segments over one cycle. The divisors are
        // powers of two so the renderer remains multiply/shift only.
        if (index < 256u) {
            return -2047 + ((int32_t)index * 4094 >> 8);
        }
        if (index < 512u) {
            return 2047 - ((int32_t)(index - 256u) * 4094 >> 8);
        }
        if (index < 768u) {
            return -2047 + ((int32_t)(index - 512u) * 4094 >> 8);
        }
        return 2047 - ((int32_t)(index - 768u) * 4094 >> 8);
    }

    if (waveform == 5u) {
        // Rising saw: one ramp with a single wraparound edge per cycle.
        return -2047 + ((int32_t)index * 4094 >> 10);
    }

    // Falling saw: the same waveform with the phase direction reversed.
    return 2047 - ((int32_t)index * 4094 >> 10);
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
    const int32_t sample0 = render_waveform_value(voice->waveform, index);
    const int32_t next_sample =
        render_waveform_value(voice->waveform, next_index);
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
                          uint16_t gain_q15,
                          bool adsr_enabled,
                          bool allow_legato) {
    const uint8_t waveform = patch->waveform;
    const bool was_active =
        voice->active && voice->envelope.stage != SYNTH_ADSR_IDLE;
    const bool same_note_legato =
        allow_legato && was_active && voice->note_off_pending &&
        voice->note == midi_note && voice->waveform == waveform &&
        voice->adsr_enabled == adsr_enabled;
    const bool restarting_envelope =
        !was_active || (!voice->adsr_enabled && adsr_enabled);
    voice->note_off_pending = false;
    if (restarting_envelope) {
        // Preserve phase when switching an active voice from ADSR bypass back
        // to the envelope, but start a fresh Attack stage.
        if (!was_active) {
            voice->phase = 0u;
            voice->lfsr_state = 1u;
        }
    }
    envelope_configure(&voice->envelope, patch, !restarting_envelope);

    voice->velocity = velocity;
    voice->gain_q15 = gain_q15;
    voice->velocity_gain_q15 = voice_gain_q15(velocity, gain_q15);
    voice->pan_left_gain_q15 = pan_gain_q15(127u - pan);
    voice->pan_right_gain_q15 = pan_gain_q15(pan);
    voice->note = midi_note;
    voice->waveform = waveform < SYNTH_WAVEFORM_COUNT ? waveform : 0u;
    voice->adsr_enabled = adsr_enabled;
    voice_set_pitch_bend(voice,
                         SYNTH_MIDI_PITCH_BEND_CENTER,
                         SYNTH_DEFAULT_PITCH_BEND_RANGE_SEMITONES);

    // Ordinary retriggers during Release change only the envelope stage and
    // keep the current level and phase to prevent a click. A same-note
    // legato retrigger skips gate_on() altogether, so the envelope itself is
    // continuous as well.
    if (!same_note_legato) {
        if (adsr_enabled) {
            synth_adsr_gate_on(&voice->envelope);
        } else {
            // ADSR OFF means a constant full-level oscillator while the note
            // is held. Note Off below stops it immediately rather than
            // releasing.
            voice->envelope.level_q16_16 = SYNTH_ADSR_LEVEL_MAX_Q16_16;
            voice->envelope.stage = SYNTH_ADSR_SUSTAIN;
        }
    }
    voice->active = true;
}

static void voice_apply_note_off(synth_voice_t *voice) {
    if (!voice->active) {
        return;
    }
    if (!voice->adsr_enabled) {
        voice->envelope.level_q16_16 = 0u;
        voice->envelope.stage = SYNTH_ADSR_IDLE;
        voice->active = false;
        return;
    }
    synth_adsr_gate_off(&voice->envelope);
    if (voice->envelope.stage == SYNTH_ADSR_IDLE) {
        voice->active = false;
    }
}

static int find_percussion_voice(const synth_engine_t *engine) {
    int selected = -1;
    uint32_t oldest_age = UINT32_MAX;
    for (unsigned voice_index = 0u;
         voice_index < SYNTH_PERCUSSION_VOICE_COUNT;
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
                                   uint8_t velocity,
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
    voice->velocity_gain_q15 = velocity_gain_q15(velocity);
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
        envelope_init(&voice->envelope);
    }
    for (unsigned voice_index = 0u;
         voice_index < SYNTH_PERCUSSION_VOICE_COUNT;
         ++voice_index) {
        engine->percussion[voice_index] = (synth_percussion_voice_t){0};
    }
    engine->percussion_age = 0u;
    engine->clipped_frame_count = 0u;
}

void synth_engine_note_on(synth_engine_t *engine,
                          uint8_t voice_index,
                          uint8_t midi_note,
                          uint8_t velocity,
                          uint8_t pan,
                          uint8_t waveform,
                          bool adsr_enabled) {
    if (voice_index >= SYNTH_VOICE_COUNT) {
        return;
    }
    const synth_patch_t patch = default_patch(waveform);
    voice_note_on(&engine->voices[voice_index],
                  midi_note,
                  velocity,
                  pan,
                  &patch,
                  SYNTH_ADSR_LEVEL_MAX_Q15,
                  adsr_enabled,
                  true);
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
    voice_note_on(voice, midi_note, velocity, pan, patch, gain_q15, true,
                  false);
    voice_set_pitch_bend(voice, pitch_bend, bend_range_semitones);
}

void synth_engine_set_voice_gain(synth_engine_t *engine,
                                 uint8_t voice_index,
                                 uint16_t gain_q15) {
    if (voice_index >= SYNTH_VOICE_COUNT) {
        return;
    }
    synth_voice_t *voice = &engine->voices[voice_index];
    voice->gain_q15 = gain_q15;
    voice->velocity_gain_q15 = voice_gain_q15(voice->velocity, gain_q15);
}

void synth_engine_note_off(synth_engine_t *engine, uint8_t voice_index) {
    if (voice_index >= SYNTH_VOICE_COUNT) {
        return;
    }
    synth_voice_t *voice = &engine->voices[voice_index];
    if (voice->active) {
        // Defer the actual release until the renderer sees it. A Note On for
        // the same note can then cancel this pending gate-off, which gives
        // q8 same-note MML sequences true PSG-style legato without resetting
        // either oscillator phase or the ADSR level. The delay is at most one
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
    voice_set_pitch_bend(&engine->voices[voice_index],
                         pitch_bend,
                         bend_range_semitones);
}

void synth_engine_set_voice_note(synth_engine_t *engine,
                                 uint8_t voice_index,
                                 uint8_t midi_note) {
    if (voice_index >= SYNTH_VOICE_COUNT) {
        return;
    }
    synth_voice_t *voice = &engine->voices[voice_index];
    voice->note = midi_note;
    voice_set_pitch_bend(voice,
                         SYNTH_MIDI_PITCH_BEND_CENTER,
                         SYNTH_DEFAULT_PITCH_BEND_RANGE_SEMITONES);
}

void synth_engine_all_notes_off(synth_engine_t *engine) {
    for (unsigned voice_index = 0u;
         voice_index < SYNTH_VOICE_COUNT;
         ++voice_index) {
        engine->voices[voice_index].note_off_pending = false;
        voice_apply_note_off(&engine->voices[voice_index]);
    }
    synth_engine_percussion_all_off(engine);
}

void synth_engine_percussion_trigger(synth_engine_t *engine,
                                     percussion_sound_t sound,
                                     uint8_t velocity,
                                     uint8_t pan) {
    if (sound >= PERCUSSION_SOUND_COUNT || velocity == 0u) {
        return;
    }
    const ima_adpcm_clip_t *clip = percussion_sample_get(sound);
    if (clip == NULL) {
        return;
    }

    const int voice_index = find_percussion_voice(engine);
    if (voice_index >= 0) {
        percussion_voice_start(engine,
                               &engine->percussion[voice_index],
                               clip,
                               velocity,
                               pan > 127u ? 127u : pan);
    }
}

void synth_engine_percussion_all_off(synth_engine_t *engine) {
    for (unsigned voice_index = 0u;
         voice_index < SYNTH_PERCUSSION_VOICE_COUNT;
         ++voice_index) {
        percussion_voice_stop(&engine->percussion[voice_index]);
    }
}

void synth_engine_render(synth_engine_t *engine,
                         uint32_t *frames,
                         size_t frame_count) {
    for (size_t frame = 0; frame < frame_count; ++frame) {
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

            uint32_t envelope_q15 = SYNTH_ADSR_LEVEL_MAX_Q15;
            if (voice->adsr_enabled) {
                envelope_q15 = synth_adsr_process(&voice->envelope);
                if (voice->envelope.stage == SYNTH_ADSR_IDLE) {
                    voice->active = false;
                    continue;
                }
            }

            int32_t sample = render_voice_sample(voice);
            sample = (sample * (int32_t)envelope_q15) >> 15;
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
            synth_percussion_voice_t *voice = &engine->percussion[voice_index];
            if (!voice->active) {
                continue;
            }

            int32_t sample = render_percussion_sample(voice);
            sample = (sample * (int32_t)voice->velocity_gain_q15) >> 15;
            sample = (sample * (int32_t)SYNTH_PERCUSSION_MIX_GAIN_Q15) >> 15;
            mix_left +=
                (sample * (int32_t)voice->pan_left_gain_q15) >> 15;
            mix_right +=
                (sample * (int32_t)voice->pan_right_gain_q15) >> 15;
        }

        int32_t output_left = mix_left * 8;
        int32_t output_right = mix_right * 8;
        const bool clipped = output_left > INT16_MAX ||
                             output_left < INT16_MIN ||
                             output_right > INT16_MAX ||
                             output_right < INT16_MIN;
        if (clipped) {
            ++engine->clipped_frame_count;
        }
        if (output_left > INT16_MAX) {
            output_left = INT16_MAX;
        } else if (output_left < INT16_MIN) {
            output_left = INT16_MIN;
        }
        if (output_right > INT16_MAX) {
            output_right = INT16_MAX;
        } else if (output_right < INT16_MIN) {
            output_right = INT16_MIN;
        }

        frames[frame] = ((uint32_t)(uint16_t)(int16_t)output_left << 16) |
                        (uint32_t)(uint16_t)(int16_t)output_right;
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
