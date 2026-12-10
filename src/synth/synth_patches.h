#ifndef SYNTH_PATCHES_H
#define SYNTH_PATCHES_H

// MIDI program -> patch (waveform + ADSR). Plain C.
//
//   0..9    waveform 0..9 with the default ADSR (sustained sounds)
//   10..19  waveform 0..9 with a short decay and no sustain (plucks, effects)
//   others  program 0
//
// See SYNTH_WAVEFORM_COUNT in synth_config.h for the waveform numbers.

#include <stdint.h>

#include "synth_engine.h"

#define SYNTH_PATCH_COUNT 20u

const synth_patch_t *synth_patch_get(uint8_t program);

#endif
