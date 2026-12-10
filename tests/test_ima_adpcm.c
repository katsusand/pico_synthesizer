#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#include "ima_adpcm.h"
#include "percussion_samples.h"

static void test_clip_decodes_to_declared_length(void) {
    for (percussion_sound_t sound = 0u;
         sound < PERCUSSION_SOUND_COUNT;
         ++sound) {
        const ima_adpcm_clip_t *clip = percussion_sample_get(sound);
        assert(clip != NULL);
        assert(clip->sample_count > 0u);
        assert(clip->sample_count <=
               PERCUSSION_SAMPLE_RATE_HZ * PERCUSSION_MAX_SAMPLE_MS / 1000u);
        assert(clip->data_size == (clip->sample_count - 1u + 1u) / 2u);

        ima_adpcm_decoder_t decoder;
        ima_adpcm_decoder_init(&decoder, clip);
        uint32_t sample_count = 0u;
        int16_t sample = 0;
        int16_t first_sample = 0;
        while (ima_adpcm_decoder_next(&decoder, &sample)) {
            if (sample_count == 0u) {
                first_sample = sample;
            }
            ++sample_count;
        }
        assert(sample_count == clip->sample_count);
        assert(first_sample == clip->initial_predictor);
        assert(!ima_adpcm_decoder_next(&decoder, &sample));
    }
}

static void test_midi_note_mapping(void) {
    const struct {
        uint8_t note;
        percussion_sound_t sound;
    } expected[] = {
        {36u, PERCUSSION_BASS_DRUM},
        {37u, PERCUSSION_RIMSHOT},
        {38u, PERCUSSION_SNARE},
        {42u, PERCUSSION_HIHAT_CLOSE},
        {45u, PERCUSSION_TOM_L},
        {46u, PERCUSSION_HIHAT_OPEN},
        {47u, PERCUSSION_TOM_M},
        {50u, PERCUSSION_TOM_H},
    };

    for (size_t i = 0u; i < sizeof(expected) / sizeof(expected[0]); ++i) {
        percussion_sound_t sound;
        assert(percussion_sound_from_midi_note(expected[i].note, &sound));
        assert(sound == expected[i].sound);
    }

    percussion_sound_t sound;
    assert(!percussion_sound_from_midi_note(60u, &sound));
    assert(percussion_sample_get(PERCUSSION_SOUND_COUNT) == NULL);
}

int main(void) {
    test_clip_decodes_to_declared_length();
    test_midi_note_mapping();
    puts("ima_adpcm tests passed");
    return 0;
}
