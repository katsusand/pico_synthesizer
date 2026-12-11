#ifndef MIDI_UART_H
#define MIDI_UART_H

#include <stdbool.h>
#include <stdint.h>

#include "midi_synth.h"
#include "board_config.h"

void midi_init(void);

// Dispatches every complete packet received so far (the UART interrupt fills
// a ring buffer).
void midi_poll(void);

// Handles the DATA part of one packet (command byte first, e.g. 70 90 3C 64),
// the same path the UART takes. Used by the console to inject packets.
// Returns false (and counts a packet error) for an empty or too long DATA or
// an unknown command.
bool midi_dispatch_packet_data(const uint8_t *data, uint8_t length);

midi_status_t midi_get_status(void);

#endif
