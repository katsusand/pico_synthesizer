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

int main(void) {
    stdio_init_all();

    gpio_init(TEST_TONE_BUTTON_PIN);
    gpio_set_dir(TEST_TONE_BUTTON_PIN, GPIO_IN);
    // The board has an external 10 kOhm pull-up. Keep the internal pull-up as a
    // fallback for an unpopulated or disconnected button circuit.
    gpio_pull_up(TEST_TONE_BUTTON_PIN);

    const bool initial_button_pressed = !gpio_get(TEST_TONE_BUTTON_PIN);
    uint test_scale_index = 0;
    uint next_scale_index = initial_button_pressed ? 1u : 0u;
    bool previous_button_pressed = initial_button_pressed;

    audio_i2s_set_test_tone_note(test_scale_notes[test_scale_index]);
    audio_i2s_set_test_tone_enabled(initial_button_pressed);

    printf("\nRP2040 wavetable synthesizer\n");
    printf("sysclk: %" PRIu32 " Hz\n", clock_get_hz(clk_sys));
    printf("test scale: C4 D4 E4 F4 G4 A4 B4 C5\n");
    printf("initial note: %s (MIDI %u)\n",
           test_scale_names[test_scale_index],
           test_scale_notes[test_scale_index]);
    printf("I2S: %u Hz, 16-bit stereo, BCK=GPIO%u, LRCK=GPIO%u, DATA=GPIO%u\n",
           SYNTH_SAMPLE_RATE_HZ,
           I2S_BCK_PIN,
           I2S_LRCK_PIN,
           I2S_DATA_PIN);
    printf("test scale button: GPIO%u, active low, hardware debounce\n",
           TEST_TONE_BUTTON_PIN);

    audio_i2s_init();

    absolute_time_t next_status_time = make_timeout_time_ms(1000);
    while (true) {
        // The external 10 kOhm pull-up and capacitor perform button debounce.
        // Firmware intentionally applies no debounce state machine.
        const bool button_pressed = !gpio_get(TEST_TONE_BUTTON_PIN);

        if (button_pressed && !previous_button_pressed) {
            test_scale_index = next_scale_index;
            next_scale_index =
                (next_scale_index + 1u) % count_of(test_scale_notes);
            audio_i2s_set_test_tone_note(test_scale_notes[test_scale_index]);
            printf("test scale note: %s (MIDI %u)\n",
                   test_scale_names[test_scale_index],
                   test_scale_notes[test_scale_index]);
        }

        audio_i2s_set_test_tone_enabled(button_pressed);
        previous_button_pressed = button_pressed;

        if (time_reached(next_status_time)) {
            const audio_i2s_status_t status = audio_i2s_get_status();
            printf("audio: tone=%s note=%u frames=%" PRIu32
                   " dma_irq=%" PRIu32 " underrun=%" PRIu32
                   " pio_clk=%" PRIu32 " Hz\n",
                   status.test_tone_enabled ? "on" : "off",
                   status.test_tone_note,
                   status.sample_frames,
                   status.dma_interrupt_count,
                   status.underrun_count,
                   status.pio_clock_hz);
            next_status_time = delayed_by_ms(next_status_time, 1000);
        }

        sleep_ms(2);
    }
}
