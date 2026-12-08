#include "midi_parser.h"

#include <stddef.h>

static uint8_t message_data_length(uint8_t status) {
    const uint8_t command = status & 0xf0u;
    return command == 0xc0u || command == 0xd0u ? 1u : 2u;
}

void midi_parser_init(midi_parser_t *parser) {
    *parser = (midi_parser_t){0};
}

bool midi_parser_feed(midi_parser_t *parser,
                      uint8_t byte,
                      midi_message_t *message) {
    if ((byte & 0x80u) != 0u) {
        // MIDI realtime messages may occur between any two bytes, including
        // in the middle of a running-status message.
        if (byte >= 0xf8u) {
            return false;
        }

        if (byte == 0xf0u) {
            parser->in_sysex = true;
            parser->running_status = 0u;
            parser->data_count = 0u;
            return false;
        }
        if (byte == 0xf7u) {
            parser->in_sysex = false;
            parser->data_count = 0u;
            return false;
        }
        if (parser->in_sysex) {
            return false;
        }

        // System common messages are not needed by this instrument. They
        // cancel running status; their data bytes are ignored until the next
        // channel status byte.
        if (byte >= 0xf1u) {
            parser->running_status = 0u;
            parser->data_count = 0u;
            return false;
        }

        parser->running_status = byte;
        parser->data_count = 0u;
        return false;
    }

    if (parser->in_sysex || parser->running_status < 0x80u ||
        parser->running_status >= 0xf0u) {
        return false;
    }

    const uint8_t required = message_data_length(parser->running_status);
    if (parser->data_count < sizeof(parser->data)) {
        parser->data[parser->data_count++] = byte;
    } else {
        parser->data_count = 0u;
        return false;
    }

    if (parser->data_count < required) {
        return false;
    }

    if (message != NULL) {
        message->status = parser->running_status;
        message->data1 = parser->data[0];
        message->data2 = required > 1u ? parser->data[1] : 0u;
    }
    parser->data_count = 0u;
    return true;
}
