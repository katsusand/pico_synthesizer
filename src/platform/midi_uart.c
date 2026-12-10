#include "midi_uart.h"

#include "hardware/gpio.h"
#include "hardware/irq.h"
#include "hardware/uart.h"

#include "audio_i2s.h"
#include "cyd_packet.h"
#include "midi_parser.h"
#include "midi_synth.h"

#if MIDI_UART_INDEX == 0u
#define MIDI_UART_INSTANCE uart0
#elif MIDI_UART_INDEX == 1u
#define MIDI_UART_INSTANCE uart1
#else
#error "MIDI_UART_INDEX must be 0 or 1"
#endif

static_assert((MIDI_RX_RING_SIZE & (MIDI_RX_RING_SIZE - 1u)) == 0u,
              "MIDI_RX_RING_SIZE must be a power of two");

// UART input and the glue from midi_synth (plain C) to the locked audio_i2s
// API. Voice allocation and message handling live in midi_synth.c.
//
// The UART interrupt moves bytes from the 32-byte hardware FIFO into a ring
// buffer, so the main loop may be busy for a while (MML parsing, USB output)
// without losing input. The ring has one producer (the interrupt) and one
// consumer (the main loop).

static uint8_t rx_ring[MIDI_RX_RING_SIZE];
static volatile uint32_t rx_head; // written by the interrupt
static volatile uint32_t rx_tail; // written by the main loop
static volatile uint32_t rx_uart_errors;
static volatile uint32_t rx_overflows;

static midi_parser_t parser;
static midi_synth_t synth;
#if SYNTH_INPUT_CYD_PACKETS
static cyd_packet_decoder_t packet_decoder;
#endif

static void __isr midi_uart_irq_handler(void) {
    uart_hw_t *const hw = uart_get_hw(MIDI_UART_INSTANCE);
    while ((hw->fr & UART_UARTFR_RXFE_BITS) == 0u) {
        const uint32_t data = hw->dr;
        if ((data & (UART_UARTDR_OE_BITS | UART_UARTDR_BE_BITS |
                     UART_UARTDR_PE_BITS | UART_UARTDR_FE_BITS)) != 0u) {
            ++rx_uart_errors;
            // On overrun the byte itself is valid (an earlier one was lost);
            // framing, parity and break errors make the byte meaningless.
            if ((data & (UART_UARTDR_BE_BITS | UART_UARTDR_PE_BITS |
                         UART_UARTDR_FE_BITS)) != 0u) {
                continue;
            }
        }
        const uint32_t head = rx_head;
        if (head - rx_tail >= MIDI_RX_RING_SIZE) {
            ++rx_overflows;
            continue;
        }
        rx_ring[head & (MIDI_RX_RING_SIZE - 1u)] = (uint8_t)data;
        rx_head = head + 1u;
    }
}

static bool rx_pop(uint8_t *byte) {
    const uint32_t tail = rx_tail;
    if (tail == rx_head) {
        return false;
    }
    *byte = rx_ring[tail & (MIDI_RX_RING_SIZE - 1u)];
    rx_tail = tail + 1u;
    return true;
}

static void output_note_on(void *context,
                           uint8_t voice_index,
                           uint8_t midi_note,
                           uint8_t velocity,
                           uint8_t pan,
                           const synth_patch_t *patch,
                           uint16_t gain_q15,
                           int16_t pitch_bend,
                           uint8_t bend_range_semitones) {
    (void)context;
    audio_i2s_voice_note_on_patch(voice_index,
                                  midi_note,
                                  velocity,
                                  pan,
                                  patch,
                                  gain_q15,
                                  pitch_bend,
                                  bend_range_semitones);
}

static void output_set_gain(void *context,
                            uint8_t voice_index,
                            uint16_t gain_q15) {
    (void)context;
    audio_i2s_voice_set_gain(voice_index, gain_q15);
}

static void output_note_off(void *context, uint8_t voice_index) {
    (void)context;
    audio_i2s_voice_note_off(voice_index);
}

static void output_set_pitch_bend(void *context,
                                  uint8_t voice_index,
                                  int16_t pitch_bend,
                                  uint8_t bend_range_semitones) {
    (void)context;
    audio_i2s_voice_set_pitch_bend(voice_index,
                                   pitch_bend,
                                   bend_range_semitones);
}

static void output_percussion_trigger(void *context,
                                      percussion_sound_t sound,
                                      uint8_t velocity,
                                      uint8_t pan) {
    (void)context;
    audio_i2s_percussion_trigger(sound, velocity, pan);
}

static void output_percussion_all_off(void *context) {
    (void)context;
    audio_i2s_percussion_all_off();
}

static const midi_synth_output_t audio_output = {
    .context = NULL,
    .note_on = output_note_on,
    .note_off = output_note_off,
    .set_gain = output_set_gain,
    .set_pitch_bend = output_set_pitch_bend,
    .percussion_trigger = output_percussion_trigger,
    .percussion_all_off = output_percussion_all_off,
};

typedef struct {
    void (*before_first_message)(void);
    bool handled;
    bool notified;
} poll_state_t;

static void notify_input(poll_state_t *state) {
    if (!state->notified && state->before_first_message != NULL) {
        state->before_first_message();
    }
    state->notified = true;
}

static void feed_midi_byte(poll_state_t *state, uint8_t byte) {
    midi_message_t message;
    if (midi_parser_feed(&parser, byte, &message)) {
        ++synth.status.received_messages;
        notify_input(state);
        state->handled = midi_synth_dispatch(&synth, &message) ||
                         state->handled;
    }
}

#if SYNTH_INPUT_CYD_PACKETS
static void handle_packet(poll_state_t *state,
                          const cyd_packet_decoder_t *packet) {
    if (packet->data_len == 0u) {
        ++synth.status.packet_errors;
        return;
    }
    switch (packet->data[0]) {
        case CYD_PACKET_CMD_MIDI:
            ++synth.status.packets;
            // Running status is valid only inside one packet, so a lost
            // packet cannot corrupt the next one.
            midi_parser_init(&parser);
            for (uint8_t i = 1u; i < packet->data_len; ++i) {
                feed_midi_byte(state, packet->data[i]);
            }
            midi_parser_init(&parser);
            break;
        case CYD_PACKET_CMD_RESET:
            ++synth.status.packets;
            notify_input(state);
            midi_parser_init(&parser);
            midi_synth_reset(&synth);
            break;
        default:
            ++synth.status.packet_errors;
            break;
    }
}

static void feed_byte(poll_state_t *state, uint8_t byte) {
    switch (cyd_packet_decoder_feed(&packet_decoder, byte)) {
        case CYD_PACKET_ACCEPTED:
            handle_packet(state, &packet_decoder);
            break;
        case CYD_PACKET_ERR_SUM:
        case CYD_PACKET_ERR_LENGTH:
            ++synth.status.packet_errors;
            break;
        default:
            break;
    }
}
#else
static void feed_byte(poll_state_t *state, uint8_t byte) {
    feed_midi_byte(state, byte);
}
#endif

void midi_init(void) {
    midi_parser_init(&parser);
    midi_synth_init(&synth, &audio_output);
#if SYNTH_INPUT_CYD_PACKETS
    cyd_packet_decoder_init(&packet_decoder);
#endif

    uart_init(MIDI_UART_INSTANCE, MIDI_UART_BAUD_RATE);
    uart_set_format(MIDI_UART_INSTANCE, 8u, 1u, UART_PARITY_NONE);
    uart_set_fifo_enabled(MIDI_UART_INSTANCE, true);
    gpio_set_function(MIDI_UART_TX_PIN, GPIO_FUNC_UART);
    gpio_set_function(MIDI_UART_RX_PIN, GPIO_FUNC_UART);
    // Keep RX idle-high while nothing drives it (cable unplugged, sender
    // powered off), so noise does not arrive as bytes.
    gpio_pull_up(MIDI_UART_RX_PIN);

    const uint irq = UART_IRQ_NUM(MIDI_UART_INSTANCE);
    irq_set_exclusive_handler(irq, midi_uart_irq_handler);
    irq_set_enabled(irq, true);
    uart_set_irqs_enabled(MIDI_UART_INSTANCE, true, false);
}

bool midi_poll(void (*before_first_message)(void)) {
    poll_state_t state = {
        .before_first_message = before_first_message,
        .handled = false,
        .notified = false,
    };
    uint8_t byte;
    while (rx_pop(&byte)) {
        ++synth.status.received_bytes;
        feed_byte(&state, byte);
    }
    return state.handled;
}

bool midi_has_active_notes(void) {
    const audio_i2s_status_t audio_status = audio_i2s_get_status();
    return synth.status.active_note_count != 0u ||
           audio_status.active_percussion_count != 0u;
}

void midi_all_notes_off(void) {
    midi_synth_all_notes_off(&synth);
}

midi_status_t midi_get_status(void) {
    midi_status_t status = synth.status;
    status.uart_errors = rx_uart_errors;
    status.rx_overflows = rx_overflows;
    return status;
}
