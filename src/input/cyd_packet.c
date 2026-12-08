#include "cyd_packet.h"

enum {
    STATE_WAIT_SYNC = 0,
    STATE_DST,
    STATE_LEN,
    STATE_DATA,
    STATE_SUM,
    STATE_SKIP, // bad LEN: ignore bytes until the next SYNC
};

void cyd_packet_decoder_init(cyd_packet_decoder_t *decoder) {
    *decoder = (cyd_packet_decoder_t){0};
    decoder->state = STATE_WAIT_SYNC;
}

static cyd_packet_result_t take(cyd_packet_decoder_t *decoder, uint8_t byte) {
    switch (decoder->state) {
        case STATE_DST:
            decoder->dst = byte;
            decoder->sum = byte;
            decoder->state = STATE_LEN;
            return CYD_PACKET_NONE;

        case STATE_LEN:
            decoder->sum = (uint8_t)(decoder->sum + byte);
            if (byte == 0u || byte - 1u > CYD_PACKET_MAX_DATA) {
                decoder->state = STATE_SKIP;
                return CYD_PACKET_ERR_LENGTH;
            }
            decoder->data_len = (uint8_t)(byte - 1u);
            decoder->pos = 0u;
            decoder->state =
                decoder->data_len == 0u ? STATE_SUM : STATE_DATA;
            return CYD_PACKET_NONE;

        case STATE_DATA:
            decoder->data[decoder->pos++] = byte;
            decoder->sum = (uint8_t)(decoder->sum + byte);
            if (decoder->pos == decoder->data_len) {
                decoder->state = STATE_SUM;
            }
            return CYD_PACKET_NONE;

        case STATE_SUM:
            decoder->state = STATE_WAIT_SYNC;
            if (byte != decoder->sum) {
                return CYD_PACKET_ERR_SUM;
            }
            return decoder->dst == CYD_PACKET_ADDR_SYNTH
                       ? CYD_PACKET_ACCEPTED
                       : CYD_PACKET_OTHER_DST;

        default:
            return CYD_PACKET_NONE;
    }
}

cyd_packet_result_t cyd_packet_decoder_feed(cyd_packet_decoder_t *decoder,
                                            uint8_t byte) {
    if (byte == CYD_PACKET_SYNC) {
        decoder->state = STATE_DST;
        decoder->escape = false;
        return CYD_PACKET_NONE;
    }
    if (decoder->state == STATE_WAIT_SYNC || decoder->state == STATE_SKIP) {
        return CYD_PACKET_NONE;
    }
    if (decoder->escape) {
        decoder->escape = false;
        byte = (uint8_t)(byte + 1u);
    } else if (byte == CYD_PACKET_ESCAPE) {
        decoder->escape = true;
        return CYD_PACKET_NONE;
    }
    return take(decoder, byte);
}
