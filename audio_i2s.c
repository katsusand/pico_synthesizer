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
#include "synth_config.h"
#include "synth_engine.h"
#include "synth_pitch.h"

#define I2S_BITS_PER_CHANNEL 16u
#define I2S_CHANNEL_COUNT 2u
#define I2S_PIO_CYCLES_PER_BIT 2u
#define I2S_PIO_CYCLES_PER_FRAME \
    (I2S_BITS_PER_CHANNEL * I2S_CHANNEL_COUNT * I2S_PIO_CYCLES_PER_BIT)

// The synthesizer state lives in synth_engine (plain C). This file owns the
// I2S PIO, the DMA double buffer and the interrupt that renders into it.
// Every call from the main loop changes the engine with interrupts disabled,
// because the DMA interrupt renders from the same state.

static PIO audio_pio = pio0;
static uint audio_sm;
static int dma_channels[2];
static uint32_t dma_buffers[2][I2S_DMA_FRAMES];

static synth_engine_t engine;
static bool audio_initialized;
static volatile bool test_tone_enabled;
static volatile uint8_t test_tone_note = TEST_TONE_INITIAL_NOTE;
static volatile uint32_t dma_interrupt_count;
static volatile uint32_t underrun_count;
static volatile uint32_t rendered_sample_frames;
static uint32_t actual_pio_clock_hz;

static void render_buffer(uint32_t *buffer) {
    synth_engine_render(&engine, buffer, I2S_DMA_FRAMES);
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
    static_assert(I2S_LRCK_PIN == I2S_BCK_PIN + 1u,
                  "PIO side-set requires LRCK immediately after BCK");

    synth_engine_init(&engine);

    audio_initialized = true;
    if (test_tone_enabled) {
        synth_engine_note_on(&engine, 0u, test_tone_note, 127u, 64u, 0u, true);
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
    const uint32_t interrupt_state = save_and_disable_interrupts();
    synth_engine_note_on(&engine,
                         voice_index,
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
    const uint32_t interrupt_state = save_and_disable_interrupts();
    synth_engine_note_on_bent(&engine,
                              voice_index,
                              midi_note,
                              velocity,
                              pan,
                              waveform,
                              pitch_bend,
                              bend_range_semitones);
    restore_interrupts(interrupt_state);
}

void audio_i2s_voice_note_off(uint8_t voice_index) {
    const uint32_t interrupt_state = save_and_disable_interrupts();
    synth_engine_note_off(&engine, voice_index);
    restore_interrupts(interrupt_state);
}

void audio_i2s_voice_set_pitch_bend(uint8_t voice_index,
                                    int16_t pitch_bend,
                                    uint8_t bend_range_semitones) {
    const uint32_t interrupt_state = save_and_disable_interrupts();
    synth_engine_set_pitch_bend(&engine,
                                voice_index,
                                pitch_bend,
                                bend_range_semitones);
    restore_interrupts(interrupt_state);
}

void audio_i2s_all_notes_off(void) {
    const uint32_t interrupt_state = save_and_disable_interrupts();
    synth_engine_all_notes_off(&engine);
    restore_interrupts(interrupt_state);
}

void audio_i2s_percussion_trigger(percussion_sound_t sound,
                                  uint8_t velocity,
                                  uint8_t pan) {
    const uint32_t interrupt_state = save_and_disable_interrupts();
    synth_engine_percussion_trigger(&engine, sound, velocity, pan);
    restore_interrupts(interrupt_state);
}

void audio_i2s_percussion_all_off(void) {
    const uint32_t interrupt_state = save_and_disable_interrupts();
    synth_engine_percussion_all_off(&engine);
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
        synth_engine_note_on(&engine, 0u, test_tone_note, 127u, 64u, 0u, true);
    } else {
        synth_engine_note_off(&engine, 0u);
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
    synth_engine_set_voice_note(&engine, 0u, midi_note);
    restore_interrupts(interrupt_state);
}

audio_i2s_status_t audio_i2s_get_status(void) {
    const uint32_t interrupt_state = save_and_disable_interrupts();
    const audio_i2s_status_t status = {
        .dma_interrupt_count = dma_interrupt_count,
        .underrun_count = underrun_count,
        .clipped_frame_count = engine.clipped_frame_count,
        .sample_frames = rendered_sample_frames,
        .pio_clock_hz = actual_pio_clock_hz,
        .active_voice_count = synth_engine_active_voice_count(&engine),
        .active_percussion_count =
            synth_engine_active_percussion_count(&engine),
        .test_tone_enabled = test_tone_enabled,
        .test_tone_note = test_tone_note,
        .envelope_stage = engine.voices[0].envelope.stage,
        .envelope_level_q15 =
            (uint16_t)synth_adsr_level_q15(&engine.voices[0].envelope),
    };
    restore_interrupts(interrupt_state);
    return status;
}
