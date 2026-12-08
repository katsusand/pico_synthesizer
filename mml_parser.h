#ifndef MML_PARSER_H
#define MML_PARSER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "percussion_samples.h"

#define MML_MAX_TRACKS 8u
#define MML_MAX_COMMAND_LENGTH 1024u

#define MML_DEFAULT_TEMPO 120u
#define MML_DEFAULT_OCTAVE 4u
#define MML_DEFAULT_LENGTH 4u
#define MML_DEFAULT_VELOCITY 100u
#define MML_DEFAULT_PAN 64u
#define MML_DEFAULT_GATE 8u
#define MML_DEFAULT_WAVEFORM 0u
#define MML_DEFAULT_ADSR_ENABLED true

typedef enum {
    MML_ERROR_NONE,
    MML_ERROR_COMMAND_TOO_LONG,
    MML_ERROR_EXPECTED_MML_COMMAND,
    MML_ERROR_EXPECTED_TRACK_ARRAY,
    MML_ERROR_EXPECTED_TRACK_STRING,
    MML_ERROR_UNTERMINATED_TRACK_STRING,
    MML_ERROR_EXPECTED_COMMA_OR_END,
    MML_ERROR_TRAILING_CHARACTERS,
    MML_ERROR_EMPTY_TRACK_LIST,
    MML_ERROR_EMPTY_TRACK,
    MML_ERROR_TOO_MANY_TRACKS,
    MML_ERROR_UNEXPECTED_CHARACTER,
    MML_ERROR_EXPECTED_NUMBER,
    MML_ERROR_VALUE_OUT_OF_RANGE,
    MML_ERROR_INVALID_NOTE_LENGTH,
    MML_ERROR_OCTAVE_OUT_OF_RANGE,
    MML_ERROR_EXPECTED_TIED_NOTE,
    MML_ERROR_TIED_NOTE_MISMATCH,
} mml_error_code_t;

typedef struct {
    mml_error_code_t code;
    uint8_t track_number; // 1-based; 0 means the outer command
    size_t position;      // 1-based character position
    char unexpected;
} mml_error_t;

typedef enum {
    MML_EVENT_NOTE_ON,
    MML_EVENT_NOTE_OFF,
    MML_EVENT_PERCUSSION_ON,
} mml_event_type_t;

typedef struct {
    uint64_t sample_time;
    mml_event_type_t type;
    uint8_t track;
    uint8_t note;
    uint8_t velocity;
    uint8_t pan;
    uint8_t waveform;
    bool adsr_enabled;
    percussion_sound_t percussion_sound;
} mml_event_t;

typedef enum {
    MML_PARSE_EVENT,
    MML_PARSE_END,
    MML_PARSE_ERROR,
} mml_parse_result_t;

typedef struct {
    char storage[MML_MAX_COMMAND_LENGTH + 1u];
    const char *tracks[MML_MAX_TRACKS];
    uint8_t track_count;
} mml_score_t;

typedef struct {
    const char *source;
    size_t length;
    size_t position;
    uint64_t cursor_q32;
    uint64_t pending_note_off_q32;
    uint32_t sample_rate_hz;
    uint16_t tempo;
    uint8_t track;
    uint8_t octave;
    uint8_t default_length;
    uint8_t velocity;
    uint8_t pan;
    uint8_t gate;
    uint8_t waveform;
    bool adsr_enabled;
    bool percussion_track;
    uint8_t pending_note;
    bool note_off_pending;
} mml_track_parser_t;

bool mml_score_parse(mml_score_t *score,
                     const char *command,
                     uint32_t sample_rate_hz,
                     uint16_t default_tempo,
                     mml_error_t *error);

void mml_track_parser_init(mml_track_parser_t *parser,
                           const char *track,
                           uint8_t track_index,
                           uint32_t sample_rate_hz,
                           uint16_t default_tempo);

mml_parse_result_t mml_track_next_event(mml_track_parser_t *parser,
                                        mml_event_t *event,
                                        mml_error_t *error);

const char *mml_error_message(mml_error_code_t code);

#endif
