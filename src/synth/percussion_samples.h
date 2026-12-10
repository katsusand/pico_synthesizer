#ifndef PERCUSSION_SAMPLES_H
#define PERCUSSION_SAMPLES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ima_adpcm.h"

#define PERCUSSION_SAMPLE_RATE_HZ 16000u
#define PERCUSSION_MAX_SAMPLE_MS  200u

typedef enum {
    PERCUSSION_BASS_DRUM = 0,
    PERCUSSION_SNARE,
    PERCUSSION_RIMSHOT,
    PERCUSSION_TOM_L,
    PERCUSSION_TOM_M,
    PERCUSSION_TOM_H,
    PERCUSSION_HIHAT_CLOSE,
    PERCUSSION_HIHAT_OPEN,
    PERCUSSION_SOUND_COUNT,
} percussion_sound_t;

const ima_adpcm_clip_t *percussion_sample_get(percussion_sound_t sound);
const char *percussion_sound_name(percussion_sound_t sound);
bool percussion_sound_from_midi_note(uint8_t midi_note,
                                     percussion_sound_t *sound);

#endif
