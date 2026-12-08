#ifndef MIDI_H
#define MIDI_H

#include <stdbool.h>
#include <stdint.h>

#include "midi_synth.h"
#include "synth_config.h"

void midi_init(void);

// Poll the non-blocking MIDI UART and dispatch all complete messages.
bool midi_poll(void);

bool midi_input_pending(void);
bool midi_has_active_notes(void);
void midi_all_notes_off(void);
midi_status_t midi_get_status(void);

#endif
