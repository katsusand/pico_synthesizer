#!/usr/bin/env python3
"""Generate the small built-in 16 kHz IMA ADPCM percussion kit.

The project intentionally keeps the first kit deterministic and source-free:
these are compact synthesized reference sounds, not recordings. A later kit
can use the same encoder with captured PCM samples.
"""

import math
import random
import sys


SAMPLE_RATE = 16000
INITIAL_STEP_INDEX = 40
MAX_PEAK = 30000

STEP_TABLE = [
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31,
    34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130,
    143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449,
    494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411,
    1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026,
    4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487,
    12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794,
    32767,
]
INDEX_TABLE = [-1, -1, -1, -1, 2, 4, 6, 8]


def noise_source(seed):
    rng = random.Random(seed)
    return [rng.uniform(-1.0, 1.0) for _ in range(4000)]


def normalize(samples):
    peak = max(abs(value) for value in samples) or 1.0
    scale = MAX_PEAK / peak
    return [max(-32768, min(32767, round(value * scale))) for value in samples]


def kick(duration_ms):
    count = SAMPLE_RATE * duration_ms // 1000
    phase = 0.0
    noise = noise_source(0xBADA55)
    result = []
    for i in range(count):
        t = i / SAMPLE_RATE
        frequency = 48.0 + 155.0 * math.exp(-t * 20.0)
        phase += frequency / SAMPLE_RATE
        body = math.sin(2.0 * math.pi * phase) * math.exp(-t * 19.0)
        click = noise[i] * math.exp(-t * 130.0) * 0.16
        result.append(body + click)
    return normalize(result)


def snare(duration_ms):
    count = SAMPLE_RATE * duration_ms // 1000
    phase = 0.0
    noise = noise_source(0x5A7E)
    result = []
    for i in range(count):
        t = i / SAMPLE_RATE
        phase += 190.0 / SAMPLE_RATE
        tone = math.sin(2.0 * math.pi * phase) * math.exp(-t * 27.0) * 0.30
        wire = noise[i] * math.exp(-t * 25.0) * 0.82
        result.append(tone + wire)
    return normalize(result)


def rimshot(duration_ms):
    count = SAMPLE_RATE * duration_ms // 1000
    phase = 0.0
    noise = noise_source(0x71A)
    result = []
    for i in range(count):
        t = i / SAMPLE_RATE
        phase += 1750.0 / SAMPLE_RATE
        tone = math.sin(2.0 * math.pi * phase) * math.exp(-t * 70.0) * 0.75
        click = noise[i] * math.exp(-t * 95.0) * 0.55
        result.append(tone + click)
    return normalize(result)


def tom(duration_ms, start_frequency):
    count = SAMPLE_RATE * duration_ms // 1000
    phase = 0.0
    noise = noise_source(int(start_frequency * 17))
    result = []
    for i in range(count):
        t = i / SAMPLE_RATE
        frequency = start_frequency * (0.68 + 0.32 * math.exp(-t * 7.0))
        phase += frequency / SAMPLE_RATE
        body = math.sin(2.0 * math.pi * phase) * math.exp(-t * 17.0)
        attack = noise[i] * math.exp(-t * 110.0) * 0.10
        result.append(body + attack)
    return normalize(result)


def hat(duration_ms, seed, decay):
    count = SAMPLE_RATE * duration_ms // 1000
    noise = noise_source(seed)
    previous = 0.0
    result = []
    for i in range(count):
        current = noise[i]
        high_pass = current - previous * 0.92
        previous = current
        t = i / SAMPLE_RATE
        result.append(high_pass * math.exp(-t * decay))
    return normalize(result)


def encode(samples):
    predictor = samples[0]
    step_index = INITIAL_STEP_INDEX
    packed = []
    pending = None

    for target in samples[1:]:
        step = STEP_TABLE[step_index]
        difference = target - predictor
        code = 0
        if difference < 0:
            code = 8
            difference = -difference

        residual = difference
        if residual >= step:
            code |= 4
            residual -= step
        if residual >= step >> 1:
            code |= 2
            residual -= step >> 1
        if residual >= step >> 2:
            code |= 1

        delta = step >> 3
        if code & 1:
            delta += step >> 2
        if code & 2:
            delta += step >> 1
        if code & 4:
            delta += step
        predictor += -delta if code & 8 else delta
        predictor = max(-32768, min(32767, predictor))
        step_index = max(0, min(88, step_index + INDEX_TABLE[code & 7]))

        if pending is None:
            pending = code
        else:
            packed.append(pending | (code << 4))
            pending = None

    if pending is not None:
        packed.append(pending)
    return samples[0], INITIAL_STEP_INDEX, len(samples), packed


def c_bytes(values):
    lines = []
    for offset in range(0, len(values), 16):
        row = values[offset:offset + 16]
        lines.append("    " + ", ".join(f"0x{value:02X}" for value in row) + ",")
    return "\n".join(lines)


def main():
    sounds = [
        ("bass_drum", "PERCUSSION_BASS_DRUM", kick(180)),
        ("snare", "PERCUSSION_SNARE", snare(160)),
        ("rimshot", "PERCUSSION_RIMSHOT", rimshot(80)),
        ("tom_l", "PERCUSSION_TOM_L", tom(180, 92.0)),
        ("tom_m", "PERCUSSION_TOM_M", tom(160, 124.0)),
        ("tom_h", "PERCUSSION_TOM_H", tom(140, 166.0)),
        ("hihat_close", "PERCUSSION_HIHAT_CLOSE", hat(70, 0xC105E, 62.0)),
        ("hihat_open", "PERCUSSION_HIHAT_OPEN", hat(200, 0x0A3, 14.0)),
    ]

    encoded = []
    for name, enum_name, samples in sounds:
        predictor, step_index, sample_count, data = encode(samples)
        encoded.append((name, enum_name, predictor, step_index, sample_count, data))

    output = [
        '#include "percussion_samples.h"',
        "",
        "// Generated by tools/generate_percussion_samples.py.",
        "// The reference kit is synthesized, 16 kHz, mono, 4-bit IMA ADPCM.",
        "",
    ]
    for name, _, _, _, _, data in encoded:
        output.append(f"static const uint8_t {name}_data[] = {{")
        output.append(c_bytes(data))
        output.append("};")
        output.append("")

    output.append("static const ima_adpcm_clip_t samples[PERCUSSION_SOUND_COUNT] = {")
    for name, enum_name, predictor, step_index, sample_count, data in encoded:
        output.extend([
            f"    [{enum_name}] = {{",
            f"        .initial_predictor = {predictor},",
            f"        .initial_step_index = {step_index}u,",
            f"        .sample_count = {sample_count}u,",
            f"        .data = {name}_data,",
            f"        .data_size = sizeof({name}_data),",
            "    },",
        ])
    output.extend([
        "};",
        "",
        "const ima_adpcm_clip_t *percussion_sample_get(percussion_sound_t sound) {",
        "    if (sound >= PERCUSSION_SOUND_COUNT) {",
        "        return NULL;",
        "    }",
        "    return &samples[sound];",
        "}",
        "",
        "const char *percussion_sound_name(percussion_sound_t sound) {",
        "    static const char *const names[PERCUSSION_SOUND_COUNT] = {",
        '        "BASS_DRUM", "SNARE", "RIMSHOT", "TOM_L",',
        '        "TOM_M", "TOM_H", "HIHAT_CLOSE", "HIHAT_OPEN",',
        "    };",
        "    return sound < PERCUSSION_SOUND_COUNT ? names[sound] : "
        '"UNKNOWN";',
        "}",
        "",
        "bool percussion_sound_from_midi_note(uint8_t midi_note,",
        "                                     percussion_sound_t *sound) {",
        "    percussion_sound_t selected;",
        "    switch (midi_note) {",
        "        case 36u:",
        "            selected = PERCUSSION_BASS_DRUM;",
        "            break;",
        "        case 38u:",
        "            selected = PERCUSSION_SNARE;",
        "            break;",
        "        case 37u:",
        "            selected = PERCUSSION_RIMSHOT;",
        "            break;",
        "        case 45u:",
        "            selected = PERCUSSION_TOM_L;",
        "            break;",
        "        case 47u:",
        "            selected = PERCUSSION_TOM_M;",
        "            break;",
        "        case 50u:",
        "            selected = PERCUSSION_TOM_H;",
        "            break;",
        "        case 42u:",
        "            selected = PERCUSSION_HIHAT_CLOSE;",
        "            break;",
        "        case 46u:",
        "            selected = PERCUSSION_HIHAT_OPEN;",
        "            break;",
        "        default:",
        "            return false;",
        "    }",
        "    if (sound != NULL) {",
        "        *sound = selected;",
        "    }",
        "    return true;",
        "}",
        "",
    ])
    sys.stdout.write("\n".join(output))


if __name__ == "__main__":
    main()
