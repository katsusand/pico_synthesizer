#include "midi.h"

#include <limits.h>

#include "hardware/gpio.h"
#include "hardware/uart.h"

#include "audio_i2s.h"
#include "midi_parser.h"
#include "synth_pitch.h"

#if MIDI_UART_INDEX == 0u
#define MIDI_UART_INSTANCE uart0
#elif MIDI_UART_INDEX == 1u
#define MIDI_UART_INSTANCE uart1
#else
#error "MIDI_UART_INDEX must be 0 or 1"
#endif

typedef struct {
    bool allocated;
    bool key_down;
    uint8_t channel;
    uint8_t note;
    uint32_t age;
} midi_voice_t;

static midi_parser_t parser;
static midi_voice_t voices[SYNTH_VOICE_COUNT];
static int16_t channel_pitch_bend[MIDI_CHANNEL_COUNT];
static uint8_t channel_pitch_bend_range[MIDI_CHANNEL_COUNT];
static uint32_t voice_age;
static midi_status_t status;

static int find_held_voice(uint8_t channel, uint8_t note) {
    int selected = -1;
    uint32_t newest_age = 0u;
    for (uint voice_index = 0u;
         voice_index < SYNTH_VOICE_COUNT;
         ++voice_index) {
        if (voices[voice_index].allocated && voices[voice_index].key_down &&
            voices[voice_index].channel == channel &&
            voices[voice_index].note == note &&
            (selected < 0 || voices[voice_index].age >= newest_age)) {
            selected = (int)voice_index;
            newest_age = voices[voice_index].age;
        }
    }
    return selected;
}

static int find_oldest_voice(bool released_only) {
    int selected = -1;
    uint32_t oldest_age = UINT_MAX;
    for (uint voice_index = 0u;
         voice_index < SYNTH_VOICE_COUNT;
         ++voice_index) {
        if (!voices[voice_index].allocated ||
            (released_only && voices[voice_index].key_down)) {
            continue;
        }
        if (selected < 0 || voices[voice_index].age < oldest_age) {
            selected = (int)voice_index;
            oldest_age = voices[voice_index].age;
        }
    }
    return selected;
}

static int find_voice_for_note(void) {
    for (uint voice_index = 0u;
         voice_index < SYNTH_VOICE_COUNT;
         ++voice_index) {
        if (!voices[voice_index].allocated) {
            return (int)voice_index;
        }
    }

    int selected = find_oldest_voice(true);
    if (selected >= 0) {
        return selected;
    }

    // All voices are held. Steal the oldest held voice; the audio layer
    // retriggers it at the new note without an extra allocation.
    uint32_t oldest_age = UINT_MAX;
    for (uint voice_index = 0u;
         voice_index < SYNTH_VOICE_COUNT;
         ++voice_index) {
        if (voices[voice_index].age < oldest_age) {
            selected = (int)voice_index;
            oldest_age = voices[voice_index].age;
        }
    }
    return selected;
}

static void refresh_active_note_count(void) {
    uint8_t count = 0u;
    for (uint voice_index = 0u;
         voice_index < SYNTH_VOICE_COUNT;
         ++voice_index) {
        if (voices[voice_index].allocated && voices[voice_index].key_down) {
            ++count;
        }
    }
    status.active_note_count = count;
}

static void set_channel_pitch_bend(uint8_t channel, int16_t pitch_bend) {
    channel_pitch_bend[channel] = pitch_bend;
    for (uint voice_index = 0u;
         voice_index < SYNTH_VOICE_COUNT;
         ++voice_index) {
        if (!voices[voice_index].allocated ||
            voices[voice_index].channel != channel) {
            continue;
        }
        audio_i2s_voice_set_pitch_bend(
            (uint8_t)voice_index,
            pitch_bend,
            channel_pitch_bend_range[channel]);
    }
}

static void release_channel(uint8_t channel) {
    for (uint voice_index = 0u;
         voice_index < SYNTH_VOICE_COUNT;
         ++voice_index) {
        if (!voices[voice_index].allocated ||
            voices[voice_index].channel != channel) {
            continue;
        }
        audio_i2s_voice_note_off((uint8_t)voice_index);
        voices[voice_index].allocated = false;
        voices[voice_index].key_down = false;
    }
    refresh_active_note_count();
}

static void handle_note_on(uint8_t channel,
                           uint8_t note,
                           uint8_t velocity) {
    if (channel == MIDI_PERCUSSION_CHANNEL) {
        if (velocity == 0u) {
            ++status.note_off_count;
            return;
        }

        percussion_sound_t sound;
        if (percussion_sound_from_midi_note(note, &sound)) {
            audio_i2s_percussion_trigger(sound, velocity, 64u);
            ++status.note_on_count;
        }
        return;
    }

    if (velocity == 0u) {
        // MIDI defines Note On with velocity zero as Note Off.
        ++status.note_off_count;
        const int voice_index = find_held_voice(channel, note);
        if (voice_index >= 0) {
            audio_i2s_voice_note_off((uint8_t)voice_index);
            voices[voice_index].key_down = false;
        }
        refresh_active_note_count();
        return;
    }

    const int existing_voice = find_held_voice(channel, note);
    const int voice_index = existing_voice >= 0
                                ? existing_voice
                                : find_voice_for_note();
    if (voice_index < 0) {
        return;
    }

    voices[voice_index] = (midi_voice_t){
        .allocated = true,
        .key_down = true,
        .channel = channel,
        .note = note,
        .age = ++voice_age,
    };
    audio_i2s_voice_note_on_bent(
        (uint8_t)voice_index,
        note,
        velocity,
        64u,
        0u,
        channel_pitch_bend[channel],
        channel_pitch_bend_range[channel]);
    ++status.note_on_count;
    refresh_active_note_count();
}

static void handle_note_off(uint8_t channel, uint8_t note) {
    if (channel == MIDI_PERCUSSION_CHANNEL) {
        (void)note;
        ++status.note_off_count;
        return;
    }

    const int voice_index = find_held_voice(channel, note);
    if (voice_index < 0) {
        return;
    }
    audio_i2s_voice_note_off((uint8_t)voice_index);
    voices[voice_index].key_down = false;
    ++status.note_off_count;
    refresh_active_note_count();
}

static void handle_control_change(uint8_t channel,
                                  uint8_t controller,
                                  uint8_t value) {
    if (controller == 120u || controller == 123u) {
        // All Sound Off and All Notes Off both release our active voices. The
        // audio layer keeps its configured release envelope to avoid clicks.
        if (channel == MIDI_PERCUSSION_CHANNEL) {
            audio_i2s_percussion_all_off();
        } else {
            release_channel(channel);
        }
    } else if (controller == 121u) {
        set_channel_pitch_bend(channel, SYNTH_MIDI_PITCH_BEND_CENTER);
    }
    (void)value;
}

static bool dispatch_message(const midi_message_t *message) {
    const uint8_t command = message->status & 0xf0u;
    const uint8_t channel = message->status & 0x0fu;

    switch (command) {
        case 0x80u:
            handle_note_off(channel, message->data1);
            return true;
        case 0x90u:
            handle_note_on(channel, message->data1, message->data2);
            return true;
        case 0xb0u:
            handle_control_change(channel, message->data1, message->data2);
            return true;
        case 0xe0u: {
            const uint16_t value =
                (uint16_t)message->data1 | ((uint16_t)message->data2 << 7u);
            const int16_t bend = (int16_t)value - 8192;
            set_channel_pitch_bend(channel, bend);
            ++status.pitch_bend_count;
            return true;
        }
        default:
            return false;
    }
}

void midi_init(void) {
    midi_parser_init(&parser);
    status = (midi_status_t){0};
    voice_age = 0u;
    for (uint channel = 0u; channel < MIDI_CHANNEL_COUNT; ++channel) {
        channel_pitch_bend[channel] = SYNTH_MIDI_PITCH_BEND_CENTER;
        channel_pitch_bend_range[channel] =
            MIDI_DEFAULT_PITCH_BEND_RANGE_SEMITONES;
    }
    for (uint voice_index = 0u;
         voice_index < SYNTH_VOICE_COUNT;
         ++voice_index) {
        voices[voice_index] = (midi_voice_t){0};
    }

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
        ++status.received_bytes;
        midi_message_t message;
        if (midi_parser_feed(&parser, byte, &message)) {
            ++status.received_messages;
            handled_message = dispatch_message(&message) || handled_message;
        }
    }
    return handled_message;
}

bool midi_has_active_notes(void) {
    const audio_i2s_status_t audio_status = audio_i2s_get_status();
    return status.active_note_count != 0u ||
           audio_status.active_percussion_count != 0u;
}

void midi_all_notes_off(void) {
    for (uint voice_index = 0u;
         voice_index < SYNTH_VOICE_COUNT;
         ++voice_index) {
        if (!voices[voice_index].allocated) {
            continue;
        }
        audio_i2s_voice_note_off((uint8_t)voice_index);
        voices[voice_index] = (midi_voice_t){0};
    }
    audio_i2s_percussion_all_off();
    refresh_active_note_count();
}

midi_status_t midi_get_status(void) {
    return status;
}
