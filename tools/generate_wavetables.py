#!/usr/bin/env python3
"""Generate the wavetables (src/synth/wavetables.c and wavetables.h).

Waveforms 0..6 are the built-in tables (sine, pulses 1/2, 1/4 and 1/8,
triangle, rising and falling saw). They are written bit for bit as the old
per-sample code computed them. Waveforms 7..10 are noise and the variable
pulse, computed in the renderer, so they have no table. Tables added from the
spec file (tools/wavetables.spec) or with --wav become waveforms 11 and up, in
that order.

    python3 tools/generate_wavetables.py                 # rewrite src/synth
    python3 tools/generate_wavetables.py --wav kick=k.wav
    python3 tools/generate_wavetables.py --out-dir /tmp/check

Every added table is made zero-mean and then scaled to the signed 12-bit
range: level=rms (default) sets the RMS to that of the sine (2047 / sqrt(2),
about 1447) unless the peak would pass 2047, in which case the peak is set to
2047; level=peak always sets the peak to 2047. Standard library only.
"""

import argparse
import math
import os
import re
import sys
import wave

POINTS = 1024
PEAK = 2047
PULSE_PEAK = 1448
RMS_TARGET = PEAK / math.sqrt(2.0)
MAX_TOTAL_BYTES = 64 * 1024
FIRST_EXTRA_WAVEFORM = 11
BASE_NAMES = ["sine", "pulse_1_2", "pulse_1_4", "pulse_1_8", "triangle",
              "saw_up", "saw_down"]


def base_tables():
    """The tables of waveforms 0..6, equal to the old computed values."""
    sine = [round(PEAK * math.sin(2.0 * math.pi * i / POINTS))
            for i in range(POINTS)]
    pulses = [[PULSE_PEAK if i < (POINTS >> k) else -PULSE_PEAK
               for i in range(POINTS)] for k in (1, 2, 3)]
    triangle = []
    for i in range(POINTS):
        segment, offset = divmod(i, 256)
        ramp = offset * 4094 >> 8
        triangle.append(-PEAK + ramp if segment % 2 == 0 else PEAK - ramp)
    saw_up = [-PEAK + (i * 4094 >> 10) for i in range(POINTS)]
    saw_down = [PEAK - (i * 4094 >> 10) for i in range(POINTS)]
    return [sine] + pulses + [triangle, saw_up, saw_down]


def normalize(cycle, level):
    mean = sum(cycle) / len(cycle)
    cycle = [value - mean for value in cycle]
    peak = max(abs(value) for value in cycle)
    if peak == 0.0:
        raise ValueError("table is silent")
    rms = math.sqrt(sum(value * value for value in cycle) / len(cycle))
    scale = PEAK / peak
    if level == "rms":
        scale = min(scale, RMS_TARGET / rms)
    return [max(-PEAK, min(PEAK, round(value * scale))) for value in cycle]


def from_harmonics(amplitudes):
    if not 1 <= len(amplitudes) <= POINTS // 2:
        raise ValueError("harmonics needs 1..512 values")
    return [sum(a * math.sin(2.0 * math.pi * (n + 1) * i / POINTS)
                for n, a in enumerate(amplitudes) if a != 0.0)
            for i in range(POINTS)]


def from_pulse(duty, harmonics):
    if not 0.0 < duty < 1.0 or not 1 <= harmonics <= POINTS // 2:
        raise ValueError("pulse needs 0 < duty < 1 and 1..512 harmonics")
    high = round(duty * POINTS)
    pulse = [1.0 if i < high else -1.0 for i in range(POINTS)]
    result = [0.0] * POINTS
    for n in range(1, harmonics + 1):
        c = sum(pulse[i] * math.cos(2.0 * math.pi * n * i / POINTS)
                for i in range(POINTS)) * 2.0 / POINTS
        s = sum(pulse[i] * math.sin(2.0 * math.pi * n * i / POINTS)
                for i in range(POINTS)) * 2.0 / POINTS
        for i in range(POINTS):
            angle = 2.0 * math.pi * n * i / POINTS
            result[i] += c * math.cos(angle) + s * math.sin(angle)
    return result


def from_wav(path):
    with wave.open(path, "rb") as w:
        if w.getnchannels() != 1 or w.getsampwidth() != 2:
            raise ValueError(f"{path}: need a 16-bit mono WAV")
        count = w.getnframes()
        raw = w.readframes(count)
    if count < 2:
        raise ValueError(f"{path}: too short")
    samples = [int.from_bytes(raw[2 * i:2 * i + 2], "little", signed=True)
               for i in range(count)]
    cycle = []
    for i in range(POINTS):
        position = i * count / POINTS  # one cycle, wrapping at the end
        index = int(position)
        fraction = position - index
        cycle.append(samples[index] * (1.0 - fraction) +
                     samples[(index + 1) % count] * fraction)
    return cycle


def parse_spec_line(line, base_dir):
    match = re.fullmatch(r"([A-Za-z][A-Za-z0-9_]*)\s*:\s*(.*)", line)
    if not match:
        raise ValueError(f"bad line: {line!r}")
    name, rest = match.groups()
    options = {}
    for word in rest.split():
        key, sep, value = word.partition("=")
        if not sep:
            raise ValueError(f"{name}: bad option {word!r}")
        options[key] = value
    level = options.pop("level", "rms")
    if level not in ("rms", "peak"):
        raise ValueError(f"{name}: level must be rms or peak")
    if "wav" in options and len(options) == 1:
        cycle = from_wav(os.path.join(base_dir, options["wav"]))
    elif "pulse" in options and set(options) == {"pulse", "harmonics"}:
        cycle = from_pulse(float(options["pulse"]), int(options["harmonics"]))
    elif set(options) == {"harmonics"}:
        cycle = from_harmonics([float(v) for v in options["harmonics"].split(",")])
    else:
        raise ValueError(f"{name}: unknown or mixed options {sorted(options)}")
    return name, normalize(cycle, level)


def read_spec(path):
    tables = []
    base_dir = os.path.dirname(os.path.abspath(path))
    with open(path, encoding="utf-8") as f:
        for number, line in enumerate(f, 1):
            line = line.split("#", 1)[0].strip()
            if not line:
                continue
            try:
                tables.append(parse_spec_line(line, base_dir))
            except (ValueError, OSError, wave.Error) as error:
                sys.exit(f"{path}:{number}: {error}")
    return tables


def format_table(name, values, comment):
    lines = [f"    // {comment}", "    {"]
    for i in range(0, POINTS, 16):
        lines.append("        " + ", ".join(f"{v:5d}" for v in values[i:i + 16]) + ",")
    lines.append("    },")
    return lines


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--spec", default=os.path.join(here, "wavetables.spec"))
    parser.add_argument("--wav", action="append", default=[], metavar="NAME=PATH",
                        help="append a table from a 16-bit mono WAV")
    parser.add_argument("--out-dir", default=os.path.join(here, "..", "src", "synth"))
    args = parser.parse_args()

    extra = read_spec(args.spec)
    for item in args.wav:
        name, sep, path = item.partition("=")
        if not sep or not re.fullmatch(r"[A-Za-z][A-Za-z0-9_]*", name):
            sys.exit(f"--wav expects NAME=PATH, got {item!r}")
        try:
            extra.append((name, normalize(from_wav(path), "rms")))
        except (ValueError, OSError, wave.Error) as error:
            sys.exit(str(error))
    names = [n for n, _ in extra]
    if len(set(names)) != len(names) or set(names) & set(BASE_NAMES):
        sys.exit("table names must be unique")

    base = base_tables()
    tables = [(n, t) for n, t in zip(BASE_NAMES, base)] + extra
    total_bytes = len(tables) * POINTS * 2
    if total_bytes > MAX_TOTAL_BYTES:
        sys.exit(f"wavetables use {total_bytes} bytes, over the 64 KB budget")

    base_count = len(base)
    header = [
        "// Generated by tools/generate_wavetables.py. Do not edit.",
        "#ifndef WAVETABLES_H",
        "#define WAVETABLES_H",
        "",
        "#include <stdint.h>",
        "",
        f"#define SYNTH_WAVETABLE_POINTS       {POINTS}u",
        f"#define SYNTH_WAVETABLE_BASE_COUNT   {base_count}u  // waveforms 0..{base_count - 1}",
        f"#define SYNTH_WAVETABLE_EXTRA_COUNT  {len(extra)}u  // waveforms {FIRST_EXTRA_WAVEFORM} and up",
        f"#define SYNTH_WAVETABLE_COUNT        {len(tables)}u",
        f"#define SYNTH_WAVETABLE_MAX_BYTES    {MAX_TOTAL_BYTES}u",
        "",
        "extern const int16_t synth_wavetables[SYNTH_WAVETABLE_COUNT][SYNTH_WAVETABLE_POINTS];",
        "",
        "// Registry entries of waveforms 11 and up, in waveform-number order.",
        "#define SYNTH_WAVETABLE_EXTRA_DESCRIPTORS \\",
    ]
    for k, (name, _) in enumerate(extra):
        tail = " \\" if k + 1 < len(extra) else ""
        header.append(f'    {{SYNTH_WAVEFORM_KIND_TABLE, synth_wavetables[{base_count + k}], "{name}"}},{tail}')
    if not extra:
        header.append("    /* none */")
    header += ["", "#endif", ""]

    source = [
        "// Generated by tools/generate_wavetables.py. Do not edit.",
        '#include "wavetables.h"',
        "",
        '#include "synth_config.h"',
        "",
        "_Static_assert(SYNTH_WAVETABLE_POINTS == SYNTH_WAVETABLE_SIZE,",
        '               "Wavetable length differs from SYNTH_WAVETABLE_SIZE");',
        "_Static_assert(sizeof(synth_wavetables) <= SYNTH_WAVETABLE_MAX_BYTES,",
        '               "Wavetables are over the 64 KB budget");',
        "",
        "const int16_t synth_wavetables[SYNTH_WAVETABLE_COUNT][SYNTH_WAVETABLE_POINTS] = {",
    ]
    for k, (name, values) in enumerate(tables):
        wave_no = k if k < base_count else FIRST_EXTRA_WAVEFORM + k - base_count
        source += format_table(name, values, f"waveform {wave_no}: {name}")
    source += ["};", ""]

    os.makedirs(args.out_dir, exist_ok=True)
    with open(os.path.join(args.out_dir, "wavetables.h"), "w") as f:
        f.write("\n".join(header))
    with open(os.path.join(args.out_dir, "wavetables.c"), "w") as f:
        f.write("\n".join(source))
    for k, (name, values) in enumerate(extra):
        rms = math.sqrt(sum(v * v for v in values) / POINTS)
        print(f"waveform {FIRST_EXTRA_WAVEFORM + k}: {name} peak {max(map(abs, values))} rms {rms:.0f}",
              file=sys.stderr)
    print(f"{len(tables)} tables, {total_bytes} bytes", file=sys.stderr)


if __name__ == "__main__":
    main()
