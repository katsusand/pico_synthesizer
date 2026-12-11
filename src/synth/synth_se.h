#ifndef SYNTH_SE_H
#define SYNTH_SE_H

// Sound effect definitions: a bank of 64 slots of 48 bytes (little endian),
// written by the CYD with packet command 72, and helpers to decode a slot
// into structs. Plain C with no Pico SDK headers. The layout and the units
// are in docs/game-sound.md section 5 (and cyd_game_engine docs/sound.md).
//
//   offset 0   header (8 bytes)
//   offset 8   layer 1 (20 bytes)
//   offset 28  layer 2 (20 bytes)

#include <stdbool.h>
#include <stdint.h>

#define SYNTH_SE_SLOT_COUNT   64u
#define SYNTH_SE_DEF_SIZE     48u
#define SYNTH_SE_HEADER_SIZE   8u
#define SYNTH_SE_LAYER_SIZE   20u
#define SYNTH_SE_LAYER_COUNT   2u

#define SYNTH_SE_FLAG_LAYER1  0x01u
#define SYNTH_SE_FLAG_LAYER2  0x02u
#define SYNTH_SE_FLAG_PCM     0x04u

// One synthesized layer. Fields are as stored; units:
//   pitch        MIDI note x 256 (1/256 semitone). Noise: the noise clock
//   slide        1/256 semitone per ms (per control step: x2)
//   slide_accel  added to slide at every control step, 1/256 semitone/ms
//   vib_depth    1/16 semitone, vib_rate 0.25 Hz
//   arp_step     semitones, arp_time 4 ms (0 = off)
//   duty         wave 10: high part of the period in 1/256; duty_sweep per
//                control step
//   attack 1 ms, hold 4 ms, decay 8 ms; punch: extra level at the start of
//   hold in 1/256 of full scale
//   repeat       4 ms (0 = off)
//   lpf          0 = off, 1..255 = cutoff index; lpf_sweep per control step
typedef struct {
    uint8_t wave;
    uint8_t volume;
    uint16_t pitch;
    int16_t slide;
    int8_t slide_accel;
    uint8_t vib_depth;
    uint8_t vib_rate;
    int8_t arp_step;
    uint8_t arp_time;
    uint8_t duty;
    int8_t duty_sweep;
    uint8_t attack;
    uint8_t hold;
    uint8_t decay;
    uint8_t punch;
    uint8_t repeat;
    uint8_t lpf;
    int8_t lpf_sweep;
} synth_se_layer_t;

typedef struct {
    uint8_t flags;
    uint8_t priority;
    uint8_t volume;
    uint8_t layer2_delay; // 2 ms units
    uint8_t pcm_id;
    uint8_t pcm_volume;
    synth_se_layer_t layers[SYNTH_SE_LAYER_COUNT];
} synth_se_def_t;

typedef struct {
    uint8_t bytes[SYNTH_SE_SLOT_COUNT][SYNTH_SE_DEF_SIZE];
} synth_se_bank_t;

// Clears every slot, then loads the built-in demo effects into slots 0..5
// (0 jump, 1 coin, 2 explosion with PCM, 3 laser, 4 hit (PCM only), 5 power-up
// with PCM). The CYD overwrites them.
void synth_se_bank_init(synth_se_bank_t *bank);

// Writes bytes into a slot at `offset`. Returns false (and writes nothing)
// if slot >= 64 or offset + length exceeds 48 bytes.
bool synth_se_bank_write(synth_se_bank_t *bank,
                         uint8_t slot,
                         uint8_t offset,
                         const uint8_t *data,
                         uint8_t length);

// Decodes a slot. Returns false for a slot out of range or an undefined one
// (flags with no layer and no PCM).
bool synth_se_decode(const synth_se_bank_t *bank,
                     uint8_t slot,
                     synth_se_def_t *def);

// Number of synthesized layers the definition uses (0..2).
unsigned synth_se_used_layer_count(const synth_se_def_t *def);

// Serializes a definition into 48 bytes (tests and the built-in demos).
void synth_se_encode(const synth_se_def_t *def, uint8_t bytes[SYNTH_SE_DEF_SIZE]);

#endif
