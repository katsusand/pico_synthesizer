#ifndef SYNTH_CONFIG_H
#define SYNTH_CONFIG_H

#define SYNTH_SAMPLE_RATE_HZ       32000u
#define SYNTH_WAVETABLE_BITS       10u
#define SYNTH_WAVETABLE_SIZE       (1u << SYNTH_WAVETABLE_BITS)
#define SYNTH_WAVETABLE_INDEX_MASK (SYNTH_WAVETABLE_SIZE - 1u)
#define SYNTH_PHASE_FRACTION_BITS  (32u - SYNTH_WAVETABLE_BITS)
#define SYNTH_VOICE_COUNT            8u
#define SYNTH_PERCUSSION_VOICE_COUNT 8u
#define SYNTH_DEFAULT_PITCH_BEND_RANGE_SEMITONES 2u
// Fixed 8-voice headroom. With the renderer's 12-bit-to-16-bit output scale
// and equal-power pan, this keeps even full-level hard-panned unison voices
// within the signed 16-bit output range before the final safety clamp.
#define SYNTH_VOICE_MIX_GAIN_Q15   8192u // 0.25 in Q1.15
#define SYNTH_PERCUSSION_MIX_GAIN_Q15 4096u // 0.125 in Q1.15
// Waveforms: 0 sine, 1..3 pulse (1/2, 1/4, 1/8), 4 triangle, 5 rising saw,
// 6 falling saw, 7 white noise, 8 PSG noise (15-bit LFSR, long period),
// 9 PSG noise (short period, metallic). PSG noise is clocked at 16x the note
// frequency, so the note number sets its colour.
#define SYNTH_WAVEFORM_COUNT        10u
#define SYNTH_WAVEFORM_WHITE_NOISE   7u
#define SYNTH_WAVEFORM_PSG_NOISE     8u
#define SYNTH_WAVEFORM_PSG_NOISE_SHORT 9u
#define SYNTH_PULSE_PEAK_LEVEL     1448u // 2047 / sqrt(2), RMS-match sine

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

// MIDI IN uses the hardware UART. USB CDC remains the debug/MML console.
#define MIDI_UART_INDEX             0u
#define MIDI_UART_TX_PIN            0u // XIAO D6; future MIDI OUT
#define MIDI_UART_RX_PIN            1u // XIAO D7; MIDI IN

// UART input protocol (CMake option SYNTH_INPUT_CYD_PACKETS):
//   0: plain MIDI IN, 31250 bps.
//   1: sound packets from the CYD game engine, 115200 bps: MIDI bytes in
//      JVS-like packets addressed to 0x10 (cyd_packet.h).
#ifndef SYNTH_INPUT_CYD_PACKETS
#define SYNTH_INPUT_CYD_PACKETS     0
#endif
#if SYNTH_INPUT_CYD_PACKETS
#define MIDI_UART_BAUD_RATE     115200u
#else
#define MIDI_UART_BAUD_RATE      31250u
#endif
// Received bytes wait here between the UART interrupt and the main loop.
// Must be a power of two. 256 bytes is 22 ms at 115200 bps.
#define MIDI_RX_RING_SIZE          256u
#define MIDI_PERCUSSION_CHANNEL      9u // MIDI channel 10, zero-based

#endif
