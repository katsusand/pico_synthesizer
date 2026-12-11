#ifndef SYNTH_ADSR_H
#define SYNTH_ADSR_H

#include <stdint.h>

#define SYNTH_ADSR_LEVEL_MAX_Q15 32767u
#define SYNTH_ADSR_FRACTION_BITS 16u
#define SYNTH_ADSR_LEVEL_MAX_Q16_16 \
    (SYNTH_ADSR_LEVEL_MAX_Q15 << SYNTH_ADSR_FRACTION_BITS)

typedef enum {
    SYNTH_ADSR_IDLE,
    SYNTH_ADSR_ATTACK,
    SYNTH_ADSR_DECAY,
    SYNTH_ADSR_SUSTAIN,
    SYNTH_ADSR_RELEASE,
} synth_adsr_stage_t;

typedef struct {
    uint32_t level_q16_16;
    uint32_t sustain_level_q16_16;
    uint32_t attack_step_q16_16;
    uint32_t decay_step_q16_16;
    uint32_t release_step_q16_16;
    uint32_t release_samples;
    synth_adsr_stage_t stage;
} synth_adsr_t;

void synth_adsr_init(synth_adsr_t *envelope,
                     uint32_t sample_rate_hz,
                     uint32_t attack_ms,
                     uint32_t decay_ms,
                     uint32_t sustain_level_q15,
                     uint32_t release_ms);
void synth_adsr_gate_on(synth_adsr_t *envelope);
void synth_adsr_gate_off(synth_adsr_t *envelope);
uint32_t synth_adsr_process(synth_adsr_t *envelope);
// Same result as calling synth_adsr_process() `frames` times, in a few steps
// (a division per stage, no per-sample loop). Used to keep the shadow
// envelope of a silent note in step with the sample clock.
void synth_adsr_advance(synth_adsr_t *envelope, uint32_t frames);
uint32_t synth_adsr_level_q15(const synth_adsr_t *envelope);

#endif
