#include "waveforms.h"

#include <stddef.h>

#define TABLE_ENTRY(number, label) \
    [number] = {SYNTH_WAVEFORM_KIND_TABLE, synth_wavetables[number], label}
#define COMPUTED_ENTRY(number, wave_kind, label) \
    [number] = {wave_kind, NULL, label}

_Static_assert(SYNTH_WAVETABLE_BASE_COUNT == 7u,
               "Waveforms 0..6 are the base tables");
_Static_assert(SYNTH_WAVEFORM_VARIABLE_PULSE + 1u == SYNTH_WAVEFORM_FIRST_EXTRA,
               "Generated tables start right after the variable pulse");

const synth_waveform_t synth_waveforms[SYNTH_WAVEFORM_COUNT] = {
    TABLE_ENTRY(0u, "sine"),
    TABLE_ENTRY(1u, "pulse 1/2"),
    TABLE_ENTRY(2u, "pulse 1/4"),
    TABLE_ENTRY(3u, "pulse 1/8"),
    TABLE_ENTRY(4u, "triangle"),
    TABLE_ENTRY(5u, "saw up"),
    TABLE_ENTRY(6u, "saw down"),
    COMPUTED_ENTRY(SYNTH_WAVEFORM_WHITE_NOISE,
                   SYNTH_WAVEFORM_KIND_WHITE_NOISE, "white noise"),
    COMPUTED_ENTRY(SYNTH_WAVEFORM_PSG_NOISE,
                   SYNTH_WAVEFORM_KIND_PSG_NOISE, "psg noise"),
    COMPUTED_ENTRY(SYNTH_WAVEFORM_PSG_NOISE_SHORT,
                   SYNTH_WAVEFORM_KIND_PSG_NOISE_SHORT, "psg noise short"),
    COMPUTED_ENTRY(SYNTH_WAVEFORM_VARIABLE_PULSE,
                   SYNTH_WAVEFORM_KIND_VARIABLE_PULSE, "variable pulse"),
    // Waveforms 11 and up, from the generated tables.
    SYNTH_WAVETABLE_EXTRA_DESCRIPTORS
};

const synth_waveform_t *synth_waveform_get(uint8_t waveform) {
    return &synth_waveforms[waveform < SYNTH_WAVEFORM_COUNT ? waveform : 0u];
}
