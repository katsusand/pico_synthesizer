#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "synth_engine.h"

#define BLOCK_FRAMES 64u

static const synth_patch_t default_patch = {
    .waveform = 0u,
    .attack_ms = SYNTH_ADSR_ATTACK_MS,
    .decay_ms = SYNTH_ADSR_DECAY_MS,
    .sustain_q15 = SYNTH_ADSR_SUSTAIN_Q15,
    .release_ms = SYNTH_ADSR_RELEASE_MS,
};

// Plain note on with the default envelope, centre pitch bend and unity gain.
static void note_on(synth_engine_t *engine,
                    uint8_t voice,
                    uint8_t note,
                    uint8_t velocity,
                    uint8_t pan,
                    uint8_t waveform) {
    synth_patch_t patch = default_patch;
    patch.waveform = waveform;
    synth_engine_note_on_patch(engine, voice, note, velocity, pan, &patch,
                               SYNTH_ADSR_LEVEL_MAX_Q15,
                               0,
                               SYNTH_DEFAULT_PITCH_BEND_RANGE_SEMITONES);
}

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

    note_on(&engine, 0u, 69u, 127u, 64u, 0u);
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

static void test_hard_pan(void) {
    synth_engine_t engine;
    synth_engine_init(&engine);

    int32_t left = 0;
    int32_t right = 0;
    note_on(&engine, 0u, 69u, 127u, 0u, 0u);
    render_frames(&engine, 512u, &left, &right);
    assert(left > 1000);
    assert(right == 0);

    synth_engine_all_notes_off(&engine);
    left = right = 0;
    note_on(&engine, 0u, 69u, 127u, 127u, 0u);
    render_frames(&engine, 512u, &left, &right);
    assert(left == 0);
    assert(right > 1000);
}

static void test_pitch_bend_changes_increment(void) {
    synth_engine_t engine;
    synth_engine_init(&engine);

    note_on(&engine, 0u, 60u, 100u, 64u, 0u);
    const uint32_t centre = engine.voices[0].phase_increment;
    synth_engine_set_pitch_bend(&engine, 0u, 8191, 2u);
    assert(engine.voices[0].phase_increment > centre);
    synth_engine_set_pitch_bend(&engine, 0u, 0, 2u); // back to the centre
    assert(engine.voices[0].phase_increment == centre);

    synth_engine_note_on_patch(&engine, 1u, 60u, 100u, 64u, &default_patch,
                               SYNTH_ADSR_LEVEL_MAX_Q15, -8192, 2u);
    assert(engine.voices[1].phase_increment < centre);
}

static void test_midi_note_on_always_restrikes(void) {
    synth_engine_t engine;
    synth_engine_init(&engine);

    synth_engine_note_on_patch(&engine, 0u, 60u, 100u, 64u, &default_patch,
                               SYNTH_ADSR_LEVEL_MAX_Q15, 0, 2u);
    render_frames(&engine, ms_to_frames(400u), NULL, NULL);
    assert(engine.voices[0].envelope.stage == SYNTH_ADSR_SUSTAIN);

    // Note Off + Note On of the same note in one tick: a new attack.
    synth_engine_note_off(&engine, 0u);
    synth_engine_note_on_patch(&engine, 0u, 60u, 100u, 64u, &default_patch,
                               SYNTH_ADSR_LEVEL_MAX_Q15, 0, 2u);
    assert(engine.voices[0].envelope.stage == SYNTH_ADSR_ATTACK);
    assert(!engine.voices[0].note_off_pending);
}

static void test_patch_envelope(void) {
    synth_engine_t engine;
    synth_engine_init(&engine);

    // A percussive patch: no sustain, short release.
    const synth_patch_t pluck = {
        .waveform = 4u,
        .attack_ms = 0u,
        .decay_ms = 50u,
        .sustain_q15 = 0u,
        .release_ms = 10u,
    };
    synth_engine_note_on_patch(&engine, 2u, 60u, 127u, 64u, &pluck,
                               SYNTH_ADSR_LEVEL_MAX_Q15, 0, 2u);
    assert(engine.voices[2].waveform == 4u);
    render_frames(&engine, ms_to_frames(60u), NULL, NULL);
    assert(engine.voices[2].envelope.stage == SYNTH_ADSR_SUSTAIN);
    assert(synth_adsr_level_q15(&engine.voices[2].envelope) == 0u);

    synth_engine_note_off(&engine, 2u);
    render_frames(&engine, 64u, NULL, NULL);
    assert(!engine.voices[2].active);
}

static void test_voice_gain(void) {
    synth_engine_t engine;
    synth_engine_init(&engine);

    synth_engine_note_on_patch(&engine, 0u, 69u, 127u, 64u, &default_patch,
                               SYNTH_ADSR_LEVEL_MAX_Q15, 0, 2u);
    const uint16_t full = engine.voices[0].velocity_gain_q15;
    assert(full == SYNTH_ADSR_LEVEL_MAX_Q15);

    synth_engine_set_voice_gain(&engine, 0u, 16384u);
    assert(engine.voices[0].velocity_gain_q15 == 16384u);
    synth_engine_set_voice_gain(&engine, 0u, 0u);
    assert(engine.voices[0].velocity_gain_q15 == 0u);
    synth_engine_set_voice_gain(&engine, 0u, SYNTH_ADSR_LEVEL_MAX_Q15);
    assert(engine.voices[0].velocity_gain_q15 == full);

    synth_engine_note_on_patch(&engine, 1u, 69u, 64u, 64u, &default_patch,
                               8192u, 0, 2u);
    assert(engine.voices[1].velocity_gain_q15 < 8192u / 2u + 100u);
}

// Steps one PSG-noise voice clock by clock and returns the LFSR period.
static uint32_t lfsr_period(uint8_t waveform) {
    synth_engine_t engine;
    synth_engine_init(&engine);
    note_on(&engine, 0u, 69u, 127u, 64u, waveform);
    synth_voice_t *voice = &engine.voices[0];
    // Exactly one LFSR clock per frame.
    voice->phase = 0u;
    voice->phase_increment = 1u << 28;

    uint32_t buffer[1];
    for (uint32_t i = 0u; i < 1000u; ++i) { // leave any initial transient
        synth_engine_render(&engine, buffer, 1u);
    }
    const uint16_t start = voice->lfsr_state;
    for (uint32_t period = 1u; period <= 40000u; ++period) {
        synth_engine_render(&engine, buffer, 1u);
        if (voice->lfsr_state == start) {
            return period;
        }
    }
    return 0u;
}

static void test_psg_noise(void) {
    assert(lfsr_period(SYNTH_WAVEFORM_PSG_NOISE) == 32767u);
    const uint32_t short_period = lfsr_period(SYNTH_WAVEFORM_PSG_NOISE_SHORT);
    printf("PSG short noise period %u\n", (unsigned)short_period);
    assert(short_period > 1u && short_period < 128u);

    // The note sets the clock: a higher note changes the LFSR more often.
    synth_engine_t engine;
    synth_engine_init(&engine);
    note_on(&engine, 0u, 36u, 127u, 64u, SYNTH_WAVEFORM_PSG_NOISE);
    note_on(&engine, 1u, 96u, 127u, 64u, SYNTH_WAVEFORM_PSG_NOISE);
    uint32_t buffer[BLOCK_FRAMES];
    uint32_t low_changes = 0u;
    uint32_t high_changes = 0u;
    for (uint32_t block = 0u; block < 16u; ++block) {
        const uint16_t low = engine.voices[0].lfsr_state;
        const uint16_t high = engine.voices[1].lfsr_state;
        synth_engine_render(&engine, buffer, 1u);
        low_changes += engine.voices[0].lfsr_state != low;
        high_changes += engine.voices[1].lfsr_state != high;
    }
    assert(high_changes > low_changes);
    assert(render_frames(&engine, 256u, NULL, NULL) > 0u);
}

static void test_out_of_range_voice_is_ignored(void) {
    synth_engine_t engine;
    synth_engine_init(&engine);

    note_on(&engine, SYNTH_VOICE_COUNT, 60u, 100u, 64u, 0u);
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

// A resumed voice continues from the given envelope state (no attack) and
// fades in over SYNTH_RESUME_FADE_FRAMES frames.
static void test_resume_with_fade_in(void) {
    // Reference: the same voice playing normally, to know the full level.
    synth_engine_t engine;
    synth_engine_init(&engine);
    synth_patch_t patch = default_patch;
    patch.waveform = 2u; // pulse: constant magnitude, easy to compare
    synth_adsr_t state;
    synth_adsr_init(&state, SYNTH_SAMPLE_RATE_HZ, patch.attack_ms,
                    patch.decay_ms, patch.sustain_q15, patch.release_ms);
    state.stage = SYNTH_ADSR_SUSTAIN;
    state.level_q16_16 = state.sustain_level_q16_16;

    synth_engine_resume_patch(&engine, 0u, 60u, 127u, 64u, &patch,
                              SYNTH_ADSR_LEVEL_MAX_Q15, 0,
                              SYNTH_DEFAULT_PITCH_BEND_RANGE_SEMITONES,
                              &state);
    assert(synth_engine_active_voice_count(&engine) == 1u);

    uint32_t buffer[SYNTH_RESUME_FADE_FRAMES * 2u];
    synth_engine_render(&engine, buffer, SYNTH_RESUME_FADE_FRAMES * 2u);

    // No attack: the first frame is already at sustain level times the
    // first fade step, and the magnitude rises through the fade.
    int32_t first = left_of(buffer[0]);
    int32_t mid = left_of(buffer[SYNTH_RESUME_FADE_FRAMES / 2u]);
    int32_t late = 0;
    for (unsigned i = SYNTH_RESUME_FADE_FRAMES;
         i < SYNTH_RESUME_FADE_FRAMES * 3u / 2u; ++i) {
        const int32_t a = left_of(buffer[i]);
        late = (a < 0 ? -a : a) > late ? (a < 0 ? -a : a) : late;
    }
    first = first < 0 ? -first : first;
    mid = mid < 0 ? -mid : mid;
    assert(late > 500);
    assert(first * 16 < late);
    assert(mid > first * 8 && mid < late);
    // Monotonic magnitude during the fade (pulse wave: constant peak).
    int32_t previous = 0;
    for (unsigned i = 0u; i < SYNTH_RESUME_FADE_FRAMES; ++i) {
        int32_t value = left_of(buffer[i]);
        value = value < 0 ? -value : value;
        assert(value >= previous);
        previous = value;
    }
    // After the fade the level is steady (edge samples are interpolated).
    int32_t steady_peak = 0;
    for (unsigned i = SYNTH_RESUME_FADE_FRAMES * 3u / 2u;
         i < SYNTH_RESUME_FADE_FRAMES * 2u; ++i) {
        const int32_t a = left_of(buffer[i]);
        steady_peak = (a < 0 ? -a : a) > steady_peak ? (a < 0 ? -a : a)
                                                     : steady_peak;
    }
    assert(steady_peak >= late - 1 && steady_peak <= late + 1);

    // An idle state is refused; cut stops the voice at once.
    synth_adsr_t idle = state;
    idle.stage = SYNTH_ADSR_IDLE;
    synth_engine_resume_patch(&engine, 1u, 60u, 127u, 64u, &patch,
                              SYNTH_ADSR_LEVEL_MAX_Q15, 0, 2u, &idle);
    assert(synth_engine_active_voice_count(&engine) == 1u);
    synth_engine_voice_cut(&engine, 0u);
    assert(synth_engine_active_voice_count(&engine) == 0u);
    synth_engine_render(&engine, buffer, BLOCK_FRAMES);
    assert(left_of(buffer[0]) == 0 && right_of(buffer[0]) == 0);

    // A normal Note On afterwards does not inherit a fade.
    synth_engine_note_on_patch(&engine, 0u, 60u, 127u, 64u, &patch,
                               SYNTH_ADSR_LEVEL_MAX_Q15, 0, 2u);
    assert(engine.voices[0].fade_remaining == 0u);
}

// Guards against unintended changes of the rendered sound. If a change to the
// sound is intended, update the expected value (and say so in the commit).
static void test_render_regression(void) {
    synth_engine_t engine;
    synth_engine_init(&engine);

    for (uint8_t w = 0u; w < 8u; ++w) {
        note_on(&engine, w, (uint8_t)(48u + 5u * w),
                (uint8_t)(40u + 10u * w), (uint8_t)(16u * w), w);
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
    assert(hash == UINT64_C(0x7fbb25cd2306a0b2));
}

int main(void) {
    test_init_is_silent();
    test_note_on_release_and_idle();
    test_hard_pan();
    test_pitch_bend_changes_increment();
    test_midi_note_on_always_restrikes();
    test_patch_envelope();
    test_voice_gain();
    test_psg_noise();
    test_out_of_range_voice_is_ignored();
    test_percussion();
    test_resume_with_fade_in();
    test_render_regression();
    puts("synth_engine tests passed");
    return 0;
}
