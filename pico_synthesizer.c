#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>

#include "hardware/clocks.h"
#include "pico/stdlib.h"

#include "audio_i2s.h"
#include "synth_config.h"

static const uint8_t test_scale_notes[] = {
    60u, // C4
    62u, // D4
    64u, // E4
    65u, // F4
    67u, // G4
    69u, // A4
    71u, // B4
    72u, // C5
};

static const char *const test_scale_names[] = {
    "C4", "D4", "E4", "F4", "G4", "A4", "B4", "C5",
};

static_assert(count_of(test_scale_notes) == count_of(test_scale_names),
              "Each test-scale note requires a display name");

static const char *adsr_stage_name(synth_adsr_stage_t stage) {
    switch (stage) {
        case SYNTH_ADSR_IDLE:
            return "idle";
        case SYNTH_ADSR_ATTACK:
            return "attack";
        case SYNTH_ADSR_DECAY:
            return "decay";
        case SYNTH_ADSR_SUSTAIN:
            return "sustain";
        case SYNTH_ADSR_RELEASE:
            return "release";
    }
    return "unknown";
}

int main(void) {
    gpio_init(EXPANSION_SD_CS_PIN);
    gpio_put(EXPANSION_SD_CS_PIN, true);
    gpio_set_dir(EXPANSION_SD_CS_PIN, GPIO_OUT);

    stdio_init_all();

    gpio_init(TEST_TONE_BUTTON_PIN);
    gpio_set_dir(TEST_TONE_BUTTON_PIN, GPIO_IN);
    gpio_pull_up(TEST_TONE_BUTTON_PIN);

    const bool initial_button_pressed = !gpio_get(TEST_TONE_BUTTON_PIN);
    uint test_scale_index = 0;
    uint next_scale_index = initial_button_pressed ? 1u : 0u;
    bool raw_button_pressed = initial_button_pressed;
    bool button_pressed = initial_button_pressed;
    absolute_time_t raw_button_change_time = get_absolute_time();

    audio_i2s_set_test_tone_note(test_scale_notes[test_scale_index]);
    audio_i2s_set_test_tone_enabled(initial_button_pressed);

    printf("\nXIAO RP2040 wavetable synthesizer\n");
    printf("sysclk: %" PRIu32 " Hz\n", clock_get_hz(clk_sys));
    printf("test scale: C4 D4 E4 F4 G4 A4 B4 C5\n");
    printf("initial note: %s (MIDI %u)\n",
           test_scale_names[test_scale_index],
           test_scale_notes[test_scale_index]);
    printf("I2S: %u Hz, 16-bit stereo, "
           "BCK=D8/GPIO%u, LRCK=D10/GPIO%u, DATA=D9/GPIO%u\n",
           SYNTH_SAMPLE_RATE_HZ,
           I2S_BCK_PIN,
           I2S_LRCK_PIN,
           I2S_DATA_PIN);
    printf("test scale button: D1/GPIO%u, active low, %u ms debounce\n",
           TEST_TONE_BUTTON_PIN,
           TEST_TONE_DEBOUNCE_MS);
    printf("ADSR: A=%u ms D=%u ms S=%u/32767 R=%u ms\n",
           SYNTH_ADSR_ATTACK_MS,
           SYNTH_ADSR_DECAY_MS,
           SYNTH_ADSR_SUSTAIN_Q15,
           SYNTH_ADSR_RELEASE_MS);
    printf("SD slot disabled: D2/GPIO%u CS=high; remove the microSD card\n",
           EXPANSION_SD_CS_PIN);

    audio_i2s_init();

    absolute_time_t next_status_time = make_timeout_time_ms(1000);
    while (true) {
        const absolute_time_t now = get_absolute_time();
        const bool current_raw_button_pressed =
            !gpio_get(TEST_TONE_BUTTON_PIN);

        if (current_raw_button_pressed != raw_button_pressed) {
            raw_button_pressed = current_raw_button_pressed;
            raw_button_change_time = now;
        } else if (raw_button_pressed != button_pressed &&
                   absolute_time_diff_us(raw_button_change_time, now) >=
                       (int64_t)TEST_TONE_DEBOUNCE_MS * 1000) {
            button_pressed = raw_button_pressed;
            if (button_pressed) {
                test_scale_index = next_scale_index;
                next_scale_index =
                    (next_scale_index + 1u) % count_of(test_scale_notes);
                audio_i2s_set_test_tone_note(
                    test_scale_notes[test_scale_index]);
                printf("test scale note: %s (MIDI %u)\n",
                       test_scale_names[test_scale_index],
                       test_scale_notes[test_scale_index]);
            }
        }

        audio_i2s_set_test_tone_enabled(button_pressed);

        if (time_reached(next_status_time)) {
            const audio_i2s_status_t status = audio_i2s_get_status();
            printf("audio: gate=%s note=%u env=%s level=%u frames=%" PRIu32
                   " dma_irq=%" PRIu32 " underrun=%" PRIu32
                   " pio_clk=%" PRIu32 " Hz\n",
                   status.test_tone_enabled ? "on" : "off",
                   status.test_tone_note,
                   adsr_stage_name(status.envelope_stage),
                   status.envelope_level_q15,
                   status.sample_frames,
                   status.dma_interrupt_count,
                   status.underrun_count,
                   status.pio_clock_hz);
            next_status_time = delayed_by_ms(next_status_time, 1000);
        }

        sleep_ms(2);
    }
}
