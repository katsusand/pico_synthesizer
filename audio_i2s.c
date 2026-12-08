#include "audio_i2s.h"

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>

#include "hardware/clocks.h"
#include "hardware/dma.h"
#include "hardware/irq.h"
#include "hardware/pio.h"
#include "hardware/sync.h"
#include "pico/stdlib.h"

#include "i2s_tx.pio.h"
#include "synth_adsr.h"
#include "synth_config.h"
#include "synth_pitch.h"
#include "waveforms.h"

#define I2S_BITS_PER_CHANNEL 16u
#define I2S_CHANNEL_COUNT 2u
#define I2S_PIO_CYCLES_PER_BIT 2u
#define I2S_PIO_CYCLES_PER_FRAME \
    (I2S_BITS_PER_CHANNEL * I2S_CHANNEL_COUNT * I2S_PIO_CYCLES_PER_BIT)

static PIO audio_pio = pio0;
static uint audio_sm;
static int dma_channels[2];
static uint32_t dma_buffers[2][I2S_DMA_FRAMES];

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
    uint32_t noise_state;
    bool adsr_enabled;
    bool note_off_pending;
    bool active;
} synth_voice_t;

static synth_voice_t voices[SYNTH_VOICE_COUNT];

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
} percussion_voice_t;

static percussion_voice_t percussion_voices[SYNTH_PERCUSSION_VOICE_COUNT];
static bool audio_initialized;
static volatile bool test_tone_enabled;
static volatile uint8_t test_tone_note = TEST_TONE_INITIAL_NOTE;
static volatile uint32_t dma_interrupt_count;
static volatile uint32_t underrun_count;
static volatile uint32_t clipped_frame_count;
static volatile uint32_t rendered_sample_frames;
static uint32_t actual_pio_clock_hz;
static uint32_t percussion_age;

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

static int16_t render_voice_sample(synth_voice_t *voice) {
    if (voice->waveform == 7u) {
        return render_white_noise_sample(voice);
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

static int16_t render_percussion_sample(percussion_voice_t *voice) {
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

static void voice_set_pitch_bend_locked(synth_voice_t *voice,
                                        int16_t pitch_bend,
                                        uint8_t bend_range_semitones) {
    voice->pitch_bend = pitch_bend;
    voice->bend_range_semitones = bend_range_semitones;
    voice->phase_increment = synth_midi_note_to_phase_increment_bent(
        voice->note, pitch_bend, bend_range_semitones);
}

static void voice_note_on_locked(synth_voice_t *voice,
                                 uint8_t midi_note,
                                 uint8_t velocity,
                                 uint8_t pan,
                                 uint8_t waveform,
                                 bool adsr_enabled) {
    const bool was_active =
        voice->active && voice->envelope.stage != SYNTH_ADSR_IDLE;
    const bool same_note_legato =
        was_active && voice->note_off_pending && voice->note == midi_note &&
        voice->waveform == waveform && voice->adsr_enabled == adsr_enabled;
    const bool restarting_envelope =
        !was_active || (!voice->adsr_enabled && adsr_enabled);
    voice->note_off_pending = false;
    if (restarting_envelope) {
        // Preserve phase when switching an active voice from ADSR bypass back
        // to the envelope, but start a fresh Attack stage.
        if (!was_active) {
            voice->phase = 0u;
        }
        synth_adsr_init(&voice->envelope,
                        SYNTH_SAMPLE_RATE_HZ,
                        SYNTH_ADSR_ATTACK_MS,
                        SYNTH_ADSR_DECAY_MS,
                        SYNTH_ADSR_SUSTAIN_Q15,
                        SYNTH_ADSR_RELEASE_MS);
    }

    voice->velocity_gain_q15 = velocity_gain_q15(velocity);
    voice->pan_left_gain_q15 = pan_gain_q15(127u - pan);
    voice->pan_right_gain_q15 = pan_gain_q15(pan);
    voice->note = midi_note;
    voice->waveform = waveform < SYNTH_WAVEFORM_COUNT ? waveform : 0u;
    voice->adsr_enabled = adsr_enabled;
    voice_set_pitch_bend_locked(voice,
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

static void voice_apply_note_off_locked(synth_voice_t *voice) {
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

static void voice_note_off_locked(synth_voice_t *voice) {
    if (voice->active) {
        // Defer the actual release until the renderer sees it. A Note On for
        // the same note can then cancel this pending gate-off, which gives
        // q8 same-note MML sequences true PSG-style legato without resetting
        // either oscillator phase or the ADSR level. The delay is at most one
        // 64-frame DMA block (2 ms at 32 kHz).
        voice->note_off_pending = true;
    }
}

static int find_percussion_voice_locked(void) {
    int selected = -1;
    uint32_t oldest_age = UINT32_MAX;
    for (uint voice_index = 0u;
         voice_index < SYNTH_PERCUSSION_VOICE_COUNT;
         ++voice_index) {
        if (!percussion_voices[voice_index].active) {
            return (int)voice_index;
        }
        if (selected < 0 || percussion_voices[voice_index].age < oldest_age) {
            selected = (int)voice_index;
            oldest_age = percussion_voices[voice_index].age;
        }
    }
    return selected;
}

static void percussion_voice_stop_locked(percussion_voice_t *voice) {
    voice->active = false;
    voice->has_next_sample = false;
}

static void percussion_voice_start_locked(percussion_voice_t *voice,
                                          const ima_adpcm_clip_t *clip,
                                          uint8_t velocity,
                                          uint8_t pan) {
    ima_adpcm_decoder_init(&voice->decoder, clip);
    if (!ima_adpcm_decoder_next(&voice->decoder, &voice->current_sample)) {
        percussion_voice_stop_locked(voice);
        return;
    }

    voice->has_next_sample =
        ima_adpcm_decoder_next(&voice->decoder, &voice->next_sample);
    voice->subframe = 0u;
    voice->age = ++percussion_age;
    voice->velocity_gain_q15 = velocity_gain_q15(velocity);
    voice->pan_left_gain_q15 = pan_gain_q15(127u - pan);
    voice->pan_right_gain_q15 = pan_gain_q15(pan);
    voice->active = true;
}

static void render_buffer(uint32_t *buffer) {
    for (uint frame = 0; frame < I2S_DMA_FRAMES; ++frame) {
        int32_t mix_left = 0;
        int32_t mix_right = 0;
        for (uint voice_index = 0u;
             voice_index < SYNTH_VOICE_COUNT;
             ++voice_index) {
            synth_voice_t *voice = &voices[voice_index];
            if (!voice->active) {
                continue;
            }

            if (voice->note_off_pending) {
                voice_apply_note_off_locked(voice);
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

        for (uint voice_index = 0u;
             voice_index < SYNTH_PERCUSSION_VOICE_COUNT;
             ++voice_index) {
            percussion_voice_t *voice = &percussion_voices[voice_index];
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
            ++clipped_frame_count;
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

        buffer[frame] = ((uint32_t)(uint16_t)(int16_t)output_left << 16) |
                        (uint32_t)(uint16_t)(int16_t)output_right;
    }
    rendered_sample_frames += I2S_DMA_FRAMES;
}

static void prepare_completed_dma_channel(uint buffer_index) {
    render_buffer(dma_buffers[buffer_index]);

    const int channel = dma_channels[buffer_index];
    dma_channel_set_read_addr(channel, dma_buffers[buffer_index], false);
    dma_channel_set_trans_count(channel, I2S_DMA_FRAMES, false);
}

static void __isr audio_dma_irq_handler(void) {
    const uint32_t channel0_mask = 1u << dma_channels[0];
    const uint32_t channel1_mask = 1u << dma_channels[1];
    const uint32_t pending = dma_hw->ints0 & (channel0_mask | channel1_mask);

    const bool both_channels_completed =
        pending == (channel0_mask | channel1_mask);
    if (both_channels_completed) {
        // Both halves completed before service, so the renderer missed its 2 ms
        // refill deadline at least once.
        ++underrun_count;
    }

    if (pending & channel0_mask) {
        dma_hw->ints0 = channel0_mask;
        ++dma_interrupt_count;
        prepare_completed_dma_channel(0);
    }

    if (pending & channel1_mask) {
        dma_hw->ints0 = channel1_mask;
        ++dma_interrupt_count;
        prepare_completed_dma_channel(1);
    }

    if (both_channels_completed) {
        // The second channel already attempted to chain to an empty first
        // channel. Restart the pair after both transfer counts are restored.
        dma_start_channel_mask(channel0_mask);
    }
}

static void configure_dma_channel(uint buffer_index, uint other_index) {
    const int channel = dma_channels[buffer_index];
    dma_channel_config config = dma_channel_get_default_config(channel);
    channel_config_set_transfer_data_size(&config, DMA_SIZE_32);
    channel_config_set_read_increment(&config, true);
    channel_config_set_write_increment(&config, false);
    channel_config_set_dreq(&config, pio_get_dreq(audio_pio, audio_sm, true));
    channel_config_set_chain_to(&config, dma_channels[other_index]);

    dma_channel_configure(channel,
                          &config,
                          &audio_pio->txf[audio_sm],
                          dma_buffers[buffer_index],
                          I2S_DMA_FRAMES,
                          false);
    dma_channel_set_irq0_enabled(channel, true);
}

void audio_i2s_init(void) {
    static_assert(SYNTH_WAVETABLE_SIZE == 1024u,
                  "The initial renderer requires a 1024-sample wavetable");
    static_assert(SYNTH_SAMPLE_RATE_HZ == PERCUSSION_SAMPLE_RATE_HZ * 2u,
                  "The percussion renderer expects a 2x 16 kHz to 32 kHz rate");
    static_assert(I2S_LRCK_PIN == I2S_BCK_PIN + 1u,
                  "PIO side-set requires LRCK immediately after BCK");

    for (uint voice_index = 0u;
         voice_index < SYNTH_VOICE_COUNT;
         ++voice_index) {
        voices[voice_index] = (synth_voice_t){0};
        voices[voice_index].noise_state =
            0x9e3779b9u * (voice_index + 1u);
        synth_adsr_init(&voices[voice_index].envelope,
                        SYNTH_SAMPLE_RATE_HZ,
                        SYNTH_ADSR_ATTACK_MS,
                        SYNTH_ADSR_DECAY_MS,
                        SYNTH_ADSR_SUSTAIN_Q15,
                        SYNTH_ADSR_RELEASE_MS);
    }
    for (uint voice_index = 0u;
         voice_index < SYNTH_PERCUSSION_VOICE_COUNT;
         ++voice_index) {
        percussion_voices[voice_index] = (percussion_voice_t){0};
    }
    percussion_age = 0u;

    audio_initialized = true;
    if (test_tone_enabled) {
        voice_note_on_locked(&voices[0],
                             test_tone_note,
                             127u,
                             64u,
                             0u,
                             true);
    }

    audio_sm = pio_claim_unused_sm(audio_pio, true);
    const uint offset = pio_add_program(audio_pio, &i2s_tx_program);

    const uint32_t sys_clock_hz = clock_get_hz(clk_sys);
    const uint32_t target_pio_clock_hz =
        SYNTH_SAMPLE_RATE_HZ * I2S_PIO_CYCLES_PER_FRAME;
    const uint32_t clock_divider_256 = (uint32_t)(
        ((uint64_t)sys_clock_hz * 256u + target_pio_clock_hz / 2u) /
        target_pio_clock_hz);
    assert(clock_divider_256 >= 256u);
    assert(clock_divider_256 <= (65535u * 256u + 255u));
    const uint16_t clock_divider_int = clock_divider_256 >> 8;
    const uint8_t clock_divider_frac = clock_divider_256 & 0xffu;
    actual_pio_clock_hz = (uint32_t)(
        ((uint64_t)sys_clock_hz * 256u + clock_divider_256 / 2u) /
        clock_divider_256);

    i2s_tx_program_init(audio_pio,
                        audio_sm,
                        offset,
                        I2S_DATA_PIN,
                        I2S_BCK_PIN,
                        clock_divider_int,
                        clock_divider_frac);

    dma_channels[0] = dma_claim_unused_channel(true);
    dma_channels[1] = dma_claim_unused_channel(true);

    render_buffer(dma_buffers[0]);
    render_buffer(dma_buffers[1]);

    configure_dma_channel(0, 1);
    configure_dma_channel(1, 0);

    irq_set_exclusive_handler(DMA_IRQ_0, audio_dma_irq_handler);
    irq_set_priority(DMA_IRQ_0, PICO_HIGHEST_IRQ_PRIORITY);
    irq_set_enabled(DMA_IRQ_0, true);

    dma_start_channel_mask(1u << dma_channels[0]);
    pio_sm_set_enabled(audio_pio, audio_sm, true);
}

void audio_i2s_voice_note_on(uint8_t voice_index,
                             uint8_t midi_note,
                             uint8_t velocity,
                             uint8_t pan,
                             uint8_t waveform) {
    audio_i2s_voice_note_on_bent(voice_index,
                                 midi_note,
                                 velocity,
                                 pan,
                                 waveform,
                                 SYNTH_MIDI_PITCH_BEND_CENTER,
                                 SYNTH_DEFAULT_PITCH_BEND_RANGE_SEMITONES);
}

void audio_i2s_voice_note_on_adsr(uint8_t voice_index,
                                  uint8_t midi_note,
                                  uint8_t velocity,
                                  uint8_t pan,
                                  uint8_t waveform,
                                  bool adsr_enabled) {
    if (voice_index >= SYNTH_VOICE_COUNT) {
        return;
    }
    const uint32_t interrupt_state = save_and_disable_interrupts();
    voice_note_on_locked(&voices[voice_index],
                         midi_note,
                         velocity,
                         pan,
                         waveform,
                         adsr_enabled);
    restore_interrupts(interrupt_state);
}

void audio_i2s_voice_note_on_bent(uint8_t voice_index,
                                  uint8_t midi_note,
                                  uint8_t velocity,
                                  uint8_t pan,
                                  uint8_t waveform,
                                  int16_t pitch_bend,
                                  uint8_t bend_range_semitones) {
    if (voice_index >= SYNTH_VOICE_COUNT) {
        return;
    }
    const uint32_t interrupt_state = save_and_disable_interrupts();
    voice_note_on_locked(&voices[voice_index],
                         midi_note,
                         velocity,
                         pan,
                         waveform,
                         true);
    voice_set_pitch_bend_locked(&voices[voice_index],
                                pitch_bend,
                                bend_range_semitones);
    restore_interrupts(interrupt_state);
}

void audio_i2s_voice_note_off(uint8_t voice_index) {
    if (voice_index >= SYNTH_VOICE_COUNT) {
        return;
    }
    const uint32_t interrupt_state = save_and_disable_interrupts();
    voice_note_off_locked(&voices[voice_index]);
    restore_interrupts(interrupt_state);
}

void audio_i2s_voice_set_pitch_bend(uint8_t voice_index,
                                    int16_t pitch_bend,
                                    uint8_t bend_range_semitones) {
    if (voice_index >= SYNTH_VOICE_COUNT) {
        return;
    }
    const uint32_t interrupt_state = save_and_disable_interrupts();
    voice_set_pitch_bend_locked(&voices[voice_index],
                                pitch_bend,
                                bend_range_semitones);
    restore_interrupts(interrupt_state);
}

void audio_i2s_all_notes_off(void) {
    const uint32_t interrupt_state = save_and_disable_interrupts();
    for (uint voice_index = 0u;
         voice_index < SYNTH_VOICE_COUNT;
         ++voice_index) {
        voices[voice_index].note_off_pending = false;
        voice_apply_note_off_locked(&voices[voice_index]);
    }
    for (uint voice_index = 0u;
         voice_index < SYNTH_PERCUSSION_VOICE_COUNT;
         ++voice_index) {
        percussion_voice_stop_locked(&percussion_voices[voice_index]);
    }
    restore_interrupts(interrupt_state);
}

void audio_i2s_percussion_trigger(percussion_sound_t sound,
                                  uint8_t velocity,
                                  uint8_t pan) {
    if (sound >= PERCUSSION_SOUND_COUNT || velocity == 0u) {
        return;
    }
    const ima_adpcm_clip_t *clip = percussion_sample_get(sound);
    if (clip == NULL) {
        return;
    }

    const uint32_t interrupt_state = save_and_disable_interrupts();
    const int voice_index = find_percussion_voice_locked();
    if (voice_index >= 0) {
        percussion_voice_start_locked(&percussion_voices[voice_index],
                                      clip,
                                      velocity,
                                      pan > 127u ? 127u : pan);
    }
    restore_interrupts(interrupt_state);
}

void audio_i2s_percussion_all_off(void) {
    const uint32_t interrupt_state = save_and_disable_interrupts();
    for (uint voice_index = 0u;
         voice_index < SYNTH_PERCUSSION_VOICE_COUNT;
         ++voice_index) {
        percussion_voice_stop_locked(&percussion_voices[voice_index]);
    }
    restore_interrupts(interrupt_state);
}

void audio_i2s_set_test_tone_enabled(bool enabled) {
    const bool changed = test_tone_enabled != enabled;
    test_tone_enabled = enabled;
    if (!audio_initialized || !changed) {
        return;
    }

    const uint32_t interrupt_state = save_and_disable_interrupts();
    if (enabled) {
        voice_note_on_locked(&voices[0],
                             test_tone_note,
                             127u,
                             64u,
                             0u,
                             true);
    } else {
        voice_note_off_locked(&voices[0]);
    }
    restore_interrupts(interrupt_state);
}

void audio_i2s_set_test_tone_note(uint8_t midi_note) {
    if (midi_note >= SYNTH_MIDI_NOTE_COUNT) {
        midi_note = SYNTH_MIDI_NOTE_COUNT - 1u;
    }

    test_tone_note = midi_note;
    if (!audio_initialized || !test_tone_enabled) {
        return;
    }

    const uint32_t interrupt_state = save_and_disable_interrupts();
    voices[0].note = midi_note;
    voice_set_pitch_bend_locked(&voices[0],
                                SYNTH_MIDI_PITCH_BEND_CENTER,
                                SYNTH_DEFAULT_PITCH_BEND_RANGE_SEMITONES);
    restore_interrupts(interrupt_state);
}

audio_i2s_status_t audio_i2s_get_status(void) {
    const uint32_t interrupt_state = save_and_disable_interrupts();
    uint8_t active_voice_count = 0u;
    for (uint voice_index = 0u;
         voice_index < SYNTH_VOICE_COUNT;
         ++voice_index) {
        if (voices[voice_index].active) {
            ++active_voice_count;
        }
    }
    uint8_t active_percussion_count = 0u;
    for (uint voice_index = 0u;
         voice_index < SYNTH_PERCUSSION_VOICE_COUNT;
         ++voice_index) {
        if (percussion_voices[voice_index].active) {
            ++active_percussion_count;
        }
    }
    const audio_i2s_status_t status = {
        .dma_interrupt_count = dma_interrupt_count,
        .underrun_count = underrun_count,
        .clipped_frame_count = clipped_frame_count,
        .sample_frames = rendered_sample_frames,
        .pio_clock_hz = actual_pio_clock_hz,
        .active_voice_count = active_voice_count,
        .active_percussion_count = active_percussion_count,
        .test_tone_enabled = test_tone_enabled,
        .test_tone_note = test_tone_note,
        .envelope_stage = voices[0].envelope.stage,
        .envelope_level_q15 =
            (uint16_t)synth_adsr_level_q15(&voices[0].envelope),
    };
    restore_interrupts(interrupt_state);
    return status;
}
