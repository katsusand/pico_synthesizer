#ifndef IMA_ADPCM_H
#define IMA_ADPCM_H

#include <stdbool.h>
#include <stdint.h>

// A small, block-independent IMA ADPCM clip. The first PCM sample is stored
// in initial_predictor; the following samples are packed as low-nibble-first
// 4-bit IMA ADPCM codes.
typedef struct {
    int16_t initial_predictor;
    uint8_t initial_step_index;
    uint16_t sample_count;
    const uint8_t *data;
    uint16_t data_size;
} ima_adpcm_clip_t;

typedef struct {
    const ima_adpcm_clip_t *clip;
    int32_t predictor;
    uint8_t step_index;
    uint16_t sample_index;
} ima_adpcm_decoder_t;

void ima_adpcm_decoder_init(ima_adpcm_decoder_t *decoder,
                             const ima_adpcm_clip_t *clip);
bool ima_adpcm_decoder_next(ima_adpcm_decoder_t *decoder,
                            int16_t *sample);

#endif
