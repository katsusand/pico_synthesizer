#ifndef MIDI_PARSER_H
#define MIDI_PARSER_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint8_t status;
    uint8_t data1;
    uint8_t data2;
} midi_message_t;

typedef struct {
    uint8_t running_status;
    uint8_t data[2];
    uint8_t data_count;
    bool in_sysex;
} midi_parser_t;

void midi_parser_init(midi_parser_t *parser);

// Returns true only when a complete MIDI channel message is emitted.
// System common and system exclusive messages are consumed and ignored;
// realtime bytes are ignored without disturbing the current message.
bool midi_parser_feed(midi_parser_t *parser,
                      uint8_t byte,
                      midi_message_t *message);

#endif
