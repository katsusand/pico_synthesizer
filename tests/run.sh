#!/usr/bin/env bash
# Builds and runs the host tests with AddressSanitizer and UBSan.
# Usage: bash tests/run.sh   (from anywhere)
set -euo pipefail

root="$(cd "$(dirname "$0")/.." && pwd)"
out="${TMPDIR:-/tmp}/pico_synthesizer_tests"
mkdir -p "$out"

cc_flags=(-std=c11 -Wall -Wextra -Werror -g -O1
          -fsanitize=address,undefined -fno-omit-frame-pointer
          -I"$root")

engine_sources=(synth_engine.c synth_adsr.c synth_pitch.c waveforms.c
                percussion_samples.c ima_adpcm.c)

build_and_run() {
    local name="$1"
    shift
    local sources=()
    for source in "$@"; do
        sources+=("$root/$source")
    done
    cc "${cc_flags[@]}" "${sources[@]}" -o "$out/$name"
    "$out/$name"
}

build_and_run test_midi_parser tests/test_midi_parser.c midi_parser.c
build_and_run test_synth_adsr tests/test_synth_adsr.c synth_adsr.c
build_and_run test_synth_pitch tests/test_synth_pitch.c synth_pitch.c
build_and_run test_ima_adpcm tests/test_ima_adpcm.c ima_adpcm.c \
    percussion_samples.c
build_and_run test_mml_parser tests/test_mml_parser.c mml_parser.c \
    percussion_samples.c ima_adpcm.c
build_and_run test_synth_engine tests/test_synth_engine.c \
    "${engine_sources[@]}"
build_and_run test_midi_synth tests/test_midi_synth.c midi_synth.c \
    synth_pitch.c percussion_samples.c ima_adpcm.c
build_and_run test_cyd_packet tests/test_cyd_packet.c cyd_packet.c

echo "all host tests passed"
