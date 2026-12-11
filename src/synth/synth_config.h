#ifndef SYNTH_CONFIG_H
#define SYNTH_CONFIG_H

// Sound settings shared by the synth core, the MIDI handling and the
// host tests. Pins and other board settings are in platform/board_config.h.

#define SYNTH_SAMPLE_RATE_HZ       32000u
#define SYNTH_WAVETABLE_BITS       10u
#define SYNTH_WAVETABLE_SIZE       (1u << SYNTH_WAVETABLE_BITS)
#define SYNTH_WAVETABLE_INDEX_MASK (SYNTH_WAVETABLE_SIZE - 1u)
#define SYNTH_PHASE_FRACTION_BITS  (32u - SYNTH_WAVETABLE_BITS)
#define SYNTH_VOICE_COUNT            8u
#define SYNTH_PERCUSSION_VOICE_COUNT 8u
#define SYNTH_DEFAULT_PITCH_BEND_RANGE_SEMITONES 2u
// Fixed 8-voice headroom. With the renderer's 12-bit-to-16-bit output scale
// and equal-power pan, this keeps even full-level hard-panned unison voices
// within the signed 16-bit output range before the final safety clamp.
#define SYNTH_VOICE_MIX_GAIN_Q15   8192u // 0.25 in Q1.15
#define SYNTH_PERCUSSION_MIX_GAIN_Q15 4096u // 0.125 in Q1.15
// Waveforms: 0 sine, 1..3 pulse (1/2, 1/4, 1/8), 4 triangle, 5 rising saw,
// 6 falling saw, 7 white noise, 8 PSG noise (15-bit LFSR, long period),
// 9 PSG noise (short period, metallic). PSG noise is clocked at 16x the note
// frequency, so the note number sets its colour.
#define SYNTH_WAVEFORM_COUNT        10u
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

#define MIDI_PERCUSSION_CHANNEL      9u // MIDI channel 10, zero-based
#define MIDI_SE_PITCHED_CHANNEL     14u // MIDI channel 15: pitched sound effects
#define MIDI_SE_CHANNEL             15u // MIDI channel 16: sound effects

#endif
