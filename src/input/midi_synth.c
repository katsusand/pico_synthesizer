#include "midi_synth.h"

#include <limits.h>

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
    }
}

static int find_held_voice(const midi_synth_t *synth,
                           uint8_t channel,
                           uint8_t note) {
    int selected = -1;
    uint32_t newest_age = 0u;
    for (unsigned voice_index = 0u;
         voice_index < SYNTH_VOICE_COUNT;
         ++voice_index) {
        const midi_synth_voice_t *voice = &synth->voices[voice_index];
        if (voice->allocated && voice->key_down && voice->channel == channel &&
            voice->note == note &&
            (selected < 0 || voice->age >= newest_age)) {
            selected = (int)voice_index;
            newest_age = voice->age;
        }
    }
    return selected;
}

static int find_oldest_voice(const midi_synth_t *synth, bool released_only) {
    int selected = -1;
    uint32_t oldest_age = UINT_MAX;
    for (unsigned voice_index = 0u;
         voice_index < SYNTH_VOICE_COUNT;
         ++voice_index) {
        const midi_synth_voice_t *voice = &synth->voices[voice_index];
        if (!voice->allocated || (released_only && voice->key_down)) {
            continue;
        }
        if (selected < 0 || voice->age < oldest_age) {
            selected = (int)voice_index;
            oldest_age = voice->age;
        }
    }
    return selected;
}

static int find_voice_for_note(const midi_synth_t *synth) {
    for (unsigned voice_index = 0u;
         voice_index < SYNTH_VOICE_COUNT;
         ++voice_index) {
        if (!synth->voices[voice_index].allocated) {
            return (int)voice_index;
        }
    }

    int selected = find_oldest_voice(synth, true);
    if (selected >= 0) {
        return selected;
    }

    // All voices are held. Steal the oldest held voice; the audio layer
    // retriggers it at the new note without an extra allocation.
    uint32_t oldest_age = UINT_MAX;
    for (unsigned voice_index = 0u;
         voice_index < SYNTH_VOICE_COUNT;
         ++voice_index) {
        if (synth->voices[voice_index].age < oldest_age) {
            selected = (int)voice_index;
            oldest_age = synth->voices[voice_index].age;
        }
    }
    return selected;
}

static void refresh_active_note_count(midi_synth_t *synth) {
    uint8_t count = 0u;
    for (unsigned voice_index = 0u;
         voice_index < SYNTH_VOICE_COUNT;
         ++voice_index) {
        if (synth->voices[voice_index].allocated &&
            synth->voices[voice_index].key_down) {
            ++count;
        }
    }
    synth->status.active_note_count = count;
}

static void output_note_off(midi_synth_t *synth, unsigned voice_index) {
    synth->output.note_off(synth->output.context, (uint8_t)voice_index);
}

static void set_channel_pitch_bend(midi_synth_t *synth,
                                   uint8_t channel,
                                   int16_t pitch_bend) {
    synth->channel_pitch_bend[channel] = pitch_bend;
    for (unsigned voice_index = 0u;
         voice_index < SYNTH_VOICE_COUNT;
         ++voice_index) {
        if (!synth->voices[voice_index].allocated ||
            synth->voices[voice_index].channel != channel) {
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
        if (!synth->voices[voice_index].allocated ||
            synth->voices[voice_index].channel != channel) {
            continue;
        }
        synth->output.set_gain(synth->output.context,
                               (uint8_t)voice_index,
                               gain);
    }
}

static void release_channel(midi_synth_t *synth, uint8_t channel) {
    for (unsigned voice_index = 0u;
         voice_index < SYNTH_VOICE_COUNT;
         ++voice_index) {
        midi_synth_voice_t *voice = &synth->voices[voice_index];
        if (!voice->allocated || voice->channel != channel) {
            continue;
        }
        output_note_off(synth, voice_index);
        voice->allocated = false;
        voice->key_down = false;
    }
    refresh_active_note_count(synth);
}

static void handle_note_on(midi_synth_t *synth,
                           uint8_t channel,
                           uint8_t note,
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
        if (percussion_sound_from_midi_note(note, &sound)) {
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
        const int voice_index = find_held_voice(synth, channel, note);
        if (voice_index >= 0) {
            output_note_off(synth, (unsigned)voice_index);
            synth->voices[voice_index].key_down = false;
        }
        refresh_active_note_count(synth);
        return;
    }

    const int existing_voice = find_held_voice(synth, channel, note);
    const int voice_index = existing_voice >= 0 ? existing_voice
                                                : find_voice_for_note(synth);
    if (voice_index < 0) {
        return;
    }

    synth->voices[voice_index] = (midi_synth_voice_t){
        .allocated = true,
        .key_down = true,
        .channel = channel,
        .note = note,
        .age = ++synth->voice_age,
    };
    synth->output.note_on(synth->output.context,
                          (uint8_t)voice_index,
                          note,
                          velocity,
                          64u,
                          synth_patch_get(synth->channel_program[channel]),
                          channel_gain_q15(synth, channel),
                          synth->channel_pitch_bend[channel],
                          synth->channel_pitch_bend_range[channel]);
    ++synth->status.note_on_count;
    refresh_active_note_count(synth);
}

static void handle_note_off(midi_synth_t *synth,
                            uint8_t channel,
                            uint8_t note) {
    if (channel == MIDI_SE_PITCHED_CHANNEL || channel == MIDI_SE_CHANNEL) {
        return; // Note Off is ignored on sound effect channels
    }
    if (channel == MIDI_PERCUSSION_CHANNEL) {
        ++synth->status.note_off_count;
        return;
    }

    const int voice_index = find_held_voice(synth, channel, note);
    if (voice_index < 0) {
        return;
    }
    output_note_off(synth, (unsigned)voice_index);
    synth->voices[voice_index].key_down = false;
    ++synth->status.note_off_count;
    refresh_active_note_count(synth);
}

static void handle_control_change(midi_synth_t *synth,
                                  uint8_t channel,
                                  uint8_t controller,
                                  uint8_t value) {
    if (controller == 120u || controller == 123u) {
        // All Sound Off and All Notes Off both release our active voices. The
        // audio layer keeps its configured release envelope to avoid clicks.
        if (channel == MIDI_PERCUSSION_CHANNEL) {
            synth->output.percussion_all_off(synth->output.context);
        } else {
            release_channel(synth, channel);
        }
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
    for (unsigned voice_index = 0u;
         voice_index < SYNTH_VOICE_COUNT;
         ++voice_index) {
        if (!synth->voices[voice_index].allocated) {
            continue;
        }
        output_note_off(synth, voice_index);
        synth->voices[voice_index] = (midi_synth_voice_t){0};
    }
    synth->output.percussion_all_off(synth->output.context);
    refresh_active_note_count(synth);
}
