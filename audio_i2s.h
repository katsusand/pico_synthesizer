#ifndef AUDIO_I2S_H
#define AUDIO_I2S_H

#include <stdbool.h>
#include <stdint.h>

#include "synth_adsr.h"

typedef struct {
    uint32_t dma_interrupt_count;
    uint32_t underrun_count;
    uint32_t sample_frames;
    uint32_t pio_clock_hz;
    bool test_tone_enabled;
    uint8_t test_tone_note;
    synth_adsr_stage_t envelope_stage;
    uint16_t envelope_level_q15;
} audio_i2s_status_t;

void audio_i2s_init(void);
void audio_i2s_set_test_tone_enabled(bool enabled);
void audio_i2s_set_test_tone_note(uint8_t midi_note);
audio_i2s_status_t audio_i2s_get_status(void);

#endif
