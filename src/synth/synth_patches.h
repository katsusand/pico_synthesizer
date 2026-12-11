#ifndef SYNTH_PATCHES_H
#define SYNTH_PATCHES_H

// MIDI program -> patch (waveform + ADSR). Plain C.
//
//   0..9    waveform 0..9 with the default ADSR (sustained sounds)
//   10..19  waveform 0..9 with a short decay and no sustain (plucks, effects)
//   20      waveform 10 with the default ADSR
//   21      waveform 10 with a short decay and no sustain
//   22..    for each wavetable waveform 11, 12, ... : a sustained Program, then
//           a plucked one (22 = wave 11 sustained, 23 = wave 11 plucked,
//           24 = wave 12 sustained, ..., 31 = wave 15 plucked)
//   others  program 0 (numbers 0..31 never change: songs depend on them)
//
// Waveform 10 (variable pulse) plays at a fixed 50% duty in a melodic patch.
//
// See SYNTH_WAVEFORM_COUNT in synth_config.h for the waveform numbers.

#include <stdint.h>

#include "synth_engine.h"

// 22 fixed Programs, then 2 per generated wavetable.
#define SYNTH_PATCH_COUNT (22u + 2u * SYNTH_WAVETABLE_EXTRA_COUNT)

const synth_patch_t *synth_patch_get(uint8_t program);

#endif
