# Extra wavetables for tools/generate_wavetables.py (waveforms 11 and up).
# One table per line, in waveform-number order; the first line is waveform 11.
# Never reorder or delete a line that has shipped: songs and sound effects
# refer to the waveform numbers.
#
#   name: harmonics=a1,a2,a3,...  [level=rms|peak]
#       sum of sine harmonics; a_n is the amplitude of harmonic n (1 = the
#       fundamental, at most 512 values)
#   name: pulse=DUTY harmonics=N  [level=rms|peak]
#       a pulse (0 < DUTY < 1) with only the first N harmonics (band-limited)
#   name: wav=PATH.wav            [level=rms|peak]
#       one cycle from a 16-bit mono WAV (any length; path relative to this
#       file); resampled to 1024 points
#
# level=rms (default) scales the table to the RMS of the sine (about 1447),
# unless that would pass the 12-bit peak (2047); level=peak scales the peak
# to 2047. See docs/wavetables.md.

organ:    harmonics=1,0.5,0.25,0,0.1
bright:   harmonics=1,0.5,0.33,0.25,0.2,0.17,0.14,0.12
hollow:   harmonics=1,0,0.33,0,0.2,0,0.14,0,0.11
bell:     harmonics=1,0,0.3,0.6,0,0.5,0,0.4,0,0.3,0,0,0.2
pulse25:  pulse=0.25 harmonics=12
