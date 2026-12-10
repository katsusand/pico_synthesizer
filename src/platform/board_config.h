#ifndef BOARD_CONFIG_H
#define BOARD_CONFIG_H

// XIAO RP2040 + Expansion Base: pins, UART input and the I2S buffer.
// Sound settings are in synth/synth_config.h.

#include "synth_config.h"

#define I2S_DMA_FRAMES              64u
#define I2S_BCK_PIN                  2u // XIAO D8 / SD SCK
#define I2S_LRCK_PIN                 3u // XIAO D10 / SD MOSI; must follow BCK
#define I2S_DATA_PIN                 4u // XIAO D9 / SD MISO

#define TEST_TONE_BUTTON_PIN       27u // XIAO D1 / expansion USER button
#define TEST_TONE_INITIAL_NOTE     60u
#define TEST_TONE_DEBOUNCE_MS      20u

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
//      JVS-like packets addressed to 0x10 (input/cyd_packet.h).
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

#endif
