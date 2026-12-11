#include "cyd_dispatch.h"

#include "cyd_packet.h"

void cyd_dispatch_init(cyd_dispatch_t *dispatch, midi_synth_t *synth) {
    midi_parser_init(&dispatch->parser);
    dispatch->synth = synth;
}

static void feed_midi_byte(cyd_dispatch_t *dispatch, uint8_t byte) {
    midi_message_t message;
    if (midi_parser_feed(&dispatch->parser, byte, &message)) {
        ++dispatch->synth->status.received_messages;
        midi_synth_dispatch(dispatch->synth, &message);
    }
}

bool cyd_dispatch_packet_data(cyd_dispatch_t *dispatch,
                              const uint8_t *data,
                              uint8_t length) {
    midi_synth_t *const synth = dispatch->synth;
    if (length == 0u || length > CYD_PACKET_MAX_DATA) {
        ++synth->status.packet_errors;
        return false;
    }
    switch (data[0]) {
        case CYD_PACKET_CMD_MIDI:
            ++synth->status.packets;
            // Running status is valid only inside one packet, so a lost
            // packet cannot corrupt the next one.
            midi_parser_init(&dispatch->parser);
            for (uint8_t i = 1u; i < length; ++i) {
                feed_midi_byte(dispatch, data[i]);
            }
            midi_parser_init(&dispatch->parser);
            return true;
        case CYD_PACKET_CMD_RESET:
            ++synth->status.packets;
            midi_parser_init(&dispatch->parser);
            midi_synth_reset(synth);
            return true;
        case CYD_PACKET_CMD_SE_DEFINE:
            // 72 slot offset bytes... (at least one byte)
            if (length >= 4u &&
                midi_synth_se_define(synth,
                                     data[1],
                                     data[2],
                                     &data[3],
                                     (uint8_t)(length - 3u))) {
                ++synth->status.packets;
                return true;
            }
            ++synth->status.packet_errors;
            return false;
        default:
            ++synth->status.packet_errors;
            return false;
    }
}
