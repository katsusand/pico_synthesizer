#ifndef BOARD_CONFIG_H
#define BOARD_CONFIG_H

// XIAO RP2040 + Expansion Base: pins, UART input and the I2S buffer.
// Sound settings are in synth/synth_config.h.

#include "synth_config.h"

#define I2S_DMA_FRAMES              64u
#define I2S_BCK_PIN                  2u // XIAO D8 / SD SCK
#define I2S_LRCK_PIN                 3u // XIAO D10 / SD MOSI; must follow BCK
#define I2S_DATA_PIN                 4u // XIAO D9 / SD MISO

// The expansion board SD slot is not used. Keep its active-low CS deasserted
// before starting I2S on the three pins otherwise shared with the SD socket.
#define EXPANSION_SD_CS_PIN        28u // XIAO D2 / SD CS

// The UART receives the CYD game engine's sound packets (input/cyd_packet.h):
// MIDI bytes in JVS-like packets addressed to 0x10, 115200 bps, receive only.
// USB CDC is the debug console.
#define MIDI_UART_INDEX             0u
#define MIDI_UART_TX_PIN            0u // XIAO D6; not used
#define MIDI_UART_RX_PIN            1u // XIAO D7; from the CYD TX
#define MIDI_UART_BAUD_RATE     115200u
// Received bytes wait here between the UART interrupt and the main loop.
// Must be a power of two. 256 bytes is 22 ms at 115200 bps.
#define MIDI_RX_RING_SIZE          256u

#endif
