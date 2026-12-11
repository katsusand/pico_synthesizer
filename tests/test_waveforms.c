#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "synth_engine.h"
#include "synth_patches.h"
#include "synth_se.h"
#include "waveforms.h"

// The formulas the renderer used before waveforms 0..6 became tables.
static int32_t old_value(uint8_t waveform, uint32_t index) {
    if (waveform == 0u) {
        return synth_wavetables[0][index];
    }
    if (waveform <= 3u) {
        return index < (SYNTH_WAVETABLE_SIZE >> waveform)
                   ? (int32_t)SYNTH_PULSE_PEAK_LEVEL
                   : -(int32_t)SYNTH_PULSE_PEAK_LEVEL;
    }
    if (waveform == 4u) {
        if (index < 256u) {
            return -2047 + ((int32_t)index * 4094 >> 8);
        }
        if (index < 512u) {
            return 2047 - ((int32_t)(index - 256u) * 4094 >> 8);
        }
        if (index < 768u) {
            return -2047 + ((int32_t)(index - 512u) * 4094 >> 8);
        }
        return 2047 - ((int32_t)(index - 768u) * 4094 >> 8);
    }
    if (waveform == 5u) {
        return -2047 + ((int32_t)index * 4094 >> 10);
    }
    return 2047 - ((int32_t)index * 4094 >> 10);
}

static void test_base_tables_equal_the_old_formulas(void) {
    for (uint8_t w = 0u; w <= 6u; ++w) {
        assert(synth_waveforms[w].kind == SYNTH_WAVEFORM_KIND_TABLE);
        for (uint32_t i = 0u; i < SYNTH_WAVETABLE_SIZE; ++i) {
            assert(synth_waveforms[w].table[i] == old_value(w, i));
        }
    }
    // The sine is round(2047 * sin(...)): symmetric, with the right extremes.
    assert(synth_wavetables[0][0] == 0 && synth_wavetables[0][256] == 2047);
    assert(synth_wavetables[0][768] == -2047);
}

static void test_registry_is_consistent(void) {
    assert(SYNTH_WAVEFORM_COUNT ==
           SYNTH_WAVEFORM_FIRST_EXTRA + SYNTH_WAVETABLE_EXTRA_COUNT);
    assert(SYNTH_WAVETABLE_COUNT ==
           SYNTH_WAVETABLE_BASE_COUNT + SYNTH_WAVETABLE_EXTRA_COUNT);
    assert(synth_waveforms[SYNTH_WAVEFORM_WHITE_NOISE].kind ==
           SYNTH_WAVEFORM_KIND_WHITE_NOISE);
    assert(synth_waveforms[SYNTH_WAVEFORM_PSG_NOISE].kind ==
           SYNTH_WAVEFORM_KIND_PSG_NOISE);
    assert(synth_waveforms[SYNTH_WAVEFORM_PSG_NOISE_SHORT].kind ==
           SYNTH_WAVEFORM_KIND_PSG_NOISE_SHORT);
    assert(synth_waveforms[SYNTH_WAVEFORM_VARIABLE_PULSE].kind ==
           SYNTH_WAVEFORM_KIND_VARIABLE_PULSE);
    for (unsigned w = 0u; w < SYNTH_WAVEFORM_COUNT; ++w) {
        const synth_waveform_t *entry = &synth_waveforms[w];
        assert(entry->name != NULL && entry->name[0] != '\0');
        if (entry->kind == SYNTH_WAVEFORM_KIND_TABLE) {
            assert(entry->table != NULL);
            int32_t peak = 0;
            for (unsigned i = 0u; i < SYNTH_WAVETABLE_SIZE; ++i) {
                const int32_t v = entry->table[i];
                peak = v < 0 ? (-v > peak ? -v : peak) : (v > peak ? v : peak);
            }
            assert(peak <= 2047 && peak > 1000);
        } else {
            assert(entry->table == NULL);
            assert(w >= 7u && w <= 10u);
        }
    }
    for (unsigned w = SYNTH_WAVEFORM_FIRST_EXTRA; w < SYNTH_WAVEFORM_COUNT; ++w) {
        assert(synth_waveforms[w].kind == SYNTH_WAVEFORM_KIND_TABLE);
        assert(synth_waveform_get((uint8_t)w) == &synth_waveforms[w]);
    }
    assert(synth_waveform_get(SYNTH_WAVEFORM_COUNT) == &synth_waveforms[0]);
    assert(synth_waveform_get(255u) == &synth_waveforms[0]);
}

static void test_programs_for_new_waveforms(void) {
    assert(SYNTH_PATCH_COUNT == 22u + 2u * SYNTH_WAVETABLE_EXTRA_COUNT);
    for (unsigned k = 0u; k < SYNTH_WAVETABLE_EXTRA_COUNT; ++k) {
        const synth_patch_t *sustained = synth_patch_get((uint8_t)(22u + 2u * k));
        const synth_patch_t *plucked = synth_patch_get((uint8_t)(23u + 2u * k));
        assert(sustained->waveform == SYNTH_WAVEFORM_FIRST_EXTRA + k);
        assert(plucked->waveform == SYNTH_WAVEFORM_FIRST_EXTRA + k);
        assert(sustained->sustain_q15 == SYNTH_ADSR_SUSTAIN_Q15);
        assert(plucked->sustain_q15 == 0u);
    }
    assert(synth_patch_get(SYNTH_PATCH_COUNT) == synth_patch_get(0u));
    assert(synth_patch_get(127u) == synth_patch_get(0u));
}

// Renders 2048 frames; returns a sum of absolute left samples and whether the
// result differs from the sine.
static int64_t render_sum(synth_engine_t *engine, int16_t *first_block) {
    uint32_t buffer[64];
    int64_t sum = 0;
    for (unsigned block = 0u; block < 32u; ++block) {
        synth_engine_render(engine, buffer, 64u);
        for (unsigned i = 0u; i < 64u; ++i) {
            const int16_t left = (int16_t)(uint16_t)(buffer[i] >> 16);
            sum += left < 0 ? -left : left;
            if (block == 0u) {
                first_block[i] = left;
            }
        }
    }
    return sum;
}

static void test_new_waveform_plays_through_program_and_se(void) {
    int16_t sine_block[64];
    synth_engine_t reference;
    synth_engine_init(&reference);
    synth_engine_note_on_patch(&reference, 0u, 60u, 127u, 64u,
                               synth_patch_get(0u), SYNTH_ADSR_LEVEL_MAX_Q15,
                               0, SYNTH_DEFAULT_PITCH_BEND_RANGE_SEMITONES);
    assert(render_sum(&reference, sine_block) > 0);

    for (unsigned w = SYNTH_WAVEFORM_FIRST_EXTRA; w < SYNTH_WAVEFORM_COUNT; ++w) {
        int16_t block[64];
        synth_engine_t engine;
        synth_engine_init(&engine);
        const uint8_t program = (uint8_t)(22u + 2u * (w - SYNTH_WAVEFORM_FIRST_EXTRA));
        synth_engine_note_on_patch(&engine, 0u, 60u, 127u, 64u,
                                   synth_patch_get(program),
                                   SYNTH_ADSR_LEVEL_MAX_Q15, 0,
                                   SYNTH_DEFAULT_PITCH_BEND_RANGE_SEMITONES);
        assert(engine.voices[0].waveform == w);
        assert(engine.voices[0].table == synth_waveforms[w].table);
        assert(render_sum(&engine, block) > 0);
        assert(memcmp(block, sine_block, sizeof block) != 0);

        // The same waveform from a sound effect layer.
        synth_se_layer_t layer;
        memset(&layer, 0, sizeof layer);
        layer.wave = (uint8_t)w;
        layer.volume = 255u;
        layer.pitch = (uint16_t)(60u << 8);
        layer.hold = 40u;
        layer.decay = 40u;
        synth_engine_t se_engine;
        synth_engine_init(&se_engine);
        synth_engine_se_start(&se_engine, 0u, &layer, 0,
                              SYNTH_ADSR_LEVEL_MAX_Q15, 64u);
        assert(se_engine.voices[0].waveform == w);
        assert(se_engine.voices[0].table == synth_waveforms[w].table);
        assert(render_sum(&se_engine, block) > 0);
    }

    // An invalid number in a layer plays as waveform 0.
    synth_se_layer_t layer;
    memset(&layer, 0, sizeof layer);
    layer.wave = SYNTH_WAVEFORM_COUNT;
    layer.volume = 255u;
    layer.pitch = (uint16_t)(60u << 8);
    layer.hold = 10u;
    synth_engine_t engine;
    synth_engine_init(&engine);
    synth_engine_se_start(&engine, 0u, &layer, 0, SYNTH_ADSR_LEVEL_MAX_Q15, 64u);
    assert(engine.voices[0].waveform == 0u);
    assert(engine.voices[0].table == synth_waveforms[0].table);
}

int main(void) {
    test_base_tables_equal_the_old_formulas();
    test_registry_is_consistent();
    test_programs_for_new_waveforms();
    test_new_waveform_plays_through_program_and_se();
    puts("waveforms tests passed");
    return 0;
}
