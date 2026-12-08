#ifndef AUDIO_I2S_H
#define AUDIO_I2S_H

#include <stdbool.h>
#include <stdint.h>

#include "percussion_samples.h"
#include "synth_adsr.h"

typedef struct {
    uint32_t dma_interrupt_count;
    uint32_t underrun_count;
    uint32_t clipped_frame_count;
    uint32_t sample_frames;
    uint32_t pio_clock_hz;
    uint8_t active_voice_count;
    uint8_t active_percussion_count;
    bool test_tone_enabled;
    uint8_t test_tone_note;
    synth_adsr_stage_t envelope_stage;
    uint16_t envelope_level_q15;
} audio_i2s_status_t;

void audio_i2s_init(void);
void audio_i2s_voice_note_on(uint8_t voice_index,
                             uint8_t midi_note,
                             uint8_t velocity,
                             uint8_t pan,
                             uint8_t waveform);
void audio_i2s_voice_note_on_adsr(uint8_t voice_index,
                                  uint8_t midi_note,
                                  uint8_t velocity,
                                  uint8_t pan,
                                  uint8_t waveform,
                                  bool adsr_enabled);
void audio_i2s_voice_note_on_bent(uint8_t voice_index,
                                  uint8_t midi_note,
                                  uint8_t velocity,
                                  uint8_t pan,
                                  uint8_t waveform,
                                  int16_t pitch_bend,
                                  uint8_t bend_range_semitones);
void audio_i2s_voice_note_off(uint8_t voice_index);
void audio_i2s_voice_set_pitch_bend(uint8_t voice_index,
                                    int16_t pitch_bend,
                                    uint8_t bend_range_semitones);
void audio_i2s_all_notes_off(void);
void audio_i2s_percussion_trigger(percussion_sound_t sound,
                                  uint8_t velocity,
                                  uint8_t pan);
void audio_i2s_percussion_all_off(void);
void audio_i2s_set_test_tone_enabled(bool enabled);
void audio_i2s_set_test_tone_note(uint8_t midi_note);
audio_i2s_status_t audio_i2s_get_status(void);

#endif
