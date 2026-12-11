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

static void assert_same_envelope(const synth_adsr_t *a, const synth_adsr_t *b) {
    assert(a->stage == b->stage);
    assert(a->level_q16_16 == b->level_q16_16);
}

// advance(n) must give exactly what n calls of process() give, in every
// stage and for any way of splitting n.
static void test_advance_matches_single_steps(void) {
    static const struct {
        uint32_t attack_ms, decay_ms, sustain, release_ms;
    } configs[] = {
        {10u, 20u, 16384u, 30u},
        {0u, 0u, 10000u, 0u},
        {0u, 7u, 0u, 13u},
        {100u, 50u, 32767u, 50u}, // no decay: sustain is the peak
        {3u, 1u, 1u, 200u},
        {20u, 180u, 22937u, 300u},
    };
    const uint32_t rate = 1000u;
    for (unsigned c = 0u; c < sizeof(configs) / sizeof(configs[0]); ++c) {
        for (uint32_t n = 0u; n < 700u; n += 3u) {
            for (uint32_t gate_off_at = 0u; gate_off_at < 400u;
                 gate_off_at += 37u) {
                synth_adsr_t stepped;
                synth_adsr_init(&stepped, rate, configs[c].attack_ms,
                                configs[c].decay_ms, configs[c].sustain,
                                configs[c].release_ms);
                synth_adsr_t advanced = stepped;
                synth_adsr_gate_on(&stepped);
                synth_adsr_gate_on(&advanced);

                // First part (before the gate off), then the second part.
                const uint32_t first = gate_off_at < n ? gate_off_at : n;
                process_samples(&stepped, first);
                synth_adsr_advance(&advanced, first);
                assert_same_envelope(&stepped, &advanced);
                synth_adsr_gate_off(&stepped);
                synth_adsr_gate_off(&advanced);
                process_samples(&stepped, n - first);
                // The second part in two pieces.
                synth_adsr_advance(&advanced, (n - first) / 2u);
                synth_adsr_advance(&advanced, (n - first) - (n - first) / 2u);
                assert_same_envelope(&stepped, &advanced);
            }
        }
    }
}

static void test_advance_default_profile_in_one_step(void) {
    synth_adsr_t stepped;
    synth_adsr_init(&stepped, SYNTH_SAMPLE_RATE_HZ, SYNTH_ADSR_ATTACK_MS,
                    SYNTH_ADSR_DECAY_MS, SYNTH_ADSR_SUSTAIN_Q15,
                    SYNTH_ADSR_RELEASE_MS);
    synth_adsr_t advanced = stepped;
    synth_adsr_gate_on(&stepped);
    synth_adsr_gate_on(&advanced);

    // Attack 640 + decay 5760 samples, then 1000 samples of sustain.
    process_samples(&stepped, 640u + 5760u + 1000u);
    synth_adsr_advance(&advanced, 640u + 5760u + 1000u);
    assert_same_envelope(&stepped, &advanced);
    assert(advanced.stage == SYNTH_ADSR_SUSTAIN);

    synth_adsr_gate_off(&stepped);
    synth_adsr_gate_off(&advanced);
    synth_adsr_advance(&advanced, 9599u);
    assert(advanced.stage == SYNTH_ADSR_RELEASE);
    synth_adsr_advance(&advanced, 1u);
    assert(advanced.stage == SYNTH_ADSR_IDLE);
    assert(synth_adsr_level_q15(&advanced) == 0u);

    // Idle stays idle; zero frames change nothing.
    synth_adsr_advance(&advanced, 100000u);
    assert(advanced.stage == SYNTH_ADSR_IDLE);
    synth_adsr_advance(&stepped, 0u);
    assert(stepped.stage == SYNTH_ADSR_RELEASE);
}

int main(void) {
    test_full_envelope();
    test_release_during_attack_and_retrigger();
    test_zero_length_stages();
    test_initial_profile_timing();
    test_advance_matches_single_steps();
    test_advance_default_profile_in_one_step();
    puts("synth_adsr tests passed");
    return 0;
}
