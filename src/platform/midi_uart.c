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
// buffer, so the main loop may be busy for a while (USB output)
// without losing input. The ring has one producer (the interrupt) and one
// consumer (the main loop).

static uint8_t rx_ring[MIDI_RX_RING_SIZE];
static volatile uint32_t rx_head; // written by the interrupt
static volatile uint32_t rx_tail; // written by the main loop
static volatile uint32_t rx_uart_errors;
static volatile uint32_t rx_overflows;

static midi_parser_t parser;
static midi_synth_t synth;
static cyd_packet_decoder_t packet_decoder;
static uint32_t last_advance_frames; // audio_i2s_sample_frames() at the last advance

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

static void output_resume(void *context,
                          uint8_t voice_index,
                          uint8_t midi_note,
                          uint8_t velocity,
                          uint8_t pan,
                          const synth_patch_t *patch,
                          uint16_t gain_q15,
                          int16_t pitch_bend,
                          uint8_t bend_range_semitones,
                          const synth_adsr_t *envelope_state) {
    (void)context;
    audio_i2s_voice_resume_patch(voice_index,
                                 midi_note,
                                 velocity,
                                 pan,
                                 patch,
                                 gain_q15,
                                 pitch_bend,
                                 bend_range_semitones,
                                 envelope_state);
}

static void output_voice_cut(void *context, uint8_t voice_index) {
    (void)context;
    audio_i2s_voice_cut(voice_index);
}

static void output_se_start(void *context,
                            uint8_t voice_index,
                            const synth_se_layer_t *layer,
                            int16_t pitch_offset_q8,
                            uint16_t gain_q15,
                            uint8_t pan) {
    (void)context;
    audio_i2s_voice_se_start(voice_index,
                             layer,
                             pitch_offset_q8,
                             gain_q15,
                             pan);
}

static bool output_voice_active(void *context, uint8_t voice_index) {
    (void)context;
    return audio_i2s_voice_is_active(voice_index);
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
                                      uint8_t pcm_id,
                                      uint8_t velocity,
                                      uint8_t pan) {
    (void)context;
    audio_i2s_percussion_trigger(pcm_id, velocity, pan);
}

static void output_percussion_all_off(void *context) {
    (void)context;
    audio_i2s_percussion_all_off();
}

static void output_pcm_se_start(void *context,
                                uint8_t pcm_id,
                                uint16_t gain_q15,
                                uint8_t pan) {
    (void)context;
    audio_i2s_pcm_se_start(pcm_id, gain_q15, pan);
}

static void output_pcm_se_stop(void *context) {
    (void)context;
    audio_i2s_pcm_se_stop();
}

static bool output_pcm_se_active(void *context) {
    (void)context;
    return audio_i2s_pcm_se_is_active();
}

static const midi_synth_output_t audio_output = {
    .context = NULL,
    .note_on = output_note_on,
    .note_off = output_note_off,
    .resume = output_resume,
    .voice_cut = output_voice_cut,
    .se_start = output_se_start,
    .voice_active = output_voice_active,
    .set_gain = output_set_gain,
    .set_pitch_bend = output_set_pitch_bend,
    .percussion_trigger = output_percussion_trigger,
    .percussion_all_off = output_percussion_all_off,
    .pcm_se_start = output_pcm_se_start,
    .pcm_se_stop = output_pcm_se_stop,
    .pcm_se_active = output_pcm_se_active,
};

static void feed_midi_byte(uint8_t byte) {
    midi_message_t message;
    if (midi_parser_feed(&parser, byte, &message)) {
        ++synth.status.received_messages;
        midi_synth_dispatch(&synth, &message);
    }
}

bool midi_dispatch_packet_data(const uint8_t *data, uint8_t length) {
    if (length == 0u || length > CYD_PACKET_MAX_DATA) {
        ++synth.status.packet_errors;
        return false;
    }
    switch (data[0]) {
        case CYD_PACKET_CMD_MIDI:
            ++synth.status.packets;
            // Running status is valid only inside one packet, so a lost
            // packet cannot corrupt the next one.
            midi_parser_init(&parser);
            for (uint8_t i = 1u; i < length; ++i) {
                feed_midi_byte(data[i]);
            }
            midi_parser_init(&parser);
            return true;
        case CYD_PACKET_CMD_RESET:
            ++synth.status.packets;
            midi_parser_init(&parser);
            midi_synth_reset(&synth);
            return true;
        case CYD_PACKET_CMD_SE_DEFINE:
            // 72 slot offset bytes... (at least one byte)
            if (length >= 4u &&
                midi_synth_se_define(&synth,
                                     data[1],
                                     data[2],
                                     &data[3],
                                     (uint8_t)(length - 3u))) {
                ++synth.status.packets;
                return true;
            }
            ++synth.status.packet_errors;
            return false;
        default:
            ++synth.status.packet_errors;
            return false;
    }
}

static void feed_byte(uint8_t byte) {
    switch (cyd_packet_decoder_feed(&packet_decoder, byte)) {
        case CYD_PACKET_ACCEPTED:
            midi_dispatch_packet_data(packet_decoder.data,
                                      packet_decoder.data_len);
            break;
        case CYD_PACKET_ERR_SUM:
        case CYD_PACKET_ERR_LENGTH:
            ++synth.status.packet_errors;
            break;
        default:
            break;
    }
}

void midi_init(void) {
    midi_parser_init(&parser);
    midi_synth_init(&synth, &audio_output);
    cyd_packet_decoder_init(&packet_decoder);
    last_advance_frames = audio_i2s_sample_frames();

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

// Tells midi_synth how many sample frames were rendered since the last call,
// so that it advances the envelopes of notes that have no voice. The unsigned
// difference stays right when the 32-bit counter wraps.
static void midi_advance(void) {
    const uint32_t now = audio_i2s_sample_frames();
    const uint32_t frames = now - last_advance_frames;
    last_advance_frames = now;
    if (frames != 0u) {
        midi_synth_advance(&synth, frames);
    }
}

void midi_poll(void) {
    midi_advance();
    uint8_t byte;
    while (rx_pop(&byte)) {
        ++synth.status.received_bytes;
        feed_byte(byte);
    }
}

midi_status_t midi_get_status(void) {
    midi_status_t status = synth.status;
    status.uart_errors = rx_uart_errors;
    status.rx_overflows = rx_overflows;
    return status;
}
