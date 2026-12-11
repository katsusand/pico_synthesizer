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
    uint8_t sound_effects = 0u;
    for (unsigned i = 0u; i < MIDI_SYNTH_SE_MAX_INSTANCES; ++i) {
        if (synth->se[i].used) {
            ++sound_effects;
        }
    }
    synth->status.active_se_count = sound_effects;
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

// --- Sound effects ------------------------------------------------------------
// A sound effect (ch 16 Note On, or ch 15 with a Program Change slot) takes
// one voice per layer from midi_synth_reserve_voice(), at most
// MIDI_SYNTH_SE_MAX_VOICES in total. The engine runs the layer's modulators;
// midi_synth_advance() starts a delayed layer 2 and gives voices back when
// their envelopes have ended.

static unsigned se_voice_count(const midi_synth_se_t *se) {
    unsigned count = 0u;
    for (unsigned i = 0u; i < SYNTH_SE_LAYER_COUNT; ++i) {
        if (se->layers[i].voice >= 0) {
            ++count;
        }
    }
    return count;
}

static unsigned se_voices_in_use(const midi_synth_t *synth) {
    unsigned count = 0u;
    for (unsigned i = 0u; i < MIDI_SYNTH_SE_MAX_INSTANCES; ++i) {
        if (synth->se[i].used) {
            count += se_voice_count(&synth->se[i]);
        }
    }
    return count;
}

// Gain = channel volume x expression x velocity x header volume x layer
// volume, each as a fraction of its maximum (Q15). Computed once at the start.
static uint16_t se_gain_q15(uint16_t channel_gain_q15,
                            uint8_t velocity,
                            uint8_t header_volume,
                            uint8_t layer_volume) {
    uint32_t gain = channel_gain_q15;
    gain = (gain * velocity + 63u) / 127u;
    gain = (gain * header_volume + 127u) / 255u;
    gain = (gain * layer_volume + 127u) / 255u;
    return (uint16_t)gain;
}

static void se_start_layer(midi_synth_t *synth,
                           const midi_synth_se_t *se,
                           const midi_synth_se_layer_t *entry) {
    synth->output.se_start(synth->output.context,
                           (uint8_t)entry->voice,
                           &entry->layer,
                           se->pitch_offset_q8,
                           entry->gain_q15,
                           64u);
}

// Stops a sound effect at once. Its voices go into pool (still reserved, for
// the caller to reuse) or, with pool NULL, back to the BGM.
static void se_stop(midi_synth_t *synth,
                    midi_synth_se_t *se,
                    uint8_t *pool,
                    unsigned *pool_count) {
    for (unsigned i = 0u; i < SYNTH_SE_LAYER_COUNT; ++i) {
        midi_synth_se_layer_t *entry = &se->layers[i];
        if (entry->voice < 0) {
            continue;
        }
        const uint8_t voice = (uint8_t)entry->voice;
        entry->voice = -1;
        if (!entry->pending) {
            synth->output.voice_cut(synth->output.context, voice);
        }
        if (pool != NULL) {
            pool[(*pool_count)++] = voice;
        } else {
            midi_synth_release_voice(synth, voice);
        }
    }
    if (se->pcm) {
        synth->output.pcm_se_stop(synth->output.context);
        se->pcm = false;
    }
    se->used = false;
}

// The sound effect to take over: the lowest priority among those not above
// `priority`, the oldest on a tie. Returns -1 if there is none.
static int se_find_victim(const midi_synth_t *synth, uint8_t priority) {
    int selected = -1;
    for (unsigned i = 0u; i < MIDI_SYNTH_SE_MAX_INSTANCES; ++i) {
        const midi_synth_se_t *se = &synth->se[i];
        // An instance with only the PCM has no voice to give.
        if (!se->used || se->priority > priority ||
            se_voice_count(se) == 0u) {
            continue;
        }
        if (selected < 0 || se->priority < synth->se[selected].priority ||
            (se->priority == synth->se[selected].priority &&
             se->age < synth->se[selected].age)) {
            selected = (int)i;
        }
    }
    return selected;
}

// The instance that holds the PCM voice, or -1. An instance whose sample has
// ended (se_service has not noticed yet) lets go of it here.
static int se_pcm_owner(midi_synth_t *synth) {
    const bool sounding = synth->output.pcm_se_active(synth->output.context);
    int owner = -1;
    for (unsigned i = 0u; i < MIDI_SYNTH_SE_MAX_INSTANCES; ++i) {
        midi_synth_se_t *se = &synth->se[i];
        if (!se->used || !se->pcm) {
            continue;
        }
        if (sounding) {
            owner = (int)i;
        } else {
            se->pcm = false;
            if (se_voice_count(se) == 0u) {
                se->used = false;
            }
        }
    }
    return owner;
}

// Takes the PCM voice away from an instance; the instance ends if that was
// all it had left.
static void se_stop_pcm(midi_synth_t *synth, midi_synth_se_t *se) {
    synth->output.pcm_se_stop(synth->output.context);
    se->pcm = false;
    if (se_voice_count(se) == 0u) {
        se->used = false;
    }
}

static void se_play(midi_synth_t *synth,
                    uint8_t slot,
                    int16_t pitch_offset_q8,
                    uint8_t velocity,
                    uint8_t channel) {
    synth_se_def_t def;
    if (!synth_se_decode(&synth->se_bank, slot, &def)) {
        return; // undefined slot
    }
    uint8_t used_layers[SYNTH_SE_LAYER_COUNT];
    unsigned needed = 0u;
    if ((def.flags & SYNTH_SE_FLAG_LAYER1) != 0u) {
        used_layers[needed++] = 0u;
    }
    if ((def.flags & SYNTH_SE_FLAG_LAYER2) != 0u) {
        used_layers[needed++] = 1u;
    }
    bool want_pcm = (def.flags & SYNTH_SE_FLAG_PCM) != 0u;
    if (want_pcm && pcm_sample_get(def.pcm_id) == NULL) {
        want_pcm = false; // unknown sample: no PCM part
        ++synth->status.se_pcm_skipped;
    }
    if (needed == 0u && !want_pcm) {
        return;
    }

    // The same slot again: the old sound stops, its voices carry over.
    uint8_t pool[SYNTH_SE_LAYER_COUNT];
    unsigned pool_count = 0u;
    for (unsigned i = 0u; i < MIDI_SYNTH_SE_MAX_INSTANCES; ++i) {
        if (synth->se[i].used && synth->se[i].slot == slot) {
            se_stop(synth, &synth->se[i], pool, &pool_count);
        }
    }

    // Free voices, then voices of yieldable BGM notes; if still short, take
    // over a sound effect that is not stronger (its whole instance).
    uint8_t voices[SYNTH_SE_LAYER_COUNT];
    unsigned got = 0u;
    unsigned in_use = se_voices_in_use(synth);
    for (;;) {
        while (got < needed && pool_count > 0u) {
            voices[got++] = pool[--pool_count];
        }
        while (got < needed && in_use + got < MIDI_SYNTH_SE_MAX_VOICES) {
            const int voice = midi_synth_reserve_voice(synth);
            if (voice < 0) {
                break;
            }
            voices[got++] = (uint8_t)voice;
        }
        if (got >= needed) {
            break;
        }
        const int victim = se_find_victim(synth, def.priority);
        if (victim < 0) {
            break;
        }
        in_use -= se_voice_count(&synth->se[victim]);
        se_stop(synth, &synth->se[victim], pool, &pool_count);
    }
    while (pool_count > 0u) {
        midi_synth_release_voice(synth, pool[--pool_count]);
    }

    // The PCM voice: free, or taken from an instance that is not stronger
    // (priority higher or equal wins); otherwise the PCM part is skipped.
    bool play_pcm = false;
    if (want_pcm) {
        const int owner = se_pcm_owner(synth);
        if (owner < 0) {
            play_pcm = true;
        } else if (synth->se[owner].priority <= def.priority) {
            se_stop_pcm(synth, &synth->se[owner]);
            play_pcm = true;
        } else {
            ++synth->status.se_pcm_skipped;
        }
    }

    midi_synth_se_t *se = NULL;
    for (unsigned i = 0u; i < MIDI_SYNTH_SE_MAX_INSTANCES && (got > 0u || play_pcm);
         ++i) {
        if (!synth->se[i].used) {
            se = &synth->se[i];
            break;
        }
    }
    if (se == NULL) {
        // Nothing to play (no voice and no PCM), or, impossibly, no free
        // instance.
        while (got > 0u) {
            midi_synth_release_voice(synth, voices[--got]);
        }
        if (needed > 0u) {
            ++synth->status.se_dropped;
        }
        refresh_status(synth);
        return;
    }

    // With fewer voices than layers only the first layers play (layer 1 first).
    *se = (midi_synth_se_t){
        .used = true,
        .slot = slot,
        .priority = def.priority,
        .age = ++synth->se_age,
        .pitch_offset_q8 = pitch_offset_q8,
    };
    for (unsigned i = 0u; i < SYNTH_SE_LAYER_COUNT; ++i) {
        se->layers[i].voice = -1;
    }
    const uint16_t channel_gain = channel_gain_q15(synth, channel);
    for (unsigned k = 0u; k < got; ++k) {
        const unsigned layer_index = used_layers[k];
        midi_synth_se_layer_t *entry = &se->layers[k];
        entry->voice = (int8_t)voices[k];
        entry->layer = def.layers[layer_index];
        entry->gain_q15 = se_gain_q15(channel_gain, velocity, def.volume,
                                      entry->layer.volume);
        entry->delay_frames =
            layer_index == 1u
                ? (uint32_t)def.layer2_delay * SYNTH_CONTROL_FRAMES
                : 0u;
        entry->pending = entry->delay_frames != 0u;
        if (!entry->pending) {
            se_start_layer(synth, se, entry);
        }
    }
    if (play_pcm) {
        se->pcm = true;
        synth->output.pcm_se_start(
            synth->output.context,
            def.pcm_id,
            se_gain_q15(channel_gain, velocity, def.volume, def.pcm_volume),
            64u);
    }
    ++synth->status.se_played;
    refresh_status(synth);
}

// Called from midi_synth_advance(): starts layers whose delay has passed and
// gives back the voices of layers that have ended.
static void se_service(midi_synth_t *synth, uint32_t frames) {
    for (unsigned i = 0u; i < MIDI_SYNTH_SE_MAX_INSTANCES; ++i) {
        midi_synth_se_t *se = &synth->se[i];
        if (!se->used) {
            continue;
        }
        for (unsigned k = 0u; k < SYNTH_SE_LAYER_COUNT; ++k) {
            midi_synth_se_layer_t *entry = &se->layers[k];
            if (entry->voice < 0) {
                continue;
            }
            if (entry->pending) {
                if (frames >= entry->delay_frames) {
                    entry->pending = false;
                    entry->delay_frames = 0u;
                    se_start_layer(synth, se, entry);
                } else {
                    entry->delay_frames -= frames;
                }
            } else if (!synth->output.voice_active(synth->output.context,
                                                   (uint8_t)entry->voice)) {
                const uint8_t voice = (uint8_t)entry->voice;
                entry->voice = -1;
                midi_synth_release_voice(synth, voice);
            }
        }
        if (se->pcm && !synth->output.pcm_se_active(synth->output.context)) {
            se->pcm = false; // the sample has ended
        }
        if (se_voice_count(se) == 0u && !se->pcm) {
            se->used = false;
        }
    }
}

static void handle_note_on(midi_synth_t *synth,
                           uint8_t channel,
                           uint8_t note_number,
                           uint8_t velocity) {
    if (channel == MIDI_SE_CHANNEL) {
        // ch 16: note = slot, velocity = volume (0 would be a Note Off,
        // which is ignored).
        if (velocity != 0u) {
            se_play(synth, note_number, 0, velocity, channel);
        }
        return;
    }
    if (channel == MIDI_SE_PITCHED_CHANNEL) {
        // ch 15: the channel's Program Change selects the slot; the note
        // shifts the pitch by (note - 60) semitones.
        if (velocity != 0u) {
            se_play(synth,
                    synth->channel_program[channel],
                    (int16_t)(((int)note_number - 60) * 256),
                    velocity,
                    channel);
        }
        return;
    }
    if (channel == MIDI_PERCUSSION_CHANNEL) {
        if (velocity == 0u) {
            ++synth->status.note_off_count;
            return;
        }

        uint8_t pcm_id;
        if (pcm_drum_from_midi_note(note_number, &pcm_id)) {
            synth->output.percussion_trigger(synth->output.context,
                                             pcm_id,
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
    synth_se_bank_init(&synth->se_bank);
    for (unsigned i = 0u; i < MIDI_SYNTH_SE_MAX_INSTANCES; ++i) {
        for (unsigned k = 0u; k < SYNTH_SE_LAYER_COUNT; ++k) {
            synth->se[i].layers[k].voice = -1;
        }
    }
    reset_channels(synth);
}

bool midi_synth_se_define(midi_synth_t *synth,
                          uint8_t slot,
                          uint8_t offset,
                          const uint8_t *data,
                          uint8_t length) {
    return synth_se_bank_write(&synth->se_bank, slot, offset, data, length);
}

void midi_synth_se_stop_all(midi_synth_t *synth) {
    for (unsigned i = 0u; i < MIDI_SYNTH_SE_MAX_INSTANCES; ++i) {
        if (synth->se[i].used) {
            se_stop(synth, &synth->se[i], NULL, NULL);
        }
    }
    refresh_status(synth);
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
    // Notes first: the sound effects' voices then have no stolen note to
    // bring back.
    midi_synth_all_notes_off(synth);
    midi_synth_se_stop_all(synth);
    reset_channels(synth);
    synth->voice_age = 0u;
    synth->se_age = 0u;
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
    se_service(synth, frames);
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
