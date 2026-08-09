#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#include "synth_adsr.h"
#include "synth_config.h"

static uint32_t process_samples(synth_adsr_t *envelope, uint32_t count) {
    uint32_t level = synth_adsr_level_q15(envelope);
    for (uint32_t i = 0; i < count; ++i) {
        level = synth_adsr_process(envelope);
    }
    return level;
}

static void test_full_envelope(void) {
    synth_adsr_t envelope;
    synth_adsr_init(&envelope, 1000u, 10u, 20u, 16384u, 30u);

    assert(envelope.stage == SYNTH_ADSR_IDLE);
    assert(synth_adsr_level_q15(&envelope) == 0u);

    synth_adsr_gate_on(&envelope);
    assert(envelope.stage == SYNTH_ADSR_ATTACK);

    process_samples(&envelope, 9u);
    assert(envelope.stage == SYNTH_ADSR_ATTACK);
    assert(synth_adsr_level_q15(&envelope) < SYNTH_ADSR_LEVEL_MAX_Q15);

    process_samples(&envelope, 1u);
    assert(envelope.stage == SYNTH_ADSR_DECAY);
    assert(synth_adsr_level_q15(&envelope) == SYNTH_ADSR_LEVEL_MAX_Q15);

    process_samples(&envelope, 20u);
    assert(envelope.stage == SYNTH_ADSR_SUSTAIN);
    assert(synth_adsr_level_q15(&envelope) == 16384u);

    synth_adsr_gate_off(&envelope);
    assert(envelope.stage == SYNTH_ADSR_RELEASE);

    process_samples(&envelope, 29u);
    assert(envelope.stage == SYNTH_ADSR_RELEASE);
    assert(synth_adsr_level_q15(&envelope) > 0u);

    process_samples(&envelope, 1u);
    assert(envelope.stage == SYNTH_ADSR_IDLE);
    assert(synth_adsr_level_q15(&envelope) == 0u);
}

static void test_release_during_attack_and_retrigger(void) {
    synth_adsr_t envelope;
    synth_adsr_init(&envelope, 1000u, 100u, 20u, 20000u, 50u);

    synth_adsr_gate_on(&envelope);
    process_samples(&envelope, 25u);
    const uint32_t attack_level = synth_adsr_level_q15(&envelope);
    assert(attack_level > 0u);

    synth_adsr_gate_off(&envelope);
    assert(envelope.stage == SYNTH_ADSR_RELEASE);
    process_samples(&envelope, 10u);
    const uint32_t release_level = synth_adsr_level_q15(&envelope);
    assert(release_level < attack_level);

    synth_adsr_gate_on(&envelope);
    assert(envelope.stage == SYNTH_ADSR_ATTACK);
    process_samples(&envelope, 1u);
    assert(synth_adsr_level_q15(&envelope) > release_level);
}

static void test_zero_length_stages(void) {
    synth_adsr_t envelope;
    synth_adsr_init(&envelope, 1000u, 0u, 0u, 10000u, 0u);

    synth_adsr_gate_on(&envelope);
    assert(envelope.stage == SYNTH_ADSR_DECAY);
    assert(synth_adsr_level_q15(&envelope) == SYNTH_ADSR_LEVEL_MAX_Q15);

    process_samples(&envelope, 1u);
    assert(envelope.stage == SYNTH_ADSR_SUSTAIN);
    assert(synth_adsr_level_q15(&envelope) == 10000u);

    synth_adsr_gate_off(&envelope);
    assert(envelope.stage == SYNTH_ADSR_IDLE);
    assert(synth_adsr_level_q15(&envelope) == 0u);
}

static void test_initial_profile_timing(void) {
    synth_adsr_t envelope;
    synth_adsr_init(&envelope,
                    SYNTH_SAMPLE_RATE_HZ,
                    SYNTH_ADSR_ATTACK_MS,
                    SYNTH_ADSR_DECAY_MS,
                    SYNTH_ADSR_SUSTAIN_Q15,
                    SYNTH_ADSR_RELEASE_MS);

    synth_adsr_gate_on(&envelope);
    uint32_t attack_samples = 0u;
    while (envelope.stage == SYNTH_ADSR_ATTACK) {
        synth_adsr_process(&envelope);
        ++attack_samples;
    }
    assert(attack_samples == 640u);

    uint32_t decay_samples = 0u;
    while (envelope.stage == SYNTH_ADSR_DECAY) {
        synth_adsr_process(&envelope);
        ++decay_samples;
    }
    assert(decay_samples == 5760u);
    assert(synth_adsr_level_q15(&envelope) == SYNTH_ADSR_SUSTAIN_Q15);

    synth_adsr_gate_off(&envelope);
    uint32_t release_samples = 0u;
    while (envelope.stage == SYNTH_ADSR_RELEASE) {
        synth_adsr_process(&envelope);
        ++release_samples;
    }
    assert(release_samples == 9600u);
    assert(synth_adsr_level_q15(&envelope) == 0u);
}

int main(void) {
    test_full_envelope();
    test_release_during_attack_and_retrigger();
    test_zero_length_stages();
    test_initial_profile_timing();
    puts("synth_adsr tests passed");
    return 0;
}
