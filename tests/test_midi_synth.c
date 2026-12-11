#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "midi_synth.h"
#include "synth_patches.h"
#include "synth_pitch.h"

typedef enum {
    CALL_NOTE_ON,
    CALL_NOTE_OFF,
    CALL_SET_GAIN,
    CALL_PITCH_BEND,
    CALL_PERCUSSION,
    CALL_PERCUSSION_ALL_OFF,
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
    percussion_sound_t sound;
} call_t;

typedef struct {
    call_t calls[64];
    unsigned count;
} recorder_t;

static call_t *push(void *context, call_type_t type) {
    recorder_t *recorder = context;
    assert(recorder->count < 64u);
    call_t *call = &recorder->calls[recorder->count++];
    memset(call, 0, sizeof(*call));
    call->type = type;
    return call;
}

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

static void rec_percussion(void *context, percussion_sound_t sound,
                           uint8_t velocity, uint8_t pan) {
    call_t *call = push(context, CALL_PERCUSSION);
    call->sound = sound;
    call->velocity = velocity;
    call->pan = pan;
}

static void rec_percussion_all_off(void *context) {
    push(context, CALL_PERCUSSION_ALL_OFF);
}

static recorder_t recorder;
static midi_synth_t synth;

static void setup(void) {
    memset(&recorder, 0, sizeof(recorder));
    const midi_synth_output_t output = {
        .context = &recorder,
        .note_on = rec_note_on,
        .note_off = rec_note_off,
        .set_gain = rec_set_gain,
        .set_pitch_bend = rec_pitch_bend,
        .percussion_trigger = rec_percussion,
        .percussion_all_off = rec_percussion_all_off,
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
    assert(last()->sound == PERCUSSION_BASS_DRUM);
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

    assert(send(0xb0u, 123u, 0u));
    assert(recorder.calls[3].type == CALL_NOTE_OFF &&
           recorder.calls[3].voice == 0u);
    assert(recorder.calls[4].type == CALL_NOTE_OFF &&
           recorder.calls[4].voice == 1u);
    assert(recorder.count == 5u);
    assert(synth.status.active_note_count == 1u);

    // Released channel voices are free again: the next note takes voice 0.
    send(0x90u, 72u, 100u);
    assert(last()->voice == 0u);

    midi_synth_all_notes_off(&synth);
    assert(last()->type == CALL_PERCUSSION_ALL_OFF);
    assert(synth.status.active_note_count == 0u);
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

// Channels 15 and 16 are sound effect channels (not implemented yet): their
// notes must not play as melodic notes.
static void test_sound_effect_channels_are_silent(void) {
    setup();
    send(0x9eu, 60u, 100u);
    send(0x9fu, 3u, 100u);
    send(0x8eu, 60u, 0u);
    send(0x8fu, 3u, 0u);
    assert(recorder.count == 0u);
    assert(synth.status.active_note_count == 0u);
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
    test_sound_effect_channels_are_silent();
    puts("midi_synth tests passed");
    return 0;
}
