#!/usr/bin/env bash
# Builds the WAV renderer for the host: tools/render_wav/build/render_wav.
# Usage: bash tools/render_wav/build.sh   (from anywhere)
# Extra compiler flags can be passed as arguments (the tests add sanitizers
# and a different output with RENDER_WAV_OUT).
set -euo pipefail

root="$(cd "$(dirname "$0")/../.." && pwd)"
out="${RENDER_WAV_OUT:-$root/tools/render_wav/build/render_wav}"
mkdir -p "$(dirname "$out")"

cc -std=c11 -Wall -Wextra -Werror -O2 "$@" \
    -I"$root/src/synth" -I"$root/src/input" \
    "$root/tools/render_wav/render_wav.c" \
    "$root"/src/synth/*.c \
    "$root/src/input/midi_parser.c" "$root/src/input/midi_synth.c" \
    "$root/src/input/cyd_packet.c" "$root/src/input/cyd_dispatch.c" \
    -o "$out" -lm
