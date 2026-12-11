#ifndef AUDIO_I2S_H
#define AUDIO_I2S_H

#include <stdbool.h>
#include <stdint.h>

#include "pcm_samples.h"
#include "board_config.h"
#include "synth_engine.h"

// One DMA buffer (I2S_DMA_FRAMES frames) lasts this long: 64 / 32 kHz = 2 ms.
#define AUDIO_RENDER_BUDGET_US \
    (I2S_DMA_FRAMES * 1000000u / SYNTH_SAMPLE_RATE_HZ)

typedef struct {
    uint32_t dma_interrupt_count;
    uint32_t underrun_count;
    uint32_t clipped_frame_count;
    uint32_t limited_block_count;
    uint32_t sample_frames;
    uint32_t pio_clock_hz;
    uint8_t active_voice_count;
    uint8_t active_percussion_count;
    // Time to render one DMA buffer, in microseconds. The max is since the
    // last audio_i2s_reset_render_max(); the average is a moving average.
    uint32_t render_us_max;
    uint32_t render_us_avg;
    uint32_t render_budget_us; // time one buffer lasts: the deadline
} audio_i2s_status_t;

void audio_i2s_init(void);
// MIDI Note On: see synth_engine_note_on_patch().
void audio_i2s_voice_note_on_patch(uint8_t voice_index,
                                   uint8_t midi_note,
                                   uint8_t velocity,
                                   uint8_t pan,
                                   const synth_patch_t *patch,
                                   uint16_t gain_q15,
                                   int16_t pitch_bend,
                                   uint8_t bend_range_semitones);
// Resumes a stolen note: see synth_engine_resume_patch().
void audio_i2s_voice_resume_patch(uint8_t voice_index,
                                  uint8_t midi_note,
                                  uint8_t velocity,
                                  uint8_t pan,
                                  const synth_patch_t *patch,
                                  uint16_t gain_q15,
                                  int16_t pitch_bend,
                                  uint8_t bend_range_semitones,
                                  const synth_adsr_t *envelope_state);
// Stops a voice at once: see synth_engine_voice_cut().
void audio_i2s_voice_cut(uint8_t voice_index);
// Starts a sound effect layer: see synth_engine_se_start().
void audio_i2s_voice_se_start(uint8_t voice_index,
                              const synth_se_layer_t *layer,
                              int16_t pitch_offset_q8,
                              uint16_t gain_q15,
                              uint8_t pan);
// True while the voice sounds (a sound effect voice ends by itself).
bool audio_i2s_voice_is_active(uint8_t voice_index);
void audio_i2s_voice_set_gain(uint8_t voice_index, uint16_t gain_q15);
void audio_i2s_voice_note_off(uint8_t voice_index);
void audio_i2s_voice_set_pitch_bend(uint8_t voice_index,
                                    int16_t pitch_bend,
                                    uint8_t bend_range_semitones);
void audio_i2s_all_notes_off(void);
void audio_i2s_percussion_trigger(uint8_t pcm_id,
                                  uint8_t velocity,
                                  uint8_t pan);
void audio_i2s_percussion_all_off(void);
// The sound effect PCM voice (see synth_engine_pcm_se_start()).
void audio_i2s_pcm_se_start(uint8_t pcm_id, uint16_t gain_q15, uint8_t pan);
void audio_i2s_pcm_se_stop(void);
bool audio_i2s_pcm_se_is_active(void);
// Sample frames rendered since start. Wraps at 2^32 (about 37 hours); take
// differences with unsigned arithmetic.
uint32_t audio_i2s_sample_frames(void);
// Clears render_us_max (the status print does this every second).
void audio_i2s_reset_render_max(void);
audio_i2s_status_t audio_i2s_get_status(void);

#endif
