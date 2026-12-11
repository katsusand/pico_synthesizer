#ifndef CYD_PACKET_H
#define CYD_PACKET_H

// Receiver for the CYD game engine's sound packets: the JVS-like framing of
// cyd_game_engine (docs/uart_pad.md "Packet Format", docs/sound.md).
//
//   E0 | DST | LEN | DATA... | SUM
//   LEN = DATA bytes + 1, SUM = (DST + LEN + DATA) & 0xFF on unescaped bytes.
//   After SYNC, E0 is sent as D0 DF and D0 as D0 CF.
//
// The synth is a receive-only node at CYD_PACKET_ADDR_SYNTH and never replies.
// Broadcast (0xFF) is ignored on purpose: the CYD broadcasts a pad reset about
// once a second while the pad is unplugged.
//
// Plain C with no Pico SDK headers.

#include <stdbool.h>
#include <stdint.h>

#define CYD_PACKET_SYNC 0xe0u
#define CYD_PACKET_ESCAPE 0xd0u
#define CYD_PACKET_ADDR_SYNTH 0x10u

// Largest DATA (command byte included) the sender uses (PAD_PROTO_MAX_DATA).
#define CYD_PACKET_MAX_DATA 32u

#define CYD_PACKET_CMD_MIDI 0x70u  // + MIDI bytes
#define CYD_PACKET_CMD_RESET 0x71u // all sound off, back to power-on state
#define CYD_PACKET_CMD_SE_DEFINE 0x72u // + slot, offset, bytes (SE definition)

typedef enum {
    CYD_PACKET_NONE = 0,  // nothing complete yet
    CYD_PACKET_ACCEPTED,  // a packet for this node: data / data_len are valid
    CYD_PACKET_OTHER_DST, // a valid packet for another node, ignored
    CYD_PACKET_ERR_SUM,   // complete but SUM mismatched, dropped
    CYD_PACKET_ERR_LENGTH // LEN 0 or DATA too long, ignored until next SYNC
} cyd_packet_result_t;

typedef struct {
    uint8_t state;    // internal
    bool escape;      // internal: the previous byte was D0
    uint8_t pos;      // internal: DATA bytes received
    uint8_t sum;      // internal: running SUM
    uint8_t dst;      // DST of the current packet
    uint8_t data_len; // DATA bytes, SUM excluded (LEN - 1)
    uint8_t data[CYD_PACKET_MAX_DATA];
} cyd_packet_decoder_t;

void cyd_packet_decoder_init(cyd_packet_decoder_t *decoder);

// Feeds one received byte. E0 always starts a new packet, also in the middle
// of one (what came before is dropped).
cyd_packet_result_t cyd_packet_decoder_feed(cyd_packet_decoder_t *decoder,
                                            uint8_t byte);

#endif
