#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "synth_engine.h"

#define BLOCK_FRAMES 64u

static int16_t left_of(uint32_t frame) {
    return (int16_t)(uint16_t)(frame >> 16);
}

static int16_t right_of(uint32_t frame) {
    return (int16_t)(uint16_t)(frame & 0xffffu);
}

// Renders count frames in 64-frame blocks (as the DMA does) and returns the
// number of non-silent frames. Optionally reports channel peaks.
static uint32_t render_frames(synth_engine_t *engine,
                              uint32_t count,
                              int32_t *left_peak,
                              int32_t *right_peak) {
    uint32_t buffer[BLOCK_FRAMES];
    uint32_t loud = 0u;
    while (count > 0u) {
        const uint32_t n = count < BLOCK_FRAMES ? count : BLOCK_FRAMES;
        synth_engine_render(engine, buffer, n);
        for (uint32_t i = 0; i < n; ++i) {
            const int32_t l = left_of(buffer[i]);
            const int32_t r = right_of(buffer[i]);
            if (l != 0 || r != 0) {
                ++loud;
            }
            if (left_peak != NULL && (l < 0 ? -l : l) > *left_peak) {
                *left_peak = l < 0 ? -l : l;
            }
            if (right_peak != NULL && (r < 0 ? -r : r) > *right_peak) {
                *right_peak = r < 0 ? -r : r;
            }
        }
        count -= n;
    }
    return loud;
}

static uint32_t ms_to_frames(uint32_t ms) {
    return SYNTH_SAMPLE_RATE_HZ / 1000u * ms;
}

static void test_init_is_silent(void) {
    synth_engine_t engine;
    synth_engine_init(&engine);
    assert(render_frames(&engine, 1024u, NULL, NULL) == 0u);
    assert(synth_engine_active_voice_count(&engine) == 0u);
    assert(synth_engine_active_percussion_count(&engine) == 0u);
}

static void test_note_on_release_and_idle(void) {
    synth_engine_t engine;
    synth_engine_init(&engine);

    synth_engine_note_on(&engine, 0u, 69u, 127u, 64u, 0u, true);
    assert(synth_engine_active_voice_count(&engine) == 1u);
    assert(render_frames(&engine, ms_to_frames(50u), NULL, NULL) > 0u);
    assert(engine.voices[0].envelope.stage == SYNTH_ADSR_DECAY);

    synth_engine_note_off(&engine, 0u);
    // The release starts at the next rendered frame, not at note_off().
    assert(engine.voices[0].note_off_pending);
    render_frames(&engine, 1u, NULL, NULL);
    assert(engine.voices[0].envelope.stage == SYNTH_ADSR_RELEASE);

    render_frames(&engine, ms_to_frames(SYNTH_ADSR_RELEASE_MS) + 64u, NULL,
                  NULL);
    assert(synth_engine_active_voice_count(&engine) == 0u);
    assert(render_frames(&engine, 256u, NULL, NULL) == 0u);
}

static void test_adsr_off_stops_at_next_frame(void) {
    synth_engine_t engine;
    synth_engine_init(&engine);

    synth_engine_note_on(&engine, 3u, 60u, 100u, 64u, 1u, false);
    assert(render_frames(&engine, 256u, NULL, NULL) > 0u);
    synth_engine_note_off(&engine, 3u);
    assert(render_frames(&engine, 256u, NULL, NULL) == 0u);
    assert(!engine.voices[3].active);
}

static void test_hard_pan(void) {
    synth_engine_t engine;
    synth_engine_init(&engine);

    int32_t left = 0;
    int32_t right = 0;
    synth_engine_note_on(&engine, 0u, 69u, 127u, 0u, 0u, false);
    render_frames(&engine, 512u, &left, &right);
    assert(left > 1000);
    assert(right == 0);

    synth_engine_all_notes_off(&engine);
    left = right = 0;
    synth_engine_note_on(&engine, 0u, 69u, 127u, 127u, 0u, false);
    render_frames(&engine, 512u, &left, &right);
    assert(left == 0);
    assert(right > 1000);
}

static void test_same_note_legato_and_retrigger(void) {
    synth_engine_t engine;
    synth_engine_init(&engine);

    synth_engine_note_on(&engine, 0u, 60u, 100u, 64u, 0u, true);
    render_frames(&engine, ms_to_frames(400u), NULL, NULL);
    assert(engine.voices[0].envelope.stage == SYNTH_ADSR_SUSTAIN);

    // Note Off then the same note before a render: legato, no new attack.
    synth_engine_note_off(&engine, 0u);
    synth_engine_note_on(&engine, 0u, 60u, 100u, 64u, 0u, true);
    assert(engine.voices[0].envelope.stage == SYNTH_ADSR_SUSTAIN);
    assert(!engine.voices[0].note_off_pending);

    // A different note retriggers the envelope from its current level.
    const uint32_t level = engine.voices[0].envelope.level_q16_16;
    synth_engine_note_off(&engine, 0u);
    synth_engine_note_on(&engine, 0u, 62u, 100u, 64u, 0u, true);
    assert(engine.voices[0].envelope.stage == SYNTH_ADSR_ATTACK);
    assert(engine.voices[0].envelope.level_q16_16 == level);
}

static void test_pitch_bend_changes_increment(void) {
    synth_engine_t engine;
    synth_engine_init(&engine);

    synth_engine_note_on(&engine, 0u, 60u, 100u, 64u, 0u, true);
    const uint32_t centre = engine.voices[0].phase_increment;
    synth_engine_set_pitch_bend(&engine, 0u, 8191, 2u);
    assert(engine.voices[0].phase_increment > centre);
    synth_engine_set_voice_note(&engine, 0u, 60u);
    assert(engine.voices[0].phase_increment == centre);

    synth_engine_note_on_bent(&engine, 1u, 60u, 100u, 64u, 0u, -8192, 2u);
    assert(engine.voices[1].phase_increment < centre);
}

static void test_out_of_range_voice_is_ignored(void) {
    synth_engine_t engine;
    synth_engine_init(&engine);

    synth_engine_note_on(&engine, SYNTH_VOICE_COUNT, 60u, 100u, 64u, 0u, true);
    synth_engine_note_off(&engine, SYNTH_VOICE_COUNT);
    synth_engine_set_pitch_bend(&engine, SYNTH_VOICE_COUNT, 100, 2u);
    assert(synth_engine_active_voice_count(&engine) == 0u);
}

static void test_percussion(void) {
    synth_engine_t engine;
    synth_engine_init(&engine);

    synth_engine_percussion_trigger(&engine, PERCUSSION_SNARE, 0u, 64u);
    synth_engine_percussion_trigger(&engine, PERCUSSION_SOUND_COUNT, 100u, 64u);
    assert(synth_engine_active_percussion_count(&engine) == 0u);

    synth_engine_percussion_trigger(&engine, PERCUSSION_BASS_DRUM, 127u, 64u);
    assert(synth_engine_active_percussion_count(&engine) == 1u);
    assert(render_frames(&engine, 512u, NULL, NULL) > 0u);

    // Clips are at most PERCUSSION_MAX_SAMPLE_MS long.
    render_frames(&engine, ms_to_frames(PERCUSSION_MAX_SAMPLE_MS), NULL, NULL);
    assert(synth_engine_active_percussion_count(&engine) == 0u);

    // Nine triggers on eight voices: the oldest is replaced.
    for (unsigned i = 0u; i < SYNTH_PERCUSSION_VOICE_COUNT + 1u; ++i) {
        synth_engine_percussion_trigger(&engine, PERCUSSION_HIHAT_OPEN, 100u,
                                        64u);
    }
    assert(synth_engine_active_percussion_count(&engine) ==
           SYNTH_PERCUSSION_VOICE_COUNT);
    synth_engine_percussion_all_off(&engine);
    assert(synth_engine_active_percussion_count(&engine) == 0u);
}

// Guards against unintended changes of the rendered sound. If a change to the
// sound is intended, update the expected value (and say so in the commit).
static void test_render_regression(void) {
    synth_engine_t engine;
    synth_engine_init(&engine);

    for (uint8_t w = 0u; w < SYNTH_WAVEFORM_COUNT; ++w) {
        synth_engine_note_on(&engine, w, (uint8_t)(48u + 5u * w),
                             (uint8_t)(40u + 10u * w), (uint8_t)(16u * w), w,
                             (w & 1u) == 0u);
    }
    synth_engine_percussion_trigger(&engine, PERCUSSION_SNARE, 100u, 30u);

    uint64_t hash = 1469598103934665603ull;
    uint32_t buffer[BLOCK_FRAMES];
    for (unsigned block = 0u; block < 100u; ++block) {
        if (block == 50u) {
            for (uint8_t v = 0u; v < SYNTH_VOICE_COUNT; v += 2u) {
                synth_engine_note_off(&engine, v);
            }
        }
        synth_engine_render(&engine, buffer, BLOCK_FRAMES);
        for (unsigned i = 0u; i < BLOCK_FRAMES; ++i) {
            for (unsigned b = 0u; b < 4u; ++b) {
                hash ^= (buffer[i] >> (8u * b)) & 0xffu;
                hash *= 1099511628211ull;
            }
        }
    }
    printf("synth_engine render hash %016llx\n", (unsigned long long)hash);
    assert(hash == UINT64_C(0xabb09fed6ffa13dd));
}

int main(void) {
    test_init_is_silent();
    test_note_on_release_and_idle();
    test_adsr_off_stops_at_next_frame();
    test_hard_pan();
    test_same_note_legato_and_retrigger();
    test_pitch_bend_changes_increment();
    test_out_of_range_voice_is_ignored();
    test_percussion();
    test_render_regression();
    puts("synth_engine tests passed");
    return 0;
}
