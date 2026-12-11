#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "midi_synth.h"
#include "synth_se.h"

// --- Definitions (bank) --------------------------------------------------------

static synth_se_def_t sample_def(void) {
    synth_se_def_t def = {.flags = SYNTH_SE_FLAG_LAYER1 | SYNTH_SE_FLAG_LAYER2,
                          .priority = 7u, .volume = 200u, .layer2_delay = 9u,
                          .pcm_id = 3u, .pcm_volume = 99u};
    def.layers[0] = (synth_se_layer_t){
        .wave = 10u, .volume = 11u, .pitch = 0x1234u, .slide = -300,
        .slide_accel = -2, .vib_depth = 3u, .vib_rate = 4u, .arp_step = -5,
        .arp_time = 6u, .duty = 7u, .duty_sweep = -8, .attack = 9u,
        .hold = 10u, .decay = 11u, .punch = 12u, .repeat = 13u, .lpf = 14u,
        .lpf_sweep = -15};
    def.layers[1] = def.layers[0];
    def.layers[1].pitch = 0xabcdu;
    def.layers[1].slide = 0x1234;
    return def;
}

static void test_encode_decode_little_endian(void) {
    const synth_se_def_t def = sample_def();
    uint8_t bytes[SYNTH_SE_DEF_SIZE];
    synth_se_encode(&def, bytes);
    assert(bytes[0] == 3u && bytes[1] == 7u && bytes[2] == 200u &&
           bytes[3] == 9u && bytes[4] == 3u && bytes[5] == 99u);
    assert(bytes[6] == 0u && bytes[7] == 0u);
    // Layer 1 at offset 8: pitch (little endian) at 10..11, slide at 12..13.
    assert(bytes[8] == 10u && bytes[9] == 11u);
    assert(bytes[10] == 0x34u && bytes[11] == 0x12u);
    assert(bytes[12] == (uint8_t)(-300 & 0xff) && bytes[13] == 0xfeu);
    assert(bytes[14] == 0xfeu);                  // slide_accel
    assert(bytes[17] == (uint8_t)-5);            // arp_step
    assert(bytes[27] == (uint8_t)-15);           // lpf_sweep
    // Layer 2 at offset 28.
    assert(bytes[30] == 0xcdu && bytes[31] == 0xabu);

    synth_se_bank_t bank;
    synth_se_bank_init(&bank);
    assert(synth_se_bank_write(&bank, 20u, 0u, bytes, SYNTH_SE_DEF_SIZE));
    synth_se_def_t back;
    assert(synth_se_decode(&bank, 20u, &back));
    uint8_t again[SYNTH_SE_DEF_SIZE];
    synth_se_encode(&back, again);
    assert(memcmp(bytes, again, sizeof(bytes)) == 0);
    assert(back.layers[0].slide == -300 && back.layers[0].slide_accel == -2);
    assert(back.layers[1].pitch == 0xabcdu && back.layers[1].slide == 0x1234);
    assert(back.layer2_delay == 9u && back.pcm_id == 3u &&
           back.pcm_volume == 99u && back.priority == 7u);
    assert(synth_se_used_layer_count(&back) == 2u);
}

static void test_bank_write_bounds_and_undefined_slots(void) {
    synth_se_bank_t bank;
    synth_se_bank_init(&bank);
    const synth_se_bank_t before = bank;
    const uint8_t data[16] = {1u, 2u, 3u};

    assert(!synth_se_bank_write(&bank, 64u, 0u, data, 4u));
    assert(!synth_se_bank_write(&bank, 255u, 0u, data, 4u));
    assert(!synth_se_bank_write(&bank, 10u, 40u, data, 16u)); // 56 > 48
    assert(!synth_se_bank_write(&bank, 10u, 48u, data, 1u));
    assert(!synth_se_bank_write(&bank, 10u, 255u, data, 16u)); // no wrap
    assert(memcmp(&before, &bank, sizeof(bank)) == 0);
    assert(synth_se_bank_write(&bank, 10u, 32u, data, 16u)); // exactly to 48
    assert(synth_se_bank_write(&bank, 63u, 0u, data, 4u));

    // No layer and no PCM: undefined. Out of range: undefined. PCM only:
    // defined (parsed), with no synthesized layer.
    synth_se_def_t def;
    assert(!synth_se_decode(&bank, 10u, &def));
    assert(!synth_se_decode(&bank, 40u, &def));
    assert(!synth_se_decode(&bank, 64u, &def));
    const uint8_t pcm_only[] = {SYNTH_SE_FLAG_PCM, 4u, 255u, 0u, 7u, 128u};
    assert(synth_se_bank_write(&bank, 41u, 0u, pcm_only, sizeof(pcm_only)));
    assert(synth_se_decode(&bank, 41u, &def));
    assert(synth_se_used_layer_count(&def) == 0u);
    assert(def.pcm_id == 7u && def.pcm_volume == 128u);
}

static void test_demo_effects(void) {
    synth_se_bank_t bank;
    synth_se_bank_init(&bank);
    synth_se_def_t def;
    for (uint8_t slot = 0u; slot < 6u; ++slot) {
        assert(synth_se_decode(&bank, slot, &def));
        assert(synth_se_used_layer_count(&def) >= 1u ||
               (def.flags & SYNTH_SE_FLAG_PCM) != 0u);
        assert(def.priority > 0u && def.volume > 0u);
        if ((def.flags & SYNTH_SE_FLAG_PCM) != 0u) {
            assert(pcm_sample_get(def.pcm_id) != NULL && def.pcm_volume > 0u);
        }
    }
    for (uint8_t slot = 6u; slot < SYNTH_SE_SLOT_COUNT; ++slot) {
        assert(!synth_se_decode(&bank, slot, &def));
    }
    assert(synth_se_decode(&bank, 2u, &def)); // explosion: two layers + PCM
    assert(synth_se_used_layer_count(&def) == 2u);
    assert((def.flags & SYNTH_SE_FLAG_PCM) != 0u && def.pcm_id == PCM_EXPLOSION);
    assert(synth_se_decode(&bank, 4u, &def)); // hit: PCM only
    assert(synth_se_used_layer_count(&def) == 0u && def.pcm_id == PCM_HIT);
    assert(synth_se_decode(&bank, 2u, &def));
    assert(def.layers[0].wave == 7u && def.layers[0].lpf != 0u);
    assert(def.layers[1].slide < 0);
}

// --- With the real engine -------------------------------------------------------

static synth_engine_t engine;
static midi_synth_t synth;
static uint32_t total_frames;

static void eng_note_on(void *c, uint8_t voice, uint8_t note, uint8_t velocity,
                        uint8_t pan, const synth_patch_t *patch, uint16_t gain,
                        int16_t bend, uint8_t range) {
    synth_engine_note_on_patch(c, voice, note, velocity, pan, patch, gain, bend,
                               range);
}
static void eng_note_off(void *c, uint8_t voice) {
    synth_engine_note_off(c, voice);
}
static void eng_resume(void *c, uint8_t voice, uint8_t note, uint8_t velocity,
                       uint8_t pan, const synth_patch_t *patch, uint16_t gain,
                       int16_t bend, uint8_t range,
                       const synth_adsr_t *envelope) {
    synth_engine_resume_patch(c, voice, note, velocity, pan, patch, gain, bend,
                              range, envelope);
}
static void eng_cut(void *c, uint8_t voice) {
    synth_engine_voice_cut(c, voice);
}
static void eng_se_start(void *c, uint8_t voice, const synth_se_layer_t *layer,
                         int16_t offset, uint16_t gain, uint8_t pan) {
    synth_engine_se_start(c, voice, layer, offset, gain, pan);
}
static bool eng_voice_active(void *c, uint8_t voice) {
    return synth_engine_voice_active(c, voice);
}
static void eng_set_gain(void *c, uint8_t voice, uint16_t gain) {
    synth_engine_set_voice_gain(c, voice, gain);
}
static void eng_bend(void *c, uint8_t voice, int16_t bend, uint8_t range) {
    synth_engine_set_pitch_bend(c, voice, bend, range);
}
static void eng_percussion(void *c, uint8_t pcm_id, uint8_t velocity,
                           uint8_t pan) {
    synth_engine_percussion_trigger(c, pcm_id, velocity, pan);
}
static void eng_pcm_se_start(void *c, uint8_t pcm_id, uint16_t gain,
                             uint8_t pan) {
    synth_engine_pcm_se_start(c, pcm_id, gain, pan);
}
static void eng_pcm_se_stop(void *c) {
    synth_engine_pcm_se_stop(c);
}
static bool eng_pcm_se_active(void *c) {
    return synth_engine_pcm_se_active(c);
}
static void eng_percussion_off(void *c) {
    synth_engine_percussion_all_off(c);
}

static void setup(void) {
    synth_engine_init(&engine);
    total_frames = 0u;
    const midi_synth_output_t output = {
        .context = &engine,
        .note_on = eng_note_on,
        .note_off = eng_note_off,
        .resume = eng_resume,
        .voice_cut = eng_cut,
        .se_start = eng_se_start,
        .voice_active = eng_voice_active,
        .set_gain = eng_set_gain,
        .set_pitch_bend = eng_bend,
        .percussion_trigger = eng_percussion,
        .percussion_all_off = eng_percussion_off,
        .pcm_se_start = eng_pcm_se_start,
        .pcm_se_stop = eng_pcm_se_stop,
        .pcm_se_active = eng_pcm_se_active,
    };
    midi_synth_init(&synth, &output);
}

static void send(uint8_t status, uint8_t data1, uint8_t data2) {
    const midi_message_t message = {status, data1, data2};
    midi_synth_dispatch(&synth, &message);
}

// Renders like the device: a buffer, then the main loop's advance.
static uint64_t run(uint32_t frames, uint64_t hash) {
    uint32_t buffer[64];
    while (frames > 0u) {
        const uint32_t n = frames < 64u ? frames : 64u;
        synth_engine_render(&engine, buffer, n);
        midi_synth_advance(&synth, n);
        total_frames += n;
        frames -= n;
        for (uint32_t i = 0u; i < n; ++i) {
            for (unsigned b = 0u; b < 4u; ++b) {
                hash ^= (buffer[i] >> (8u * b)) & 0xffu;
                hash *= 1099511628211ull;
            }
        }
    }
    return hash;
}

static void define(uint8_t slot, const synth_se_def_t *def) {
    uint8_t bytes[SYNTH_SE_DEF_SIZE];
    synth_se_encode(def, bytes);
    // Sent the way the CYD does: several packets, in pieces.
    assert(midi_synth_se_define(&synth, slot, 32u, &bytes[32], 16u));
    assert(midi_synth_se_define(&synth, slot, 0u, &bytes[0], 20u));
    assert(midi_synth_se_define(&synth, slot, 20u, &bytes[20], 12u));
}

static unsigned se_voices_sounding(void) {
    unsigned count = 0u;
    for (unsigned i = 0u; i < SYNTH_VOICE_COUNT; ++i) {
        count += engine.voices[i].active && engine.voices[i].se ? 1u : 0u;
    }
    return count;
}

static void test_split_definition_plays_and_ends(void) {
    setup();
    synth_se_def_t def = sample_def();
    def.flags = SYNTH_SE_FLAG_LAYER1;
    def.layers[0].wave = 0u;
    def.layers[0].volume = 255u;
    def.layers[0].pitch = 60u * 256u;
    def.layers[0].slide = 0;
    def.layers[0].slide_accel = 0;
    def.layers[0].lpf = 0u;
    def.layers[0].attack = 1u;
    def.layers[0].hold = 5u;   // 640 frames
    def.layers[0].decay = 3u;  // 768 frames
    def.layers[0].punch = 0u;
    def.layers[0].repeat = 0u;
    def.layers[0].arp_time = 0u;
    def.layers[0].vib_depth = 0u;
    define(30u, &def);

    send(0x9fu, 30u, 127u);
    assert(se_voices_sounding() == 1u && synth.status.active_se_count == 1u);
    const uint32_t length = 32u + 640u + 768u;
    run(length - 64u, 0u);
    assert(se_voices_sounding() == 1u);
    run(64u, 0u);
    assert(se_voices_sounding() == 0u);
    // The voice goes back at the next advance after the end (run() did it).
    assert(synth.status.active_se_count == 0u);
    assert(synth.voices[0].owner == MIDI_VOICE_FREE);
}

static void test_bgm_yields_and_resumes_with_real_engine(void) {
    setup();
    synth_se_def_t def = sample_def();
    def.flags = SYNTH_SE_FLAG_LAYER1;
    def.layers[0].attack = 1u;
    def.layers[0].hold = 2u;
    def.layers[0].decay = 2u; // 32 + 256 + 512 frames
    define(30u, &def);

    send(0xb0u, MIDI_YIELD_CC, 127u);
    for (uint8_t i = 0u; i < 8u; ++i) {
        send(0x90u, (uint8_t)(48u + i), 100u);
    }
    run(640u, 0u); // the notes are past their attack
    assert(synth_engine_active_voice_count(&engine) == 8u);

    send(0x9fu, 30u, 127u);
    assert(engine.voices[0].se && engine.voices[0].active);
    assert(synth.status.stolen_note_count == 1u);
    run(800u - 64u, 0u);
    assert(engine.voices[0].se);
    run(64u, 0u);
    // The effect ended; the stolen note is sounding again on the voice, from
    // its envelope position (not from an attack), with a fade-in.
    assert(!engine.voices[0].se && engine.voices[0].active);
    assert(engine.voices[0].note == 48u);
    assert(engine.voices[0].envelope.stage != SYNTH_ADSR_ATTACK);
    assert(synth.status.stolen_note_count == 0u);
    assert(synth_engine_active_voice_count(&engine) == 8u);
}

static void test_non_yieldable_bgm_is_never_taken(void) {
    setup();
    for (uint8_t i = 0u; i < 8u; ++i) {
        send(0x90u, (uint8_t)(48u + i), 100u);
    }
    run(256u, 0u);
    send(0x9fu, 0u, 127u); // the built-in jump
    assert(se_voices_sounding() == 0u);
    assert(synth.status.se_dropped == 1u && synth.status.se_played == 0u);
    assert(synth_engine_active_voice_count(&engine) == 8u);
}

static void test_layer2_delay_with_real_engine(void) {
    setup();
    synth_se_def_t def = sample_def();
    def.flags = SYNTH_SE_FLAG_LAYER1 | SYNTH_SE_FLAG_LAYER2;
    def.layer2_delay = 10u; // 20 ms = 640 frames
    def.layers[0].hold = 100u;
    def.layers[1].hold = 100u;
    def.layers[0].repeat = 0u;
    def.layers[1].repeat = 0u;
    define(30u, &def);
    send(0x9fu, 30u, 127u);
    assert(se_voices_sounding() == 1u);
    run(576u, 0u);
    assert(se_voices_sounding() == 1u);
    run(64u, 0u);
    assert(se_voices_sounding() == 2u);
}

static void test_pcm_only_definition_plays_and_the_instance_ends(void) {
    setup();
    synth_se_def_t def = {.flags = SYNTH_SE_FLAG_PCM, .priority = 4u,
                          .volume = 255u, .pcm_id = PCM_EXPLOSION,
                          .pcm_volume = 255u};
    define(30u, &def);
    send(0x9fu, 30u, 127u);
    assert(synth_engine_pcm_se_active(&engine));
    assert(se_voices_sounding() == 0u && synth.status.active_se_count == 1u);
    assert(synth.status.se_played == 1u && synth.status.se_dropped == 0u);

    // 600 ms at 32 kHz = 19200 frames (a multiple of 64): it ends exactly
    // there, and the instance is released at the next advance.
    const uint32_t frames = 600u * 32u;
    run(frames - 64u, 0u);
    assert(synth_engine_pcm_se_active(&engine));
    assert(synth.status.active_se_count == 1u);
    run(64u, 0u);
    assert(!synth_engine_pcm_se_active(&engine));
    assert(synth.status.active_se_count == 0u);
}

static void test_pcm_does_not_use_drum_voices_and_drums_do_not_use_it(void) {
    setup();
    // Seven drums busy, then a sound effect PCM: it still plays.
    for (unsigned i = 0u; i < SYNTH_DRUM_VOICE_COUNT; ++i) {
        send(0x99u, 46u, 100u); // open hi-hat
    }
    assert(synth_engine_active_percussion_count(&engine) == 7u);
    send(0x9fu, 4u, 127u); // built-in hit (PCM only)
    assert(synth_engine_pcm_se_active(&engine));
    assert(synth.status.active_se_count == 1u);
    // An 8th drum does not take the sound effect voice.
    send(0x99u, 38u, 100u);
    assert(synth_engine_pcm_se_active(&engine));
    assert(engine.percussion[SYNTH_PCM_SE_VOICE].decoder.clip ==
           pcm_sample_get(PCM_HIT));
}

static void test_pcm_se_priority_and_retrigger_with_real_engine(void) {
    setup();
    send(0x9fu, 2u, 127u); // explosion: priority 5, layers + PCM
    const ima_adpcm_clip_t *voice_clip =
        engine.percussion[SYNTH_PCM_SE_VOICE].decoder.clip;
    assert(voice_clip == pcm_sample_get(PCM_EXPLOSION));
    run(640u, 0u);
    // Power-up has priority 3: its PCM is skipped, the layer plays.
    send(0x9fu, 5u, 127u);
    assert(engine.percussion[SYNTH_PCM_SE_VOICE].decoder.clip == voice_clip);
    assert(synth.status.se_pcm_skipped == 1u);
    // Hit has priority 4: skipped too. Same slot again restarts the sample.
    send(0x9fu, 4u, 127u);
    assert(synth.status.se_pcm_skipped == 2u);
    const uint32_t before = engine.percussion[SYNTH_PCM_SE_VOICE].decoder.sample_index;
    assert(before > 100u);
    send(0x9fu, 2u, 127u);
    assert(engine.percussion[SYNTH_PCM_SE_VOICE].decoder.sample_index < before);
    assert(synth_engine_pcm_se_active(&engine));
}

static void test_71_stops_the_pcm(void) {
    setup();
    send(0x9fu, 4u, 127u);
    run(256u, 0u);
    assert(synth_engine_pcm_se_active(&engine));
    midi_synth_reset(&synth); // what packet command 71 does
    assert(!synth_engine_pcm_se_active(&engine));
    assert(synth.status.active_se_count == 0u);
}

// The slots 0..3 as they were before the PCM: the explosion without its
// sample. The synthesized layers are untouched by the PCM work.
static void test_demo_effects_hash_without_pcm(void) {
    setup();
    const uint8_t flags = SYNTH_SE_FLAG_LAYER1 | SYNTH_SE_FLAG_LAYER2;
    assert(midi_synth_se_define(&synth, 2u, 0u, &flags, 1u));
    uint64_t hash = 1469598103934665603ull;
    for (uint8_t slot = 0u; slot < 4u; ++slot) {
        send(0x9fu, slot, 110u);
        assert(se_voices_sounding() >= 1u);
        hash = run(24000u, hash); // longer than any of them
        assert(se_voices_sounding() == 0u);
        assert(synth.status.active_se_count == 0u);
    }
    // ch 15 with a Program Change: the jump an octave up.
    send(0xceu, 0u, 0u);
    send(0x9eu, 72u, 110u);
    hash = run(24000u, hash);
    assert(synth.status.se_played == 5u && synth.status.se_dropped == 0u);
    assert(engine.clipped_frame_count == 0u);
    printf("synth_se demo effects hash (no PCM) %016llx\n",
           (unsigned long long)hash);
    assert(hash == UINT64_C(0x789de7edd17e9005));
}

// Slots 0..5 with the PCM (the explosion gains its sample; 4 and 5 are new).
static void test_demo_effects_hash(void) {
    setup();
    uint64_t hash = 1469598103934665603ull;
    for (uint8_t slot = 0u; slot < 6u; ++slot) {
        send(0x9fu, slot, 110u);
        assert(synth.status.active_se_count == 1u);
        hash = run(24000u, hash); // 750 ms: longer than any of them
        assert(se_voices_sounding() == 0u);
        assert(!synth_engine_pcm_se_active(&engine));
        assert(synth.status.active_se_count == 0u);
    }
    send(0xceu, 0u, 0u);
    send(0x9eu, 72u, 110u);
    hash = run(24000u, hash);
    assert(synth.status.se_played == 7u && synth.status.se_dropped == 0u);
    assert(synth.status.se_pcm_skipped == 0u);
    assert(engine.clipped_frame_count == 0u);
    printf("synth_se demo effects hash %016llx\n", (unsigned long long)hash);
    assert(hash == UINT64_C(0x04c66eda79056f93));
}

int main(void) {
    test_encode_decode_little_endian();
    test_bank_write_bounds_and_undefined_slots();
    test_demo_effects();
    test_split_definition_plays_and_ends();
    test_bgm_yields_and_resumes_with_real_engine();
    test_non_yieldable_bgm_is_never_taken();
    test_layer2_delay_with_real_engine();
    test_pcm_only_definition_plays_and_the_instance_ends();
    test_pcm_does_not_use_drum_voices_and_drums_do_not_use_it();
    test_pcm_se_priority_and_retrigger_with_real_engine();
    test_71_stops_the_pcm();
    test_demo_effects_hash_without_pcm();
    test_demo_effects_hash();
    puts("synth_se tests passed");
    return 0;
}
