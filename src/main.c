#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>

#include "hardware/clocks.h"
#include "pico/stdlib.h"

#include "audio_i2s.h"
#include "midi_uart.h"
#include "mml_parser.h"
#include "board_config.h"

#define CONSOLE_LINE_BUFFER_SIZE (MML_MAX_COMMAND_LENGTH + 1u)

static char console_line[CONSOLE_LINE_BUFFER_SIZE];
static size_t console_line_length;
static bool console_line_overflow;
static bool console_ignore_lf;

typedef struct {
    mml_score_t score;
    mml_track_parser_t track_parsers[MML_MAX_TRACKS];
    mml_event_t next_events[MML_MAX_TRACKS];
    uint32_t start_sample_frame;
    uint8_t track_count;
    bool event_pending[MML_MAX_TRACKS];
    bool playing;
} mml_player_t;

static mml_player_t mml_player;

static_assert(SYNTH_VOICE_COUNT >= MML_MAX_TRACKS,
              "MML tracks require one audio voice per track");

static void mml_player_stop(void) {
    mml_player.playing = false;
    audio_i2s_all_notes_off();
}

static void console_print_mml_error(const mml_error_t *error) {
    printf("ERR MML code=%u track=%u position=%zu message=%s",
           (unsigned int)error->code,
           (unsigned int)error->track_number,
           error->position,
           mml_error_message(error->code));
    if (error->unexpected != '\0') {
        printf(" unexpected=0x%02X", (unsigned int)(uint8_t)error->unexpected);
    }
    printf("\n");
}

static void mml_score_copy(mml_score_t *destination,
                           const mml_score_t *source) {
    size_t track_offsets[MML_MAX_TRACKS];
    for (uint8_t track = 0u; track < source->track_count; ++track) {
        track_offsets[track] =
            (size_t)(source->tracks[track] - source->storage);
    }

    *destination = *source;
    for (uint8_t track = 0u; track < source->track_count; ++track) {
        destination->tracks[track] = destination->storage + track_offsets[track];
    }
}

static bool mml_player_fetch_event(uint8_t track, mml_error_t *error) {
    const mml_parse_result_t result =
        mml_track_next_event(&mml_player.track_parsers[track],
                             &mml_player.next_events[track],
                             error);
    if (result == MML_PARSE_EVENT) {
        mml_player.event_pending[track] = true;
        return true;
    }
    if (result == MML_PARSE_END) {
        mml_player.event_pending[track] = false;
        return true;
    }
    return false;
}

static bool mml_player_start(const mml_score_t *score, mml_error_t *error) {
    mml_player.playing = false;
    audio_i2s_all_notes_off();
    audio_i2s_set_test_tone_enabled(false);
    mml_score_copy(&mml_player.score, score);
    mml_player.track_count = mml_player.score.track_count;
    mml_player.start_sample_frame = audio_i2s_get_status().sample_frames;

    bool any_pending = false;
    for (uint8_t track = 0u; track < mml_player.track_count; ++track) {
        mml_track_parser_init(&mml_player.track_parsers[track],
                              mml_player.score.tracks[track],
                              track,
                              SYNTH_SAMPLE_RATE_HZ,
                              MML_DEFAULT_TEMPO);
        if (!mml_player_fetch_event(track, error)) {
            audio_i2s_all_notes_off();
            return false;
        }
        any_pending = any_pending || mml_player.event_pending[track];
    }

    mml_player.playing = any_pending;
    return true;
}

static void mml_player_poll(void) {
    if (!mml_player.playing) {
        return;
    }

    const uint32_t current_sample_frame =
        audio_i2s_get_status().sample_frames;
    const uint64_t elapsed_samples =
        (uint32_t)(current_sample_frame - mml_player.start_sample_frame);
    mml_error_t error;

    for (uint8_t track = 0u; track < mml_player.track_count; ++track) {
        while (mml_player.event_pending[track] &&
               mml_player.next_events[track].sample_time <= elapsed_samples) {
            const mml_event_t event = mml_player.next_events[track];
            if (event.type == MML_EVENT_NOTE_ON) {
                audio_i2s_voice_note_on_adsr(event.track,
                                             event.note,
                                             event.velocity,
                                             event.pan,
                                             event.waveform,
                                             event.adsr_enabled);
            } else if (event.type == MML_EVENT_PERCUSSION_ON) {
                audio_i2s_percussion_trigger(event.percussion_sound,
                                              event.velocity,
                                              event.pan);
            } else {
                audio_i2s_voice_note_off(event.track);
            }

            if (!mml_player_fetch_event(track, &error)) {
                mml_player.playing = false;
                audio_i2s_all_notes_off();
                console_print_mml_error(&error);
                return;
            }
        }
    }

    for (uint8_t track = 0u; track < mml_player.track_count; ++track) {
        if (mml_player.event_pending[track]) {
            return;
        }
    }

    mml_player.playing = false;
    printf("MML playback finished\n");
}

static bool mml_player_is_playing(void) {
    return mml_player.playing;
}

// MML, the test tone and MIDI share the fixed voice array. Called by
// midi_poll() before it dispatches the first message of a poll.
static void stop_sources_for_midi(void) {
    if (mml_player_is_playing()) {
        mml_player_stop();
    }
    audio_i2s_set_test_tone_enabled(false);
}

static void console_submit_line(void) {
    if (console_line_overflow) {
        const mml_error_t error = {
            .code = MML_ERROR_COMMAND_TOO_LONG,
            .track_number = 0u,
            .position = MML_MAX_COMMAND_LENGTH + 1u,
            .unexpected = '\0',
        };
        console_print_mml_error(&error);
    } else {
        mml_score_t score;
        mml_error_t error;
        if (mml_score_parse(&score,
                            console_line,
                            SYNTH_SAMPLE_RATE_HZ,
                            MML_DEFAULT_TEMPO,
                            &error)) {
            // MIDI and MML currently share the same eight audio voices. A
            // newly submitted MML score takes ownership of them cleanly.
            midi_all_notes_off();
            if (mml_player_start(&score, &error)) {
                printf("OK MML tracks=%u\n", (unsigned int)score.track_count);
            } else {
                console_print_mml_error(&error);
            }
        } else {
            console_print_mml_error(&error);
        }
    }

    console_line_length = 0u;
    console_line_overflow = false;
    console_line[0] = '\0';
}

static void console_poll(void) {
    int character;
    while ((character = stdio_getchar_timeout_us(0u)) >= 0) {
        if (character == '\r') {
            console_submit_line();
            console_ignore_lf = true;
            continue;
        }
        if (character == '\n') {
            if (!console_ignore_lf) {
                console_submit_line();
            }
            console_ignore_lf = false;
            continue;
        }

        console_ignore_lf = false;
        if (console_line_length < MML_MAX_COMMAND_LENGTH) {
            console_line[console_line_length++] = (char)character;
            console_line[console_line_length] = '\0';
        } else {
            console_line_overflow = true;
        }
    }
}

static const uint8_t test_scale_notes[] = {
    60u, // C4
    62u, // D4
    64u, // E4
    65u, // F4
    67u, // G4
    69u, // A4
    71u, // B4
    72u, // C5
};

static const char *const test_scale_names[] = {
    "C4", "D4", "E4", "F4", "G4", "A4", "B4", "C5",
};

static_assert(count_of(test_scale_notes) == count_of(test_scale_names),
              "Each test-scale note requires a display name");

static const char *adsr_stage_name(synth_adsr_stage_t stage) {
    switch (stage) {
        case SYNTH_ADSR_IDLE:
            return "idle";
        case SYNTH_ADSR_ATTACK:
            return "attack";
        case SYNTH_ADSR_DECAY:
            return "decay";
        case SYNTH_ADSR_SUSTAIN:
            return "sustain";
        case SYNTH_ADSR_RELEASE:
            return "release";
    }
    return "unknown";
}

int main(void) {
    gpio_init(EXPANSION_SD_CS_PIN);
    gpio_put(EXPANSION_SD_CS_PIN, true);
    gpio_set_dir(EXPANSION_SD_CS_PIN, GPIO_OUT);

    stdio_init_all();

    gpio_init(TEST_TONE_BUTTON_PIN);
    gpio_set_dir(TEST_TONE_BUTTON_PIN, GPIO_IN);
    gpio_pull_up(TEST_TONE_BUTTON_PIN);

    const bool initial_button_pressed = !gpio_get(TEST_TONE_BUTTON_PIN);
    uint test_scale_index = 0;
    uint next_scale_index = initial_button_pressed ? 1u : 0u;
    bool raw_button_pressed = initial_button_pressed;
    bool button_pressed = initial_button_pressed;
    absolute_time_t raw_button_change_time = get_absolute_time();

    audio_i2s_set_test_tone_note(test_scale_notes[test_scale_index]);
    audio_i2s_set_test_tone_enabled(initial_button_pressed);

    printf("\nXIAO RP2040 wavetable synthesizer\n");
    printf("sysclk: %" PRIu32 " Hz\n", clock_get_hz(clk_sys));
    printf("test scale: C4 D4 E4 F4 G4 A4 B4 C5\n");
    printf("initial note: %s (MIDI %u)\n",
           test_scale_names[test_scale_index],
           test_scale_notes[test_scale_index]);
    printf("I2S: %u Hz, 16-bit stereo, "
           "BCK=D8/GPIO%u, LRCK=D10/GPIO%u, DATA=D9/GPIO%u\n",
           SYNTH_SAMPLE_RATE_HZ,
           I2S_BCK_PIN,
           I2S_LRCK_PIN,
           I2S_DATA_PIN);
    printf("test scale button: D1/GPIO%u, active low, %u ms debounce\n",
           TEST_TONE_BUTTON_PIN,
           TEST_TONE_DEBOUNCE_MS);
    printf("ADSR: A=%u ms D=%u ms S=%u/32767 R=%u ms\n",
           SYNTH_ADSR_ATTACK_MS,
           SYNTH_ADSR_DECAY_MS,
           SYNTH_ADSR_SUSTAIN_Q15,
           SYNTH_ADSR_RELEASE_MS);
    printf("SD slot disabled: D2/GPIO%u CS=high; remove the microSD card\n",
           EXPANSION_SD_CS_PIN);
    printf("MIDI IN: UART0 RX=D7/GPIO%u, %u baud, %s, "
           "pitch bend +/- %u semitones\n",
           MIDI_UART_RX_PIN,
           MIDI_UART_BAUD_RATE,
           SYNTH_INPUT_CYD_PACKETS ? "CYD packets to 0x10" : "plain MIDI",
           MIDI_DEFAULT_PITCH_BEND_RANGE_SEMITONES);
    printf("console: USB CDC; MIDI note input takes priority over MML/test tone\n");
    printf("drums: MIDI channel 10; notes 36,37,38,42,45,46,47,50\n");
    printf("console input: send MML [\"o4 C4\"] followed by Enter\n");
    printf("console response: OK MML tracks=N or ERR MML ...\n");

    audio_i2s_init();
    midi_init();

    absolute_time_t next_status_time = make_timeout_time_ms(1000);
    while (true) {
        midi_poll(stop_sources_for_midi);
        console_poll();
        mml_player_poll();

        const absolute_time_t now = get_absolute_time();
        const bool current_raw_button_pressed =
            !gpio_get(TEST_TONE_BUTTON_PIN);

        if (current_raw_button_pressed != raw_button_pressed) {
            raw_button_pressed = current_raw_button_pressed;
            raw_button_change_time = now;
        } else if (raw_button_pressed != button_pressed &&
                   absolute_time_diff_us(raw_button_change_time, now) >=
                       (int64_t)TEST_TONE_DEBOUNCE_MS * 1000) {
            button_pressed = raw_button_pressed;
            if (button_pressed && !mml_player_is_playing()) {
                test_scale_index = next_scale_index;
                next_scale_index =
                    (next_scale_index + 1u) % count_of(test_scale_notes);
                audio_i2s_set_test_tone_note(
                    test_scale_notes[test_scale_index]);
                printf("test scale note: %s (MIDI %u)\n",
                       test_scale_names[test_scale_index],
                       test_scale_notes[test_scale_index]);
            }
        }

        audio_i2s_set_test_tone_enabled(
            button_pressed && !mml_player_is_playing() &&
            !midi_has_active_notes());

        if (time_reached(next_status_time)) {
            const audio_i2s_status_t status = audio_i2s_get_status();
            const midi_status_t midi_status = midi_get_status();
            printf("audio: mml=%s voices=%u percussion=%u gate=%s note=%u env=%s level=%u frames=%" PRIu32
                   " dma_irq=%" PRIu32 " underrun=%" PRIu32
                   " clipped=%" PRIu32
                   " pio_clk=%" PRIu32 " Hz\n",
                   mml_player_is_playing() ? "on" : "off",
                   status.active_voice_count,
                   status.active_percussion_count,
                   status.test_tone_enabled ? "on" : "off",
                   status.test_tone_note,
                   adsr_stage_name(status.envelope_stage),
                   status.envelope_level_q15,
                   status.sample_frames,
                   status.dma_interrupt_count,
                   status.underrun_count,
                   status.clipped_frame_count,
                   status.pio_clock_hz);
            printf("midi: active=%u rx=%" PRIu32 " messages=%" PRIu32
                   " note_on=%" PRIu32 " note_off=%" PRIu32
                   " pitch_bend=%" PRIu32 " uart_err=%" PRIu32
                   " rx_overflow=%" PRIu32 " packets=%" PRIu32
                   " packet_err=%" PRIu32 "\n",
                   midi_status.active_note_count,
                   midi_status.received_bytes,
                   midi_status.received_messages,
                   midi_status.note_on_count,
                   midi_status.note_off_count,
                   midi_status.pitch_bend_count,
                   midi_status.uart_errors,
                   midi_status.rx_overflows,
                   midi_status.packets,
                   midi_status.packet_errors);
            next_status_time = delayed_by_ms(next_status_time, 1000);
        }

        sleep_ms(2);
    }
}
