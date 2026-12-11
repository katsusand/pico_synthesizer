#!/usr/bin/env python3
"""Generate the built-in 16 kHz IMA ADPCM PCM sample table (src/synth/pcm_samples.c).

The table is indexed by pcm_id. Ids 0..7 are the eight drums (ch 10), made
deterministically (normalized by loudness, see TARGET_WINDOW_RMS_DBFS); the
sound effect samples follow from id 8. Sound effect presets are also synthesized
deterministically. Recorded sounds can be appended with --wav:

    python3 tools/generate_pcm_samples.py \\
        --wav boom=sounds/boom.wav --wav voice=sounds/voice.wav \\
        > src/synth/pcm_samples.c

--wav takes a 16-bit mono WAV of any sample rate; it is resampled linearly to
16 kHz (no low-pass filter: record or export at 16 kHz or higher). The table
and its size go to stderr. The total ADPCM size must stay within 64 KB.
Standard library only.
"""

import argparse
import math
import random
import re
import sys
import wave


SAMPLE_RATE = 16000
INITIAL_STEP_INDEX = 40
# Level plan (docs/game-sound.md, "音量"): every sample is scaled so that its
# loudest 100 ms window has this RMS, in dBFS of the sample itself. At unity
# gain the mixer plays a sample as it is, centered (-3 dB per channel), so this
# lands at about -19 dBFS in the output: the level of a melodic voice at full
# volume. The peak never goes above MAX_PEAK; a sample that would be over it
# (a click with little body) is limited by the peak and ends up quieter.
TARGET_WINDOW_RMS_DBFS = -16.0
WINDOW_SAMPLES = SAMPLE_RATE // 10
WINDOW_HOP = SAMPLE_RATE // 100
MAX_PEAK = 32000
MAX_TOTAL_BYTES = 64 * 1024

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


def upsample_like_mixer(samples):
    """The 32 kHz signal the mixer makes: each sample, then the mean of it and
    the next one. This low-passes noise and highs, so loudness is measured on
    it rather than on the 16 kHz samples."""
    result = []
    for i, value in enumerate(samples):
        result.append(value)
        following = samples[i + 1] if i + 1 < len(samples) else value
        result.append((value + following) / 2.0)
    return result


def window_rms(samples):
    """Largest RMS over 100 ms windows (hop 10 ms) of the 32 kHz signal.
    Samples past the end count as silence, so a sound shorter than 100 ms is
    diluted as in the mixer."""
    wide = upsample_like_mixer(samples)
    window = 2 * WINDOW_SAMPLES
    prefix = [0.0]
    for value in wide:
        prefix.append(prefix[-1] + value * value)
    best = 0.0
    for start in range(0, len(wide), 2 * WINDOW_HOP):
        end = min(start + window, len(wide))
        best = max(best, prefix[end] - prefix[start])
    return math.sqrt(best / window)


def normalize(samples):
    peak = max(abs(value) for value in samples) or 1.0
    rms = window_rms(samples) or 1.0
    target = 32768.0 * 10.0 ** (TARGET_WINDOW_RMS_DBFS / 20.0)
    scale = min(target / rms, MAX_PEAK / peak)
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


# --- Sound effect presets (ids 8..) ------------------------------------------

def lowpass_noise(noise, cutoff_start, cutoff_end, count):
    """One-pole low-pass whose coefficient glides from start to end (0..1)."""
    state = 0.0
    result = []
    for i in range(count):
        k = cutoff_start + (cutoff_end - cutoff_start) * i / max(1, count - 1)
        state += k * (noise[i % len(noise)] - state)
        result.append(state)
    return result


def explosion(duration_ms):
    """Noise burst that darkens, over a falling low thump."""
    count = SAMPLE_RATE * duration_ms // 1000
    noise = noise_source(0xE0501)
    dark = lowpass_noise(noise, 0.9, 0.04, count)
    phase = 0.0
    result = []
    for i in range(count):
        t = i / SAMPLE_RATE
        attack = min(1.0, t / 0.002)
        burst = dark[i] * attack * math.exp(-t * 5.0) * 1.6
        phase += (30.0 + 50.0 * math.exp(-t * 14.0)) / SAMPLE_RATE
        thump = math.sin(2.0 * math.pi * phase) * math.exp(-t * 9.0) * 0.9
        result.append(burst + thump)
    return normalize(result)


def hit(duration_ms):
    """Small punch: a short noise click on a quickly falling tone."""
    count = SAMPLE_RATE * duration_ms // 1000
    noise = noise_source(0x417)
    phase = 0.0
    result = []
    for i in range(count):
        t = i / SAMPLE_RATE
        phase += (60.0 + 140.0 * math.exp(-t * 45.0)) / SAMPLE_RATE
        body = math.sin(2.0 * math.pi * phase) * math.exp(-t * 32.0)
        click = noise[i] * math.exp(-t * 90.0) * 0.45
        result.append(body + click)
    return normalize(result)


def coin(duration_ms):
    """Two-note chime: B5, then E6 after 80 ms, with a little second harmonic."""
    count = SAMPLE_RATE * duration_ms // 1000
    phase = 0.0
    result = []
    for i in range(count):
        t = i / SAMPLE_RATE
        frequency = 987.77 if t < 0.08 else 1318.51
        phase += frequency / SAMPLE_RATE
        local = t if t < 0.08 else t - 0.08
        attack = min(1.0, local / 0.002)
        tone = math.sin(2.0 * math.pi * phase)
        tone += 0.3 * math.sin(4.0 * math.pi * phase)
        result.append(tone * attack * math.exp(-local * (22.0 if t < 0.08 else 11.0)))
    return normalize(result)


def zap(duration_ms):
    """Shot: a falling saw with a little noise."""
    count = SAMPLE_RATE * duration_ms // 1000
    noise = noise_source(0x2A9)
    phase = 0.0
    result = []
    for i in range(count):
        t = i / SAMPLE_RATE
        phase += (320.0 + 2100.0 * math.exp(-t * 16.0)) / SAMPLE_RATE
        saw = 2.0 * (phase - math.floor(phase)) - 1.0
        attack = min(1.0, t / 0.001)
        result.append((saw * 0.85 + noise[i] * 0.12) * attack * math.exp(-t * 9.0))
    return normalize(result)


def powerup(duration_ms):
    """Whoosh: rising filtered noise and a rising tone under a swell."""
    count = SAMPLE_RATE * duration_ms // 1000
    noise = noise_source(0x90E2)
    airy = lowpass_noise(noise, 0.05, 0.7, count)
    phase = 0.0
    result = []
    for i in range(count):
        t = i / SAMPLE_RATE
        swell = math.sin(math.pi * i / count) ** 1.5
        phase += (220.0 + 1100.0 * (i / count) ** 2) / SAMPLE_RATE
        tone = math.sin(2.0 * math.pi * phase) * 0.35
        result.append((airy[i] * 1.2 + tone) * swell)
    return normalize(result)


# --- WAV input ---------------------------------------------------------------

def read_wav(path):
    """Reads a 16-bit mono WAV and resamples it linearly to SAMPLE_RATE."""
    with wave.open(path, "rb") as wav:
        if wav.getnchannels() != 1 or wav.getsampwidth() != 2:
            raise SystemExit(f"{path}: need a 16-bit mono WAV")
        rate = wav.getframerate()
        raw = wav.readframes(wav.getnframes())
    count = len(raw) // 2
    if count < 2:
        raise SystemExit(f"{path}: too short")
    source = [int.from_bytes(raw[2 * i:2 * i + 2], "little", signed=True)
              for i in range(count)]
    if rate == SAMPLE_RATE:
        return source
    out_count = max(2, round(count * SAMPLE_RATE / rate))
    result = []
    for i in range(out_count):
        position = i * rate / SAMPLE_RATE
        index = min(int(position), count - 1)
        fraction = position - index
        following = source[min(index + 1, count - 1)]
        result.append(round(source[index] + (following - source[index]) * fraction))
    return result


# --- Output ------------------------------------------------------------------

def c_bytes(values):
    lines = []
    for offset in range(0, len(values), 16):
        row = values[offset:offset + 16]
        lines.append("    " + ", ".join(f"0x{value:02X}" for value in row) + ",")
    return "\n".join(lines)


# The drums keep ids 0..7 and their MIDI notes (ch 10).
DRUMS = [
    ("bass_drum", "BASS_DRUM", 36, lambda: kick(180)),
    ("snare", "SNARE", 38, lambda: snare(160)),
    ("rimshot", "RIMSHOT", 37, lambda: rimshot(80)),
    ("tom_l", "TOM_L", 45, lambda: tom(180, 92.0)),
    ("tom_m", "TOM_M", 47, lambda: tom(160, 124.0)),
    ("tom_h", "TOM_H", 50, lambda: tom(140, 166.0)),
    ("hihat_close", "HIHAT_CLOSE", 42, lambda: hat(70, 0xC105E, 62.0)),
    ("hihat_open", "HIHAT_OPEN", 46, lambda: hat(200, 0x0A3, 14.0)),
]

SE_PRESETS = [
    ("explosion", lambda: explosion(600)),
    ("hit", lambda: hit(120)),
    ("coin", lambda: coin(300)),
    ("zap", lambda: zap(200)),
    ("powerup", lambda: powerup(500)),
]


def parse_args():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--wav", action="append", default=[],
                        metavar="NAME=PATH",
                        help="append a 16-bit mono WAV as an extra entry")
    return parser.parse_args()


def main():
    args = parse_args()

    entries = []  # (identifier, display name, samples, midi note or None)
    for ident, name, note, make in DRUMS:
        entries.append((ident, name, make(), note))
    for ident, make in SE_PRESETS:
        entries.append((ident, ident.upper(), make(), None))
    for spec in args.wav:
        name, _, path = spec.partition("=")
        if not re.fullmatch(r"[A-Za-z][A-Za-z0-9_]*", name) or not path:
            raise SystemExit(f"--wav expects NAME=PATH (NAME like a C name): {spec}")
        entries.append((name.lower(), name.upper(), read_wav(path), None))
    names = [entry[1] for entry in entries]
    if len(set(names)) != len(names):
        raise SystemExit("duplicate sample names")
    if len(entries) > 256:
        raise SystemExit("pcm_id is 8 bits: at most 256 samples")

    encoded = []
    for ident, name, samples, note in entries:
        predictor, step_index, sample_count, data = encode(samples)
        encoded.append((ident, name, predictor, step_index, sample_count, data))

    total = sum(len(entry[5]) for entry in encoded)
    sys.stderr.write(f"{'id':>3} {'name':<12} {'ms':>5} {'bytes':>6}\n")
    for pcm_id, (ident, name, _, _, sample_count, data) in enumerate(encoded):
        sys.stderr.write(f"{pcm_id:>3} {name:<12} "
                         f"{sample_count * 1000 // SAMPLE_RATE:>5} {len(data):>6}\n")
    sys.stderr.write(f"total {total} bytes of {MAX_TOTAL_BYTES} "
                     f"({total * 100 / MAX_TOTAL_BYTES:.1f}%)\n")
    if total > MAX_TOTAL_BYTES:
        raise SystemExit("the ADPCM data is over 64 KB")

    output = [
        '#include "pcm_samples.h"',
        "",
        "// Generated by tools/generate_pcm_samples.py. Do not edit by hand.",
        "// 16 kHz, mono, 4-bit IMA ADPCM, indexed by pcm_id.",
        "",
    ]
    for ident, _, _, _, _, data in encoded:
        output.append(f"static const uint8_t {ident}_data[] = {{")
        output.append(c_bytes(data))
        output.append("};")
        output.append("")

    output.append("#define PCM_TOTAL_ADPCM_BYTES ( \\")
    output.append(" + \\\n".join(f"    sizeof({e[0]}_data)" for e in encoded) + \
                  " )")
    output.append("")
    output.append("_Static_assert(PCM_TOTAL_ADPCM_BYTES <= PCM_MAX_TOTAL_BYTES,")
    output.append('               "PCM data is over the 64 KB budget");')
    output.append("")
    output.append("static const ima_adpcm_clip_t samples[] = {")
    for pcm_id, (ident, name, predictor, step_index, sample_count, data) in enumerate(encoded):
        output.extend([
            f"    [{pcm_id}] = {{  // {name}",
            f"        .initial_predictor = {predictor},",
            f"        .initial_step_index = {step_index}u,",
            f"        .sample_count = {sample_count}u,",
            f"        .data = {ident}_data,",
            f"        .data_size = sizeof({ident}_data),",
            "    },",
        ])
    output.extend([
        "};",
        "",
        "static const char *const names[] = {",
    ])
    for name in names:
        output.append(f'    "{name}",')
    output.extend([
        "};",
        "",
        "unsigned pcm_sample_count(void) {",
        "    return (unsigned)(sizeof(samples) / sizeof(samples[0]));",
        "}",
        "",
        "uint32_t pcm_total_bytes(void) {",
        "    return (uint32_t)(PCM_TOTAL_ADPCM_BYTES);",
        "}",
        "",
        "const ima_adpcm_clip_t *pcm_sample_get(uint8_t pcm_id) {",
        "    return pcm_id < pcm_sample_count() ? &samples[pcm_id] : NULL;",
        "}",
        "",
        "const char *pcm_sample_name(uint8_t pcm_id) {",
        '    return pcm_id < pcm_sample_count() ? names[pcm_id] : "UNKNOWN";',
        "}",
        "",
        "bool pcm_drum_from_midi_note(uint8_t midi_note, uint8_t *pcm_id) {",
        "    uint8_t selected;",
        "    switch (midi_note) {",
    ])
    for pcm_id, (ident, name, note, _) in enumerate(
            (e[0], e[1], e[3], None) for e in entries):
        if note is not None:
            output.extend([
                f"        case {note}u:",
                f"            selected = {pcm_id}u;  // {name}",
                "            break;",
            ])
    output.extend([
        "        default:",
        "            return false;",
        "    }",
        "    if (pcm_id != NULL) {",
        "        *pcm_id = selected;",
        "    }",
        "    return true;",
        "}",
        "",
    ])
    sys.stdout.write("\n".join(output))


if __name__ == "__main__":
    main()
