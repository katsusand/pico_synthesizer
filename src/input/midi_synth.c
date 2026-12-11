#include "midi_synth.h"

#include "synth_patches.h"
#include "synth_pitch.h"

static uint16_t channel_gain_q15(const midi_synth_t *synth, uint8_t channel) {
    const uint32_t product = (uint32_t)synth->channel_volume[channel] *
                             synth->channel_expression[channel];
    // 127 * 127 maps to exactly 32767 (unity).
    return (uint16_t)((product * SYNTH_ADSR_LEVEL_MAX_Q15 + 8064u) / 16129u);
}

static void reset_channels(midi_synth_t *synth) {
    for (unsigned channel = 0u; channel < MIDI_CHANNEL_COUNT; ++channel) {
        synth->channel_pitch_bend[channel] = SYNTH_MIDI_PITCH_BEND_CENTER;
        synth->channel_pitch_bend_range[channel] =
            MIDI_DEFAULT_PITCH_BEND_RANGE_SEMITONES;
        synth->channel_program[channel] = 0u;
        synth->channel_volume[channel] = MIDI_DEFAULT_CHANNEL_VOLUME;
        synth->channel_expression[channel] = MIDI_DEFAULT_EXPRESSION;
        synth->channel_yieldable[channel] = false;
    }
}

// Priority among BGM notes: key down over released, then newer over older.
static bool note_outranks(const midi_synth_note_t *a,
                          const midi_synth_note_t *b) {
    if (a->key_down != b->key_down) {
        return a->key_down;
    }
    return a->age > b->age;
}

static void refresh_status(midi_synth_t *synth) {
    uint8_t held = 0u;
    uint8_t logical = 0u;
    uint8_t stolen = 0u;
    for (unsigned i = 0u; i < MIDI_SYNTH_LOGICAL_NOTE_COUNT; ++i) {
        const midi_synth_note_t *note = &synth->notes[i];
        if (!note->used) {
            continue;
        }
        ++logical;
        if (note->key_down) {
            ++held;
        }
        if (note->voice < 0) {
            ++stolen;
        }
    }
    synth->status.active_note_count = held;
    synth->status.logical_note_count = logical;
    synth->status.stolen_note_count = stolen;
}

// The newest key-down note of this channel and note, or -1.
static int find_held_note(const midi_synth_t *synth,
                          uint8_t channel,
                          uint8_t note_number) {
    int selected = -1;
    for (unsigned i = 0u; i < MIDI_SYNTH_LOGICAL_NOTE_COUNT; ++i) {
        const midi_synth_note_t *note = &synth->notes[i];
        if (note->used && note->key_down && note->channel == channel &&
            note->note == note_number &&
            (selected < 0 || note->age >= synth->notes[selected].age)) {
            selected = (int)i;
        }
    }
    return selected;
}

static void output_note_off(midi_synth_t *synth, unsigned voice_index) {
    synth->output.note_off(synth->output.context, (uint8_t)voice_index);
}

// Removes a logical note. Its voice (if any) becomes free; the caller decides
// what happens to the sound.
static void remove_note(midi_synth_t *synth, unsigned note_index) {
    midi_synth_note_t *note = &synth->notes[note_index];
    if (note->voice >= 0) {
        synth->voices[note->voice] = (midi_synth_voice_t){0};
    }
    *note = (midi_synth_note_t){0};
    note->voice = -1;
}

static void assign_voice(midi_synth_t *synth,
                         unsigned note_index,
                         unsigned voice_index) {
    synth->voices[voice_index] = (midi_synth_voice_t){
        .owner = MIDI_VOICE_NOTE,
        .note = (uint8_t)note_index,
    };
    synth->notes[note_index].voice = (int8_t)voice_index;
}

static void resume_note(midi_synth_t *synth,
                        unsigned note_index,
                        unsigned voice_index) {
    midi_synth_note_t *note = &synth->notes[note_index];
    assign_voice(synth, note_index, voice_index);
    synth->output.resume(synth->output.context,
                         (uint8_t)voice_index,
                         note->note,
                         note->velocity,
                         64u,
                         note->patch,
                         channel_gain_q15(synth, note->channel),
                         synth->channel_pitch_bend[note->channel],
                         synth->channel_pitch_bend_range[note->channel],
                         &note->envelope);
}

static int find_free_voice(const midi_synth_t *synth) {
    for (unsigned i = 0u; i < SYNTH_VOICE_COUNT; ++i) {
        if (synth->voices[i].owner == MIDI_VOICE_FREE) {
            return (int)i;
        }
    }
    return -1;
}

// The voice playing the lowest-priority note. With yieldable_only, only notes
// of yieldable channels count. Returns -1 if there is none.
static int find_lowest_priority_voice(const midi_synth_t *synth,
                                      bool yieldable_only) {
    int selected = -1;
    for (unsigned i = 0u; i < SYNTH_VOICE_COUNT; ++i) {
        if (synth->voices[i].owner != MIDI_VOICE_NOTE) {
            continue;
        }
        const midi_synth_note_t *note = &synth->notes[synth->voices[i].note];
        if (yieldable_only && !synth->channel_yieldable[note->channel]) {
            continue;
        }
        if (selected < 0 ||
            note_outranks(&synth->notes[synth->voices[selected].note],
                          note)) {
            selected = (int)i;
        }
    }
    return selected;
}

// Gives free voices to the best silent notes that can still be heard.
static void fill_free_voices(midi_synth_t *synth) {
    for (;;) {
        const int voice_index = find_free_voice(synth);
        if (voice_index < 0) {
            return;
        }
        int selected = -1;
        for (unsigned i = 0u; i < MIDI_SYNTH_LOGICAL_NOTE_COUNT; ++i) {
            const midi_synth_note_t *note = &synth->notes[i];
            if (!note->used || note->voice >= 0) {
                continue;
            }
            if (!note->key_down && synth_adsr_level_q15(&note->envelope) == 0u) {
                continue;
            }
            if (selected < 0 || note_outranks(note, &synth->notes[selected])) {
                selected = (int)i;
            }
        }
        if (selected < 0) {
            return;
        }
        resume_note(synth, (unsigned)selected, (unsigned)voice_index);
    }
}

// A free table slot; else the oldest released note; else the oldest note.
// The note that was dropped stops sounding at once.
static unsigned acquire_note_slot(midi_synth_t *synth) {
    int released = -1;
    int oldest = -1;
    for (unsigned i = 0u; i < MIDI_SYNTH_LOGICAL_NOTE_COUNT; ++i) {
        const midi_synth_note_t *note = &synth->notes[i];
        if (!note->used) {
            return i;
        }
        if (!note->key_down &&
            (released < 0 || note->age < synth->notes[released].age)) {
            released = (int)i;
        }
        if (oldest < 0 || note->age < synth->notes[oldest].age) {
            oldest = (int)i;
        }
    }
    const unsigned dropped = (unsigned)(released >= 0 ? released : oldest);
    if (synth->notes[dropped].voice >= 0) {
        synth->output.voice_cut(synth->output.context,
                                (uint8_t)synth->notes[dropped].voice);
    }
    remove_note(synth, dropped);
    return dropped;
}

static void set_channel_pitch_bend(midi_synth_t *synth,
                                   uint8_t channel,
                                   int16_t pitch_bend) {
    synth->channel_pitch_bend[channel] = pitch_bend;
    for (unsigned voice_index = 0u;
         voice_index < SYNTH_VOICE_COUNT;
         ++voice_index) {
        if (synth->voices[voice_index].owner != MIDI_VOICE_NOTE ||
            synth->notes[synth->voices[voice_index].note].channel != channel) {
            continue;
        }
        synth->output.set_pitch_bend(synth->output.context,
                                     (uint8_t)voice_index,
                                     pitch_bend,
                                     synth->channel_pitch_bend_range[channel]);
    }
}

static void update_channel_gain(midi_synth_t *synth, uint8_t channel) {
    const uint16_t gain = channel_gain_q15(synth, channel);
    for (unsigned voice_index = 0u;
         voice_index < SYNTH_VOICE_COUNT;
         ++voice_index) {
        if (synth->voices[voice_index].owner != MIDI_VOICE_NOTE ||
            synth->notes[synth->voices[voice_index].note].channel != channel) {
            continue;
        }
        synth->output.set_gain(synth->output.context,
                               (uint8_t)voice_index,
                               gain);
    }
}

// Releases the key of a logical note: its shadow and, if it has one, its real
// voice. A note whose shadow is already idle is removed at once.
static void release_note(midi_synth_t *synth, unsigned note_index) {
    midi_synth_note_t *note = &synth->notes[note_index];
    note->key_down = false;
    synth_adsr_gate_off(&note->envelope);
    if (note->voice >= 0) {
        output_note_off(synth, (unsigned)note->voice);
    }
    if (note->envelope.stage == SYNTH_ADSR_IDLE) {
        remove_note(synth, note_index);
    }
}

// CC 123: releases the channel's notes. They keep their voices until the
// release has finished (midi_synth_advance() removes them).
static void release_channel(midi_synth_t *synth, uint8_t channel) {
    for (unsigned i = 0u; i < MIDI_SYNTH_LOGICAL_NOTE_COUNT; ++i) {
        if (synth->notes[i].used && synth->notes[i].channel == channel &&
            synth->notes[i].key_down) {
            release_note(synth, i);
        }
    }
    refresh_status(synth);
}

// CC 120: removes the channel's notes now. The real voices get a Note Off, so
// the audio layer's own release envelope still avoids a click.
static void sound_off_channel(midi_synth_t *synth, uint8_t channel) {
    for (unsigned i = 0u; i < MIDI_SYNTH_LOGICAL_NOTE_COUNT; ++i) {
        midi_synth_note_t *note = &synth->notes[i];
        if (!note->used || note->channel != channel) {
            continue;
        }
        if (note->voice >= 0) {
            output_note_off(synth, (unsigned)note->voice);
        }
        remove_note(synth, i);
    }
    fill_free_voices(synth);
    refresh_status(synth);
}

static void handle_note_off_for(midi_synth_t *synth,
                                uint8_t channel,
                                uint8_t note_number) {
    const int note_index = find_held_note(synth, channel, note_number);
    if (note_index >= 0) {
        release_note(synth, (unsigned)note_index);
        fill_free_voices(synth);
    }
    refresh_status(synth);
}

static void handle_note_on(midi_synth_t *synth,
                           uint8_t channel,
                           uint8_t note_number,
                           uint8_t velocity) {
    if (channel == MIDI_SE_PITCHED_CHANNEL || channel == MIDI_SE_CHANNEL) {
        // Sound effects are not implemented yet; do not play them as notes.
        return;
    }
    if (channel == MIDI_PERCUSSION_CHANNEL) {
        if (velocity == 0u) {
            ++synth->status.note_off_count;
            return;
        }

        percussion_sound_t sound;
        if (percussion_sound_from_midi_note(note_number, &sound)) {
            synth->output.percussion_trigger(synth->output.context,
                                             sound,
                                             velocity,
                                             64u);
            ++synth->status.note_on_count;
        }
        return;
    }

    if (velocity == 0u) {
        // MIDI defines Note On with velocity zero as Note Off.
        ++synth->status.note_off_count;
        handle_note_off_for(synth, channel, note_number);
        return;
    }

    // A Note On of a note that is still held strikes it again in its own
    // table entry (and on its own voice, if it has one).
    const int existing = find_held_note(synth, channel, note_number);
    const unsigned note_index =
        existing >= 0 ? (unsigned)existing : acquire_note_slot(synth);
    midi_synth_note_t *note = &synth->notes[note_index];

    // The real voice continues from its current level when it is struck
    // again (no click), so the new shadow starts from the same level.
    uint32_t carried_level = 0u;
    int voice_index = -1;
    if (existing >= 0) {
        carried_level = note->envelope.level_q16_16;
        voice_index = note->voice;
    }
    if (voice_index < 0) {
        voice_index = find_free_voice(synth);
        if (voice_index < 0) {
            // Take the voice of the lowest-priority note; the new note
            // outranks every other one. The victim keeps running silently.
            voice_index = find_lowest_priority_voice(synth, false);
            if (voice_index >= 0) {
                midi_synth_note_t *victim =
                    &synth->notes[synth->voices[voice_index].note];
                if (existing < 0) {
                    carried_level = victim->envelope.level_q16_16;
                }
                victim->voice = -1;
                synth->voices[voice_index] = (midi_synth_voice_t){0};
            }
        }
    }

    const synth_patch_t *patch = synth_patch_get(synth->channel_program[channel]);
    *note = (midi_synth_note_t){
        .used = true,
        .key_down = true,
        .channel = channel,
        .note = note_number,
        .velocity = velocity,
        .voice = -1,
        .age = ++synth->voice_age,
        .patch = patch,
    };
    synth_adsr_init(&note->envelope,
                    SYNTH_SAMPLE_RATE_HZ,
                    patch->attack_ms,
                    patch->decay_ms,
                    patch->sustain_q15,
                    patch->release_ms);
    note->envelope.level_q16_16 = carried_level;
    synth_adsr_gate_on(&note->envelope);

    if (voice_index >= 0) {
        assign_voice(synth, note_index, (unsigned)voice_index);
        synth->output.note_on(synth->output.context,
                              (uint8_t)voice_index,
                              note_number,
                              velocity,
                              64u,
                              patch,
                              channel_gain_q15(synth, channel),
                              synth->channel_pitch_bend[channel],
                              synth->channel_pitch_bend_range[channel]);
    }
    ++synth->status.note_on_count;
    refresh_status(synth);
}

static void handle_note_off(midi_synth_t *synth,
                            uint8_t channel,
                            uint8_t note_number) {
    if (channel == MIDI_SE_PITCHED_CHANNEL || channel == MIDI_SE_CHANNEL) {
        return; // Note Off is ignored on sound effect channels
    }
    if (channel == MIDI_PERCUSSION_CHANNEL) {
        ++synth->status.note_off_count;
        return;
    }

    if (find_held_note(synth, channel, note_number) < 0) {
        return;
    }
    handle_note_off_for(synth, channel, note_number);
    ++synth->status.note_off_count;
}

static void handle_control_change(midi_synth_t *synth,
                                  uint8_t channel,
                                  uint8_t controller,
                                  uint8_t value) {
    if (controller == 120u || controller == 123u) {
        // All Sound Off removes the channel's notes at once; All Notes Off
        // releases them. The audio layer keeps its configured release
        // envelope on the real voices to avoid clicks.
        if (channel == MIDI_PERCUSSION_CHANNEL) {
            synth->output.percussion_all_off(synth->output.context);
        } else {
            if (controller == 120u) {
                sound_off_channel(synth, channel);
            } else {
                release_channel(synth, channel);
            }
        }
    } else if (controller == MIDI_YIELD_CC) {
        synth->channel_yieldable[channel] = value >= MIDI_YIELD_THRESHOLD;
    } else if (controller == 121u) {
        // Reset All Controllers: pitch bend and expression (not volume, as
        // in GM).
        set_channel_pitch_bend(synth, channel, SYNTH_MIDI_PITCH_BEND_CENTER);
        synth->channel_expression[channel] = MIDI_DEFAULT_EXPRESSION;
        update_channel_gain(synth, channel);
    } else if (controller == 7u) {
        synth->channel_volume[channel] = value;
        update_channel_gain(synth, channel);
    } else if (controller == 11u) {
        synth->channel_expression[channel] = value;
        update_channel_gain(synth, channel);
    }
}

void midi_synth_init(midi_synth_t *synth, const midi_synth_output_t *output) {
    *synth = (midi_synth_t){0};
    for (unsigned i = 0u; i < MIDI_SYNTH_LOGICAL_NOTE_COUNT; ++i) {
        synth->notes[i].voice = -1;
    }
    synth->output = *output;
    reset_channels(synth);
}

bool midi_synth_dispatch(midi_synth_t *synth, const midi_message_t *message) {
    const uint8_t command = message->status & 0xf0u;
    const uint8_t channel = message->status & 0x0fu;

    switch (command) {
        case 0x80u:
            handle_note_off(synth, channel, message->data1);
            return true;
        case 0x90u:
            handle_note_on(synth, channel, message->data1, message->data2);
            return true;
        case 0xc0u:
            // Applies to the channel's next notes, as in GM.
            synth->channel_program[channel] = message->data1;
            ++synth->status.program_change_count;
            return true;
        case 0xb0u:
            handle_control_change(synth,
                                  channel,
                                  message->data1,
                                  message->data2);
            return true;
        case 0xe0u: {
            const uint16_t value =
                (uint16_t)message->data1 | ((uint16_t)message->data2 << 7u);
            const int16_t bend = (int16_t)value - 8192;
            set_channel_pitch_bend(synth, channel, bend);
            ++synth->status.pitch_bend_count;
            return true;
        }
        default:
            return false;
    }
}

void midi_synth_reset(midi_synth_t *synth) {
    midi_synth_all_notes_off(synth);
    reset_channels(synth);
    synth->voice_age = 0u;
}

void midi_synth_all_notes_off(midi_synth_t *synth) {
    for (unsigned i = 0u; i < MIDI_SYNTH_LOGICAL_NOTE_COUNT; ++i) {
        if (!synth->notes[i].used) {
            continue;
        }
        if (synth->notes[i].voice >= 0) {
            output_note_off(synth, (unsigned)synth->notes[i].voice);
        }
        remove_note(synth, i);
    }
    synth->output.percussion_all_off(synth->output.context);
    refresh_status(synth);
}

void midi_synth_advance(midi_synth_t *synth, uint32_t frames) {
    for (unsigned i = 0u; i < MIDI_SYNTH_LOGICAL_NOTE_COUNT; ++i) {
        midi_synth_note_t *note = &synth->notes[i];
        if (!note->used) {
            continue;
        }
        synth_adsr_advance(&note->envelope, frames);
        if (note->envelope.stage == SYNTH_ADSR_IDLE) {
            // Finished releasing: the real voice has finished with it too.
            remove_note(synth, i);
        }
    }
    fill_free_voices(synth);
    refresh_status(synth);
}

int midi_synth_reserve_voice(midi_synth_t *synth) {
    int voice_index = find_free_voice(synth);
    if (voice_index < 0) {
        voice_index = find_lowest_priority_voice(synth, true);
        if (voice_index < 0) {
            return -1;
        }
        synth->notes[synth->voices[voice_index].note].voice = -1;
        synth->output.voice_cut(synth->output.context, (uint8_t)voice_index);
    }
    synth->voices[voice_index] =
        (midi_synth_voice_t){.owner = MIDI_VOICE_RESERVED};
    refresh_status(synth);
    return voice_index;
}

void midi_synth_release_voice(midi_synth_t *synth, uint8_t voice) {
    if (voice >= SYNTH_VOICE_COUNT ||
        synth->voices[voice].owner != MIDI_VOICE_RESERVED) {
        return;
    }
    synth->voices[voice] = (midi_synth_voice_t){0};
    fill_free_voices(synth);
    refresh_status(synth);
}
