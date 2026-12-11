#ifndef SYNTH_PATCHES_H
#define SYNTH_PATCHES_H

// MIDI program -> patch (waveform + ADSR). Plain C.
//
//   0..9    waveform 0..9 with the default ADSR (sustained sounds)
//   10..19  waveform 0..9 with a short decay and no sustain (plucks, effects)
//   20      waveform 10 with the default ADSR
//   21      waveform 10 with a short decay and no sustain
//   others  program 0 (numbers 0..19 never change: songs depend on them)
//
// Waveform 10 (variable pulse) plays at a fixed 50% duty in a melodic patch.
//
// See SYNTH_WAVEFORM_COUNT in synth_config.h for the waveform numbers.

#include <stdint.h>

#include "synth_engine.h"

#define SYNTH_PATCH_COUNT 22u

const synth_patch_t *synth_patch_get(uint8_t program);

#endif
