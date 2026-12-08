#ifndef MIDI_H
#define MIDI_H

#include <stdbool.h>
#include <stdint.h>

#include "synth_config.h"

#define MIDI_CHANNEL_COUNT 16u
#define MIDI_DEFAULT_PITCH_BEND_RANGE_SEMITONES \
    SYNTH_DEFAULT_PITCH_BEND_RANGE_SEMITONES

typedef struct {
    uint32_t received_bytes;
    uint32_t received_messages;
    uint32_t note_on_count;
    uint32_t note_off_count;
    uint32_t pitch_bend_count;
    uint8_t active_note_count;
} midi_status_t;

void midi_init(void);

// Poll the non-blocking MIDI UART and dispatch all complete messages.
bool midi_poll(void);

bool midi_input_pending(void);
bool midi_has_active_notes(void);
void midi_all_notes_off(void);
midi_status_t midi_get_status(void);

#endif
