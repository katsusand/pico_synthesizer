#ifndef SYNTH_CONFIG_H
#define SYNTH_CONFIG_H

#include "wavetables.h"

// Sound settings shared by the synth core, the MIDI handling and the
// host tests. Pins and other board settings are in platform/board_config.h.

#define SYNTH_SAMPLE_RATE_HZ       32000u
#define SYNTH_WAVETABLE_BITS       10u
#define SYNTH_WAVETABLE_SIZE       (1u << SYNTH_WAVETABLE_BITS)
#define SYNTH_WAVETABLE_INDEX_MASK (SYNTH_WAVETABLE_SIZE - 1u)
#define SYNTH_PHASE_FRACTION_BITS  (32u - SYNTH_WAVETABLE_BITS)
#define SYNTH_VOICE_COUNT            8u
#define SYNTH_PERCUSSION_VOICE_COUNT 8u
// PCM voices 0..6 play the ch 10 drums (the oldest is stolen); the last one is
// dedicated to sound effects, which never take a drum voice (and drums never
// take it).
#define SYNTH_DRUM_VOICE_COUNT       7u
#define SYNTH_PCM_SE_VOICE           7u
#define SYNTH_DEFAULT_PITCH_BEND_RANGE_SEMITONES 2u
// Level plan (docs/game-sound.md, "音量"). A mixer gain of 1.0 is a 12-bit
// waveform (peak 2047) or a 16-bit PCM sample played as it is, and the output
// stage scales the mix by 8 (12 bits to 16 bits) times the master gain.
// A melodic voice at full volume, centered, lands at about -19 dBFS RMS
// (a 100 ms window of both channels). PCM samples are normalized by
// tools/generate_pcm_samples.py to the same loudness at unity gain; the PCM
// gain is 1/8 because a PCM sample is already 16-bit.
// With 8 voices at full level the mix can pass full scale; the limiter below
// brings it back.
#define SYNTH_VOICE_MIX_GAIN_Q15   16384u // 0.5 in Q1.15
#define SYNTH_PERCUSSION_MIX_GAIN_Q15 4096u // 0.125 in Q1.15
// Master volume of the whole mix, Q1.15 (32768 = 1.0, the most). Lower it to
// leave more headroom for the limiter.
#define SYNTH_MASTER_GAIN_Q15      32768u
// Limiter: the 64-frame block's peak (both channels) is brought down to this
// level when it is over it. The gain drops at once, so a block never goes over,
// and comes back over about 2^SHIFT blocks (2 ms each): 64 ms for 5.
#define SYNTH_LIMITER_THRESHOLD    32767
#define SYNTH_LIMITER_BLOCK_FRAMES 64u
#define SYNTH_LIMITER_RELEASE_SHIFT 5u
// Waveforms. The numbers are a contract: Programs and sound effect layers use
// them. 0 sine, 1..3 pulse (1/2, 1/4, 1/8), 4 triangle, 5 rising saw,
// 6 falling saw (all tables), 7 white noise, 8 PSG noise (15-bit LFSR, long
// period), 9 PSG noise (short period, metallic). PSG noise is clocked at 16x
// the note frequency, so the note number sets its colour.
// 10 pulse with a variable duty (sound effects set it per voice; a melodic
// patch uses SYNTH_VARIABLE_PULSE_DEFAULT_DUTY).
// 11 and up: tables made by tools/generate_wavetables.py (wavetables.h).
// The registry is in waveforms.[ch].
#define SYNTH_WAVEFORM_FIRST_EXTRA   11u
#define SYNTH_WAVEFORM_COUNT        (SYNTH_WAVEFORM_FIRST_EXTRA + \
                                     SYNTH_WAVETABLE_EXTRA_COUNT)
#define SYNTH_WAVEFORM_VARIABLE_PULSE 10u
// Duty of wave 10 as a fraction of the period, in 1/256 (128 = 50%).
#define SYNTH_VARIABLE_PULSE_DEFAULT_DUTY 128u
#define SYNTH_WAVEFORM_WHITE_NOISE   7u
#define SYNTH_WAVEFORM_PSG_NOISE     8u
#define SYNTH_WAVEFORM_PSG_NOISE_SHORT 9u
#define SYNTH_PULSE_PEAK_LEVEL     1448u // 2047 / sqrt(2), RMS-match sine

// A voice resumed after being stolen fades in over 4 ms (128 frames at
// 32 kHz); a power of two so that the render loop needs only a shift.
#define SYNTH_RESUME_FADE_SHIFT    7u
#define SYNTH_RESUME_FADE_FRAMES   (1u << SYNTH_RESUME_FADE_SHIFT)

#define SYNTH_ADSR_ATTACK_MS       20u
#define SYNTH_ADSR_DECAY_MS       180u
#define SYNTH_ADSR_SUSTAIN_Q15  22937u // 70% of Q1.15 full scale
#define SYNTH_ADSR_RELEASE_MS     300u

// Sound effect modulators (pitch slide, envelope end, duty, filter) step every
// SYNTH_CONTROL_FRAMES rendered frames: 64 frames = 2 ms at 32 kHz, the same
// as one DMA buffer. A power of two is not required; the render loop only
// counts.
#define SYNTH_CONTROL_FRAMES        64u
#define SYNTH_CONTROL_PERIOD_MS     2u

#define MIDI_PERCUSSION_CHANNEL      9u // MIDI channel 10, zero-based
#define MIDI_SE_PITCHED_CHANNEL     14u // MIDI channel 15: pitched sound effects
#define MIDI_SE_CHANNEL             15u // MIDI channel 16: sound effects

#endif
