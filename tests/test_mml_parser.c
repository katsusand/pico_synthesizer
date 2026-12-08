#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "mml_parser.h"
#include "synth_config.h"

static mml_score_t parse_score(const char *command) {
    mml_score_t score;
    mml_error_t error;
    const bool ok = mml_score_parse(&score,
                                    command,
                                    SYNTH_SAMPLE_RATE_HZ,
                                    MML_DEFAULT_TEMPO,
                                    &error);
    if (!ok) {
        fprintf(stderr,
                "parse failed: %s track=%u position=%zu unexpected=%c\n",
                mml_error_message(error.code),
                error.track_number,
                error.position,
                error.unexpected == '\0' ? '?' : error.unexpected);
    }
    assert(ok);
    return score;
}

static mml_event_t next_event(mml_track_parser_t *parser) {
    mml_event_t event;
    mml_error_t error;
    const mml_parse_result_t result =
        mml_track_next_event(parser, &event, &error);
    if (result == MML_PARSE_ERROR) {
        fprintf(stderr,
                "track parse failed: %s track=%u position=%zu\n",
                mml_error_message(error.code),
                error.track_number,
                error.position);
    }
    assert(result == MML_PARSE_EVENT);
    return event;
}

static void expect_end(mml_track_parser_t *parser) {
    mml_event_t event;
    mml_error_t error;
    assert(mml_track_next_event(parser, &event, &error) == MML_PARSE_END);
}

static void expect_invalid(const char *command,
                           mml_error_code_t expected_code,
                           uint8_t expected_track) {
    mml_score_t score;
    mml_error_t error;
    assert(!mml_score_parse(&score,
                            command,
                            SYNTH_SAMPLE_RATE_HZ,
                            MML_DEFAULT_TEMPO,
                            &error));
    assert(error.code == expected_code);
    assert(error.track_number == expected_track);
    assert(error.position > 0u);
}

static void test_parallel_chord(void) {
    mml_score_t score = parse_score(
        "MML [\"o4 C1\", \"o4 E1\", \"o4 G1\", \"o5 C1\", \"o2 C1\"]");
    const uint8_t expected_notes[] = {60u, 64u, 67u, 72u, 36u};
    assert(score.track_count == 5u);

    for (uint8_t track = 0u; track < score.track_count; ++track) {
        mml_track_parser_t parser;
        mml_track_parser_init(&parser,
                              score.tracks[track],
                              track,
                              SYNTH_SAMPLE_RATE_HZ,
                              MML_DEFAULT_TEMPO);

        const mml_event_t note_on = next_event(&parser);
        assert(note_on.type == MML_EVENT_NOTE_ON);
        assert(note_on.sample_time == 0u);
        assert(note_on.track == track);
        assert(note_on.note == expected_notes[track]);
        assert(note_on.velocity == MML_DEFAULT_VELOCITY);
        assert(note_on.pan == MML_DEFAULT_PAN);
        assert(note_on.waveform == MML_DEFAULT_WAVEFORM);
        assert(note_on.adsr_enabled == MML_DEFAULT_ADSR_ENABLED);

        const mml_event_t note_off = next_event(&parser);
        assert(note_off.type == MML_EVENT_NOTE_OFF);
        assert(note_off.sample_time == 64000u);
        assert(note_off.note == expected_notes[track]);
        expect_end(&parser);
    }
}

static void test_timing_controls_rest_and_gate(void) {
    mml_score_t score = parse_score(
        "mml [\"t120 o4 l4 v90 p12 c d8. r8 e4 q4 f4\"]");
    mml_track_parser_t parser;
    mml_track_parser_init(&parser,
                          score.tracks[0],
                          0u,
                          SYNTH_SAMPLE_RATE_HZ,
                          MML_DEFAULT_TEMPO);

    const uint8_t notes[] = {60u, 62u, 64u, 65u};
    const uint64_t starts[] = {0u, 16000u, 36000u, 52000u};
    const uint64_t stops[] = {16000u, 28000u, 52000u, 60000u};
    for (size_t i = 0u; i < 4u; ++i) {
        const mml_event_t note_on = next_event(&parser);
        const mml_event_t note_off = next_event(&parser);
        assert(note_on.type == MML_EVENT_NOTE_ON);
        assert(note_on.note == notes[i]);
        assert(note_on.sample_time == starts[i]);
        assert(note_on.velocity == 90u);
        assert(note_on.pan == 12u);
        assert(note_off.type == MML_EVENT_NOTE_OFF);
        assert(note_off.sample_time == stops[i]);
    }
    expect_end(&parser);
}

static void test_tie_dots_accidentals_and_octaves(void) {
    mml_score_t tied_score = parse_score("MML [\"o4 c4&c4\"]");
    mml_track_parser_t tied_parser;
    mml_track_parser_init(&tied_parser,
                          tied_score.tracks[0],
                          0u,
                          SYNTH_SAMPLE_RATE_HZ,
                          MML_DEFAULT_TEMPO);
    assert(next_event(&tied_parser).sample_time == 0u);
    assert(next_event(&tied_parser).sample_time == 32000u);
    expect_end(&tied_parser);

    mml_score_t dotted_score = parse_score("MML [\"o4 c4..\"]");
    mml_track_parser_t dotted_parser;
    mml_track_parser_init(&dotted_parser,
                          dotted_score.tracks[0],
                          0u,
                          SYNTH_SAMPLE_RATE_HZ,
                          MML_DEFAULT_TEMPO);
    assert(next_event(&dotted_parser).note == 60u);
    assert(next_event(&dotted_parser).sample_time == 28000u);
    expect_end(&dotted_parser);

    mml_score_t pitch_score = parse_score("MML [\"o4 b4 > c#4 < b-4\"]");
    mml_track_parser_t pitch_parser;
    mml_track_parser_init(&pitch_parser,
                          pitch_score.tracks[0],
                          0u,
                          SYNTH_SAMPLE_RATE_HZ,
                          MML_DEFAULT_TEMPO);
    const uint8_t expected_notes[] = {71u, 73u, 70u};
    for (size_t i = 0u; i < 3u; ++i) {
        assert(next_event(&pitch_parser).note == expected_notes[i]);
        assert(next_event(&pitch_parser).note == expected_notes[i]);
    }
    expect_end(&pitch_parser);
}

static void test_track_local_tempo(void) {
    mml_score_t score = parse_score("MML [\"t60 o4 c4\",\"t120 o4 c4\"]");
    for (uint8_t track = 0u; track < 2u; ++track) {
        mml_track_parser_t parser;
        mml_track_parser_init(&parser,
                              score.tracks[track],
                              track,
                              SYNTH_SAMPLE_RATE_HZ,
                              MML_DEFAULT_TEMPO);
        assert(next_event(&parser).sample_time == 0u);
        const mml_event_t note_off = next_event(&parser);
        assert(note_off.sample_time == (track == 0u ? 32000u : 16000u));
        expect_end(&parser);
    }
}

static void test_waveform_control(void) {
    mml_score_t score = parse_score(
        "MML [\"w0 c4 w1 d4 w2 e4 w3 f4 w4 g4 w5 a4 w6 b4 w7 c4 w8 d4 w9 e4\"]");
    mml_track_parser_t parser;
    mml_track_parser_init(&parser,
                          score.tracks[0],
                          0u,
                          SYNTH_SAMPLE_RATE_HZ,
                          MML_DEFAULT_TEMPO);

    for (uint8_t waveform = 0u; waveform < SYNTH_WAVEFORM_COUNT; ++waveform) {
        const mml_event_t note_on = next_event(&parser);
        assert(note_on.waveform == waveform);
        (void)next_event(&parser);
    }
    expect_end(&parser);
}

static void test_adsr_control(void) {
    mml_score_t score = parse_score(
        "MML [\"ADSR OFF c4 ADSR ON d4 ADSR0 e4 ADSR1 f4\"]");
    mml_track_parser_t parser;
    mml_track_parser_init(&parser,
                          score.tracks[0],
                          0u,
                          SYNTH_SAMPLE_RATE_HZ,
                          MML_DEFAULT_TEMPO);

    const bool expected[] = {false, true, false, true};
    for (size_t i = 0u; i < 4u; ++i) {
        const mml_event_t note_on = next_event(&parser);
        assert(note_on.type == MML_EVENT_NOTE_ON);
        assert(note_on.adsr_enabled == expected[i]);
        (void)next_event(&parser);
    }
    expect_end(&parser);
}

static void test_drum_track(void) {
    mml_score_t score = parse_score(
        "MML [\"drum t120 l8 bd sd r hc ho\", \"o4 c4\"]");
    assert(score.track_count == 2u);

    mml_track_parser_t parser;
    mml_track_parser_init(&parser,
                          score.tracks[0],
                          0u,
                          SYNTH_SAMPLE_RATE_HZ,
                          MML_DEFAULT_TEMPO);

    const percussion_sound_t sounds[] = {
        PERCUSSION_BASS_DRUM,
        PERCUSSION_SNARE,
        PERCUSSION_HIHAT_CLOSE,
        PERCUSSION_HIHAT_OPEN,
    };
    const uint64_t times[] = {0u, 8000u, 24000u, 32000u};
    for (size_t i = 0u; i < sizeof(sounds) / sizeof(sounds[0]); ++i) {
        const mml_event_t event = next_event(&parser);
        assert(event.type == MML_EVENT_PERCUSSION_ON);
        assert(event.sample_time == times[i]);
        assert(event.percussion_sound == sounds[i]);
        assert(event.velocity == MML_DEFAULT_VELOCITY);
        assert(event.pan == MML_DEFAULT_PAN);
    }
    expect_end(&parser);
}

static void test_fractional_sample_time_does_not_accumulate_rounding(void) {
    char command[512] = "MML [\"t123 o4 ";
    for (uint32_t i = 0u; i < 100u; ++i) {
        strcat(command, "c16 ");
    }
    strcat(command, "\"]");

    mml_score_t score = parse_score(command);
    mml_track_parser_t parser;
    mml_track_parser_init(&parser,
                          score.tracks[0],
                          0u,
                          SYNTH_SAMPLE_RATE_HZ,
                          MML_DEFAULT_TEMPO);

    mml_event_t final_note_off = {0};
    for (uint32_t i = 0u; i < 100u; ++i) {
        const mml_event_t note_on = next_event(&parser);
        final_note_off = next_event(&parser);
        assert(note_on.type == MML_EVENT_NOTE_ON);
        assert(final_note_off.type == MML_EVENT_NOTE_OFF);
    }
    expect_end(&parser);

    const uint64_t one_note_q32 =
        (((uint64_t)SYNTH_SAMPLE_RATE_HZ * 240u) << 32u) / (123u * 16u);
    const uint64_t expected_final_sample =
        (one_note_q32 * 100u + (UINT64_C(1) << 31u)) >> 32u;
    assert(final_note_off.sample_time == expected_final_sample);
}

static void test_errors(void) {
    expect_invalid("PLAY [\"c4\"]", MML_ERROR_EXPECTED_MML_COMMAND, 0u);
    expect_invalid("MML", MML_ERROR_EXPECTED_TRACK_ARRAY, 0u);
    expect_invalid("MML []", MML_ERROR_EMPTY_TRACK_LIST, 0u);
    expect_invalid("MML [\"\"]", MML_ERROR_EMPTY_TRACK, 0u);
    expect_invalid("MML [\"   \"]", MML_ERROR_EMPTY_TRACK, 0u);
    expect_invalid("MML [\"c4\"", MML_ERROR_EXPECTED_COMMA_OR_END, 0u);
    expect_invalid("MML [\"c4]", MML_ERROR_UNTERMINATED_TRACK_STRING, 0u);
    expect_invalid("MML [\"c4\",]", MML_ERROR_EXPECTED_TRACK_STRING, 0u);
    expect_invalid("MML [\"c4\"] x", MML_ERROR_TRAILING_CHARACTERS, 0u);
    expect_invalid(
        "MML [\"c\",\"c\",\"c\",\"c\",\"c\",\"c\",\"c\",\"c\",\"c\"]",
        MML_ERROR_TOO_MANY_TRACKS,
        0u);

    expect_invalid("MML [\"t31 c4\"]", MML_ERROR_VALUE_OUT_OF_RANGE, 1u);
    expect_invalid("MML [\"o9 c4\"]", MML_ERROR_VALUE_OUT_OF_RANGE, 1u);
    expect_invalid("MML [\"l3 c4\"]", MML_ERROR_INVALID_NOTE_LENGTH, 1u);
    expect_invalid("MML [\"v128 c4\"]", MML_ERROR_VALUE_OUT_OF_RANGE, 1u);
    expect_invalid("MML [\"p128 c4\"]", MML_ERROR_VALUE_OUT_OF_RANGE, 1u);
    expect_invalid("MML [\"q0 c4\"]", MML_ERROR_VALUE_OUT_OF_RANGE, 1u);
    expect_invalid("MML [\"w10 c4\"]", MML_ERROR_VALUE_OUT_OF_RANGE, 1u);
    expect_invalid("MML [\"ADSR2 c4\"]",
                   MML_ERROR_VALUE_OUT_OF_RANGE,
                   1u);
    expect_invalid("MML [\"ADSR MAYBE c4\"]",
                   MML_ERROR_EXPECTED_NUMBER,
                   1u);
    expect_invalid("MML [\"o4 c3\"]", MML_ERROR_INVALID_NOTE_LENGTH, 1u);
    expect_invalid("MML [\"o4 c4&d4\"]", MML_ERROR_TIED_NOTE_MISMATCH, 1u);
    expect_invalid("MML [\"o4 c4\",\"o4 x4\"]",
                   MML_ERROR_UNEXPECTED_CHARACTER,
                   2u);
    expect_invalid("MML [\"o8 > c4\"]", MML_ERROR_OCTAVE_OUT_OF_RANGE, 1u);
    expect_invalid("MML [\"t c4\"]", MML_ERROR_EXPECTED_NUMBER, 1u);
    expect_invalid("MML [\"DRUM X8\"]",
                   MML_ERROR_UNEXPECTED_CHARACTER,
                   1u);
    expect_invalid("MML [\"DRUM TL3\"]",
                   MML_ERROR_INVALID_NOTE_LENGTH,
                   1u);

    char long_command[MML_MAX_COMMAND_LENGTH + 2u];
    memset(long_command, 'A', sizeof(long_command) - 1u);
    long_command[sizeof(long_command) - 1u] = '\0';
    expect_invalid(long_command, MML_ERROR_COMMAND_TOO_LONG, 0u);
}

int main(void) {
    test_parallel_chord();
    test_timing_controls_rest_and_gate();
    test_tie_dots_accidentals_and_octaves();
    test_track_local_tempo();
    test_waveform_control();
    test_adsr_control();
    test_drum_track();
    test_fractional_sample_time_does_not_accumulate_rounding();
    test_errors();
    puts("mml_parser tests passed");
    return 0;
}
