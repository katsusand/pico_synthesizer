#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "ima_adpcm.h"
#include "pcm_samples.h"

static void test_clip_decodes_to_declared_length(void) {
    uint32_t total = 0u;
    for (unsigned id = 0u; id < pcm_sample_count(); ++id) {
        const ima_adpcm_clip_t *clip = pcm_sample_get((uint8_t)id);
        assert(clip != NULL);
        assert(clip->sample_count > 0u);
        total += clip->data_size;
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
    assert(total == pcm_total_bytes() && total <= PCM_MAX_TOTAL_BYTES);
}

static void test_table_layout(void) {
    // Ids 0..7 are the drums; the built-in sound effect samples follow.
    assert(PCM_DRUM_COUNT == 8u && pcm_sample_count() > PCM_DRUM_COUNT);
    assert(strcmp(pcm_sample_name(PCM_BASS_DRUM), "BASS_DRUM") == 0);
    assert(strcmp(pcm_sample_name(PCM_HIHAT_OPEN), "HIHAT_OPEN") == 0);
    assert(strcmp(pcm_sample_name(PCM_EXPLOSION), "EXPLOSION") == 0);
    assert(strcmp(pcm_sample_name(PCM_HIT), "HIT") == 0);
    assert(strcmp(pcm_sample_name(PCM_COIN), "COIN") == 0);
    assert(strcmp(pcm_sample_name(PCM_ZAP), "ZAP") == 0);
    assert(strcmp(pcm_sample_name(PCM_POWERUP), "POWERUP") == 0);
    // The drum clips keep their lengths (ms x 16 samples).
    assert(pcm_sample_get(PCM_BASS_DRUM)->sample_count == 180u * 16u);
    assert(pcm_sample_get(PCM_HIHAT_OPEN)->sample_count == 200u * 16u);
    // A sound effect sample is longer than 200 ms.
    assert(pcm_sample_get(PCM_EXPLOSION)->sample_count == 600u * 16u);
}

static void test_midi_note_mapping(void) {
    const struct {
        uint8_t note;
        pcm_drum_t sound;
    } expected[] = {
        {36u, PCM_BASS_DRUM},
        {37u, PCM_RIMSHOT},
        {38u, PCM_SNARE},
        {42u, PCM_HIHAT_CLOSE},
        {45u, PCM_TOM_L},
        {46u, PCM_HIHAT_OPEN},
        {47u, PCM_TOM_M},
        {50u, PCM_TOM_H},
    };

    for (size_t i = 0u; i < sizeof(expected) / sizeof(expected[0]); ++i) {
        uint8_t pcm_id;
        assert(pcm_drum_from_midi_note(expected[i].note, &pcm_id));
        assert(pcm_id == expected[i].sound);
    }

    uint8_t pcm_id;
    assert(!pcm_drum_from_midi_note(60u, &pcm_id));
    assert(pcm_sample_get((uint8_t)pcm_sample_count()) == NULL);
    assert(pcm_sample_get(255u) == NULL);
}

int main(void) {
    test_clip_decodes_to_declared_length();
    test_table_layout();
    test_midi_note_mapping();
    puts("ima_adpcm tests passed");
    return 0;
}
