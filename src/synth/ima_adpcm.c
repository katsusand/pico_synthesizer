#include "ima_adpcm.h"

#include <stddef.h>

static const int16_t step_table[] = {
    7,    8,    9,    10,   11,   12,   13,   14,   16,   17,   19,   21,
    23,   25,   28,   31,   34,   37,   41,   45,   50,   55,   60,   66,
    73,   80,   88,   97,   107,  118,  130,  143,  157,  173,  190,  209,
    230,  253,  279,  307,  337,  371,  408,  449,  494,  544,  598,  658,
    724,  796,  876,  963,  1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066,
    2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484,
    7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500,
    20350, 22385, 24623, 27086, 29794, 32767,
};

static const int8_t index_table[] = {
    -1, -1, -1, -1, 2, 4, 6, 8,
};

static int16_t clamp_predictor(int32_t predictor) {
    if (predictor > INT16_MAX) {
        return INT16_MAX;
    }
    if (predictor < INT16_MIN) {
        return INT16_MIN;
    }
    return (int16_t)predictor;
}

void ima_adpcm_decoder_init(ima_adpcm_decoder_t *decoder,
                             const ima_adpcm_clip_t *clip) {
    *decoder = (ima_adpcm_decoder_t){
        .clip = clip,
        .predictor = clip == NULL ? 0 : clip->initial_predictor,
        .step_index = clip == NULL || clip->initial_step_index > 88u
                          ? 0u
                          : clip->initial_step_index,
        .sample_index = 0u,
    };
}

bool ima_adpcm_decoder_next(ima_adpcm_decoder_t *decoder,
                            int16_t *sample) {
    if (decoder == NULL || sample == NULL || decoder->clip == NULL ||
        decoder->sample_index >= decoder->clip->sample_count) {
        return false;
    }

    if (decoder->sample_index == 0u) {
        *sample = (int16_t)decoder->predictor;
        decoder->sample_index = 1u;
        return true;
    }

    const uint32_t nibble_index = (uint32_t)decoder->sample_index - 1u;
    if ((nibble_index >> 1u) >= decoder->clip->data_size) {
        return false;
    }

    const uint8_t packed = decoder->clip->data[nibble_index >> 1u];
    const uint8_t code = (nibble_index & 1u) == 0u
                             ? packed & 0x0fu
                             : packed >> 4u;
    const int32_t step = step_table[decoder->step_index];
    int32_t difference = step >> 3;
    if (code & 1u) {
        difference += step >> 2;
    }
    if (code & 2u) {
        difference += step >> 1;
    }
    if (code & 4u) {
        difference += step;
    }

    if (code & 8u) {
        decoder->predictor -= difference;
    } else {
        decoder->predictor += difference;
    }
    decoder->predictor = clamp_predictor(decoder->predictor);

    int32_t next_index = (int32_t)decoder->step_index + index_table[code & 7u];
    if (next_index < 0) {
        next_index = 0;
    } else if (next_index > 88) {
        next_index = 88;
    }
    decoder->step_index = (uint8_t)next_index;
    *sample = (int16_t)decoder->predictor;
    ++decoder->sample_index;
    return true;
}
