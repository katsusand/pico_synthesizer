#include "synth_se.h"

#include <string.h>

#include "pcm_samples.h"

static uint16_t read_u16(const uint8_t *bytes) {
    return (uint16_t)(bytes[0] | ((unsigned)bytes[1] << 8));
}

static void write_u16(uint8_t *bytes, uint16_t value) {
    bytes[0] = (uint8_t)(value & 0xffu);
    bytes[1] = (uint8_t)(value >> 8);
}

static void decode_layer(const uint8_t *b, synth_se_layer_t *layer) {
    layer->wave = b[0];
    layer->volume = b[1];
    layer->pitch = read_u16(&b[2]);
    layer->slide = (int16_t)read_u16(&b[4]);
    layer->slide_accel = (int8_t)b[6];
    layer->vib_depth = b[7];
    layer->vib_rate = b[8];
    layer->arp_step = (int8_t)b[9];
    layer->arp_time = b[10];
    layer->duty = b[11];
    layer->duty_sweep = (int8_t)b[12];
    layer->attack = b[13];
    layer->hold = b[14];
    layer->decay = b[15];
    layer->punch = b[16];
    layer->repeat = b[17];
    layer->lpf = b[18];
    layer->lpf_sweep = (int8_t)b[19];
}

static void encode_layer(const synth_se_layer_t *layer, uint8_t *b) {
    b[0] = layer->wave;
    b[1] = layer->volume;
    write_u16(&b[2], layer->pitch);
    write_u16(&b[4], (uint16_t)layer->slide);
    b[6] = (uint8_t)layer->slide_accel;
    b[7] = layer->vib_depth;
    b[8] = layer->vib_rate;
    b[9] = (uint8_t)layer->arp_step;
    b[10] = layer->arp_time;
    b[11] = layer->duty;
    b[12] = (uint8_t)layer->duty_sweep;
    b[13] = layer->attack;
    b[14] = layer->hold;
    b[15] = layer->decay;
    b[16] = layer->punch;
    b[17] = layer->repeat;
    b[18] = layer->lpf;
    b[19] = (uint8_t)layer->lpf_sweep;
}

void synth_se_encode(const synth_se_def_t *def, uint8_t bytes[SYNTH_SE_DEF_SIZE]) {
    memset(bytes, 0, SYNTH_SE_DEF_SIZE);
    bytes[0] = def->flags;
    bytes[1] = def->priority;
    bytes[2] = def->volume;
    bytes[3] = def->layer2_delay;
    bytes[4] = def->pcm_id;
    bytes[5] = def->pcm_volume;
    for (unsigned i = 0u; i < SYNTH_SE_LAYER_COUNT; ++i) {
        encode_layer(&def->layers[i],
                     &bytes[SYNTH_SE_HEADER_SIZE + i * SYNTH_SE_LAYER_SIZE]);
    }
}

bool synth_se_decode(const synth_se_bank_t *bank,
                     uint8_t slot,
                     synth_se_def_t *def) {
    if (slot >= SYNTH_SE_SLOT_COUNT) {
        return false;
    }
    const uint8_t *b = bank->bytes[slot];
    if ((b[0] & (SYNTH_SE_FLAG_LAYER1 | SYNTH_SE_FLAG_LAYER2 |
                 SYNTH_SE_FLAG_PCM)) == 0u) {
        return false;
    }
    def->flags = b[0];
    def->priority = b[1];
    def->volume = b[2];
    def->layer2_delay = b[3];
    def->pcm_id = b[4];
    def->pcm_volume = b[5];
    for (unsigned i = 0u; i < SYNTH_SE_LAYER_COUNT; ++i) {
        decode_layer(&b[SYNTH_SE_HEADER_SIZE + i * SYNTH_SE_LAYER_SIZE],
                     &def->layers[i]);
    }
    return true;
}

unsigned synth_se_used_layer_count(const synth_se_def_t *def) {
    return ((def->flags & SYNTH_SE_FLAG_LAYER1) != 0u ? 1u : 0u) +
           ((def->flags & SYNTH_SE_FLAG_LAYER2) != 0u ? 1u : 0u);
}

bool synth_se_bank_write(synth_se_bank_t *bank,
                         uint8_t slot,
                         uint8_t offset,
                         const uint8_t *data,
                         uint8_t length) {
    if (slot >= SYNTH_SE_SLOT_COUNT ||
        (unsigned)offset + length > SYNTH_SE_DEF_SIZE) {
        return false;
    }
    memcpy(&bank->bytes[slot][offset], data, length);
    return true;
}

// --- Built-in demo effects (slots 0..5) -------------------------------------
// They make the console `SE <slot>` command usable without the CYD. Notes are
// given as note * 256; slide is 1/256 semitone per ms.

#define NOTE(n) ((uint16_t)((n) * 256u))

static void load_demo(synth_se_bank_t *bank,
                      unsigned slot,
                      const synth_se_def_t *def) {
    synth_se_encode(def, bank->bytes[slot]);
}

void synth_se_bank_init(synth_se_bank_t *bank) {
    memset(bank, 0, sizeof(*bank));

    // 0 jump: 1/2 pulse sliding up one octave in about 100 ms.
    load_demo(bank, 0u, &(synth_se_def_t){
        .flags = SYNTH_SE_FLAG_LAYER1, .priority = 2u, .volume = 255u,
        .layers[0] = {.wave = 1u, .volume = 255u, .pitch = NOTE(60u),
                      .slide = 26, .attack = 1u, .hold = 8u, .decay = 12u},
    });

    // 1 coin: 1/4 pulse, B5 then E6 (+5 semitones) after 80 ms.
    load_demo(bank, 1u, &(synth_se_def_t){
        .flags = SYNTH_SE_FLAG_LAYER1, .priority = 3u, .volume = 255u,
        .layers[0] = {.wave = 2u, .volume = 255u, .pitch = NOTE(83u),
                      .arp_step = 5, .arp_time = 20u, .attack = 1u,
                      .hold = 30u, .decay = 20u},
    });

    // 2 explosion: white noise whose low-pass closes (layer 1) over a low sine
    // thump that falls about 9 semitones (layer 2), and the explosion sample.
    load_demo(bank, 2u, &(synth_se_def_t){
        .flags = SYNTH_SE_FLAG_LAYER1 | SYNTH_SE_FLAG_LAYER2 |
                 SYNTH_SE_FLAG_PCM,
        .priority = 5u, .volume = 255u,
        .pcm_id = PCM_EXPLOSION, .pcm_volume = 160u,
        .layers[0] = {.wave = 7u, .volume = 160u, .pitch = NOTE(60u),
                      .attack = 1u, .hold = 10u, .decay = 60u, .punch = 128u,
                      .lpf = 200u, .lpf_sweep = -1},
        .layers[1] = {.wave = 0u, .volume = 170u, .pitch = NOTE(36u),
                      .slide = -8, .attack = 1u, .hold = 5u, .decay = 40u},
    });

    // 3 laser: falling saw with a fast downward slide and vibrato, doubled by a
    // thinning variable pulse.
    load_demo(bank, 3u, &(synth_se_def_t){
        .flags = SYNTH_SE_FLAG_LAYER1 | SYNTH_SE_FLAG_LAYER2, .priority = 3u,
        .volume = 255u,
        .layers[0] = {.wave = 6u, .volume = 255u, .pitch = NOTE(96u),
                      .slide = -50, .vib_depth = 8u, .vib_rate = 120u,
                      .attack = 1u, .hold = 6u, .decay = 20u},
        .layers[1] = {.wave = 10u, .volume = 130u, .pitch = NOTE(84u),
                      .slide = -50, .duty = 128u, .duty_sweep = -1,
                      .attack = 1u, .hold = 6u, .decay = 20u},
    });

    // 4 hit: the punch sample alone (no layer, so it takes no melodic voice).
    load_demo(bank, 4u, &(synth_se_def_t){
        .flags = SYNTH_SE_FLAG_PCM, .priority = 4u, .volume = 255u,
        .pcm_id = PCM_HIT, .pcm_volume = 255u,
    });

    // 5 power-up: a rising triangle with the whoosh sample under it.
    load_demo(bank, 5u, &(synth_se_def_t){
        .flags = SYNTH_SE_FLAG_LAYER1 | SYNTH_SE_FLAG_PCM,
        .priority = 3u, .volume = 255u,
        .pcm_id = PCM_POWERUP, .pcm_volume = 200u,
        .layers[0] = {.wave = 4u, .volume = 200u, .pitch = NOTE(60u),
                      .slide = 20, .attack = 5u, .hold = 40u, .decay = 20u},
    });
}
