#ifndef SYNTH_CONFIG_H
#define SYNTH_CONFIG_H

#define SYNTH_SAMPLE_RATE_HZ       32000u
#define SYNTH_WAVETABLE_BITS       10u
#define SYNTH_WAVETABLE_SIZE       (1u << SYNTH_WAVETABLE_BITS)
#define SYNTH_WAVETABLE_INDEX_MASK (SYNTH_WAVETABLE_SIZE - 1u)
#define SYNTH_PHASE_FRACTION_BITS  (32u - SYNTH_WAVETABLE_BITS)

#define I2S_DMA_FRAMES              64u
#define I2S_BCK_PIN                  2u // XIAO D8 / SD SCK
#define I2S_LRCK_PIN                 3u // XIAO D10 / SD MOSI; must follow BCK
#define I2S_DATA_PIN                 4u // XIAO D9 / SD MISO

#define TEST_TONE_BUTTON_PIN       27u // XIAO D1 / expansion USER button
#define TEST_TONE_INITIAL_NOTE     60u
#define TEST_TONE_DEBOUNCE_MS      20u

#define SYNTH_ADSR_ATTACK_MS       20u
#define SYNTH_ADSR_DECAY_MS       180u
#define SYNTH_ADSR_SUSTAIN_Q15  22937u // 70% of Q1.15 full scale
#define SYNTH_ADSR_RELEASE_MS     300u

// The expansion board SD slot is not used. Keep its active-low CS deasserted
// before starting I2S on the three pins otherwise shared with the SD socket.
#define EXPANSION_SD_CS_PIN        28u // XIAO D2 / SD CS

// Reserved for the MIDI implementation. USB CDC is the debug/MML console.
#define MIDI_UART_INDEX             0u
#define MIDI_UART_TX_PIN            0u // XIAO D6; future MIDI OUT
#define MIDI_UART_RX_PIN            1u // XIAO D7; MIDI IN
#define MIDI_UART_BAUD_RATE      31250u

#endif
