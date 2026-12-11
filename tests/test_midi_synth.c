#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "midi_synth.h"
#include "synth_patches.h"
#include "synth_pitch.h"

#define RELEASE_FRAMES SYNTH_SAMPLE_RATE_HZ // longer than any release

typedef enum {
    CALL_NOTE_ON,
    CALL_NOTE_OFF,
    CALL_RESUME,
    CALL_CUT,
    CALL_SE_START,
    CALL_SET_GAIN,
    CALL_PITCH_BEND,
    CALL_PERCUSSION,
    CALL_PERCUSSION_ALL_OFF,
    CALL_PCM_START,
    CALL_PCM_STOP,
} call_type_t;

typedef struct {
    call_type_t type;
    uint8_t voice;
    uint8_t note;
    uint8_t velocity;
    uint8_t pan;
    const synth_patch_t *patch;
    uint16_t gain;
    int16_t bend;
    uint8_t range;
    uint8_t pcm_id;
    synth_adsr_t envelope; // for CALL_RESUME
    synth_se_layer_t layer; // for CALL_SE_START
    int16_t pitch_offset;   // for CALL_SE_START
} call_t;

typedef struct {
    call_t calls[128];
    unsigned count;
    bool voice_playing[SYNTH_VOICE_COUNT]; // what voice_active() answers
    bool pcm_playing;                      // what pcm_se_active() answers
} recorder_t;

static call_t *push(void *context, call_type_t type) {
    recorder_t *recorder = context;
    assert(recorder->count < 128u);
    call_t *call = &recorder->calls[recorder->count++];
    memset(call, 0, sizeof(*call));
    call->type = type;
    return call;
}

static unsigned count_calls(call_type_t type);

static void rec_note_on(void *context, uint8_t voice, uint8_t note,
                        uint8_t velocity, uint8_t pan,
                        const synth_patch_t *patch, uint16_t gain,
                        int16_t bend, uint8_t range) {
    call_t *call = push(context, CALL_NOTE_ON);
    call->voice = voice;
    call->note = note;
    call->velocity = velocity;
    call->pan = pan;
    call->patch = patch;
    call->gain = gain;
    call->bend = bend;
    call->range = range;
}

static void rec_note_off(void *context, uint8_t voice) {
    push(context, CALL_NOTE_OFF)->voice = voice;
}

static void rec_resume(void *context, uint8_t voice, uint8_t note,
                       uint8_t velocity, uint8_t pan,
                       const synth_patch_t *patch, uint16_t gain,
                       int16_t bend, uint8_t range,
                       const synth_adsr_t *envelope) {
    call_t *call = push(context, CALL_RESUME);
    call->voice = voice;
    call->note = note;
    call->velocity = velocity;
    call->pan = pan;
    call->patch = patch;
    call->gain = gain;
    call->bend = bend;
    call->range = range;
    call->envelope = *envelope;
}

static void rec_cut(void *context, uint8_t voice) {
    push(context, CALL_CUT)->voice = voice;
    ((recorder_t *)context)->voice_playing[voice] = false;
}

static void rec_se_start(void *context, uint8_t voice,
                         const synth_se_layer_t *layer, int16_t pitch_offset,
                         uint16_t gain, uint8_t pan) {
    call_t *call = push(context, CALL_SE_START);
    call->voice = voice;
    call->layer = *layer;
    call->pitch_offset = pitch_offset;
    call->gain = gain;
    call->pan = pan;
    ((recorder_t *)context)->voice_playing[voice] = true;
}

static bool rec_voice_active(void *context, uint8_t voice) {
    return ((recorder_t *)context)->voice_playing[voice];
}

static void rec_set_gain(void *context, uint8_t voice, uint16_t gain) {
    call_t *call = push(context, CALL_SET_GAIN);
    call->voice = voice;
    call->gain = gain;
}

static void rec_pitch_bend(void *context, uint8_t voice, int16_t bend,
                           uint8_t range) {
    call_t *call = push(context, CALL_PITCH_BEND);
    call->voice = voice;
    call->bend = bend;
    call->range = range;
}

static void rec_percussion(void *context, uint8_t pcm_id,
                           uint8_t velocity, uint8_t pan) {
    call_t *call = push(context, CALL_PERCUSSION);
    call->pcm_id = pcm_id;
    call->velocity = velocity;
    call->pan = pan;
}

static void rec_percussion_all_off(void *context) {
    push(context, CALL_PERCUSSION_ALL_OFF);
}

static void rec_pcm_se_start(void *context, uint8_t pcm_id, uint16_t gain,
                             uint8_t pan) {
    call_t *call = push(context, CALL_PCM_START);
    call->pcm_id = pcm_id;
    call->gain = gain;
    call->pan = pan;
    ((recorder_t *)context)->pcm_playing = true;
}

static void rec_pcm_se_stop(void *context) {
    push(context, CALL_PCM_STOP);
    ((recorder_t *)context)->pcm_playing = false;
}

static bool rec_pcm_se_active(void *context) {
    return ((recorder_t *)context)->pcm_playing;
}

static recorder_t recorder;
static midi_synth_t synth;

static void setup(void) {
    memset(&recorder, 0, sizeof(recorder));
    const midi_synth_output_t output = {
        .context = &recorder,
        .note_on = rec_note_on,
        .note_off = rec_note_off,
        .resume = rec_resume,
        .voice_cut = rec_cut,
        .se_start = rec_se_start,
        .voice_active = rec_voice_active,
        .set_gain = rec_set_gain,
        .set_pitch_bend = rec_pitch_bend,
        .percussion_trigger = rec_percussion,
        .percussion_all_off = rec_percussion_all_off,
        .pcm_se_start = rec_pcm_se_start,
        .pcm_se_stop = rec_pcm_se_stop,
        .pcm_se_active = rec_pcm_se_active,
    };
    midi_synth_init(&synth, &output);
}

static bool send(uint8_t status, uint8_t data1, uint8_t data2) {
    const midi_message_t message = {status, data1, data2};
    return midi_synth_dispatch(&synth, &message);
}

static const call_t *last(void) {
    assert(recorder.count > 0u);
    return &recorder.calls[recorder.count - 1u];
}

static void test_note_on_off_allocates_voices(void) {
    setup();
    assert(send(0x90u, 60u, 100u));
    assert(last()->type == CALL_NOTE_ON && last()->voice == 0u);
    assert(last()->note == 60u && last()->velocity == 100u);
    assert(last()->pan == 64u);
    assert(last()->patch == synth_patch_get(0u));
    assert(last()->patch->waveform == 0u);
    assert(last()->gain == 32767u);
    assert(last()->bend == SYNTH_MIDI_PITCH_BEND_CENTER);
    assert(last()->range == MIDI_DEFAULT_PITCH_BEND_RANGE_SEMITONES);

    assert(send(0x90u, 64u, 90u));
    assert(last()->voice == 1u);
    assert(synth.status.active_note_count == 2u);

    assert(send(0x80u, 60u, 0u));
    assert(last()->type == CALL_NOTE_OFF && last()->voice == 0u);

    // Note On with velocity 0 is a Note Off.
    assert(send(0x90u, 64u, 0u));
    assert(last()->type == CALL_NOTE_OFF && last()->voice == 1u);
    assert(synth.status.active_note_count == 0u);
    assert(synth.status.note_on_count == 2u);
    assert(synth.status.note_off_count == 2u);

    // Note Off for a note that is not held does nothing.
    const unsigned count = recorder.count;
    assert(send(0x80u, 70u, 0u));
    assert(recorder.count == count);
}

static void test_same_held_note_reuses_its_voice(void) {
    setup();
    send(0x90u, 60u, 100u);
    send(0x90u, 60u, 50u);
    assert(last()->voice == 0u);
    assert(synth.status.active_note_count == 1u);

    // The same note on another channel is a separate voice.
    send(0x91u, 60u, 50u);
    assert(last()->voice == 1u);
}

static void test_voice_stealing(void) {
    setup();
    for (uint8_t i = 0u; i < SYNTH_VOICE_COUNT; ++i) {
        send(0x90u, (uint8_t)(40u + i), 100u);
        assert(last()->voice == i);
    }

    // All held: the oldest held voice (0) is stolen.
    send(0x90u, 80u, 100u);
    assert(last()->type == CALL_NOTE_ON && last()->voice == 0u);

    // A released voice is preferred over a held one, oldest release first.
    send(0x80u, 45u, 0u); // voice 5
    send(0x80u, 43u, 0u); // voice 3
    send(0x90u, 81u, 100u);
    assert(last()->voice == 3u);
    send(0x90u, 82u, 100u);
    assert(last()->voice == 5u);
}

static void test_pitch_bend(void) {
    setup();
    send(0x90u, 60u, 100u);
    send(0x91u, 62u, 100u);

    // 0x2000 (data 0x00 0x40) is the centre; 0x3fff is +8191.
    assert(send(0xe0u, 0x7fu, 0x7fu));
    assert(last()->type == CALL_PITCH_BEND && last()->voice == 0u);
    assert(last()->bend == 8191);
    assert(recorder.count == 3u); // channel 2's voice is untouched
    assert(synth.status.pitch_bend_count == 1u);

    // New notes on the channel start with its bend.
    send(0x90u, 67u, 100u);
    assert(last()->type == CALL_NOTE_ON && last()->bend == 8191);

    // Reset All Controllers recentres the bend (then refreshes the gain).
    const unsigned before = recorder.count;
    assert(send(0xb0u, 121u, 0u));
    // Two channel-1 voices: two bends to the centre, then two gains.
    assert(recorder.count == before + 4u);
    for (unsigned i = before; i < before + 2u; ++i) {
        assert(recorder.calls[i].type == CALL_PITCH_BEND);
        assert(recorder.calls[i].bend == 0);
    }
    assert(last()->type == CALL_SET_GAIN);

    send(0xe1u, 0x00u, 0x00u);
    assert(last()->voice == 1u && last()->bend == -8192);
}

static void test_drums_on_channel_10(void) {
    setup();
    assert(send(0x99u, 36u, 120u));
    assert(last()->type == CALL_PERCUSSION);
    assert(last()->pcm_id == PCM_BASS_DRUM);
    assert(last()->velocity == 120u && last()->pan == 64u);

    // Unmapped drum notes and drum Note Offs produce no output.
    const unsigned count = recorder.count;
    send(0x99u, 99u, 120u);
    send(0x89u, 36u, 0u);
    send(0x99u, 36u, 0u);
    assert(recorder.count == count);
    assert(synth.status.active_note_count == 0u);

    assert(send(0xb9u, 120u, 0u));
    assert(last()->type == CALL_PERCUSSION_ALL_OFF);
}

static void test_all_notes_off_controllers(void) {
    setup();
    send(0x90u, 60u, 100u);
    send(0x90u, 64u, 100u);
    send(0x91u, 67u, 100u);
    midi_synth_advance(&synth, 320u); // 10 ms: the envelopes have started

    assert(send(0xb0u, 123u, 0u));
    assert(recorder.calls[3].type == CALL_NOTE_OFF &&
           recorder.calls[3].voice == 0u);
    assert(recorder.calls[4].type == CALL_NOTE_OFF &&
           recorder.calls[4].voice == 1u);
    assert(recorder.count == 5u);
    assert(synth.status.active_note_count == 1u);

    // CC 123 releases the notes but they keep their voices until the release but they keep their voices until the release
    // has finished: the next note takes the free voice 3.
    send(0x90u, 72u, 100u);
    assert(last()->type == CALL_NOTE_ON && last()->voice == 3u);
    assert(synth.status.logical_note_count == 4u);
    midi_synth_advance(&synth, SYNTH_SAMPLE_RATE_HZ); // 1 s: releases are over
    assert(synth.status.logical_note_count == 2u);
    send(0x90u, 73u, 100u);
    assert(last()->voice == 0u);

    midi_synth_all_notes_off(&synth);
    assert(last()->type == CALL_PERCUSSION_ALL_OFF);
    assert(synth.status.active_note_count == 0u);
    assert(synth.status.logical_note_count == 0u);
}

static void test_program_change(void) {
    setup();
    assert(send(0xc1u, 12u, 0u));
    assert(recorder.count == 0u); // no sound by itself
    assert(synth.status.program_change_count == 1u);

    send(0x91u, 60u, 100u);
    assert(last()->patch == synth_patch_get(12u));
    assert(last()->patch->waveform == 2u);
    assert(last()->patch->sustain_q15 == 0u);

    // Other channels keep program 0; unknown programs fall back to 0.
    send(0x90u, 60u, 100u);
    assert(last()->patch == synth_patch_get(0u));
    send(0xc2u, 99u, 0u);
    send(0x92u, 60u, 100u);
    assert(last()->patch == synth_patch_get(0u));

    // midi_synth_reset() returns every channel to program 0.
    midi_synth_reset(&synth);
    send(0x91u, 62u, 100u);
    assert(last()->patch == synth_patch_get(0u));
}

static void test_volume_and_expression(void) {
    setup();
    send(0x90u, 60u, 100u);
    send(0x90u, 64u, 100u);
    send(0x91u, 67u, 100u);
    recorder.count = 0u;

    // CC 7 updates every voice of the channel at once.
    assert(send(0xb0u, 7u, 64u));
    assert(recorder.count == 2u);
    assert(recorder.calls[0].type == CALL_SET_GAIN &&
           recorder.calls[0].voice == 0u);
    assert(recorder.calls[1].voice == 1u);
    const uint16_t half = recorder.calls[0].gain;
    assert(half > 16300u && half < 16600u);

    // CC 11 multiplies with CC 7.
    send(0xb0u, 11u, 64u);
    assert(last()->gain > 8100u && last()->gain < 8400u);

    // New notes start at the channel gain.
    send(0x90u, 72u, 100u);
    assert(last()->type == CALL_NOTE_ON && last()->gain == recorder.calls[2].gain);

    // Reset All Controllers restores expression, not volume.
    send(0xb0u, 121u, 0u);
    assert(last()->type == CALL_SET_GAIN && last()->gain == half);

    send(0xb0u, 7u, 0u);
    assert(last()->gain == 0u);
}

static void test_ignored_messages(void) {
    setup();
    assert(!send(0xd0u, 64u, 0u)); // Channel Pressure
    assert(!send(0xa0u, 60u, 10u)); // Poly Pressure
    assert(recorder.count == 0u);
}

// Channels 15 and 16 are sound effect channels: their notes never play as
// melodic notes, and Note Off (and Note On with velocity 0) is ignored.
static void test_sound_effect_channels_are_not_notes(void) {
    setup();
    send(0x9eu, 60u, 100u);
    send(0x9fu, 3u, 100u);
    send(0x8eu, 60u, 0u);
    send(0x8fu, 3u, 0u);
    send(0x9fu, 3u, 0u); // velocity 0 = Note Off: ignored
    assert(count_calls(CALL_NOTE_ON) == 0u);
    assert(count_calls(CALL_NOTE_OFF) == 0u);
    assert(synth.status.active_note_count == 0u);
    assert(synth.status.logical_note_count == 0u);
}


static unsigned count_calls(call_type_t type) {
    unsigned count = 0u;
    for (unsigned i = 0u; i < recorder.count; ++i) {
        count += recorder.calls[i].type == type;
    }
    return count;
}

// Lets the envelopes of the notes so far leave level 0 (10 ms). A Note Off at
// level 0 ends a note at once, as it does in the engine.
static void settle(void) {
    midi_synth_advance(&synth, 320u);
}

// Holds notes 40..40+count-1 on channel 1 (voice i for note 40+i).
static void hold_notes(uint8_t count) {
    for (uint8_t i = 0u; i < count; ++i) {
        send(0x90u, (uint8_t)(40u + i), 100u);
    }
    settle();
}

static void test_ninth_note_steals_and_victim_resumes(void) {
    setup();
    hold_notes(8u);
    send(0x90u, 48u, 100u);
    // The 9th took voice 0 from the oldest note, which runs on silently.
    assert(last()->type == CALL_NOTE_ON && last()->voice == 0u &&
           last()->note == 48u);
    assert(synth.status.active_note_count == 9u);
    assert(synth.status.logical_note_count == 9u);
    assert(synth.status.stolen_note_count == 1u);
    assert(count_calls(CALL_CUT) == 0u);

    // The victim's shadow envelope moves on while it is silent: after 100 ms
    // (20 ms attack, 180 ms decay) it is in the decay.
    midi_synth_advance(&synth, SYNTH_SAMPLE_RATE_HZ / 10u);
    assert(count_calls(CALL_RESUME) == 0u);

    // Note Off of the 9th, then its release ends: the victim comes back.
    send(0x80u, 48u, 0u);
    assert(last()->type == CALL_NOTE_OFF && last()->voice == 0u);
    midi_synth_advance(&synth, RELEASE_FRAMES);
    assert(last()->type == CALL_RESUME);
    assert(last()->voice == 0u && last()->note == 40u);
    assert(last()->velocity == 100u && last()->pan == 64u);
    assert(last()->patch == synth_patch_get(0u));
    // Resumed from where its envelope is (in the decay), not from an attack.
    assert(last()->envelope.stage == SYNTH_ADSR_DECAY ||
           last()->envelope.stage == SYNTH_ADSR_SUSTAIN);
    assert(synth_adsr_level_q15(&last()->envelope) >= SYNTH_ADSR_SUSTAIN_Q15);
    assert(synth_adsr_level_q15(&last()->envelope) <
           SYNTH_ADSR_LEVEL_MAX_Q15);
    assert(synth.status.stolen_note_count == 0u);
    assert(synth.status.logical_note_count == 8u);
}

static void test_resume_uses_current_channel_values(void) {
    setup();
    hold_notes(9u);
    send(0xe0u, 0x7fu, 0x7fu); // bend while the victim is silent
    send(0xb0u, 7u, 64u);
    const uint16_t gain = last()->gain;
    send(0x80u, 48u, 0u);
    midi_synth_advance(&synth, RELEASE_FRAMES);
    assert(last()->type == CALL_RESUME);
    assert(last()->bend == 8191 && last()->gain == gain);
}

static void test_released_victim_is_not_resumed(void) {
    setup();
    hold_notes(8u);
    send(0x80u, 40u, 0u);   // oldest note released: lowest priority
    send(0x90u, 90u, 100u); // takes the released note's voice
    assert(last()->voice == 0u);
    assert(synth.status.stolen_note_count == 1u);

    // Its release ends while silent. Then the new note ends too.
    midi_synth_advance(&synth, RELEASE_FRAMES);
    assert(synth.status.logical_note_count == 8u);
    assert(synth.status.stolen_note_count == 0u);
    send(0x80u, 90u, 0u);
    midi_synth_advance(&synth, RELEASE_FRAMES);
    assert(count_calls(CALL_RESUME) == 0u);
    assert(synth.status.logical_note_count == 7u);
}

static void test_released_but_audible_victim_is_resumed(void) {
    setup();
    hold_notes(8u);
    send(0x81u, 41u, 0u);
    send(0x80u, 41u, 0u);   // note 41 (voice 1) is released first
    midi_synth_advance(&synth, 160u);
    send(0x80u, 40u, 0u);   // then note 40 (voice 0), 5 ms later
    send(0x90u, 90u, 100u); // takes voice 0; note 40 keeps releasing
    assert(last()->voice == 0u && synth.status.stolen_note_count == 1u);

    // Note 41 ends first and frees voice 1; note 40 still has a little left.
    midi_synth_advance(&synth, 9480u);
    assert(last()->type == CALL_RESUME);
    assert(last()->voice == 1u && last()->note == 40u);
    assert(last()->envelope.stage == SYNTH_ADSR_RELEASE);
    assert(synth_adsr_level_q15(&last()->envelope) > 0u);
}

static void test_note_off_matches_logical_note(void) {
    setup();
    hold_notes(8u);
    send(0x90u, 48u, 100u); // note 40 is silent, note 48 is on voice 0
    const unsigned count = recorder.count;
    // Note Off of the silent note touches no voice but frees nothing either.
    send(0x80u, 40u, 0u);
    assert(recorder.count == count);
    assert(synth.status.active_note_count == 8u);
    assert(synth.status.logical_note_count == 9u);

    // The same note number on another channel is another logical note.
    send(0x91u, 41u, 100u);
    send(0x81u, 41u, 0u); // channel 2's note 41 only
    assert(last()->type == CALL_NOTE_OFF && last()->voice == 1u);
    assert(synth.status.active_note_count == 8u);
}

static void test_logical_note_table_overflow(void) {
    setup();
    for (uint8_t i = 0u; i < MIDI_SYNTH_LOGICAL_NOTE_COUNT; ++i) {
        send(0x90u, (uint8_t)(30u + i), 100u);
    }
    settle();
    assert(synth.status.logical_note_count == MIDI_SYNTH_LOGICAL_NOTE_COUNT);
    assert(synth.status.stolen_note_count ==
           MIDI_SYNTH_LOGICAL_NOTE_COUNT - SYNTH_VOICE_COUNT);

    // Full: the oldest released note is dropped (and cut), not a held one.
    send(0x80u, 50u, 0u);
    assert(synth.status.active_note_count ==
           MIDI_SYNTH_LOGICAL_NOTE_COUNT - 1u);
    send(0x90u, 100u, 100u);
    assert(count_calls(CALL_CUT) == 1u);
    assert(synth.status.logical_note_count == MIDI_SYNTH_LOGICAL_NOTE_COUNT);
    assert(synth.status.active_note_count == MIDI_SYNTH_LOGICAL_NOTE_COUNT);

    // With every note held, the oldest one (note 30, silent) is dropped.
    send(0x90u, 101u, 100u);
    assert(synth.status.logical_note_count == MIDI_SYNTH_LOGICAL_NOTE_COUNT);
    send(0x80u, 30u, 0u);
    assert(synth.status.active_note_count == MIDI_SYNTH_LOGICAL_NOTE_COUNT);
}

static void test_yieldable_cc80_and_reset(void) {
    setup();
    assert(!synth.channel_yieldable[0]);
    send(0xb0u, 80u, 64u);
    assert(synth.channel_yieldable[0]);
    send(0xb0u, 80u, 63u);
    assert(!synth.channel_yieldable[0]);

    send(0xb2u, 80u, 127u);
    assert(synth.channel_yieldable[2]);
    // CC 121 does not clear it; command 71 (midi_synth_reset) does.
    send(0xb2u, 121u, 0u);
    assert(synth.channel_yieldable[2]);
    midi_synth_reset(&synth);
    assert(!synth.channel_yieldable[2]);
}

static void test_reserve_voice(void) {
    setup();
    // Free voices first.
    hold_notes(6u);
    assert(midi_synth_reserve_voice(&synth) == 6);
    assert(midi_synth_reserve_voice(&synth) == 7);
    assert(count_calls(CALL_CUT) == 0u);

    // Voices 0..5 are notes of channel 1, which does not yield.
    assert(midi_synth_reserve_voice(&synth) == -1);

    // BGM never takes a reserved voice: the 7th note takes the voice of the
    // oldest note (0) instead.
    send(0x90u, 90u, 100u);
    assert(last()->type == CALL_NOTE_ON && last()->voice == 0u);
    assert(synth.status.stolen_note_count == 1u);

    // Note Off never reaches a reserved voice (the silent note has no voice).
    const unsigned count = recorder.count;
    send(0x80u, 40u, 0u);
    assert(recorder.count == count);
    midi_synth_all_notes_off(&synth);
    for (unsigned i = count; i < recorder.count; ++i) {
        if (recorder.calls[i].type == CALL_NOTE_OFF) {
            assert(recorder.calls[i].voice < 6u);
        }
    }

    // Both voices stayed reserved through all_notes_off().
    assert(synth.voices[6].owner == MIDI_VOICE_RESERVED);
    assert(synth.voices[7].owner == MIDI_VOICE_RESERVED);

    // release_voice makes it free again; releasing twice does nothing.
    midi_synth_release_voice(&synth, 6u);
    assert(synth.voices[6].owner == MIDI_VOICE_FREE);
    midi_synth_release_voice(&synth, 6u);
    midi_synth_release_voice(&synth, 200u);
    assert(synth.voices[7].owner == MIDI_VOICE_RESERVED);
    assert(midi_synth_reserve_voice(&synth) == 0); // lowest free voice
}

static void test_reserve_takes_yieldable_notes_only(void) {
    setup();
    send(0xb1u, 80u, 100u); // channel 2 yields
    send(0x90u, 60u, 100u); // voice 0, channel 1
    send(0x91u, 62u, 100u); // voice 1, channel 2, older
    send(0x91u, 64u, 100u); // voice 2, channel 2, newer
    hold_notes(5u);         // voices 3..7 (channel 1)
    settle();
    send(0x81u, 62u, 0u);   // released: lowest priority

    assert(midi_synth_reserve_voice(&synth) == 1);
    assert(last()->type == CALL_CUT && last()->voice == 1u);
    assert(synth.status.stolen_note_count == 1u);

    // Next: the other yieldable note (voice 2); then no more.
    assert(midi_synth_reserve_voice(&synth) == 2);
    assert(midi_synth_reserve_voice(&synth) == -1);
    assert(synth.status.stolen_note_count == 2u);

    // A voice back: the best silent note that is still audible comes back.
    // Note 64 (held) outranks note 62 (released).
    midi_synth_release_voice(&synth, 2u);
    assert(last()->type == CALL_RESUME && last()->voice == 2u &&
           last()->note == 64u);
    assert(synth.status.stolen_note_count == 1u);
    midi_synth_release_voice(&synth, 1u);
    assert(last()->type == CALL_RESUME && last()->voice == 1u &&
           last()->note == 62u);
    assert(synth.status.stolen_note_count == 0u);
}

static void test_reserve_takes_lowest_priority_yieldable(void) {
    setup();
    send(0xb0u, 80u, 127u);
    hold_notes(8u);
    // The released one goes first, then the oldest held one.
    send(0x80u, 43u, 0u);
    assert(midi_synth_reserve_voice(&synth) == 3);
    assert(midi_synth_reserve_voice(&synth) == 0);
    assert(midi_synth_reserve_voice(&synth) == 1);
}

static void test_cc120_removes_and_cc123_releases_logical_notes(void) {
    setup();
    hold_notes(10u); // two silent
    send(0xb0u, 123u, 0u);
    assert(synth.status.active_note_count == 0u);
    assert(synth.status.logical_note_count == 10u);
    send(0xb0u, 120u, 0u);
    assert(synth.status.logical_note_count == 0u);
    assert(count_calls(CALL_RESUME) == 0u);

    // CC 120 on one channel lets another channel's silent note back in.
    setup();
    for (uint8_t i = 0u; i < 8u; ++i) {
        send(0x91u, (uint8_t)(40u + i), 100u);
    }
    send(0x90u, 60u, 100u); // channel 1 steals channel 2's oldest voice
    assert(synth.status.stolen_note_count == 1u);
    send(0xb0u, 120u, 0u);
    assert(last()->type == CALL_RESUME && last()->note == 40u);
    assert(synth.status.stolen_note_count == 0u);
    assert(synth.status.logical_note_count == 8u);
}

static void test_retrigger_of_silent_note(void) {
    setup();
    hold_notes(9u);
    // Note 40 is silent; striking it again keeps its entry.
    send(0x90u, 40u, 100u);
    assert(synth.status.logical_note_count == 9u);
    assert(last()->type == CALL_NOTE_ON && last()->note == 40u);
    assert(synth.status.stolen_note_count == 1u);
}

// --- Sound effects (recorder) -------------------------------------------------

static void define_se(uint8_t slot, const synth_se_def_t *def) {
    uint8_t bytes[SYNTH_SE_DEF_SIZE];
    synth_se_encode(def, bytes);
    assert(midi_synth_se_define(&synth, slot, 0u, bytes, SYNTH_SE_DEF_SIZE));
}

// A one-layer effect (wave = tag, so a test can tell which one played).
static synth_se_def_t one_layer(uint8_t priority, uint8_t tag) {
    synth_se_def_t def = {.flags = SYNTH_SE_FLAG_LAYER1,
                          .priority = priority,
                          .volume = 255u};
    def.layers[0] = (synth_se_layer_t){.wave = tag, .volume = 255u,
                                       .attack = 1u, .hold = 4u, .decay = 4u};
    return def;
}

static synth_se_def_t two_layers(uint8_t priority, uint8_t delay) {
    synth_se_def_t def = one_layer(priority, 1u);
    def.flags |= SYNTH_SE_FLAG_LAYER2;
    def.layer2_delay = delay;
    def.layers[1] = def.layers[0];
    def.layers[1].wave = 2u;
    return def;
}

static const call_t *find_call(call_type_t type, unsigned nth) {
    for (unsigned i = 0u; i < recorder.count; ++i) {
        if (recorder.calls[i].type == type && nth-- == 0u) {
            return &recorder.calls[i];
        }
    }
    return NULL;
}

static unsigned reserved_voices(void) {
    unsigned count = 0u;
    for (unsigned i = 0u; i < SYNTH_VOICE_COUNT; ++i) {
        if (synth.voices[i].owner == MIDI_VOICE_RESERVED) {
            ++count;
        }
    }
    return count;
}

static void test_se_ch16_starts_on_a_free_voice(void) {
    setup();
    const synth_se_def_t def = one_layer(1u, 4u);
    define_se(10u, &def);

    send(0x9fu, 10u, 100u);
    assert(count_calls(CALL_SE_START) == 1u);
    assert(last()->type == CALL_SE_START && last()->voice == 0u);
    assert(last()->layer.wave == 4u && last()->pitch_offset == 0);
    assert(last()->pan == 64u);
    // header 255/255 x layer 255/255 x velocity 100/127 x channel unity
    assert(last()->gain == (32767u * 100u + 63u) / 127u);
    assert(synth.voices[0].owner == MIDI_VOICE_RESERVED);
    assert(synth.status.se_played == 1u);
    assert(synth.status.active_se_count == 1u);
    assert(synth.status.note_on_count == 0u);

    // Velocity 0 (Note Off), an undefined slot and a slot above 63 do
    // nothing and are not drops.
    const unsigned count = recorder.count;
    send(0x9fu, 10u, 0u);
    send(0x8fu, 10u, 64u);
    send(0x9fu, 50u, 100u);
    send(0x9fu, 100u, 100u);
    assert(recorder.count == count);
    assert(synth.status.se_played == 1u && synth.status.se_dropped == 0u);

    // A finished voice is given back at the next advance.
    recorder.voice_playing[0] = false;
    midi_synth_advance(&synth, 64u);
    assert(synth.voices[0].owner == MIDI_VOICE_FREE);
    assert(synth.status.active_se_count == 0u);
}

static void test_se_volume_cc_and_header_gain(void) {
    setup();
    synth_se_def_t def = one_layer(1u, 1u);
    def.volume = 128u;
    def.layers[0].volume = 64u;
    define_se(10u, &def);

    send(0xbfu, 7u, 64u);
    send(0xbfu, 11u, 100u);
    send(0x9fu, 10u, 127u);
    const uint32_t channel = (64u * 100u * 32767u + 8064u) / 16129u;
    uint32_t expected = channel; // velocity 127 = unity
    expected = (expected * 128u + 127u) / 255u;
    expected = (expected * 64u + 127u) / 255u;
    assert(last()->gain == expected);

    // The volume applies to the effects started afterwards.
    send(0xbfu, 7u, 127u);
    send(0xbfu, 11u, 127u);
    send(0x9fu, 10u, 127u);
    assert(last()->gain > expected);
    // 71 puts the volume back to its power-on value.
    send(0xbfu, 7u, 10u);
    midi_synth_reset(&synth);
    send(0x9fu, 10u, 127u);
    assert(last()->gain == (((32767u * 128u + 127u) / 255u) * 64u + 127u) / 255u);
}

static void test_se_two_layers_delay_and_release(void) {
    setup();
    const synth_se_def_t def = two_layers(1u, 5u); // layer 2 after 10 ms
    define_se(10u, &def);

    send(0x9fu, 10u, 127u);
    assert(count_calls(CALL_SE_START) == 1u);
    assert(last()->voice == 0u && last()->layer.wave == 1u);
    assert(reserved_voices() == 2u); // layer 2's voice is reserved already
    assert(synth.status.active_se_count == 1u);

    midi_synth_advance(&synth, 319u);
    assert(count_calls(CALL_SE_START) == 1u);
    midi_synth_advance(&synth, 1u);
    assert(count_calls(CALL_SE_START) == 2u);
    assert(last()->voice == 1u && last()->layer.wave == 2u);

    // Voices are given back one by one as they end; the effect lasts until
    // the last one.
    recorder.voice_playing[0] = false;
    midi_synth_advance(&synth, 64u);
    assert(synth.voices[0].owner == MIDI_VOICE_FREE);
    assert(synth.voices[1].owner == MIDI_VOICE_RESERVED);
    assert(synth.status.active_se_count == 1u);
    recorder.voice_playing[1] = false;
    midi_synth_advance(&synth, 64u);
    assert(reserved_voices() == 0u);
    assert(synth.status.active_se_count == 0u);
}

static void test_se_with_one_free_voice_plays_layer_1_only(void) {
    setup();
    const synth_se_def_t def = two_layers(1u, 0u);
    define_se(10u, &def);
    hold_notes(7u); // one voice left, nothing yieldable
    send(0x9fu, 10u, 127u);
    assert(count_calls(CALL_SE_START) == 1u);
    assert(last()->voice == 7u && last()->layer.wave == 1u);
    assert(synth.status.se_played == 1u && synth.status.se_dropped == 0u);
}

static void test_se_dropped_without_voices(void) {
    setup();
    const synth_se_def_t def = one_layer(9u, 1u);
    define_se(10u, &def);
    hold_notes(8u); // channel 1 does not yield
    send(0x9fu, 10u, 127u);
    assert(count_calls(CALL_SE_START) == 0u);
    assert(count_calls(CALL_CUT) == 0u);
    assert(synth.status.se_played == 0u && synth.status.se_dropped == 1u);
    assert(synth.status.active_se_count == 0u);
    assert(synth.status.stolen_note_count == 0u);
}

static void test_se_takes_yieldable_notes_and_bgm_resumes(void) {
    setup();
    const synth_se_def_t def = one_layer(1u, 1u);
    define_se(10u, &def);
    send(0xb0u, MIDI_YIELD_CC, 127u); // channel 1 yields
    hold_notes(8u);

    send(0x9fu, 10u, 127u);
    // The oldest note (40) on voice 0 is silenced and kept running silently.
    assert(count_calls(CALL_CUT) == 1u);
    assert(find_call(CALL_CUT, 0u)->voice == 0u);
    assert(last()->type == CALL_SE_START && last()->voice == 0u);
    assert(synth.status.stolen_note_count == 1u);
    assert(synth.status.note_on_count == 8u);

    // The effect ends: the note comes back from its envelope position.
    recorder.voice_playing[0] = false;
    midi_synth_advance(&synth, 64u);
    assert(last()->type == CALL_RESUME);
    assert(last()->voice == 0u && last()->note == 40u);
    assert(synth.voices[0].owner == MIDI_VOICE_NOTE);
    assert(synth.status.stolen_note_count == 0u);
    assert(synth.status.active_se_count == 0u);

    // Note Off of a note stolen by an effect finds the logical note and
    // never reaches the effect's voice.
    send(0x9fu, 10u, 127u);
    assert(reserved_voices() == 1u);
    const unsigned offs = count_calls(CALL_NOTE_OFF);
    for (unsigned i = 0u; i < MIDI_SYNTH_LOGICAL_NOTE_COUNT; ++i) {
        if (synth.notes[i].used && synth.notes[i].voice < 0) {
            send(0x80u, synth.notes[i].note, 0u);
            break;
        }
    }
    assert(count_calls(CALL_NOTE_OFF) == offs);
    assert(reserved_voices() == 1u);
}

static void test_se_priority_preemption(void) {
    setup();
    const synth_se_def_t strong2 = two_layers(5u, 0u);
    const synth_se_def_t weak2 = two_layers(1u, 0u);
    const synth_se_def_t mid1 = one_layer(3u, 3u);
    const synth_se_def_t mid1b = one_layer(3u, 4u);
    const synth_se_def_t low1 = one_layer(0u, 5u);
    define_se(10u, &weak2);
    define_se(11u, &mid1);
    define_se(12u, &mid1b);
    define_se(13u, &low1);
    define_se(14u, &strong2);

    // Two voices are the limit: a stronger effect takes the whole weak one.
    send(0x9fu, 10u, 127u);
    assert(reserved_voices() == 2u && synth.status.active_se_count == 1u);
    send(0x9fu, 11u, 127u);
    assert(synth.status.active_se_count == 1u);
    assert(reserved_voices() == 1u); // mid1 uses one voice
    assert(last()->type == CALL_SE_START && last()->layer.wave == 3u);
    assert(count_calls(CALL_CUT) == 2u); // both voices of the weak effect

    // A weaker one fits in the second voice next to it.
    send(0x9fu, 13u, 127u);
    assert(synth.status.active_se_count == 2u && reserved_voices() == 2u);
    assert(last()->layer.wave == 5u);

    // Both slots busy: priority 3 beats priority 0 (takes its voice).
    send(0x9fu, 12u, 127u);
    assert(synth.status.active_se_count == 2u && reserved_voices() == 2u);
    assert(last()->layer.wave == 4u);
    assert(synth.se[0].slot != 13u && synth.se[1].slot != 13u);

    // Tie: the newer wins, the oldest of the equals goes (slot 11).
    send(0x9fu, 11u, 127u);
    // slot 11 was already playing: it restarts and the other tie (12) stays.
    assert(synth.status.active_se_count == 2u);
    send(0x9fu, 13u, 127u); // priority 0 cannot preempt priority 3
    assert(synth.status.se_dropped == 1u);
    assert(synth.status.active_se_count == 2u);

    // Equal priority and a different slot: the older of the two is replaced.
    const synth_se_def_t mid1c = one_layer(3u, 6u);
    define_se(15u, &mid1c);
    unsigned older_slot = synth.se[0].age < synth.se[1].age ? synth.se[0].slot
                                                            : synth.se[1].slot;
    send(0x9fu, 15u, 127u);
    assert(synth.status.active_se_count == 2u);
    for (unsigned i = 0u; i < MIDI_SYNTH_SE_MAX_VOICES; ++i) {
        assert(synth.se[i].slot != older_slot);
    }
    assert(last()->layer.wave == 6u);

    // A strong two-layer effect takes both (preempting both weaker ones).
    send(0x9fu, 14u, 127u);
    assert(synth.status.active_se_count == 1u && reserved_voices() == 2u);
}

static void test_se_same_slot_restarts_on_its_voices(void) {
    setup();
    const synth_se_def_t def = two_layers(1u, 0u);
    define_se(10u, &def);
    send(0x9fu, 10u, 127u);
    const unsigned cuts = count_calls(CALL_CUT);
    send(0x9fu, 10u, 127u);
    assert(count_calls(CALL_CUT) == cuts + 2u);
    assert(count_calls(CALL_SE_START) == 4u);
    assert(synth.status.active_se_count == 1u);
    assert(reserved_voices() == 2u);
    assert(synth.status.se_played == 2u && synth.status.se_dropped == 0u);
    // The voices carried over: no BGM note was resumed or disturbed.
    assert(count_calls(CALL_RESUME) == 0u);
}

static void test_se_pitched_channel_15(void) {
    setup();
    synth_se_def_t def = one_layer(1u, 1u);
    def.layers[0].pitch = 60u * 256u;
    define_se(10u, &def);

    send(0xceu, 10u, 0u); // Program Change on channel 15 selects the slot
    send(0x9eu, 72u, 127u);
    assert(last()->type == CALL_SE_START);
    assert(last()->pitch_offset == 12 * 256);
    send(0x9eu, 60u, 127u);
    assert(last()->pitch_offset == 0);
    send(0x9eu, 48u, 100u);
    assert(last()->pitch_offset == -12 * 256);
    assert(last()->gain == (32767u * 100u + 63u) / 127u);

    // Note Off is ignored; an undefined or out-of-range program plays nothing.
    const unsigned count = recorder.count;
    send(0x8eu, 60u, 0u);
    send(0xceu, 60u, 0u);
    send(0x9eu, 60u, 127u);
    send(0xceu, 127u, 0u);
    send(0x9eu, 60u, 127u);
    assert(recorder.count == count);
    assert(count_calls(CALL_NOTE_ON) == 0u);
}

// A definition with a PCM part (and, if layers != 0, layer 1 as well).
static synth_se_def_t with_pcm(uint8_t priority, uint8_t pcm_id,
                               bool layer) {
    synth_se_def_t def = layer ? one_layer(priority, 1u)
                               : (synth_se_def_t){.priority = priority,
                                                  .volume = 255u};
    def.flags |= SYNTH_SE_FLAG_PCM;
    def.pcm_id = pcm_id;
    def.pcm_volume = 255u;
    return def;
}

static unsigned used_instances(void) {
    unsigned count = 0u;
    for (unsigned i = 0u; i < MIDI_SYNTH_SE_MAX_INSTANCES; ++i) {
        count += synth.se[i].used ? 1u : 0u;
    }
    return count;
}

static void test_se_pcm_only_plays_and_finishes_with_the_sample(void) {
    setup();
    const synth_se_def_t def = with_pcm(1u, PCM_EXPLOSION, false);
    define_se(10u, &def);
    // header volume x pcm_volume x velocity x ch 16 volume (default unity)
    send(0x9fu, 10u, 127u);
    assert(last()->type == CALL_PCM_START && last()->pcm_id == PCM_EXPLOSION);
    assert(last()->pan == 64u && last()->gain == 32767u);
    assert(count_calls(CALL_SE_START) == 0u);
    assert(reserved_voices() == 0u); // no melodic voice taken
    assert(synth.status.se_played == 1u && synth.status.se_dropped == 0u);
    assert(synth.status.active_se_count == 1u);

    midi_synth_advance(&synth, 1000u);
    assert(synth.status.active_se_count == 1u); // the sample is still going
    recorder.pcm_playing = false;               // it ends
    midi_synth_advance(&synth, 64u);
    assert(synth.status.active_se_count == 0u && used_instances() == 0u);
    assert(count_calls(CALL_PCM_STOP) == 0u);
}

static void test_se_pcm_gain_uses_all_volumes(void) {
    setup();
    synth_se_def_t def = with_pcm(1u, PCM_HIT, false);
    def.volume = 128u;
    def.pcm_volume = 64u;
    define_se(10u, &def);
    send(0xbfu, 7u, 100u);
    send(0x9fu, 10u, 100u);
    uint32_t gain = (uint32_t)(((uint32_t)100u * 127u * 32767u + 8064u) / 16129u);
    gain = (gain * 100u + 63u) / 127u;
    gain = (gain * 128u + 127u) / 255u;
    gain = (gain * 64u + 127u) / 255u;
    assert(last()->type == CALL_PCM_START && last()->gain == gain);

    // ch 15: the note shifts the layers only, never the PCM (no pitch param).
    send(0xceu, 10u, 0u);
    send(0x9eu, 72u, 127u);
    assert(last()->type == CALL_PCM_START && last()->pcm_id == PCM_HIT);
}

static void test_se_layers_and_pcm_play_together(void) {
    setup();
    const synth_se_def_t def = with_pcm(1u, PCM_COIN, true);
    define_se(10u, &def);
    send(0x9fu, 10u, 127u);
    assert(count_calls(CALL_SE_START) == 1u && count_calls(CALL_PCM_START) == 1u);
    assert(synth.status.active_se_count == 1u && reserved_voices() == 1u);

    // The layer ends first: the instance lives on for the PCM.
    recorder.voice_playing[find_call(CALL_SE_START, 0u)->voice] = false;
    midi_synth_advance(&synth, 64u);
    assert(reserved_voices() == 0u && synth.status.active_se_count == 1u);
    recorder.pcm_playing = false;
    midi_synth_advance(&synth, 64u);
    assert(synth.status.active_se_count == 0u);
}

static void test_se_pcm_priority(void) {
    setup();
    const synth_se_def_t strong = with_pcm(5u, PCM_EXPLOSION, false);
    const synth_se_def_t weak = with_pcm(2u, PCM_HIT, false);
    const synth_se_def_t equal = with_pcm(5u, PCM_COIN, false);
    const synth_se_def_t strong_layer = with_pcm(5u, PCM_ZAP, true);
    define_se(10u, &strong);
    define_se(11u, &weak);
    define_se(12u, &equal);
    define_se(13u, &strong_layer);

    send(0x9fu, 10u, 127u);
    assert(synth.status.se_pcm_skipped == 0u);
    // A weaker effect cannot take the PCM voice: nothing plays, it is counted.
    send(0x9fu, 11u, 127u);
    assert(count_calls(CALL_PCM_START) == 1u);
    assert(synth.status.se_pcm_skipped == 1u && synth.status.se_played == 1u);
    assert(used_instances() == 1u);
    // An equal priority wins: the old sample is cut, the new one starts.
    send(0x9fu, 12u, 127u);
    assert(count_calls(CALL_PCM_START) == 2u && count_calls(CALL_PCM_STOP) == 1u);
    assert(last()->pcm_id == PCM_COIN);
    assert(used_instances() == 1u && synth.status.se_played == 2u);
    // Only the PCM part is skipped for a weaker effect that also has a layer.
    send(0x9fu, 11u, 127u); // weak PCM-only again: skipped
    assert(synth.status.se_pcm_skipped == 2u);
    const synth_se_def_t weak_layer = with_pcm(2u, PCM_HIT, true);
    define_se(14u, &weak_layer);
    send(0x9fu, 14u, 127u);
    assert(count_calls(CALL_SE_START) == 1u && count_calls(CALL_PCM_START) == 2u);
    assert(synth.status.se_pcm_skipped == 3u && synth.status.se_played == 3u);
    // A stronger one takes the PCM from the PCM-only owner: that instance
    // ends; the weak layer's instance keeps its voice.
    send(0x9fu, 13u, 127u);
    assert(last()->type == CALL_PCM_START && last()->pcm_id == PCM_ZAP);
    assert(synth.status.active_se_count == 2u);
    for (unsigned i = 0u; i < MIDI_SYNTH_SE_MAX_INSTANCES; ++i) {
        assert(!synth.se[i].used || synth.se[i].slot != 12u);
    }
}

static void test_se_pcm_same_slot_restarts(void) {
    setup();
    const synth_se_def_t def = with_pcm(1u, PCM_HIT, true);
    define_se(10u, &def);
    send(0x9fu, 10u, 127u);
    send(0x9fu, 10u, 127u);
    assert(count_calls(CALL_PCM_START) == 2u && count_calls(CALL_PCM_STOP) == 1u);
    assert(synth.status.active_se_count == 1u && reserved_voices() == 1u);
    assert(synth.status.se_pcm_skipped == 0u);
}

static void test_se_pcm_busy_keeps_pcm_only_from_taking_voices(void) {
    // A PCM-only instance and two layered ones fit together.
    setup();
    const synth_se_def_t pcm = with_pcm(1u, PCM_HIT, false);
    const synth_se_def_t two = two_layers(1u, 0u);
    define_se(10u, &pcm);
    define_se(11u, &two);
    send(0x9fu, 10u, 127u);
    send(0x9fu, 11u, 127u);
    assert(reserved_voices() == 2u && used_instances() == 2u);
    assert(recorder.pcm_playing);
    assert(synth.status.se_dropped == 0u);
}

static void test_se_stop_all_stops_the_pcm(void) {
    setup();
    const synth_se_def_t def = with_pcm(1u, PCM_HIT, true);
    define_se(10u, &def);
    send(0x9fu, 10u, 127u);
    assert(recorder.pcm_playing);
    midi_synth_se_stop_all(&synth);
    assert(!recorder.pcm_playing && count_calls(CALL_PCM_STOP) == 1u);
    assert(synth.status.active_se_count == 0u && reserved_voices() == 0u);

    // Drums never stop it: CC 123 / 120 on ch 10 and all-notes-off leave it.
    send(0x9fu, 10u, 127u);
    send(0xb9u, 123u, 0u);
    midi_synth_all_notes_off(&synth);
    assert(recorder.pcm_playing);
}

static void test_se_unknown_pcm_id_is_skipped(void) {
    setup();
    synth_se_def_t def = with_pcm(1u, 200u, false);
    define_se(10u, &def);
    send(0x9fu, 10u, 127u);
    assert(recorder.count == 0u && synth.status.se_pcm_skipped == 1u);
    assert(synth.status.se_played == 0u && synth.status.se_dropped == 0u);

    def = with_pcm(1u, 200u, true); // the layer still plays
    define_se(11u, &def);
    send(0x9fu, 11u, 127u);
    assert(count_calls(CALL_SE_START) == 1u && count_calls(CALL_PCM_START) == 0u);
    assert(synth.status.se_pcm_skipped == 2u && synth.status.se_played == 1u);
}

static void test_se_reset_stops_effects_and_keeps_definitions(void) {
    setup();
    const synth_se_def_t def = two_layers(1u, 0u);
    define_se(10u, &def);
    send(0x9fu, 10u, 127u);
    assert(reserved_voices() == 2u);
    const unsigned cuts = count_calls(CALL_CUT);

    midi_synth_reset(&synth);
    assert(count_calls(CALL_CUT) == cuts + 2u);
    assert(reserved_voices() == 0u);
    assert(synth.status.active_se_count == 0u);
    assert(synth.status.se_played == 1u); // counters are kept

    // Definitions survived (also the built-in demo of slot 0).
    synth_se_def_t decoded;
    assert(synth_se_decode(&synth.se_bank, 10u, &decoded));
    assert(synth_se_decode(&synth.se_bank, 0u, &decoded));
    send(0x9fu, 10u, 127u);
    assert(last()->type == CALL_SE_START);
}

static void test_se_stop_hands_stolen_note_back(void) {
    setup();
    const synth_se_def_t def = one_layer(1u, 1u);
    define_se(10u, &def);
    send(0xb0u, MIDI_YIELD_CC, 127u);
    hold_notes(8u);
    send(0x9fu, 10u, 127u);
    assert(synth.status.stolen_note_count == 1u);
    midi_synth_reset(&synth); // 71 removes the notes too: nothing to resume
    assert(count_calls(CALL_RESUME) == 0u);
    assert(synth.status.logical_note_count == 0u);
    assert(reserved_voices() == 0u);
}

int main(void) {
    test_note_on_off_allocates_voices();
    test_same_held_note_reuses_its_voice();
    test_voice_stealing();
    test_pitch_bend();
    test_drums_on_channel_10();
    test_all_notes_off_controllers();
    test_program_change();
    test_volume_and_expression();
    test_ignored_messages();
    test_sound_effect_channels_are_not_notes();
    test_ninth_note_steals_and_victim_resumes();
    test_resume_uses_current_channel_values();
    test_released_victim_is_not_resumed();
    test_released_but_audible_victim_is_resumed();
    test_note_off_matches_logical_note();
    test_logical_note_table_overflow();
    test_yieldable_cc80_and_reset();
    test_reserve_voice();
    test_reserve_takes_yieldable_notes_only();
    test_reserve_takes_lowest_priority_yieldable();
    test_cc120_removes_and_cc123_releases_logical_notes();
    test_retrigger_of_silent_note();
    test_se_ch16_starts_on_a_free_voice();
    test_se_volume_cc_and_header_gain();
    test_se_two_layers_delay_and_release();
    test_se_with_one_free_voice_plays_layer_1_only();
    test_se_dropped_without_voices();
    test_se_takes_yieldable_notes_and_bgm_resumes();
    test_se_priority_preemption();
    test_se_same_slot_restarts_on_its_voices();
    test_se_pitched_channel_15();
    test_se_pcm_only_plays_and_finishes_with_the_sample();
    test_se_pcm_gain_uses_all_volumes();
    test_se_layers_and_pcm_play_together();
    test_se_pcm_priority();
    test_se_pcm_same_slot_restarts();
    test_se_pcm_busy_keeps_pcm_only_from_taking_voices();
    test_se_stop_all_stops_the_pcm();
    test_se_unknown_pcm_id_is_skipped();
    test_se_reset_stops_effects_and_keeps_definitions();
    test_se_stop_hands_stolen_note_back();
    puts("midi_synth tests passed");
    return 0;
}
