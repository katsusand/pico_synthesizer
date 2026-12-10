#ifndef MIDI_UART_H
#define MIDI_UART_H

#include <stdbool.h>
#include <stdint.h>

#include "midi_synth.h"
#include "board_config.h"

void midi_init(void);

// Dispatches every complete message received so far (the UART interrupt
// fills a ring buffer). before_first_message, if not NULL, is called once
// before the first message of this call is dispatched, so the caller can stop
// other sources sharing the voices. Bytes that carry no message for this
// synth (MIDI realtime, CYD packets for other nodes) do not trigger it.
// Returns true if a message was handled.
bool midi_poll(void (*before_first_message)(void));

bool midi_has_active_notes(void);
void midi_all_notes_off(void);
midi_status_t midi_get_status(void);

#endif
