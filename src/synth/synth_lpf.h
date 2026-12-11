#ifndef SYNTH_LPF_H
#define SYNTH_LPF_H

#include <stdint.h>

// Coefficients of the sound effect one-pole low-pass filter,
//   y += ((x - y) * k) >> 15
// k = 1 - exp(-2 pi fc / 32000) in Q15. Index 1..255 sets the cutoff fc
// exponentially from 60 Hz (index 1) to 16 kHz (index 255); index 0 is
// "bypass" (the engine skips the filter) and holds 32767 only as a filler.
// Computed offline; the render path only does the table lookup.
extern const uint16_t synth_lpf_k_q15[256];

#endif
