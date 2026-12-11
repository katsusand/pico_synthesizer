#!/usr/bin/env bash
# Builds and runs the host tests with AddressSanitizer and UBSan.
# Usage: bash tests/run.sh   (from anywhere)
set -euo pipefail

root="$(cd "$(dirname "$0")/.." && pwd)"
out="${TMPDIR:-/tmp}/pico_synthesizer_tests"
mkdir -p "$out"

cc_flags=(-std=c11 -Wall -Wextra -Werror -g -O1
          -fsanitize=address,undefined -fno-omit-frame-pointer
          -I"$root/src/synth" -I"$root/src/input")

# Sources under src/; the platform layer needs the Pico SDK and is not tested.
engine_sources=(synth/synth_engine.c synth/synth_patches.c synth/synth_adsr.c
                synth/synth_pitch.c synth/synth_se.c synth/synth_lpf.c
                synth/waveforms.c synth/wavetables.c synth/pcm_samples.c synth/ima_adpcm.c)

build_and_run() {
    local name="$1"
    shift
    local sources=()
    for source in "$@"; do
        case "$source" in
            tests/*) sources+=("$root/$source") ;;
            *) sources+=("$root/src/$source") ;;
        esac
    done
    cc "${cc_flags[@]}" "${sources[@]}" -o "$out/$name"
    "$out/$name"
}

build_and_run test_midi_parser tests/test_midi_parser.c input/midi_parser.c
build_and_run test_synth_adsr tests/test_synth_adsr.c synth/synth_adsr.c
build_and_run test_synth_pitch tests/test_synth_pitch.c synth/synth_pitch.c
build_and_run test_ima_adpcm tests/test_ima_adpcm.c synth/ima_adpcm.c \
    synth/pcm_samples.c
build_and_run test_waveforms tests/test_waveforms.c "${engine_sources[@]}"
build_and_run test_synth_engine tests/test_synth_engine.c \
    "${engine_sources[@]}"
build_and_run test_midi_synth tests/test_midi_synth.c input/midi_synth.c \
    "${engine_sources[@]}"
build_and_run test_synth_se tests/test_synth_se.c input/midi_synth.c \
    "${engine_sources[@]}"
build_and_run test_cyd_packet tests/test_cyd_packet.c input/cyd_packet.c

# The committed wavetables must be what the generator makes now.
python3 -I "$root/tools/generate_wavetables.py" --out-dir "$out/wavetables" \
    2>/dev/null
for f in wavetables.c wavetables.h; do
    cmp "$out/wavetables/$f" "$root/src/synth/$f" || {
        echo "src/synth/$f is not up to date: run tools/generate_wavetables.py" >&2
        exit 1
    }
done

# The committed PCM table must be what the generator makes now.
python3 -I "$root/tools/generate_pcm_samples.py" > "$out/pcm_samples.c" \
    2>/dev/null
cmp "$out/pcm_samples.c" "$root/src/synth/pcm_samples.c" || {
    echo "src/synth/pcm_samples.c is not up to date:" \
         "run tools/generate_pcm_samples.py" >&2
    exit 1
}

# render_wav: build with sanitizers, then compare the FNV-1a 64 of the sample
# bytes (--hash) with fixed values, and check that bad input fails.
render_out="$out/render_wav"
RENDER_WAV_OUT="$render_out" bash "$root/tools/render_wav/build.sh" \
    -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer
example="$root/tools/render_wav/examples/sound.txt"

expect_hash() {
    local expected="$1"
    shift
    local actual
    actual="$("$render_out" "$@" 2>/dev/null)"
    if [ "$actual" != "$expected" ]; then
        echo "render_wav $*: hash $actual, expected $expected" >&2
        exit 1
    fi
}
expect_hash 709ebe076c3b99dc --sound "$example" --hash
expect_hash 8f70ee71eaf170a2 --se 2 --hash

expect_failure() {
    if "$render_out" "$@" >/dev/null 2>&1; then
        echo "render_wav $* should have failed" >&2
        exit 1
    fi
}
bad="$out/bad_sound.txt"
printf 't 100: 90 3C 64\nt 50: 80 3C 00\n' > "$bad"       # time goes back
expect_failure --sound "$bad" --hash
printf 't 0: 90 3C ZZ\n' > "$bad"                           # not hex
expect_failure --sound "$bad" --hash
printf 't 0: 55 01\n' > "$bad"                              # unknown first byte
expect_failure --sound "$bad" --hash
printf 'garbage\n' > "$bad"
expect_failure --sound "$bad" --hash
expect_failure --sound "$out/does_not_exist.txt" --hash
expect_failure --se 64 --hash
expect_failure --hash --bogus

echo "all host tests passed"
