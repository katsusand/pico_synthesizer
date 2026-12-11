#ifndef CYD_DISPATCH_H
#define CYD_DISPATCH_H

// Packet DATA dispatch shared by the firmware (midi_uart.c) and the host
// tools: command 70 (MIDI), 71 (reset) and 72 (sound effect definition) over a
// midi_parser and a midi_synth. Plain C with no Pico SDK headers.

#include <stdbool.h>
#include <stdint.h>

#include "midi_parser.h"
#include "midi_synth.h"

typedef struct {
    midi_parser_t parser;
    midi_synth_t *synth;
} cyd_dispatch_t;

void cyd_dispatch_init(cyd_dispatch_t *dispatch, midi_synth_t *synth);

// Handles the DATA of one accepted packet (command byte first). Running
// status is valid only inside one 70 packet. Counts packets and packet_errors
// in synth->status. Returns true if the packet was accepted.
bool cyd_dispatch_packet_data(cyd_dispatch_t *dispatch,
                              const uint8_t *data,
                              uint8_t length);

#endif
