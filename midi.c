#include "midi.h"

#include "hardware/gpio.h"
#include "hardware/uart.h"

#include "audio_i2s.h"
#include "midi_parser.h"
#include "midi_synth.h"

#if MIDI_UART_INDEX == 0u
#define MIDI_UART_INSTANCE uart0
#elif MIDI_UART_INDEX == 1u
#define MIDI_UART_INSTANCE uart1
#else
#error "MIDI_UART_INDEX must be 0 or 1"
#endif

// UART input and the glue from midi_synth (plain C) to the locked audio_i2s
// API. Voice allocation and message handling live in midi_synth.c.

static midi_parser_t parser;
static midi_synth_t synth;

static void output_note_on(void *context,
                           uint8_t voice_index,
                           uint8_t midi_note,
                           uint8_t velocity,
                           uint8_t pan,
                           uint8_t waveform,
                           int16_t pitch_bend,
                           uint8_t bend_range_semitones) {
    (void)context;
    audio_i2s_voice_note_on_bent(voice_index,
                                 midi_note,
                                 velocity,
                                 pan,
                                 waveform,
                                 pitch_bend,
                                 bend_range_semitones);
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
    .set_pitch_bend = output_set_pitch_bend,
    .percussion_trigger = output_percussion_trigger,
    .percussion_all_off = output_percussion_all_off,
};

void midi_init(void) {
    midi_parser_init(&parser);
    midi_synth_init(&synth, &audio_output);

    uart_init(MIDI_UART_INSTANCE, MIDI_UART_BAUD_RATE);
    uart_set_format(MIDI_UART_INSTANCE, 8u, 1u, UART_PARITY_NONE);
    uart_set_fifo_enabled(MIDI_UART_INSTANCE, true);
    gpio_set_function(MIDI_UART_TX_PIN, GPIO_FUNC_UART);
    gpio_set_function(MIDI_UART_RX_PIN, GPIO_FUNC_UART);
}

bool midi_input_pending(void) {
    return uart_is_readable(MIDI_UART_INSTANCE);
}

bool midi_poll(void) {
    bool handled_message = false;
    while (uart_is_readable(MIDI_UART_INSTANCE)) {
        const uint8_t byte = uart_getc(MIDI_UART_INSTANCE);
        ++synth.status.received_bytes;
        midi_message_t message;
        if (midi_parser_feed(&parser, byte, &message)) {
            ++synth.status.received_messages;
            handled_message =
                midi_synth_dispatch(&synth, &message) || handled_message;
        }
    }
    return handled_message;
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
    return synth.status;
}
