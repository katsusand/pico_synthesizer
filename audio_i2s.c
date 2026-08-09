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

static uint32_t phase;
static volatile uint32_t phase_increment;
static synth_adsr_t test_tone_envelope;
static bool envelope_gate_enabled;
static volatile bool test_tone_enabled;
static volatile uint8_t test_tone_note = TEST_TONE_INITIAL_NOTE;
static volatile uint32_t dma_interrupt_count;
static volatile uint32_t underrun_count;
static volatile uint32_t rendered_sample_frames;
static uint32_t actual_pio_clock_hz;

static int16_t render_sine_sample(void) {
    const uint32_t index = phase >> SYNTH_PHASE_FRACTION_BITS;
    const uint32_t next_index = (index + 1u) & SYNTH_WAVETABLE_INDEX_MASK;

    // Use the upper 15 fractional bits for Q1.15 interpolation. The wavetable
    // remains 12-bit, and the intermediate product fits comfortably in int32_t.
    const uint32_t fraction =
        (phase >> (SYNTH_PHASE_FRACTION_BITS - 15u)) & 0x7fffu;
    const int32_t sample0 = waveform_sine[index];
    const int32_t delta = (int32_t)waveform_sine[next_index] - sample0;
    const int32_t interpolated = sample0 + ((delta * (int32_t)fraction) >> 15);

    phase += phase_increment;
    return (int16_t)interpolated;
}

static uint32_t update_test_tone_envelope(void) {
    const bool gate_enabled = test_tone_enabled;
    if (gate_enabled != envelope_gate_enabled) {
        if (gate_enabled) {
            synth_adsr_gate_on(&test_tone_envelope);
        } else {
            synth_adsr_gate_off(&test_tone_envelope);
        }
        envelope_gate_enabled = gate_enabled;
    }

    return synth_adsr_process(&test_tone_envelope);
}

static void render_buffer(uint32_t *buffer) {
    for (uint frame = 0; frame < I2S_DMA_FRAMES; ++frame) {
        // The initial single-voice test tone uses approximately -6 dBFS peak.
        // The final mixer will replace this temporary output scaling.
        const int32_t unscaled_output = render_sine_sample() * 8;
        const int32_t gain_q15 = (int32_t)update_test_tone_envelope();
        const int16_t output =
            (int16_t)((unscaled_output * gain_q15) >> 15);
        buffer[frame] = ((uint32_t)(uint16_t)output << 16) |
                        (uint32_t)(uint16_t)output;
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
    static_assert(I2S_LRCK_PIN == I2S_BCK_PIN + 1u,
                  "PIO side-set requires LRCK immediately after BCK");

    phase = 0;
    envelope_gate_enabled = false;
    synth_adsr_init(&test_tone_envelope,
                    SYNTH_SAMPLE_RATE_HZ,
                    SYNTH_ADSR_ATTACK_MS,
                    SYNTH_ADSR_DECAY_MS,
                    SYNTH_ADSR_SUSTAIN_Q15,
                    SYNTH_ADSR_RELEASE_MS);
    phase_increment = synth_midi_note_to_phase_increment(test_tone_note);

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

void audio_i2s_set_test_tone_enabled(bool enabled) {
    test_tone_enabled = enabled;
}

void audio_i2s_set_test_tone_note(uint8_t midi_note) {
    if (midi_note >= SYNTH_MIDI_NOTE_COUNT) {
        midi_note = SYNTH_MIDI_NOTE_COUNT - 1u;
    }

    phase_increment = synth_midi_note_to_phase_increment(midi_note);
    test_tone_note = midi_note;
}

audio_i2s_status_t audio_i2s_get_status(void) {
    const uint32_t interrupt_state = save_and_disable_interrupts();
    const audio_i2s_status_t status = {
        .dma_interrupt_count = dma_interrupt_count,
        .underrun_count = underrun_count,
        .sample_frames = rendered_sample_frames,
        .pio_clock_hz = actual_pio_clock_hz,
        .test_tone_enabled = test_tone_enabled,
        .test_tone_note = test_tone_note,
        .envelope_stage = test_tone_envelope.stage,
        .envelope_level_q15 =
            (uint16_t)synth_adsr_level_q15(&test_tone_envelope),
    };
    restore_interrupts(interrupt_state);
    return status;
}
