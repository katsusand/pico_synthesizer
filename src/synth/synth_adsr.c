#include "synth_adsr.h"

#include <assert.h>
#include <stddef.h>

static uint32_t ceil_div_u32(uint32_t numerator, uint32_t denominator) {
    assert(denominator != 0u);
    return (numerator + denominator - 1u) / denominator;
}

static uint32_t milliseconds_to_samples(uint32_t sample_rate_hz,
                                        uint32_t milliseconds) {
    if (milliseconds == 0u) {
        return 0u;
    }

    return (uint32_t)(((uint64_t)sample_rate_hz * milliseconds + 999u) /
                      1000u);
}

void synth_adsr_init(synth_adsr_t *envelope,
                     uint32_t sample_rate_hz,
                     uint32_t attack_ms,
                     uint32_t decay_ms,
                     uint32_t sustain_level_q15,
                     uint32_t release_ms) {
    assert(envelope != NULL);
    assert(sample_rate_hz != 0u);

    if (sustain_level_q15 > SYNTH_ADSR_LEVEL_MAX_Q15) {
        sustain_level_q15 = SYNTH_ADSR_LEVEL_MAX_Q15;
    }

    const uint32_t attack_samples =
        milliseconds_to_samples(sample_rate_hz, attack_ms);
    const uint32_t decay_samples =
        milliseconds_to_samples(sample_rate_hz, decay_ms);

    envelope->level_q16_16 = 0u;
    envelope->sustain_level_q16_16 =
        sustain_level_q15 << SYNTH_ADSR_FRACTION_BITS;
    envelope->attack_step_q16_16 =
        attack_samples == 0u
            ? SYNTH_ADSR_LEVEL_MAX_Q16_16
            : ceil_div_u32(SYNTH_ADSR_LEVEL_MAX_Q16_16, attack_samples);
    envelope->decay_step_q16_16 =
        decay_samples == 0u
            ? SYNTH_ADSR_LEVEL_MAX_Q16_16
            : ceil_div_u32(SYNTH_ADSR_LEVEL_MAX_Q16_16 -
                               envelope->sustain_level_q16_16,
                           decay_samples);
    envelope->release_step_q16_16 = 0u;
    envelope->release_samples =
        milliseconds_to_samples(sample_rate_hz, release_ms);
    envelope->stage = SYNTH_ADSR_IDLE;
}

void synth_adsr_gate_on(synth_adsr_t *envelope) {
    assert(envelope != NULL);

    if (envelope->attack_step_q16_16 >= SYNTH_ADSR_LEVEL_MAX_Q16_16) {
        envelope->level_q16_16 = SYNTH_ADSR_LEVEL_MAX_Q16_16;
        envelope->stage = SYNTH_ADSR_DECAY;
        return;
    }

    envelope->stage = SYNTH_ADSR_ATTACK;
}

void synth_adsr_gate_off(synth_adsr_t *envelope) {
    assert(envelope != NULL);

    if (envelope->stage == SYNTH_ADSR_IDLE ||
        envelope->level_q16_16 == 0u) {
        envelope->level_q16_16 = 0u;
        envelope->stage = SYNTH_ADSR_IDLE;
        return;
    }

    if (envelope->release_samples == 0u) {
        envelope->level_q16_16 = 0u;
        envelope->stage = SYNTH_ADSR_IDLE;
        return;
    }

    // Calculate once at gate-off so release always takes the configured time,
    // even when it begins during attack or decay.
    envelope->release_step_q16_16 =
        ceil_div_u32(envelope->level_q16_16, envelope->release_samples);
    envelope->stage = SYNTH_ADSR_RELEASE;
}

uint32_t synth_adsr_process(synth_adsr_t *envelope) {
    assert(envelope != NULL);

    switch (envelope->stage) {
        case SYNTH_ADSR_IDLE:
            envelope->level_q16_16 = 0u;
            break;

        case SYNTH_ADSR_ATTACK:
            if (envelope->level_q16_16 >=
                SYNTH_ADSR_LEVEL_MAX_Q16_16 -
                    envelope->attack_step_q16_16) {
                envelope->level_q16_16 = SYNTH_ADSR_LEVEL_MAX_Q16_16;
                envelope->stage = SYNTH_ADSR_DECAY;
            } else {
                envelope->level_q16_16 += envelope->attack_step_q16_16;
            }
            break;

        case SYNTH_ADSR_DECAY:
            if (envelope->level_q16_16 <=
                envelope->sustain_level_q16_16 +
                    envelope->decay_step_q16_16) {
                envelope->level_q16_16 = envelope->sustain_level_q16_16;
                envelope->stage = SYNTH_ADSR_SUSTAIN;
            } else {
                envelope->level_q16_16 -= envelope->decay_step_q16_16;
            }
            break;

        case SYNTH_ADSR_SUSTAIN:
            envelope->level_q16_16 = envelope->sustain_level_q16_16;
            break;

        case SYNTH_ADSR_RELEASE:
            if (envelope->level_q16_16 <=
                envelope->release_step_q16_16) {
                envelope->level_q16_16 = 0u;
                envelope->stage = SYNTH_ADSR_IDLE;
            } else {
                envelope->level_q16_16 -= envelope->release_step_q16_16;
            }
            break;
    }

    return synth_adsr_level_q15(envelope);
}

void synth_adsr_advance(synth_adsr_t *envelope, uint32_t frames) {
    assert(envelope != NULL);

    // Each ramp stage takes `plain` samples that only move the level and one
    // more sample that crosses the limit, exactly as synth_adsr_process()
    // decides it. A stage with a zero step never ends.
    while (frames > 0u) {
        switch (envelope->stage) {
            case SYNTH_ADSR_IDLE:
                envelope->level_q16_16 = 0u;
                return;

            case SYNTH_ADSR_SUSTAIN:
                envelope->level_q16_16 = envelope->sustain_level_q16_16;
                return;

            case SYNTH_ADSR_ATTACK: {
                const uint32_t step = envelope->attack_step_q16_16;
                const uint32_t limit = SYNTH_ADSR_LEVEL_MAX_Q16_16 - step;
                if (envelope->level_q16_16 < limit) {
                    if (step == 0u) {
                        return;
                    }
                    const uint32_t plain =
                        ceil_div_u32(limit - envelope->level_q16_16, step);
                    if (frames <= plain) {
                        envelope->level_q16_16 += frames * step;
                        return;
                    }
                    frames -= plain;
                }
                --frames;
                envelope->level_q16_16 = SYNTH_ADSR_LEVEL_MAX_Q16_16;
                envelope->stage = SYNTH_ADSR_DECAY;
                break;
            }

            case SYNTH_ADSR_DECAY: {
                const uint32_t step = envelope->decay_step_q16_16;
                const uint32_t limit = envelope->sustain_level_q16_16 + step;
                if (envelope->level_q16_16 > limit) {
                    if (step == 0u) {
                        return;
                    }
                    const uint32_t plain =
                        ceil_div_u32(envelope->level_q16_16 - limit, step);
                    if (frames <= plain) {
                        envelope->level_q16_16 -= frames * step;
                        return;
                    }
                    frames -= plain;
                }
                --frames;
                envelope->level_q16_16 = envelope->sustain_level_q16_16;
                envelope->stage = SYNTH_ADSR_SUSTAIN;
                break;
            }

            case SYNTH_ADSR_RELEASE: {
                const uint32_t step = envelope->release_step_q16_16;
                if (envelope->level_q16_16 > step) {
                    if (step == 0u) {
                        return;
                    }
                    const uint32_t plain =
                        ceil_div_u32(envelope->level_q16_16 - step, step);
                    if (frames <= plain) {
                        envelope->level_q16_16 -= frames * step;
                        return;
                    }
                    frames -= plain;
                }
                --frames;
                envelope->level_q16_16 = 0u;
                envelope->stage = SYNTH_ADSR_IDLE;
                break;
            }
        }
    }
}

uint32_t synth_adsr_level_q15(const synth_adsr_t *envelope) {
    assert(envelope != NULL);
    return envelope->level_q16_16 >> SYNTH_ADSR_FRACTION_BITS;
}
