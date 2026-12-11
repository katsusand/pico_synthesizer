#include "synth_pitch.h"

#include <assert.h>

#include "synth_config.h"

static_assert(SYNTH_SAMPLE_RATE_HZ == 32000u,
              "Regenerate the MIDI pitch table when changing sample rate");

// 32-bit phase increments for MIDI notes 0..127 at 32 kHz.
// Values are round(440 * 2^((note - 69) / 12) * 2^32 / 32000).
static const uint32_t midi_phase_increments[SYNTH_MIDI_NOTE_COUNT] = {
    1097337u, 1162588u, 1231719u, 1304961u, 1382558u, 1464769u, 1551869u, 1644148u,
    1741914u, 1845494u, 1955233u, 2071497u, 2194674u, 2325176u, 2463439u, 2609922u,
    2765116u, 2929539u, 3103738u, 3288296u, 3483828u, 3690988u, 3910465u, 4142993u,
    4389349u, 4650353u, 4926877u, 5219845u, 5530233u, 5859077u, 6207476u, 6576592u,
    6967657u, 7381975u, 7820930u, 8285987u, 8778697u, 9300706u, 9853754u, 10439689u,
    11060465u, 11718155u, 12414953u, 13153184u, 13935313u, 14763950u, 15641860u, 16571974u,
    17557394u, 18601411u, 19707509u, 20879378u, 22120931u, 23436310u, 24829905u, 26306368u,
    27870626u, 29527900u, 31283720u, 33143947u, 35114789u, 37202823u, 39415018u, 41758757u,
    44241862u, 46872620u, 49659811u, 52612737u, 55741253u, 59055800u, 62567441u, 66287895u,
    70229578u, 74405646u, 78830036u, 83517514u, 88483724u, 93745240u, 99319622u, 105225474u,
    111482506u, 118111601u, 125134882u, 132575789u, 140459156u, 148811292u, 157660072u, 167035027u,
    176967447u, 187490479u, 198639243u, 210450947u, 222965012u, 236223201u, 250269764u, 265151578u,
    280918312u, 297622584u, 315320144u, 334070055u, 353934894u, 374980958u, 397278486u, 420901894u,
    445930023u, 472446403u, 500539528u, 530303157u, 561836623u, 595245168u, 630640287u, 668140110u,
    707869788u, 749961916u, 794556973u, 841803789u, 891860047u, 944892805u, 1001079055u, 1060606313u,
    1123673247u, 1190490335u, 1261280574u, 1336280220u, 1415739577u, 1499923833u, 1589113945u, 1683607578u
};

uint32_t synth_midi_note_to_phase_increment(uint8_t midi_note) {
    if (midi_note >= SYNTH_MIDI_NOTE_COUNT) {
        midi_note = SYNTH_MIDI_NOTE_COUNT - 1u;
    }
    return midi_phase_increments[midi_note];
}

uint32_t synth_midi_note_to_phase_increment_bent(uint8_t midi_note,
                                                 int16_t pitch_bend,
                                                 uint8_t bend_range_semitones) {
    if (pitch_bend < SYNTH_MIDI_PITCH_BEND_MIN) {
        pitch_bend = SYNTH_MIDI_PITCH_BEND_MIN;
    } else if (pitch_bend > SYNTH_MIDI_PITCH_BEND_MAX) {
        pitch_bend = SYNTH_MIDI_PITCH_BEND_MAX;
    }

    if (bend_range_semitones == 0u || pitch_bend == 0) {
        return synth_midi_note_to_phase_increment(midi_note);
    }

    // Represent the fractional MIDI note in Q16.16. Interpolation between
    // adjacent table entries is linear in frequency and keeps all pitch-bend
    // work out of the sample renderer. The maximum error within one semitone
    // is small enough for the default +/-2-semitone performance range.
    const int64_t bend_offset_q16 =
        ((int64_t)pitch_bend * bend_range_semitones * 65536ll) / 8192ll;
    int64_t bent_note_q16 = ((int64_t)midi_note << 16u) + bend_offset_q16;
    const int64_t max_note_q16 =
        ((int64_t)(SYNTH_MIDI_NOTE_COUNT - 1u) << 16u);
    if (bent_note_q16 < 0) {
        bent_note_q16 = 0;
    } else if (bent_note_q16 > max_note_q16) {
        bent_note_q16 = max_note_q16;
    }

    const uint8_t lower_note = (uint8_t)(bent_note_q16 >> 16u);
    const uint32_t fraction_q16 = (uint32_t)bent_note_q16 & 0xffffu;
    const uint32_t lower_increment = midi_phase_increments[lower_note];
    const uint32_t upper_increment =
        lower_note + 1u < SYNTH_MIDI_NOTE_COUNT
            ? midi_phase_increments[lower_note + 1u]
            : lower_increment;
    const uint64_t interpolated =
        (uint64_t)lower_increment +
        (((uint64_t)(upper_increment - lower_increment) * fraction_q16 +
          0x8000u) >> 16u);
    return (uint32_t)interpolated;
}

uint32_t synth_pitch_q8_to_phase_increment(int32_t pitch_q8) {
    const int32_t max_q8 = (int32_t)((SYNTH_MIDI_NOTE_COUNT - 1u) << 8);
    if (pitch_q8 < 0) {
        pitch_q8 = 0;
    } else if (pitch_q8 > max_q8) {
        pitch_q8 = max_q8;
    }
    const uint32_t note = (uint32_t)pitch_q8 >> 8;
    const uint32_t fraction = (uint32_t)pitch_q8 & 0xffu;
    const uint32_t lower = midi_phase_increments[note];
    if (note + 1u >= SYNTH_MIDI_NOTE_COUNT) {
        return lower;
    }
    const uint32_t upper = midi_phase_increments[note + 1u];
    return lower + (uint32_t)(((uint64_t)(upper - lower) * fraction) >> 8);
}
