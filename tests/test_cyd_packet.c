#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "cyd_packet.h"

// Encodes like the CYD side (pad_proto_encode): SYNC, then DST LEN DATA SUM
// with E0 -> D0 DF and D0 -> D0 CF.
static size_t encode(uint8_t dst,
                     const uint8_t *data,
                     size_t len,
                     uint8_t *out) {
    size_t n = 0u;
    uint8_t raw[3u + 255u];
    size_t raw_len = 0u;
    raw[raw_len++] = dst;
    raw[raw_len++] = (uint8_t)(len + 1u);
    uint8_t sum = (uint8_t)(dst + len + 1u);
    for (size_t i = 0u; i < len; ++i) {
        raw[raw_len++] = data[i];
        sum = (uint8_t)(sum + data[i]);
    }
    raw[raw_len++] = sum;

    out[n++] = CYD_PACKET_SYNC;
    for (size_t i = 0u; i < raw_len; ++i) {
        if (raw[i] == CYD_PACKET_SYNC || raw[i] == CYD_PACKET_ESCAPE) {
            out[n++] = CYD_PACKET_ESCAPE;
            out[n++] = (uint8_t)(raw[i] - 1u);
        } else {
            out[n++] = raw[i];
        }
    }
    return n;
}

static cyd_packet_result_t feed_all(cyd_packet_decoder_t *decoder,
                                    const uint8_t *bytes,
                                    size_t len) {
    cyd_packet_result_t last = CYD_PACKET_NONE;
    for (size_t i = 0u; i < len; ++i) {
        const cyd_packet_result_t result =
            cyd_packet_decoder_feed(decoder, bytes[i]);
        if (result != CYD_PACKET_NONE) {
            assert(i == len - 1u); // results only on the last byte
            last = result;
        }
    }
    return last;
}

static void test_doc_example(void) {
    // docs/sound.md: Note On C4, velocity 100, ch 1.
    const uint8_t wire[] = {0xe0, 0x10, 0x05, 0x70, 0x90, 0x3c, 0x64, 0xb5};
    cyd_packet_decoder_t decoder;
    cyd_packet_decoder_init(&decoder);
    assert(feed_all(&decoder, wire, sizeof wire) == CYD_PACKET_ACCEPTED);
    assert(decoder.dst == CYD_PACKET_ADDR_SYNTH);
    assert(decoder.data_len == 4u);
    const uint8_t expected[] = {0x70, 0x90, 0x3c, 0x64};
    assert(memcmp(decoder.data, expected, sizeof expected) == 0);
}

static void test_escaped_pitch_bend_and_pressure(void) {
    // E0 (pitch bend) and D0 (channel pressure) inside DATA are escaped.
    const uint8_t data[] = {0x70, 0xe0, 0x00, 0x40, 0xd0, 0x7f};
    uint8_t wire[64];
    const size_t n = encode(0x10u, data, sizeof data, wire);
    assert(n > sizeof data + 4u);

    cyd_packet_decoder_t decoder;
    cyd_packet_decoder_init(&decoder);
    assert(feed_all(&decoder, wire, n) == CYD_PACKET_ACCEPTED);
    assert(decoder.data_len == sizeof data);
    assert(memcmp(decoder.data, data, sizeof data) == 0);
}

static void test_other_addresses_are_ignored(void) {
    cyd_packet_decoder_t decoder;
    cyd_packet_decoder_init(&decoder);

    // The pad's switch read (E0 01 04 20 01 02 28) and a broadcast reset.
    const uint8_t pad_poll[] = {0xe0, 0x01, 0x04, 0x20, 0x01, 0x02, 0x28};
    assert(feed_all(&decoder, pad_poll, sizeof pad_poll) ==
           CYD_PACKET_OTHER_DST);

    const uint8_t reset[] = {0xf0, 0xd9};
    uint8_t wire[16];
    const size_t n = encode(0xffu, reset, sizeof reset, wire);
    assert(feed_all(&decoder, wire, n) == CYD_PACKET_OTHER_DST);
}

static void test_bad_sum_and_resync(void) {
    cyd_packet_decoder_t decoder;
    cyd_packet_decoder_init(&decoder);

    const uint8_t bad[] = {0xe0, 0x10, 0x02, 0x71, 0x00};
    assert(feed_all(&decoder, bad, sizeof bad) == CYD_PACKET_ERR_SUM);

    // A SYNC in the middle drops the partial packet.
    const uint8_t cut[] = {0xe0, 0x10, 0x05, 0x70, 0x90};
    assert(feed_all(&decoder, cut, sizeof cut) == CYD_PACKET_NONE);
    const uint8_t reset_cmd[] = {0x71};
    uint8_t wire[16];
    const size_t n = encode(0x10u, reset_cmd, sizeof reset_cmd, wire);
    assert(feed_all(&decoder, wire, n) == CYD_PACKET_ACCEPTED);
    assert(decoder.data_len == 1u && decoder.data[0] == 0x71u);

    // Bytes before any SYNC are ignored.
    const uint8_t noise[] = {0x90, 0x3c, 0x64, 0xd0, 0x10};
    assert(feed_all(&decoder, noise, sizeof noise) == CYD_PACKET_NONE);
}

static void test_bad_length(void) {
    cyd_packet_decoder_t decoder;
    cyd_packet_decoder_init(&decoder);

    const uint8_t zero_len[] = {0xe0, 0x10, 0x00};
    assert(feed_all(&decoder, zero_len, sizeof zero_len) ==
           CYD_PACKET_ERR_LENGTH);
    // The rest of a bad packet is skipped until the next SYNC.
    const uint8_t tail[] = {0x10, 0x02, 0x71, 0x83};
    assert(feed_all(&decoder, tail, sizeof tail) == CYD_PACKET_NONE);

    const uint8_t too_long[] = {0xe0, 0x10, (uint8_t)(CYD_PACKET_MAX_DATA + 2u)};
    assert(feed_all(&decoder, too_long, sizeof too_long) ==
           CYD_PACKET_ERR_LENGTH);

    // The largest DATA is accepted.
    uint8_t data[CYD_PACKET_MAX_DATA];
    data[0] = 0x70u;
    for (size_t i = 1u; i < sizeof data; ++i) {
        data[i] = (uint8_t)i;
    }
    uint8_t wire[2u * (CYD_PACKET_MAX_DATA + 3u) + 1u];
    const size_t n = encode(0x10u, data, sizeof data, wire);
    assert(feed_all(&decoder, wire, n) == CYD_PACKET_ACCEPTED);
    assert(decoder.data_len == CYD_PACKET_MAX_DATA);
}

int main(void) {
    test_doc_example();
    test_escaped_pitch_bend_and_pressure();
    test_other_addresses_are_ignored();
    test_bad_sum_and_resync();
    test_bad_length();
    puts("cyd_packet tests passed");
    return 0;
}
