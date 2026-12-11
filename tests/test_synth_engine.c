#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "synth_engine.h"
#include "synth_lpf.h"
#include "synth_patches.h"
#include "synth_pitch.h"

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

    synth_engine_percussion_trigger(&engine, PCM_SNARE, 0u, 64u);
    synth_engine_percussion_trigger(&engine, (uint8_t)pcm_sample_count(), 100u,
                                    64u);
    assert(synth_engine_active_percussion_count(&engine) == 0u);

    synth_engine_percussion_trigger(&engine, PCM_BASS_DRUM, 127u, 64u);
    assert(synth_engine_active_percussion_count(&engine) == 1u);
    assert(render_frames(&engine, 512u, NULL, NULL) > 0u);

    // The bass drum is 180 ms long.
    render_frames(&engine, ms_to_frames(180u), NULL, NULL);
    assert(synth_engine_active_percussion_count(&engine) == 0u);

    // Eight triggers on the seven drum voices: the oldest is replaced, and
    // the sound effect voice stays free.
    for (unsigned i = 0u; i < SYNTH_DRUM_VOICE_COUNT + 1u; ++i) {
        synth_engine_percussion_trigger(&engine, PCM_HIHAT_OPEN, 100u,
                                        64u);
    }
    assert(synth_engine_active_percussion_count(&engine) ==
           SYNTH_DRUM_VOICE_COUNT);
    assert(!synth_engine_pcm_se_active(&engine));
    synth_engine_percussion_all_off(&engine);
    assert(synth_engine_active_percussion_count(&engine) == 0u);
}

// Frames until the sound effect PCM voice has gone quiet, rendering at most
// `limit`. Returns the number of frames it was active.
static uint32_t frames_until_pcm_se_ends(synth_engine_t *engine,
                                         uint32_t limit) {
    uint32_t frames = 0u;
    uint32_t buffer[1];
    while (synth_engine_pcm_se_active(engine) && frames < limit) {
        synth_engine_render(engine, buffer, 1u);
        ++frames;
    }
    return frames;
}

static void test_pcm_samples_longer_than_200ms_play_to_the_end(void) {
    // The 600 ms explosion: 16 kHz samples at 32 kHz = 2 frames per sample.
    const ima_adpcm_clip_t *clip = pcm_sample_get(PCM_EXPLOSION);
    assert(clip != NULL && clip->sample_count > 200u * 16u);
    synth_engine_t engine;
    synth_engine_init(&engine);
    synth_engine_pcm_se_start(&engine, PCM_EXPLOSION, 32767u, 64u);
    assert(synth_engine_pcm_se_active(&engine));
    const uint32_t frames =
        frames_until_pcm_se_ends(&engine, clip->sample_count * 2u + 100u);
    assert(frames == clip->sample_count * 2u);

    // Every sample in the table plays for exactly its length x 2.
    for (unsigned id = 0u; id < pcm_sample_count(); ++id) {
        const ima_adpcm_clip_t *each = pcm_sample_get((uint8_t)id);
        synth_engine_pcm_se_start(&engine, (uint8_t)id, 32767u, 64u);
        assert(frames_until_pcm_se_ends(&engine, each->sample_count * 2u + 100u) ==
               each->sample_count * 2u);
    }
}

static void test_pcm_voices_are_split_between_drums_and_sound_effects(void) {
    synth_engine_t engine;
    synth_engine_init(&engine);
    for (unsigned i = 0u; i < SYNTH_DRUM_VOICE_COUNT; ++i) {
        synth_engine_percussion_trigger(&engine, PCM_HIHAT_OPEN, 100u, 64u);
    }
    assert(synth_engine_active_percussion_count(&engine) ==
           SYNTH_DRUM_VOICE_COUNT);
    // The sound effect still plays on its own voice.
    synth_engine_pcm_se_start(&engine, PCM_HIT, 32767u, 64u);
    assert(synth_engine_pcm_se_active(&engine));
    assert(synth_engine_active_percussion_count(&engine) ==
           SYNTH_PERCUSSION_VOICE_COUNT);
    // An 8th drum steals the oldest drum, not the sound effect.
    synth_engine_percussion_trigger(&engine, PCM_SNARE, 100u, 64u);
    assert(synth_engine_pcm_se_active(&engine));
    assert(engine.percussion[SYNTH_PCM_SE_VOICE].decoder.clip ==
           pcm_sample_get(PCM_HIT));
    assert(synth_engine_active_percussion_count(&engine) ==
           SYNTH_PERCUSSION_VOICE_COUNT);
    // Drum all-off and all-notes-off leave the sound effect alone.
    synth_engine_percussion_all_off(&engine);
    synth_engine_all_notes_off(&engine);
    assert(synth_engine_pcm_se_active(&engine));
    assert(synth_engine_active_percussion_count(&engine) == 1u);
    synth_engine_pcm_se_stop(&engine);
    assert(!synth_engine_pcm_se_active(&engine));

    // A sound effect never takes a drum voice: restarting it uses the same one.
    synth_engine_percussion_trigger(&engine, PCM_SNARE, 100u, 64u);
    synth_engine_pcm_se_start(&engine, PCM_ZAP, 32767u, 64u);
    synth_engine_pcm_se_start(&engine, PCM_COIN, 32767u, 64u);
    assert(synth_engine_active_percussion_count(&engine) == 2u);
    assert(engine.percussion[SYNTH_PCM_SE_VOICE].decoder.clip ==
           pcm_sample_get(PCM_COIN));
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

// --- Sound effect voices ---------------------------------------------------------

// A steady layer: 50% pulse, no modulation, a long hold. Tests change fields.
static synth_se_layer_t se_layer(void) {
    return (synth_se_layer_t){.wave = 1u, .volume = 255u,
                              .pitch = 60u * 256u,
                              .attack = 0u, .hold = 250u, .decay = 0u};
}

static void se_start(synth_engine_t *engine, uint8_t voice,
                     const synth_se_layer_t *layer) {
    synth_engine_se_start(engine, voice, layer, 0, SYNTH_ADSR_LEVEL_MAX_Q15,
                          64u);
}

static void test_se_slide_and_accel_step_every_2ms(void) {
    synth_engine_t engine;
    synth_engine_init(&engine);
    synth_se_layer_t layer = se_layer();
    layer.wave = 0u;
    layer.slide = 100;      // 100/256 semitone per ms
    layer.slide_accel = 10; // slide grows by 10 each step
    se_start(&engine, 0u, &layer);
    const uint32_t base = synth_midi_note_to_phase_increment(60u);
    assert(engine.voices[0].phase_increment == base);

    // Nothing moves inside a control period, whatever the render call size.
    for (unsigned i = 0u; i < 63u; ++i) {
        render_frames(&engine, 1u, NULL, NULL);
    }
    assert(engine.voices[0].phase_increment == base);
    render_frames(&engine, 1u, NULL, NULL);
    // Step 1: pitch += 2 * 100; step 2: slide is 110, pitch += 2 * 110.
    assert(engine.voices[0].phase_increment ==
           synth_pitch_q8_to_phase_increment(60 * 256 + 200));
    render_frames(&engine, 64u, NULL, NULL);
    assert(engine.voices[0].phase_increment ==
           synth_pitch_q8_to_phase_increment(60 * 256 + 200 + 220));
    render_frames(&engine, 64u, NULL, NULL);
    assert(engine.voices[0].phase_increment ==
           synth_pitch_q8_to_phase_increment(60 * 256 + 200 + 220 + 240));

    // A pitch offset and a downward slide that hits the floor.
    synth_se_layer_t down = se_layer();
    down.pitch = 256u;
    down.slide = -200;
    synth_engine_se_start(&engine, 1u, &down, 12 * 256,
                          SYNTH_ADSR_LEVEL_MAX_Q15, 64u);
    assert(engine.voices[1].phase_increment ==
           synth_midi_note_to_phase_increment(13u));
    render_frames(&engine, 64u * 20u, NULL, NULL);
    assert(engine.voices[1].phase_increment ==
           synth_midi_note_to_phase_increment(0u));
}

static void test_se_arpeggio_and_repeat(void) {
    synth_engine_t engine;
    synth_engine_init(&engine);
    synth_se_layer_t layer = se_layer();
    layer.wave = 0u;
    layer.arp_step = 7;
    layer.arp_time = 3u; // 12 ms = 6 control steps
    se_start(&engine, 0u, &layer);
    const uint32_t base = synth_midi_note_to_phase_increment(60u);
    render_frames(&engine, 64u * 5u, NULL, NULL);
    assert(engine.voices[0].phase_increment == base);
    render_frames(&engine, 64u, NULL, NULL);
    assert(engine.voices[0].phase_increment ==
           synth_midi_note_to_phase_increment(67u));
    render_frames(&engine, 64u * 20u, NULL, NULL); // once only
    assert(engine.voices[0].phase_increment ==
           synth_midi_note_to_phase_increment(67u));

    // Repeat every 20 ms (10 steps) with a slide and an arpeggio after 8 ms.
    layer.slide = 100;
    layer.arp_time = 2u; // 4 steps
    layer.arp_step = 12;
    layer.repeat = 5u;
    se_start(&engine, 1u, &layer);
    render_frames(&engine, 64u * 4u, NULL, NULL);
    assert(engine.voices[1].phase_increment ==
           synth_pitch_q8_to_phase_increment(60 * 256 + 800 + 12 * 256));
    render_frames(&engine, 64u * 5u, NULL, NULL);
    assert(engine.voices[1].phase_increment ==
           synth_pitch_q8_to_phase_increment(60 * 256 + 800 + 12 * 256 +
                                             5 * 200));
    render_frames(&engine, 64u, NULL, NULL); // step 10: everything resets
    assert(engine.voices[1].phase_increment == base);
    render_frames(&engine, 64u * 4u, NULL, NULL); // arpeggio is armed again
    assert(engine.voices[1].phase_increment ==
           synth_pitch_q8_to_phase_increment(60 * 256 + 800 + 12 * 256));
}

static void test_se_vibrato(void) {
    synth_engine_t engine;
    synth_engine_init(&engine);
    synth_se_layer_t layer = se_layer();
    layer.wave = 0u;
    layer.vib_depth = 16u; // 1 semitone
    layer.vib_rate = 100u; // 25 Hz: a quarter period is 10 ms = 5 steps
    se_start(&engine, 0u, &layer);
    const uint32_t base = synth_midi_note_to_phase_increment(60u);
    assert(engine.voices[0].phase_increment == base);
    render_frames(&engine, 64u * 5u, NULL, NULL);
    assert(engine.voices[0].phase_increment ==
           synth_pitch_q8_to_phase_increment(60 * 256 + 255));
    render_frames(&engine, 64u * 10u, NULL, NULL); // three quarters
    assert(engine.voices[0].phase_increment ==
           synth_pitch_q8_to_phase_increment(60 * 256 - 256));
    render_frames(&engine, 64u * 5u, NULL, NULL); // a whole period
    const uint32_t full = engine.voices[0].phase_increment;
    assert(full >= base - 20000u && full <= base + 20000u);
}

// Absolute left level of each frame.
static void render_levels(synth_engine_t *engine, uint32_t count,
                          int32_t *levels) {
    uint32_t buffer[BLOCK_FRAMES];
    uint32_t done = 0u;
    while (done < count) {
        const uint32_t n = count - done < BLOCK_FRAMES ? count - done
                                                        : BLOCK_FRAMES;
        synth_engine_render(engine, buffer, n);
        for (uint32_t i = 0u; i < n; ++i) {
            const int32_t l = left_of(buffer[i]);
            levels[done + i] = l < 0 ? -l : l;
        }
        done += n;
    }
}

static void test_se_envelope_attack_hold_decay(void) {
    synth_engine_t engine;
    synth_engine_init(&engine);
    synth_se_layer_t layer = se_layer();
    layer.pitch = 24u * 256u; // a period longer than the effect: steady sign
    layer.attack = 1u;        // 32 frames
    layer.hold = 1u;          // 128 frames
    layer.decay = 1u;         // 256 frames
    se_start(&engine, 0u, &layer);
    assert(synth_engine_voice_active(&engine, 0u));

    int32_t levels[416 + 64];
    render_levels(&engine, 415u, levels);
    assert(synth_engine_voice_active(&engine, 0u));
    render_levels(&engine, 1u, levels + 415);
    // 32 + 128 + 256 frames, then the voice is inactive.
    assert(!synth_engine_voice_active(&engine, 0u));
    assert(synth_engine_active_voice_count(&engine) == 0u);
    render_levels(&engine, 64u, levels + 416);
    for (unsigned i = 416u; i < 416u + 64u; ++i) {
        assert(levels[i] == 0);
    }

    assert(levels[0] == 0);
    for (unsigned i = 1u; i < 32u; ++i) {
        assert(levels[i] >= levels[i - 1u]);
    }
    assert(levels[31] < levels[32] && levels[32] > 1500);
    for (unsigned i = 33u; i < 160u; ++i) {
        assert(levels[i] == levels[32]);
    }
    for (unsigned i = 161u; i < 416u; ++i) {
        assert(levels[i] <= levels[i - 1u]);
    }
    assert(levels[415] < levels[160] / 100 + 3);
    assert(levels[288] > levels[160] / 3 && levels[288] < levels[160] * 2 / 3);

    // A zero-length envelope ends at once; a missing attack starts at full.
    synth_se_layer_t none = se_layer();
    none.hold = 0u;
    se_start(&engine, 0u, &none);
    assert(!synth_engine_voice_active(&engine, 0u));
    synth_se_layer_t no_attack = se_layer();
    no_attack.hold = 1u;
    se_start(&engine, 0u, &no_attack);
    render_levels(&engine, 1u, levels);
    assert(levels[0] > 1500);
}

static void test_se_punch(void) {
    synth_engine_t engine;
    synth_engine_init(&engine);
    synth_se_layer_t layer = se_layer();
    layer.pitch = 0u; // note 0: half a period (1956 frames) is longer than
    layer.hold = 10u; // the hold (1280 frames), so the sign stays the same
    layer.punch = 128u; // 1.5 x at the start of the hold
    se_start(&engine, 0u, &layer);
    int32_t levels[1280];
    render_levels(&engine, 1280u, levels);
    assert(levels[0] * 10 > levels[1279] * 14 && levels[0] * 10 < levels[1279] * 16);
    for (unsigned i = 1u; i < 1280u; ++i) {
        assert(levels[i] <= levels[i - 1u]);
    }
    // The extra level is gone at the end of the hold, and the clamp of the
    // mixer is not needed for the loudest punch.
    synth_se_layer_t loud = layer;
    loud.punch = 255u;
    se_start(&engine, 1u, &loud);
    synth_engine_voice_cut(&engine, 0u);
    render_frames(&engine, 1280u, NULL, NULL);
    assert(engine.clipped_frame_count == 0u);
}

static void test_se_lpf(void) {
    synth_engine_t engine;
    synth_engine_init(&engine);
    synth_se_layer_t layer = se_layer();
    layer.pitch = 69u * 256u;
    se_start(&engine, 0u, &layer);
    assert(!engine.voices[0].se_state.lpf_on);
    uint32_t buffer[512];
    synth_engine_render(&engine, buffer, 512u);
    // Bypass: a pulse has exactly two output levels.
    int16_t first_high = 0;
    int16_t first_low = 0;
    unsigned other = 0u;
    for (unsigned i = 8u; i < 512u; ++i) {
        const int16_t l = left_of(buffer[i]);
        if (l > 0 && first_high == 0) first_high = l;
        if (l < 0 && first_low == 0) first_low = l;
        if (l != first_high && l != first_low && (first_high != 0) && (first_low != 0)) {
            ++other;
        }
    }
    assert(first_high > 0 && first_low < 0);
    // Only the edge samples (the wavetable interpolation) differ.
    assert(other < 40u);

    // A closed filter rounds the pulse off: lower peak, many more levels.
    synth_engine_t filtered;
    synth_engine_init(&filtered);
    layer.lpf = 20u;
    se_start(&filtered, 0u, &layer);
    assert(filtered.voices[0].se_state.lpf_on);
    uint32_t buffer2[512];
    synth_engine_render(&filtered, buffer2, 512u);
    int32_t peak = 0;
    int32_t peak_bypass = 0;
    for (unsigned i = 8u; i < 512u; ++i) {
        const int32_t a = left_of(buffer2[i]);
        const int32_t b = left_of(buffer[i]);
        peak = (a < 0 ? -a : a) > peak ? (a < 0 ? -a : a) : peak;
        peak_bypass = (b < 0 ? -b : b) > peak_bypass ? (b < 0 ? -b : b)
                                                     : peak_bypass;
    }

    assert(peak < peak_bypass / 2 && peak > 0);

    // Sweep: the cutoff index moves by lpf_sweep per control step, within
    // 1..255, and the coefficient follows the table.
    layer.lpf = 100u;
    layer.lpf_sweep = -10;
    se_start(&engine, 1u, &layer);
    render_frames(&engine, 64u * 3u, NULL, NULL);
    assert(engine.voices[1].se_state.lpf_index == 70u);
    assert(engine.voices[1].se_state.lpf_k_q15 == synth_lpf_k_q15[70]);
    render_frames(&engine, 64u * 20u, NULL, NULL);
    assert(engine.voices[1].se_state.lpf_index == 1u);
    assert(synth_lpf_k_q15[1] < synth_lpf_k_q15[255]);
    for (unsigned i = 2u; i < 256u; ++i) {
        assert(synth_lpf_k_q15[i] > synth_lpf_k_q15[i - 1u]);
        assert(synth_lpf_k_q15[i] < 32768u);
    }
}

static void test_wave_10_variable_duty(void) {
    // Duty 128 is the same wave as the 1/2 pulse; 64 is a quarter.
    synth_engine_t a;
    synth_engine_t b;
    synth_engine_init(&a);
    synth_engine_init(&b);
    synth_se_layer_t layer = se_layer();
    layer.wave = 1u;
    se_start(&a, 0u, &layer);
    layer.wave = SYNTH_WAVEFORM_VARIABLE_PULSE;
    layer.duty = 128u;
    se_start(&b, 0u, &layer);
    uint32_t buffer_a[256];
    uint32_t buffer_b[256];
    synth_engine_render(&a, buffer_a, 256u);
    synth_engine_render(&b, buffer_b, 256u);
    for (unsigned i = 0u; i < 256u; ++i) {
        assert(buffer_a[i] == buffer_b[i]);
    }

    layer.duty = 64u;
    se_start(&b, 0u, &layer);
    unsigned positive = 0u;
    unsigned total = 0u;
    uint32_t buffer[64];
    for (unsigned block = 0u; block < 50u; ++block) {
        synth_engine_render(&b, buffer, 64u);
        for (unsigned i = 0u; i < 64u; ++i) {
            positive += left_of(buffer[i]) > 0 ? 1u : 0u;
            ++total;
        }
    }
    // The 1/4 pulse is high for a quarter of each period.
    assert(positive * 100u / total >= 22u && positive * 100u / total <= 28u);

    // Duty sweep per control step, clamped to 1..255.
    layer.duty = 100u;
    layer.duty_sweep = 10;
    se_start(&b, 1u, &layer);
    render_frames(&b, 64u * 3u, NULL, NULL);
    assert(b.voices[1].se_state.duty == 130u);
    assert(b.voices[1].duty_high_length == 130u * 4u);
    render_frames(&b, 64u * 30u, NULL, NULL);
    assert(b.voices[1].se_state.duty == 255u);

    // In a melodic patch it plays at 50%, like wave 1.
    synth_engine_t bgm1;
    synth_engine_t bgm10;
    synth_engine_init(&bgm1);
    synth_engine_init(&bgm10);
    note_on(&bgm1, 0u, 60u, 100u, 64u, 1u);
    note_on(&bgm10, 0u, 60u, 100u, 64u, SYNTH_WAVEFORM_VARIABLE_PULSE);
    synth_engine_render(&bgm1, buffer_a, 256u);
    synth_engine_render(&bgm10, buffer_b, 256u);
    for (unsigned i = 0u; i < 256u; ++i) {
        assert(buffer_a[i] == buffer_b[i]);
    }
    assert(synth_patch_get(20u)->waveform == SYNTH_WAVEFORM_VARIABLE_PULSE);
    assert(synth_patch_get(20u)->sustain_q15 == SYNTH_ADSR_SUSTAIN_Q15);
    assert(synth_patch_get(21u)->waveform == SYNTH_WAVEFORM_VARIABLE_PULSE);
    assert(synth_patch_get(21u)->sustain_q15 == 0u);
    assert(synth_patch_get(10u)->waveform == 0u);
    assert(synth_patch_get(10u)->sustain_q15 == 0u);
    assert(synth_patch_get(19u)->waveform == 9u);
    assert(synth_patch_get(SYNTH_PATCH_COUNT) == synth_patch_get(0u));
}

static void test_se_voice_ignores_midi_voice_commands(void) {
    synth_engine_t engine;
    synth_engine_init(&engine);
    synth_se_layer_t layer = se_layer();
    layer.hold = 10u;
    se_start(&engine, 0u, &layer);
    const uint32_t increment = engine.voices[0].phase_increment;
    synth_engine_note_off(&engine, 0u);
    synth_engine_set_voice_gain(&engine, 0u, 100u);
    synth_engine_set_pitch_bend(&engine, 0u, 8000, 2u);
    synth_engine_all_notes_off(&engine);
    render_frames(&engine, 128u, NULL, NULL);
    assert(synth_engine_voice_active(&engine, 0u));
    assert(engine.voices[0].phase_increment == increment);
    assert(engine.voices[0].velocity_gain_q15 == SYNTH_ADSR_LEVEL_MAX_Q15);

    // A cut stops it; a note on the voice afterwards is an ordinary note.
    synth_engine_voice_cut(&engine, 0u);
    assert(!synth_engine_voice_active(&engine, 0u));
    note_on(&engine, 0u, 60u, 100u, 64u, 0u);
    assert(!engine.voices[0].se);
    assert(synth_engine_voice_active(&engine, 0u));
    synth_engine_note_off(&engine, 0u);
    render_frames(&engine, ms_to_frames(SYNTH_ADSR_RELEASE_MS) + 64u, NULL,
                  NULL);
    assert(!synth_engine_voice_active(&engine, 0u));
    assert(!synth_engine_voice_active(&engine, 200u));
}

// A fixed set of effects that uses every modulator, rendered in blocks.
static void se_hash_setup(synth_engine_t *engine) {
    synth_se_layer_t saw = {.wave = 5u, .volume = 255u, .pitch = 60u * 256u,
                            .slide = -30, .slide_accel = 1, .vib_depth = 8u,
                            .vib_rate = 90u, .arp_step = 7, .arp_time = 20u,
                            .attack = 2u, .hold = 10u, .decay = 30u,
                            .punch = 100u, .repeat = 40u, .lpf = 150u,
                            .lpf_sweep = -2};
    synth_se_layer_t pulse = {.wave = 10u, .volume = 255u,
                              .pitch = 72u * 256u, .slide = 15,
                              .duty = 90u, .duty_sweep = 3, .attack = 1u,
                              .hold = 20u, .decay = 20u};
    synth_se_layer_t psg = {.wave = 8u, .volume = 255u, .pitch = 48u * 256u,
                            .slide = 20, .attack = 1u, .hold = 5u,
                            .decay = 40u};
    synth_se_layer_t noise = {.wave = 7u, .volume = 255u, .pitch = 60u * 256u,
                              .attack = 0u, .hold = 4u, .decay = 50u,
                              .punch = 255u, .lpf = 200u, .lpf_sweep = -1};
    synth_engine_se_start(engine, 0u, &saw, 0, 30000u, 20u);
    synth_engine_se_start(engine, 1u, &pulse, 3 * 256, 20000u, 100u);
    synth_engine_se_start(engine, 3u, &psg, -12 * 256, 25000u, 64u);
    synth_engine_se_start(engine, 5u, &noise, 0, 32767u, 64u);
}

static uint64_t hash_frames(uint64_t hash, const uint32_t *buffer,
                            uint32_t count) {
    for (uint32_t i = 0u; i < count; ++i) {
        for (unsigned b = 0u; b < 4u; ++b) {
            hash ^= (buffer[i] >> (8u * b)) & 0xffu;
            hash *= 1099511628211ull;
        }
    }
    return hash;
}

static void test_se_render_is_independent_of_block_size_and_hashed(void) {
    synth_engine_t engine;
    synth_engine_t odd;
    synth_engine_init(&engine);
    synth_engine_init(&odd);
    se_hash_setup(&engine);
    se_hash_setup(&odd);

    uint64_t hash = 1469598103934665603ull;
    uint64_t odd_hash = 1469598103934665603ull;
    uint32_t buffer[BLOCK_FRAMES];
    uint32_t odd_buffer[37];
    uint32_t odd_done = 0u;
    const uint32_t total = 300u * BLOCK_FRAMES;
    for (uint32_t done = 0u; done < total; done += BLOCK_FRAMES) {
        synth_engine_render(&engine, buffer, BLOCK_FRAMES);
        hash = hash_frames(hash, buffer, BLOCK_FRAMES);
    }
    while (odd_done < total) {
        const uint32_t n = total - odd_done < 37u ? total - odd_done : 37u;
        synth_engine_render(&odd, odd_buffer, n);
        odd_hash = hash_frames(odd_hash, odd_buffer, n);
        odd_done += n;
    }
    assert(hash == odd_hash);
    assert(engine.clipped_frame_count == 0u);
    // The effects have all ended (the longest is 9024 + frames) and sounded.
    assert(synth_engine_active_voice_count(&engine) == 0u);
    printf("synth_engine se render hash %016llx\n", (unsigned long long)hash);
    assert(hash == UINT64_C(0xdfbce2c1c4988ca6));
}

// A quiet mix passes the limiter untouched; a mix over full scale is brought
// to full scale at once (no sample over the threshold, nothing clamped) and
// the gain climbs back to unity after the notes end.
static void test_limiter(void) {
    synth_engine_t engine;
    synth_engine_init(&engine);
    assert(engine.limiter_gain_q15 == 32768u);
    uint32_t buffer[BLOCK_FRAMES];

    note_on(&engine, 0u, 60u, 127u, 64u, 0u);
    for (unsigned block = 0u; block < 50u; ++block) {
        synth_engine_render(&engine, buffer, BLOCK_FRAMES);
    }
    assert(engine.limited_block_count == 0u);
    assert(engine.limiter_gain_q15 == 32768u);

    // Eight full-velocity unison sines hard right: about 2x full scale.
    for (uint8_t v = 0u; v < SYNTH_VOICE_COUNT; ++v) {
        note_on(&engine, v, 60u, 127u, 127u, 0u);
    }
    int peak = 0;
    for (unsigned block = 0u; block < 100u; ++block) {
        synth_engine_render(&engine, buffer, BLOCK_FRAMES);
        for (unsigned i = 0u; i < BLOCK_FRAMES; ++i) {
            const int left = left_of(buffer[i]);
            const int right = right_of(buffer[i]);
            peak = abs(right) > peak ? abs(right) : peak;
            assert(abs(left) <= 32767);
            assert(abs(right) <= 32767);
        }
    }
    assert(peak > 30000);  // limited to full scale, not turned down to silence
    assert(engine.limited_block_count > 0u);
    assert(engine.limiter_gain_q15 < 32768u);
    assert(engine.clipped_frame_count == 0u);

    for (uint8_t v = 0u; v < SYNTH_VOICE_COUNT; ++v) {
        synth_engine_note_off(&engine, v);
    }
    // After the release time (300 ms) and the gain's own release (about 64 ms
    // per e-fold) the gain is back at unity.
    for (unsigned block = 0u; block < 600u; ++block) {
        synth_engine_render(&engine, buffer, BLOCK_FRAMES);
    }
    assert(engine.limiter_gain_q15 == 32768u);
    assert(engine.clipped_frame_count == 0u);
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
    synth_engine_percussion_trigger(&engine, PCM_SNARE, 100u, 30u);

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
    assert(hash == UINT64_C(0xeb7fa600177fa78c));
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
    test_pcm_samples_longer_than_200ms_play_to_the_end();
    test_pcm_voices_are_split_between_drums_and_sound_effects();
    test_resume_with_fade_in();
    test_se_slide_and_accel_step_every_2ms();
    test_se_arpeggio_and_repeat();
    test_se_vibrato();
    test_se_envelope_attack_hold_decay();
    test_se_punch();
    test_se_lpf();
    test_wave_10_variable_duty();
    test_se_voice_ignores_midi_voice_commands();
    test_se_render_is_independent_of_block_size_and_hashed();
    test_limiter();
    test_render_regression();
    puts("synth_engine tests passed");
    return 0;
}
