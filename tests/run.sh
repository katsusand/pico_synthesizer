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
                synth/waveforms.c synth/percussion_samples.c synth/ima_adpcm.c)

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
    synth/percussion_samples.c
build_and_run test_synth_engine tests/test_synth_engine.c \
    "${engine_sources[@]}"
build_and_run test_midi_synth tests/test_midi_synth.c input/midi_synth.c \
    "${engine_sources[@]}"
build_and_run test_synth_se tests/test_synth_se.c input/midi_synth.c \
    "${engine_sources[@]}"
build_and_run test_cyd_packet tests/test_cyd_packet.c input/cyd_packet.c

echo "all host tests passed"
