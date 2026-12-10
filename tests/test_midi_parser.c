#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "midi_parser.h"

static bool feed(midi_parser_t *parser,
                 uint8_t byte,
                 uint8_t status,
                 uint8_t data1,
                 uint8_t data2) {
    midi_message_t message = {0};
    const bool complete = midi_parser_feed(parser, byte, &message);
    if (complete) {
        assert(message.status == status);
        assert(message.data1 == data1);
        assert(message.data2 == data2);
    }
    return complete;
}

static void test_running_status_and_realtime(void) {
    midi_parser_t parser;
    midi_parser_init(&parser);

    assert(!feed(&parser, 0x90u, 0u, 0u, 0u));
    assert(!feed(&parser, 60u, 0u, 0u, 0u));
    assert(feed(&parser, 100u, 0x90u, 60u, 100u));
    assert(!feed(&parser, 0xf8u, 0u, 0u, 0u));
    assert(!feed(&parser, 62u, 0u, 0u, 0u));
    assert(feed(&parser, 110u, 0x90u, 62u, 110u));
}

static void test_system_messages_do_not_leak_into_channel_messages(void) {
    midi_parser_t parser;
    midi_parser_init(&parser);

    assert(!feed(&parser, 0x90u, 0u, 0u, 0u));
    assert(!feed(&parser, 60u, 0u, 0u, 0u));
    assert(!feed(&parser, 0xf0u, 0u, 0u, 0u));
    assert(!feed(&parser, 0x7du, 0u, 0u, 0u));
    assert(!feed(&parser, 0x01u, 0u, 0u, 0u));
    assert(!feed(&parser, 0xf7u, 0u, 0u, 0u));
    assert(!feed(&parser, 100u, 0u, 0u, 0u));

    assert(!feed(&parser, 0xf1u, 0u, 0u, 0u));
    assert(!feed(&parser, 0x01u, 0u, 0u, 0u));
    assert(!feed(&parser, 0x02u, 0u, 0u, 0u));
    assert(!feed(&parser, 0x90u, 0u, 0u, 0u));
    assert(!feed(&parser, 64u, 0u, 0u, 0u));
    assert(feed(&parser, 127u, 0x90u, 64u, 127u));
}

static void test_one_data_byte_message(void) {
    midi_parser_t parser;
    midi_parser_init(&parser);
    assert(!feed(&parser, 0xc2u, 0u, 0u, 0u));
    assert(feed(&parser, 5u, 0xc2u, 5u, 0u));
    assert(feed(&parser, 6u, 0xc2u, 6u, 0u));
}

int main(void) {
    test_running_status_and_realtime();
    test_system_messages_do_not_leak_into_channel_messages();
    test_one_data_byte_message();
    puts("midi_parser tests passed");
    return 0;
}
