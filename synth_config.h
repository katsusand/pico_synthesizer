#ifndef SYNTH_CONFIG_H
#define SYNTH_CONFIG_H

#define SYNTH_SAMPLE_RATE_HZ       32000u
#define SYNTH_WAVETABLE_BITS       10u
#define SYNTH_WAVETABLE_SIZE       (1u << SYNTH_WAVETABLE_BITS)
#define SYNTH_WAVETABLE_INDEX_MASK (SYNTH_WAVETABLE_SIZE - 1u)
#define SYNTH_PHASE_FRACTION_BITS  (32u - SYNTH_WAVETABLE_BITS)

#define I2S_DMA_FRAMES              64u
#define I2S_BCK_PIN                 10u
#define I2S_LRCK_PIN                11u
#define I2S_DATA_PIN                12u

#define TEST_TONE_BUTTON_PIN         15u
#define TEST_TONE_FREQUENCY_MILLIHZ 440000u
#define TEST_TONE_RAMP_TIME_MS       5u

#endif
