#include "mml_parser.h"

#include <assert.h>
#include <ctype.h>
#include <limits.h>
#include <string.h>

#include "synth_config.h"

typedef struct {
    uint8_t note;
    uint64_t duration_q32;
    bool rest;
} parsed_note_t;

static void clear_error(mml_error_t *error) {
    if (error == NULL) {
        return;
    }
    error->code = MML_ERROR_NONE;
    error->track_number = 0u;
    error->position = 0u;
    error->unexpected = '\0';
}

static void set_command_error(mml_error_t *error,
                              mml_error_code_t code,
                              size_t position,
                              char unexpected) {
    if (error == NULL) {
        return;
    }
    error->code = code;
    error->track_number = 0u;
    error->position = position + 1u;
    error->unexpected = unexpected;
}

static void set_track_error(const mml_track_parser_t *parser,
                            mml_error_t *error,
                            mml_error_code_t code,
                            size_t position) {
    if (error == NULL) {
        return;
    }
    error->code = code;
    error->track_number = parser->track + 1u;
    error->position = position + 1u;
    error->unexpected =
        position < parser->length ? parser->source[position] : '\0';
}

static char ascii_upper(char value) {
    return (char)toupper((unsigned char)value);
}

static void skip_spaces(char **cursor) {
    while (isspace((unsigned char)**cursor)) {
        ++*cursor;
    }
}

static void track_skip_spaces(mml_track_parser_t *parser) {
    while (parser->position < parser->length &&
           isspace((unsigned char)parser->source[parser->position])) {
        ++parser->position;
    }
}

static bool is_valid_length(uint32_t length) {
    return length == 1u || length == 2u || length == 4u || length == 8u ||
           length == 16u || length == 32u;
}

static bool parse_number(mml_track_parser_t *parser,
                         uint32_t *value,
                         bool required,
                         mml_error_t *error) {
    const size_t start = parser->position;
    uint32_t parsed = 0u;

    while (parser->position < parser->length &&
           isdigit((unsigned char)parser->source[parser->position])) {
        const uint32_t digit =
            (uint32_t)(parser->source[parser->position] - '0');
        if (parsed > (UINT32_MAX - digit) / 10u) {
            set_track_error(parser,
                            error,
                            MML_ERROR_VALUE_OUT_OF_RANGE,
                            start);
            return false;
        }
        parsed = parsed * 10u + digit;
        ++parser->position;
    }

    if (parser->position == start) {
        if (required) {
            set_track_error(parser,
                            error,
                            MML_ERROR_EXPECTED_NUMBER,
                            start);
            return false;
        }
        return false;
    }

    *value = parsed;
    return true;
}

static uint64_t note_duration_q32(uint32_t sample_rate_hz,
                                  uint16_t tempo,
                                  uint32_t length) {
    const uint64_t numerator =
        ((uint64_t)sample_rate_hz * 240u) << 32u;
    return numerator / ((uint64_t)tempo * length);
}

static uint64_t rounded_sample_time(uint64_t time_q32) {
    return (time_q32 + (UINT64_C(1) << 31u)) >> 32u;
}

static bool parse_duration_segment(mml_track_parser_t *parser,
                                   size_t token_position,
                                   uint64_t *duration_q32,
                                   mml_error_t *error) {
    uint32_t length = parser->default_length;
    if (parser->position < parser->length &&
        isdigit((unsigned char)parser->source[parser->position])) {
        uint32_t explicit_length = 0u;
        if (!parse_number(parser, &explicit_length, true, error)) {
            return false;
        }
        if (!is_valid_length(explicit_length)) {
            set_track_error(parser,
                            error,
                            MML_ERROR_INVALID_NOTE_LENGTH,
                            token_position);
            return false;
        }
        length = explicit_length;
    }

    uint64_t duration =
        note_duration_q32(parser->sample_rate_hz, parser->tempo, length);
    uint64_t dotted_part = duration;
    while (parser->position < parser->length &&
           parser->source[parser->position] == '.') {
        dotted_part >>= 1u;
        duration += dotted_part;
        ++parser->position;
    }
    *duration_q32 = duration;
    return true;
}

static bool parse_note_segment(mml_track_parser_t *parser,
                               parsed_note_t *parsed_note,
                               mml_error_t *error) {
    const size_t note_position = parser->position;
    if (parser->position >= parser->length) {
        set_track_error(parser,
                        error,
                        MML_ERROR_EXPECTED_TIED_NOTE,
                        parser->position);
        return false;
    }

    const char token = ascii_upper(parser->source[parser->position]);
    int semitone = 0;
    bool rest = false;
    switch (token) {
        case 'C': semitone = 0; break;
        case 'D': semitone = 2; break;
        case 'E': semitone = 4; break;
        case 'F': semitone = 5; break;
        case 'G': semitone = 7; break;
        case 'A': semitone = 9; break;
        case 'B': semitone = 11; break;
        case 'R': rest = true; break;
        default:
            set_track_error(parser,
                            error,
                            MML_ERROR_EXPECTED_TIED_NOTE,
                            note_position);
            return false;
    }
    ++parser->position;

    if (!rest && parser->position < parser->length) {
        const char accidental = parser->source[parser->position];
        if (accidental == '+' || accidental == '#') {
            ++semitone;
            ++parser->position;
        } else if (accidental == '-') {
            --semitone;
            ++parser->position;
        }
    }

    uint64_t duration = 0u;
    if (!parse_duration_segment(parser, note_position, &duration, error)) {
        return false;
    }

    if (rest) {
        parsed_note->note = 0u;
    } else {
        int midi_note = ((int)parser->octave + 1) * 12 + semitone;
        if (midi_note < 0 || midi_note > 127) {
            set_track_error(parser,
                            error,
                            MML_ERROR_OCTAVE_OUT_OF_RANGE,
                            note_position);
            return false;
        }
        parsed_note->note = (uint8_t)midi_note;
    }

    parsed_note->duration_q32 = duration;
    parsed_note->rest = rest;
    return true;
}

static bool parse_drum_hit(mml_track_parser_t *parser,
                           percussion_sound_t *sound,
                           uint64_t *duration_q32,
                           size_t token_position,
                           mml_error_t *error) {
    if (parser->position + 1u >= parser->length) {
        set_track_error(parser,
                        error,
                        MML_ERROR_UNEXPECTED_CHARACTER,
                        token_position);
        return false;
    }

    const char first = ascii_upper(parser->source[parser->position]);
    const char second = ascii_upper(parser->source[parser->position + 1u]);
    percussion_sound_t selected;
    if (first == 'B' && second == 'D') {
        selected = PERCUSSION_BASS_DRUM;
    } else if (first == 'S' && second == 'D') {
        selected = PERCUSSION_SNARE;
    } else if (first == 'R' && second == 'S') {
        selected = PERCUSSION_RIMSHOT;
    } else if (first == 'T' && second == 'L') {
        selected = PERCUSSION_TOM_L;
    } else if (first == 'T' && second == 'M') {
        selected = PERCUSSION_TOM_M;
    } else if (first == 'T' && second == 'H') {
        selected = PERCUSSION_TOM_H;
    } else if (first == 'H' && second == 'C') {
        selected = PERCUSSION_HIHAT_CLOSE;
    } else if (first == 'H' && second == 'O') {
        selected = PERCUSSION_HIHAT_OPEN;
    } else {
        set_track_error(parser,
                        error,
                        MML_ERROR_UNEXPECTED_CHARACTER,
                        token_position);
        return false;
    }

    parser->position += 2u;
    if (!parse_duration_segment(parser, token_position, duration_q32, error)) {
        return false;
    }
    *sound = selected;
    return true;
}

static bool has_drum_prefix(const char *source,
                            size_t length,
                            size_t *prefix_end) {
    size_t position = 0u;
    while (position < length && isspace((unsigned char)source[position])) {
        ++position;
    }
    if (position + 4u > length ||
        ascii_upper(source[position]) != 'D' ||
        ascii_upper(source[position + 1u]) != 'R' ||
        ascii_upper(source[position + 2u]) != 'U' ||
        ascii_upper(source[position + 3u]) != 'M') {
        return false;
    }
    if (position + 4u < length &&
        !isspace((unsigned char)source[position + 4u])) {
        return false;
    }
    *prefix_end = position + 4u;
    return true;
}

static bool apply_control(mml_track_parser_t *parser,
                          char command,
                          size_t command_position,
                          mml_error_t *error) {
    uint32_t value = 0u;
    if (!parse_number(parser, &value, true, error)) {
        return false;
    }

    switch (command) {
        case 'T':
            if (value < 32u || value > 300u) {
                set_track_error(parser,
                                error,
                                MML_ERROR_VALUE_OUT_OF_RANGE,
                                command_position);
                return false;
            }
            parser->tempo = (uint16_t)value;
            break;

        case 'O':
            if (value > 8u) {
                set_track_error(parser,
                                error,
                                MML_ERROR_VALUE_OUT_OF_RANGE,
                                command_position);
                return false;
            }
            parser->octave = (uint8_t)value;
            break;

        case 'L':
            if (!is_valid_length(value)) {
                set_track_error(parser,
                                error,
                                MML_ERROR_INVALID_NOTE_LENGTH,
                                command_position);
                return false;
            }
            parser->default_length = (uint8_t)value;
            break;

        case 'V':
            if (value > 127u) {
                set_track_error(parser,
                                error,
                                MML_ERROR_VALUE_OUT_OF_RANGE,
                                command_position);
                return false;
            }
            parser->velocity = (uint8_t)value;
            break;

        case 'P':
            if (value > 127u) {
                set_track_error(parser,
                                error,
                                MML_ERROR_VALUE_OUT_OF_RANGE,
                                command_position);
                return false;
            }
            parser->pan = (uint8_t)value;
            break;

        case 'Q':
            if (value < 1u || value > 8u) {
                set_track_error(parser,
                                error,
                                MML_ERROR_VALUE_OUT_OF_RANGE,
                                command_position);
                return false;
            }
            parser->gate = (uint8_t)value;
            break;

        case 'W':
            if (value >= SYNTH_WAVEFORM_COUNT) {
                set_track_error(parser,
                                error,
                                MML_ERROR_VALUE_OUT_OF_RANGE,
                                command_position);
                return false;
            }
            parser->waveform = (uint8_t)value;
            break;

        default:
            assert(false);
            return false;
    }

    return true;
}

static bool has_adsr_prefix(const mml_track_parser_t *parser) {
    if (parser->position + 4u > parser->length) {
        return false;
    }
    return ascii_upper(parser->source[parser->position]) == 'A' &&
           ascii_upper(parser->source[parser->position + 1u]) == 'D' &&
           ascii_upper(parser->source[parser->position + 2u]) == 'S' &&
           ascii_upper(parser->source[parser->position + 3u]) == 'R';
}

static bool apply_adsr_control(mml_track_parser_t *parser,
                               size_t command_position,
                               mml_error_t *error) {
    parser->position += 4u;
    track_skip_spaces(parser);

    if (parser->position + 2u <= parser->length &&
        ascii_upper(parser->source[parser->position]) == 'O' &&
        ascii_upper(parser->source[parser->position + 1u]) == 'N') {
        parser->position += 2u;
        parser->adsr_enabled = true;
        return true;
    }
    if (parser->position + 3u <= parser->length &&
        ascii_upper(parser->source[parser->position]) == 'O' &&
        ascii_upper(parser->source[parser->position + 1u]) == 'F' &&
        ascii_upper(parser->source[parser->position + 2u]) == 'F') {
        parser->position += 3u;
        parser->adsr_enabled = false;
        return true;
    }

    uint32_t value = 0u;
    if (parse_number(parser, &value, true, error)) {
        if (value > 1u) {
            set_track_error(parser,
                            error,
                            MML_ERROR_VALUE_OUT_OF_RANGE,
                            command_position);
            return false;
        }
        parser->adsr_enabled = value != 0u;
        return true;
    }
    return false;
}

void mml_track_parser_init(mml_track_parser_t *parser,
                           const char *track,
                           uint8_t track_index,
                           uint32_t sample_rate_hz,
                           uint16_t default_tempo) {
    assert(parser != NULL);
    assert(track != NULL);
    assert(sample_rate_hz != 0u);
    assert(default_tempo >= 32u && default_tempo <= 300u);

    const size_t length = strlen(track);
    size_t prefix_end = 0u;
    const bool percussion_track =
        has_drum_prefix(track, length, &prefix_end);
    *parser = (mml_track_parser_t){
        .source = track,
        .length = length,
        .position = percussion_track ? prefix_end : 0u,
        .sample_rate_hz = sample_rate_hz,
        .tempo = default_tempo,
        .track = track_index,
        .octave = MML_DEFAULT_OCTAVE,
        .default_length = MML_DEFAULT_LENGTH,
        .velocity = MML_DEFAULT_VELOCITY,
        .pan = MML_DEFAULT_PAN,
        .gate = MML_DEFAULT_GATE,
        .waveform = MML_DEFAULT_WAVEFORM,
        .adsr_enabled = MML_DEFAULT_ADSR_ENABLED,
        .percussion_track = percussion_track,
    };
}

mml_parse_result_t mml_track_next_event(mml_track_parser_t *parser,
                                        mml_event_t *event,
                                        mml_error_t *error) {
    assert(parser != NULL);
    assert(event != NULL);
    clear_error(error);

    if (parser->note_off_pending) {
        *event = (mml_event_t){
            .sample_time = rounded_sample_time(parser->pending_note_off_q32),
            .type = MML_EVENT_NOTE_OFF,
            .track = parser->track,
            .note = parser->pending_note,
        };
        parser->note_off_pending = false;
        return MML_PARSE_EVENT;
    }

    while (true) {
        track_skip_spaces(parser);
        if (parser->position >= parser->length) {
            return MML_PARSE_END;
        }

        const size_t token_position = parser->position;
        const char token = ascii_upper(parser->source[parser->position]);

        // ADSR is a multi-character control so it must be recognized before
        // note parsing; its prefix starts with the valid note name A.
        if (has_adsr_prefix(parser)) {
            if (!apply_adsr_control(parser, token_position, error)) {
                return MML_PARSE_ERROR;
            }
            continue;
        }

        if (parser->percussion_track) {
            const char second = parser->position + 1u < parser->length
                                    ? ascii_upper(parser->source[
                                          parser->position + 1u])
                                    : '\0';
            const bool drum_hit_prefix =
                (token == 'B' && second == 'D') ||
                (token == 'S' && second == 'D') ||
                (token == 'R' && second == 'S') ||
                (token == 'T' && (second == 'L' || second == 'M' ||
                                  second == 'H')) ||
                (token == 'H' && (second == 'C' || second == 'O'));

            if (drum_hit_prefix) {
                percussion_sound_t sound;
                uint64_t duration_q32 = 0u;
                if (!parse_drum_hit(parser,
                                    &sound,
                                    &duration_q32,
                                    token_position,
                                    error)) {
                    return MML_PARSE_ERROR;
                }

                const uint64_t note_start_q32 = parser->cursor_q32;
                parser->cursor_q32 += duration_q32;
                *event = (mml_event_t){
                    .sample_time = rounded_sample_time(note_start_q32),
                    .type = MML_EVENT_PERCUSSION_ON,
                    .track = parser->track,
                    .velocity = parser->velocity,
                    .pan = parser->pan,
                    .percussion_sound = sound,
                };
                return MML_PARSE_EVENT;
            }

            if (token == 'R') {
                parsed_note_t rest;
                if (!parse_note_segment(parser, &rest, error)) {
                    return MML_PARSE_ERROR;
                }
                if (!rest.rest) {
                    set_track_error(parser,
                                    error,
                                    MML_ERROR_UNEXPECTED_CHARACTER,
                                    token_position);
                    return MML_PARSE_ERROR;
                }
                parser->cursor_q32 += rest.duration_q32;
                continue;
            }
        }

        if (token == 'T' || token == 'O' || token == 'L' || token == 'V' ||
            token == 'P' || token == 'Q' || token == 'W') {
            ++parser->position;
            if (!apply_control(parser, token, token_position, error)) {
                return MML_PARSE_ERROR;
            }
            continue;
        }

        if (parser->percussion_track) {
            set_track_error(parser,
                            error,
                            MML_ERROR_UNEXPECTED_CHARACTER,
                            token_position);
            return MML_PARSE_ERROR;
        }

        if (token == '>') {
            ++parser->position;
            if (parser->octave >= 8u) {
                set_track_error(parser,
                                error,
                                MML_ERROR_OCTAVE_OUT_OF_RANGE,
                                token_position);
                return MML_PARSE_ERROR;
            }
            ++parser->octave;
            continue;
        }

        if (token == '<') {
            ++parser->position;
            if (parser->octave == 0u) {
                set_track_error(parser,
                                error,
                                MML_ERROR_OCTAVE_OUT_OF_RANGE,
                                token_position);
                return MML_PARSE_ERROR;
            }
            --parser->octave;
            continue;
        }

        if (token == 'C' || token == 'D' || token == 'E' || token == 'F' ||
            token == 'G' || token == 'A' || token == 'B' || token == 'R') {
            parsed_note_t parsed_note;
            if (!parse_note_segment(parser, &parsed_note, error)) {
                return MML_PARSE_ERROR;
            }

            if (parsed_note.rest) {
                track_skip_spaces(parser);
                if (parser->position < parser->length &&
                    parser->source[parser->position] == '&') {
                    set_track_error(parser,
                                    error,
                                    MML_ERROR_EXPECTED_TIED_NOTE,
                                    parser->position);
                    return MML_PARSE_ERROR;
                }
                parser->cursor_q32 += parsed_note.duration_q32;
                continue;
            }

            uint64_t total_duration_q32 = parsed_note.duration_q32;
            while (true) {
                track_skip_spaces(parser);
                if (parser->position >= parser->length ||
                    parser->source[parser->position] != '&') {
                    break;
                }

                ++parser->position;
                track_skip_spaces(parser);
                const size_t tied_note_position = parser->position;
                parsed_note_t tied_note;
                if (!parse_note_segment(parser, &tied_note, error)) {
                    return MML_PARSE_ERROR;
                }
                if (tied_note.rest || tied_note.note != parsed_note.note) {
                    set_track_error(parser,
                                    error,
                                    MML_ERROR_TIED_NOTE_MISMATCH,
                                    tied_note_position);
                    return MML_PARSE_ERROR;
                }
                total_duration_q32 += tied_note.duration_q32;
            }

            const uint64_t note_start_q32 = parser->cursor_q32;
            const uint64_t gate_duration_q32 =
                (total_duration_q32 * parser->gate) / 8u;
            parser->cursor_q32 += total_duration_q32;
            parser->pending_note_off_q32 =
                note_start_q32 + gate_duration_q32;
            parser->pending_note = parsed_note.note;
            parser->note_off_pending = true;

            *event = (mml_event_t){
                .sample_time = rounded_sample_time(note_start_q32),
                .type = MML_EVENT_NOTE_ON,
                .track = parser->track,
                .note = parsed_note.note,
                .velocity = parser->velocity,
                .pan = parser->pan,
                .waveform = parser->waveform,
                .adsr_enabled = parser->adsr_enabled,
            };
            return MML_PARSE_EVENT;
        }

        set_track_error(parser,
                        error,
                        MML_ERROR_UNEXPECTED_CHARACTER,
                        token_position);
        return MML_PARSE_ERROR;
    }
}

static bool validate_track(const char *track,
                           uint8_t track_index,
                           uint32_t sample_rate_hz,
                           uint16_t default_tempo,
                           mml_error_t *error) {
    mml_track_parser_t parser;
    mml_track_parser_init(&parser,
                          track,
                          track_index,
                          sample_rate_hz,
                          default_tempo);
    mml_event_t event;
    while (true) {
        const mml_parse_result_t result =
            mml_track_next_event(&parser, &event, error);
        if (result == MML_PARSE_END) {
            return true;
        }
        if (result == MML_PARSE_ERROR) {
            return false;
        }
    }
}

bool mml_score_parse(mml_score_t *score,
                     const char *command,
                     uint32_t sample_rate_hz,
                     uint16_t default_tempo,
                     mml_error_t *error) {
    assert(score != NULL);
    assert(command != NULL);
    assert(sample_rate_hz != 0u);
    assert(default_tempo >= 32u && default_tempo <= 300u);
    clear_error(error);
    *score = (mml_score_t){0};

    const size_t command_length = strlen(command);
    if (command_length > MML_MAX_COMMAND_LENGTH) {
        set_command_error(error,
                          MML_ERROR_COMMAND_TOO_LONG,
                          MML_MAX_COMMAND_LENGTH,
                          command[MML_MAX_COMMAND_LENGTH]);
        return false;
    }
    memcpy(score->storage, command, command_length + 1u);

    char *cursor = score->storage;
    skip_spaces(&cursor);
    if (ascii_upper(cursor[0]) != 'M' || ascii_upper(cursor[1]) != 'M' ||
        ascii_upper(cursor[2]) != 'L') {
        set_command_error(error,
                          MML_ERROR_EXPECTED_MML_COMMAND,
                          (size_t)(cursor - score->storage),
                          *cursor);
        return false;
    }
    cursor += 3;
    skip_spaces(&cursor);
    if (*cursor != '[') {
        set_command_error(error,
                          MML_ERROR_EXPECTED_TRACK_ARRAY,
                          (size_t)(cursor - score->storage),
                          *cursor);
        return false;
    }
    ++cursor;

    while (true) {
        skip_spaces(&cursor);
        if (*cursor == ']') {
            ++cursor;
            break;
        }
        if (*cursor != '"') {
            set_command_error(error,
                              MML_ERROR_EXPECTED_TRACK_STRING,
                              (size_t)(cursor - score->storage),
                              *cursor);
            return false;
        }
        if (score->track_count >= MML_MAX_TRACKS) {
            set_command_error(error,
                              MML_ERROR_TOO_MANY_TRACKS,
                              (size_t)(cursor - score->storage),
                              *cursor);
            return false;
        }

        ++cursor;
        char *track_start = cursor;
        while (*cursor != '\0' && *cursor != '"') {
            ++cursor;
        }
        if (*cursor != '"') {
            set_command_error(error,
                              MML_ERROR_UNTERMINATED_TRACK_STRING,
                              (size_t)(track_start - score->storage - 1),
                              '\0');
            return false;
        }
        bool track_has_token = false;
        for (char *track_cursor = track_start;
             track_cursor < cursor;
             ++track_cursor) {
            if (!isspace((unsigned char)*track_cursor)) {
                track_has_token = true;
                break;
            }
        }
        if (!track_has_token) {
            set_command_error(error,
                              MML_ERROR_EMPTY_TRACK,
                              (size_t)(track_start - score->storage),
                              '"');
            return false;
        }

        *cursor = '\0';
        score->tracks[score->track_count++] = track_start;
        ++cursor;
        skip_spaces(&cursor);

        if (*cursor == ',') {
            ++cursor;
            char *next_track = cursor;
            skip_spaces(&next_track);
            if (*next_track == ']') {
                set_command_error(error,
                                  MML_ERROR_EXPECTED_TRACK_STRING,
                                  (size_t)(next_track - score->storage),
                                  *next_track);
                return false;
            }
            continue;
        }
        if (*cursor == ']') {
            ++cursor;
            break;
        }
        set_command_error(error,
                          MML_ERROR_EXPECTED_COMMA_OR_END,
                          (size_t)(cursor - score->storage),
                          *cursor);
        return false;
    }

    if (score->track_count == 0u) {
        set_command_error(error,
                          MML_ERROR_EMPTY_TRACK_LIST,
                          (size_t)(cursor - score->storage - 1),
                          ']');
        return false;
    }

    skip_spaces(&cursor);
    if (*cursor != '\0') {
        set_command_error(error,
                          MML_ERROR_TRAILING_CHARACTERS,
                          (size_t)(cursor - score->storage),
                          *cursor);
        return false;
    }

    for (uint8_t track = 0u; track < score->track_count; ++track) {
        if (!validate_track(score->tracks[track],
                            track,
                            sample_rate_hz,
                            default_tempo,
                            error)) {
            return false;
        }
    }
    return true;
}

const char *mml_error_message(mml_error_code_t code) {
    switch (code) {
        case MML_ERROR_NONE: return "no error";
        case MML_ERROR_COMMAND_TOO_LONG: return "command is too long";
        case MML_ERROR_EXPECTED_MML_COMMAND: return "expected MML command";
        case MML_ERROR_EXPECTED_TRACK_ARRAY: return "expected track array";
        case MML_ERROR_EXPECTED_TRACK_STRING: return "expected track string";
        case MML_ERROR_UNTERMINATED_TRACK_STRING:
            return "unterminated track string";
        case MML_ERROR_EXPECTED_COMMA_OR_END: return "expected comma or ]";
        case MML_ERROR_TRAILING_CHARACTERS: return "unexpected trailing characters";
        case MML_ERROR_EMPTY_TRACK_LIST: return "track list is empty";
        case MML_ERROR_EMPTY_TRACK: return "track is empty";
        case MML_ERROR_TOO_MANY_TRACKS: return "too many tracks";
        case MML_ERROR_UNEXPECTED_CHARACTER: return "unexpected character";
        case MML_ERROR_EXPECTED_NUMBER: return "expected number";
        case MML_ERROR_VALUE_OUT_OF_RANGE: return "value is out of range";
        case MML_ERROR_INVALID_NOTE_LENGTH: return "invalid note length";
        case MML_ERROR_OCTAVE_OUT_OF_RANGE: return "octave is out of range";
        case MML_ERROR_EXPECTED_TIED_NOTE: return "expected tied note";
        case MML_ERROR_TIED_NOTE_MISMATCH: return "tied notes do not match";
    }
    return "unknown error";
}
