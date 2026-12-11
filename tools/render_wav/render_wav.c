// Renders the synth's output to a 32 kHz 16-bit stereo WAV file on the host.
// It drives the same synth_engine / midi_synth / cyd_dispatch code as the
// firmware, in 64-frame blocks, from a sound.txt written by the CYD game
// engine simulator (cyd_game_engine "--export"). See docs/render-wav.md.

#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cyd_dispatch.h"
#include "cyd_packet.h"
#include "midi_synth.h"
#include "synth_engine.h"
#include "synth_se.h"

#define BLOCK_FRAMES 64u
#define FRAMES_PER_MS (SYNTH_SAMPLE_RATE_HZ / 1000u)
#define MAX_TIME_MS (10u * 60u * 1000u)  // sanity limit for times and lengths
#define DEFAULT_TAIL_MS 1000u

// Order of events that share a time: --yield first, then sound.txt, then --se.
enum { GROUP_YIELD = 0, GROUP_FILE = 1, GROUP_SE = 2 };

typedef struct {
    uint32_t ms;
    uint8_t group;
    uint32_t seq;
    uint8_t length;
    uint8_t data[CYD_PACKET_MAX_DATA];  // packet DATA, command byte first
} event_t;

typedef struct {
    event_t *items;
    size_t count;
    size_t capacity;
} event_list_t;

static void die(const char *format, ...) __attribute__((noreturn, format(printf, 1, 2)));

static void die(const char *format, ...) {
    va_list args;
    va_start(args, format);
    fputs("render_wav: ", stderr);
    vfprintf(stderr, format, args);
    fputc('\n', stderr);
    va_end(args);
    exit(1);
}

static event_t *event_add(event_list_t *list, uint32_t ms, uint8_t group) {
    if (list->count == list->capacity) {
        list->capacity = list->capacity != 0u ? list->capacity * 2u : 256u;
        list->items = realloc(list->items, list->capacity * sizeof(event_t));
        if (list->items == NULL) {
            die("out of memory");
        }
    }
    event_t *event = &list->items[list->count];
    memset(event, 0, sizeof(*event));
    event->ms = ms;
    event->group = group;
    event->seq = (uint32_t)list->count;
    ++list->count;
    return event;
}

// A MIDI byte string as one 70 packet.
static void event_add_midi(event_list_t *list,
                           uint32_t ms,
                           uint8_t group,
                           const uint8_t *bytes,
                           uint8_t length) {
    event_t *event = event_add(list, ms, group);
    event->data[0] = CYD_PACKET_CMD_MIDI;
    memcpy(&event->data[1], bytes, length);
    event->length = (uint8_t)(length + 1u);
}

static int event_compare(const void *a, const void *b) {
    const event_t *x = a;
    const event_t *y = b;
    if (x->ms != y->ms) {
        return x->ms < y->ms ? -1 : 1;
    }
    if (x->group != y->group) {
        return x->group < y->group ? -1 : 1;
    }
    return x->seq < y->seq ? -1 : (x->seq > y->seq ? 1 : 0);
}

// --- sound.txt -------------------------------------------------------------

static int hex_value(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void parse_line(event_list_t *list,
                       char *line,
                       const char *path,
                       unsigned number,
                       uint32_t *last_ms) {
    const char *p = line;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
    if (*p == '\0' || *p == '#') {
        return;
    }
    if (*p != 't') {
        die("%s:%u: expected \"t <ms>: <hex bytes>\"", path, number);
    }
    ++p;
    while (*p == ' ' || *p == '\t') ++p;
    if (*p < '0' || *p > '9') {
        die("%s:%u: missing time", path, number);
    }
    char *end;
    errno = 0;
    const unsigned long ms = strtoul(p, &end, 10);
    if (errno != 0 || ms > MAX_TIME_MS) {
        die("%s:%u: time out of range (max %u ms)", path, number, MAX_TIME_MS);
    }
    p = end;
    while (*p == ' ' || *p == '\t') ++p;
    if (*p != ':') {
        die("%s:%u: missing ':' after the time", path, number);
    }
    ++p;
    if ((uint32_t)ms < *last_ms) {
        die("%s:%u: time %lu ms goes back (previous line: %u ms)", path,
            number, ms, *last_ms);
    }
    uint8_t bytes[CYD_PACKET_MAX_DATA + 1u];
    unsigned count = 0u;
    for (;;) {
        while (*p == ' ' || *p == '\t') ++p;
        if (*p == '\0' || *p == '\r' || *p == '\n') {
            break;
        }
        const int high = hex_value((unsigned char)p[0]);
        if (high < 0) {
            die("%s:%u: bad hex byte near \"%.4s\"", path, number, p);
        }
        int value = high;
        ++p;
        const int low = hex_value((unsigned char)*p);
        if (low >= 0) {
            value = value * 16 + low;
            ++p;
        }
        if (*p != ' ' && *p != '\t' && *p != '\0' && *p != '\r' && *p != '\n') {
            die("%s:%u: bad hex byte near \"%.4s\"", path, number, p);
        }
        if (count >= sizeof(bytes)) {
            die("%s:%u: too many bytes (max %u)", path, number,
                (unsigned)CYD_PACKET_MAX_DATA);
        }
        bytes[count++] = (uint8_t)value;
    }
    if (count == 0u) {
        die("%s:%u: no bytes", path, number);
    }
    *last_ms = (uint32_t)ms;
    if (bytes[0] >= 0x80u) {
        // Raw MIDI: one packet's worth, so running status ends at the line.
        if (count > CYD_PACKET_MAX_DATA - 1u) {
            die("%s:%u: too many MIDI bytes (max %u per line)", path, number,
                (unsigned)(CYD_PACKET_MAX_DATA - 1u));
        }
        event_add_midi(list, (uint32_t)ms, GROUP_FILE, bytes, (uint8_t)count);
    } else if (bytes[0] >= CYD_PACKET_CMD_MIDI &&
               bytes[0] <= CYD_PACKET_CMD_SE_DEFINE) {
        if (count > CYD_PACKET_MAX_DATA) {
            die("%s:%u: packet DATA too long (max %u)", path, number,
                (unsigned)CYD_PACKET_MAX_DATA);
        }
        event_t *event = event_add(list, (uint32_t)ms, GROUP_FILE);
        memcpy(event->data, bytes, count);
        event->length = (uint8_t)count;
    } else {
        die("%s:%u: first byte %02X is neither MIDI (>= 80) nor a packet "
            "command (70..72)", path, number, bytes[0]);
    }
}

static void load_sound_file(event_list_t *list, const char *path) {
    FILE *file = fopen(path, "r");
    if (file == NULL) {
        die("cannot open %s: %s", path, strerror(errno));
    }
    char line[1024];
    unsigned number = 0u;
    uint32_t last_ms = 0u;
    while (fgets(line, sizeof(line), file) != NULL) {
        ++number;
        if (strchr(line, '\n') == NULL && !feof(file)) {
            die("%s:%u: line too long", path, number);
        }
        parse_line(list, line, path, number, &last_ms);
    }
    fclose(file);
}

// --- Command line ----------------------------------------------------------

static unsigned parse_uint(const char *text, unsigned max, const char *what) {
    char *end;
    errno = 0;
    const unsigned long value = strtoul(text, &end, 10);
    if (text[0] < '0' || text[0] > '9' || *end != '\0' || errno != 0 ||
        value > max) {
        die("bad %s \"%s\" (0..%u)", what, text, max);
    }
    return (unsigned)value;
}

// "A" or "A:B"; B is `fallback` when missing.
static void parse_pair(const char *text,
                       unsigned max_a,
                       unsigned max_b,
                       unsigned fallback,
                       unsigned *a,
                       unsigned *b,
                       const char *what) {
    char copy[32];
    if (strlen(text) >= sizeof(copy)) {
        die("bad %s \"%s\"", what, text);
    }
    strcpy(copy, text);
    char *colon = strchr(copy, ':');
    if (colon != NULL) {
        *colon = '\0';
    }
    *a = parse_uint(copy, max_a, what);
    *b = colon != NULL ? parse_uint(colon + 1, max_b, what) : fallback;
}

static void usage(FILE *out) {
    fputs(
        "usage: render_wav [options] -o out.wav\n"
        "  -o FILE             output WAV (32 kHz, 16-bit stereo)\n"
        "  --sound FILE        sound.txt: lines \"t <ms>: <hex bytes>\"\n"
        "  --se-bank FILE      binary SE bank, N x 48 bytes (N <= 64)\n"
        "  --se SLOT[:VEL]     play sound effect SLOT at t=0 (repeatable)\n"
        "  --se-note SLOT:NOTE play SLOT on ch 15 with pitch NOTE (repeatable)\n"
        "  --tail MS           time after the last event (default 1000)\n"
        "  --length MS         fixed total length\n"
        "  --yield CH...       CC 80 = 127 on BGM channels 1..16 at t=0\n"
        "  --hash              print the FNV-1a 64 of the sample bytes\n"
        "  --stats             print peak and RMS (dBFS) and the loudest 100 ms\n",
        out);
}

// --- Level statistics --------------------------------------------------------

#define STATS_WINDOW_FRAMES (SYNTH_SAMPLE_RATE_HZ / 10u)  // 100 ms
#define STATS_HOP_FRAMES (SYNTH_SAMPLE_RATE_HZ / 100u)    // 10 ms

static double to_dbfs(double amplitude) {
    return amplitude <= 0.0 ? -120.0 : 20.0 * log10(amplitude / 32768.0);
}

// Prints the peak, the RMS of the whole render and the loudest 100 ms window
// (sliding by 10 ms), all in dBFS of the two channels together. The window RMS
// is what to compare between sounds: the whole-render RMS includes silence.
// A sound that is centered (pan 64) is 3 dB below its mono level.
static void print_stats(const uint8_t *pcm, uint32_t frames, int peak) {
    double *prefix = malloc(((size_t)frames + 1u) * sizeof(double));
    if (prefix == NULL) {
        die("out of memory");
    }
    prefix[0] = 0.0;
    for (uint32_t i = 0u; i < frames; ++i) {
        const int16_t left = (int16_t)(pcm[i * 4u] | (pcm[i * 4u + 1u] << 8));
        const int16_t right =
            (int16_t)(pcm[i * 4u + 2u] | (pcm[i * 4u + 3u] << 8));
        prefix[i + 1u] = prefix[i] + ((double)left * left + (double)right * right) * 0.5;
    }
    double best = 0.0;
    // Windows start every 10 ms; samples past the end count as silence, so a
    // sound shorter than 100 ms is diluted the same way as in a longer render.
    for (uint32_t start = 0u; start < frames; start += STATS_HOP_FRAMES) {
        const uint32_t end = start + STATS_WINDOW_FRAMES < frames
                                 ? start + STATS_WINDOW_FRAMES
                                 : frames;
        const double mean =
            (prefix[end] - prefix[start]) / (double)STATS_WINDOW_FRAMES;
        best = mean > best ? mean : best;
    }
    const double total = frames != 0u ? prefix[frames] / frames : 0.0;
    printf("stats: peak %d (%.1f dBFS), rms %.1f dBFS, max 100 ms rms %.1f dBFS\n",
           peak, to_dbfs(peak), to_dbfs(sqrt(total)), to_dbfs(sqrt(best)));
    free(prefix);
}

// --- Rendering -------------------------------------------------------------

static void out_note_on(void *c, uint8_t voice, uint8_t note, uint8_t velocity,
                        uint8_t pan, const synth_patch_t *patch, uint16_t gain,
                        int16_t bend, uint8_t range) {
    synth_engine_note_on_patch(c, voice, note, velocity, pan, patch, gain, bend,
                               range);
}
static void out_note_off(void *c, uint8_t voice) {
    synth_engine_note_off(c, voice);
}
static void out_resume(void *c, uint8_t voice, uint8_t note, uint8_t velocity,
                       uint8_t pan, const synth_patch_t *patch, uint16_t gain,
                       int16_t bend, uint8_t range,
                       const synth_adsr_t *envelope) {
    synth_engine_resume_patch(c, voice, note, velocity, pan, patch, gain, bend,
                              range, envelope);
}
static void out_cut(void *c, uint8_t voice) {
    synth_engine_voice_cut(c, voice);
}
static void out_se_start(void *c, uint8_t voice, const synth_se_layer_t *layer,
                         int16_t offset, uint16_t gain, uint8_t pan) {
    synth_engine_se_start(c, voice, layer, offset, gain, pan);
}
static bool out_voice_active(void *c, uint8_t voice) {
    return synth_engine_voice_active(c, voice);
}
static void out_set_gain(void *c, uint8_t voice, uint16_t gain) {
    synth_engine_set_voice_gain(c, voice, gain);
}
static void out_bend(void *c, uint8_t voice, int16_t bend, uint8_t range) {
    synth_engine_set_pitch_bend(c, voice, bend, range);
}
static void out_percussion(void *c, uint8_t pcm_id, uint8_t velocity,
                           uint8_t pan) {
    synth_engine_percussion_trigger(c, pcm_id, velocity, pan);
}
static void out_percussion_off(void *c) {
    synth_engine_percussion_all_off(c);
}
static void out_pcm_se_start(void *c, uint8_t pcm_id, uint16_t gain,
                             uint8_t pan) {
    synth_engine_pcm_se_start(c, pcm_id, gain, pan);
}
static void out_pcm_se_stop(void *c) {
    synth_engine_pcm_se_stop(c);
}
static bool out_pcm_se_active(void *c) {
    return synth_engine_pcm_se_active(c);
}

static synth_engine_t engine;
static midi_synth_t synth;
static cyd_dispatch_t dispatch;

static bool everything_silent(void) {
    return synth_engine_active_voice_count(&engine) == 0u &&
           synth_engine_active_percussion_count(&engine) == 0u &&
           !synth_engine_pcm_se_active(&engine) &&
           synth.status.active_se_count == 0u &&
           synth.status.stolen_note_count == 0u;
}

static void put_u16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}
static void put_u32(uint8_t *p, uint32_t v) {
    put_u16(p, (uint16_t)v);
    put_u16(p + 2, (uint16_t)(v >> 16));
}

static void write_wav(const char *path, const uint8_t *pcm, uint32_t bytes) {
    FILE *file = fopen(path, "wb");
    if (file == NULL) {
        die("cannot write %s: %s", path, strerror(errno));
    }
    uint8_t header[44];
    memcpy(header, "RIFF", 4);
    put_u32(header + 4, 36u + bytes);
    memcpy(header + 8, "WAVEfmt ", 8);
    put_u32(header + 16, 16u);
    put_u16(header + 20, 1u);  // PCM
    put_u16(header + 22, 2u);  // channels
    put_u32(header + 24, SYNTH_SAMPLE_RATE_HZ);
    put_u32(header + 28, SYNTH_SAMPLE_RATE_HZ * 4u);
    put_u16(header + 32, 4u);  // block align
    put_u16(header + 34, 16u); // bits per sample
    memcpy(header + 36, "data", 4);
    put_u32(header + 40, bytes);
    if (fwrite(header, sizeof(header), 1, file) != 1 ||
        (bytes != 0u && fwrite(pcm, bytes, 1, file) != 1) ||
        fclose(file) != 0) {
        die("write error on %s", path);
    }
}

static void load_bank(const char *path) {
    FILE *file = fopen(path, "rb");
    if (file == NULL) {
        die("cannot open %s: %s", path, strerror(errno));
    }
    uint8_t bytes[SYNTH_SE_SLOT_COUNT * SYNTH_SE_DEF_SIZE + 1u];
    const size_t size = fread(bytes, 1, sizeof(bytes), file);
    fclose(file);
    if (size == 0u || size % SYNTH_SE_DEF_SIZE != 0u ||
        size > SYNTH_SE_SLOT_COUNT * SYNTH_SE_DEF_SIZE) {
        die("%s: size %zu is not a multiple of %u bytes within %u slots", path,
            size, SYNTH_SE_DEF_SIZE, SYNTH_SE_SLOT_COUNT);
    }
    // As the CYD sends it: 72 packets of 16 bytes (before t=0).
    for (size_t slot = 0u; slot < size / SYNTH_SE_DEF_SIZE; ++slot) {
        for (uint8_t offset = 0u; offset < SYNTH_SE_DEF_SIZE; offset += 16u) {
            uint8_t data[3u + 16u] = {CYD_PACKET_CMD_SE_DEFINE, (uint8_t)slot,
                                      offset};
            memcpy(&data[3], &bytes[slot * SYNTH_SE_DEF_SIZE + offset], 16u);
            cyd_dispatch_packet_data(&dispatch, data, sizeof(data));
        }
    }
}

int main(int argc, char **argv) {
    const char *out_path = NULL;
    const char *sound_path = NULL;
    const char *bank_path = NULL;
    uint32_t tail_ms = DEFAULT_TAIL_MS;
    bool have_length = false;
    uint32_t length_ms = 0u;
    bool print_hash = false;
    bool want_stats = false;
    event_list_t events = {0};

    for (int i = 1; i < argc; ++i) {
        const char *arg = argv[i];
        const bool has_value = i + 1 < argc;
        if (strcmp(arg, "-h") == 0 || strcmp(arg, "--help") == 0) {
            usage(stdout);
            return 0;
        } else if (strcmp(arg, "--hash") == 0) {
            print_hash = true;
        } else if (strcmp(arg, "--stats") == 0) {
            want_stats = true;
        } else if (strcmp(arg, "--yield") == 0) {
            if (!has_value || argv[i + 1][0] == '-') {
                die("--yield needs at least one channel (1..16)");
            }
            while (i + 1 < argc && argv[i + 1][0] != '-') {
                const unsigned channel = parse_uint(argv[++i], 16u, "channel");
                if (channel == 0u) {
                    die("bad channel \"0\" (1..16)");
                }
                const uint8_t bytes[] = {(uint8_t)(0xb0u | (channel - 1u)),
                                         MIDI_YIELD_CC, 127u};
                event_add_midi(&events, 0u, GROUP_YIELD, bytes, sizeof(bytes));
            }
        } else if (!has_value) {
            die("unknown option or missing value: %s", arg);
        } else if (strcmp(arg, "-o") == 0) {
            out_path = argv[++i];
        } else if (strcmp(arg, "--sound") == 0) {
            sound_path = argv[++i];
        } else if (strcmp(arg, "--se-bank") == 0) {
            bank_path = argv[++i];
        } else if (strcmp(arg, "--tail") == 0) {
            tail_ms = parse_uint(argv[++i], MAX_TIME_MS, "tail");
        } else if (strcmp(arg, "--length") == 0) {
            length_ms = parse_uint(argv[++i], MAX_TIME_MS, "length");
            have_length = true;
        } else if (strcmp(arg, "--se") == 0) {
            unsigned slot, velocity;
            parse_pair(argv[++i], SYNTH_SE_SLOT_COUNT - 1u, 127u, 127u, &slot,
                       &velocity, "--se value");
            const uint8_t bytes[] = {0x90u | MIDI_SE_CHANNEL, (uint8_t)slot,
                                     (uint8_t)velocity};
            event_add_midi(&events, 0u, GROUP_SE, bytes, sizeof(bytes));
        } else if (strcmp(arg, "--se-note") == 0) {
            unsigned slot, note;
            parse_pair(argv[++i], SYNTH_SE_SLOT_COUNT - 1u, 127u, 60u, &slot,
                       &note, "--se-note value");
            const uint8_t bytes[] = {0xc0u | MIDI_SE_PITCHED_CHANNEL,
                                     (uint8_t)slot,
                                     0x90u | MIDI_SE_PITCHED_CHANNEL,
                                     (uint8_t)note, 127u};
            event_add_midi(&events, 0u, GROUP_SE, bytes, sizeof(bytes));
        } else {
            die("unknown option: %s", arg);
        }
    }
    if (out_path == NULL && !print_hash && !want_stats) {
        usage(stderr);
        die("-o out.wav (or --hash, --stats) is required");
    }

    if (sound_path != NULL) {
        load_sound_file(&events, sound_path);
    }
    qsort(events.items, events.count, sizeof(event_t), event_compare);

    const midi_synth_output_t output = {
        .context = &engine,
        .note_on = out_note_on,
        .note_off = out_note_off,
        .resume = out_resume,
        .voice_cut = out_cut,
        .se_start = out_se_start,
        .voice_active = out_voice_active,
        .set_gain = out_set_gain,
        .set_pitch_bend = out_bend,
        .percussion_trigger = out_percussion,
        .percussion_all_off = out_percussion_off,
        .pcm_se_start = out_pcm_se_start,
        .pcm_se_stop = out_pcm_se_stop,
        .pcm_se_active = out_pcm_se_active,
    };
    synth_engine_init(&engine);
    midi_synth_init(&synth, &output);
    cyd_dispatch_init(&dispatch, &synth);
    if (bank_path != NULL) {
        load_bank(bank_path);
    }

    const uint32_t last_event_ms =
        events.count != 0u ? events.items[events.count - 1u].ms : 0u;
    const uint64_t last_event_frame = (uint64_t)last_event_ms * FRAMES_PER_MS;
    const uint64_t end_frame =
        have_length ? (uint64_t)length_ms * FRAMES_PER_MS
                    : last_event_frame + (uint64_t)tail_ms * FRAMES_PER_MS;

    uint8_t *pcm = NULL;
    size_t pcm_capacity = 0u;
    uint32_t frame_count = 0u;
    uint64_t hash = 14695981039346656037ull;
    int peak = 0;
    size_t next_event = 0u;
    uint32_t buffer[BLOCK_FRAMES];

    // Same order as the device: events, render, advance (midi_poll() advances
    // by the frames rendered since its last call, then reads the input).
    while ((uint64_t)frame_count < end_frame) {
        while (next_event < events.count &&
               (uint64_t)events.items[next_event].ms * FRAMES_PER_MS <=
                   frame_count) {
            const event_t *event = &events.items[next_event++];
            cyd_dispatch_packet_data(&dispatch, event->data, event->length);
        }
        if (!have_length && next_event == events.count &&
            (uint64_t)frame_count >= last_event_frame && everything_silent()) {
            break;
        }
        uint32_t n = BLOCK_FRAMES;
        if (end_frame - frame_count < n) {
            n = (uint32_t)(end_frame - frame_count);
        }
        synth_engine_render(&engine, buffer, n);
        midi_synth_advance(&synth, n);

        const size_t need = ((size_t)frame_count + n) * 4u;
        if (need > pcm_capacity) {
            pcm_capacity = need * 2u + 4096u;
            pcm = realloc(pcm, pcm_capacity);
            if (pcm == NULL) {
                die("out of memory");
            }
        }
        for (uint32_t i = 0u; i < n; ++i) {
            const int16_t left = (int16_t)(buffer[i] >> 16);
            const int16_t right = (int16_t)(buffer[i] & 0xffffu);
            uint8_t *p = &pcm[((size_t)frame_count + i) * 4u];
            put_u16(p, (uint16_t)left);
            put_u16(p + 2, (uint16_t)right);
            for (unsigned b = 0u; b < 4u; ++b) {
                hash ^= p[b];
                hash *= 1099511628211ull;
            }
            const int al = left < 0 ? -(int)left : left;
            const int ar = right < 0 ? -(int)right : right;
            peak = al > peak ? al : peak;
            peak = ar > peak ? ar : peak;
        }
        frame_count += n;
    }

    if (out_path != NULL) {
        write_wav(out_path, pcm, frame_count * 4u);
    }
    if (print_hash) {
        printf("%016llx\n", (unsigned long long)hash);
    }
    if (want_stats) {
        print_stats(pcm, frame_count, peak);
    }
    const midi_status_t *status = &synth.status;
    fprintf(stderr,
            "render_wav: %.3f s (%u frames), peak %d, limited %u blocks, clipped %u frames, "
            "se_played %u, se_dropped %u, se_pcm_skipped %u, "
            "packet_errors %u\n",
            (double)frame_count / SYNTH_SAMPLE_RATE_HZ, frame_count, peak,
            engine.limited_block_count, engine.clipped_frame_count,
            status->se_played, status->se_dropped,
            status->se_pcm_skipped, status->packet_errors);
    free(pcm);
    free(events.items);
    return 0;
}
