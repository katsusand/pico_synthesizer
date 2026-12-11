#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hardware/clocks.h"
#include "pico/stdlib.h"

#include "audio_i2s.h"
#include "cyd_packet.h"
#include "midi_uart.h"
#include "board_config.h"

// USB CDC console: one command per line, answered with "OK" or "ERR <reason>".
//   PKT <hex bytes...>   DATA of a packet, command byte first (PKT 70 90 3C 64)
//   SE <slot> [vel]      Note On on channel 16 (slot 0..63, velocity 1..127,
//                        default 100)
//   RESET                same as packet command 71
#define CONSOLE_LINE_MAX 127u
#define SE_DEFAULT_VELOCITY 100u
#define STATUS_PERIOD_MS 1000

static char console_line[CONSOLE_LINE_MAX + 1u];
static size_t console_line_length;
static bool console_line_overflow;
static bool console_ignore_lf;

// Parses a whole token as an unsigned number in the given base.
static bool parse_number(const char *token, int base, uint32_t max,
                         uint32_t *value) {
    char *end;
    const unsigned long parsed = strtoul(token, &end, base);
    if (end == token || *end != '\0' || parsed > max) {
        return false;
    }
    *value = (uint32_t)parsed;
    return true;
}

static void console_cmd_pkt(char *arguments) {
    if (arguments == NULL) {
        printf("ERR no bytes\n");
        return;
    }
    uint8_t data[CYD_PACKET_MAX_DATA];
    uint8_t length = 0u;
    for (char *token = strtok(arguments, " \t"); token != NULL;
         token = strtok(NULL, " \t")) {
        uint32_t value;
        if (length >= CYD_PACKET_MAX_DATA) {
            printf("ERR too many bytes (max %u)\n",
                   (unsigned int)CYD_PACKET_MAX_DATA);
            return;
        }
        if (!parse_number(token, 16, 0xffu, &value)) {
            printf("ERR bad hex byte '%s'\n", token);
            return;
        }
        data[length++] = (uint8_t)value;
    }
    if (length == 0u) {
        printf("ERR no bytes\n");
        return;
    }
    if (midi_dispatch_packet_data(data, length)) {
        printf("OK\n");
    } else {
        printf("ERR unknown command %02X\n", (unsigned int)data[0]);
    }
}

static void console_cmd_se(char *arguments) {
    if (arguments == NULL) {
        printf("ERR slot must be 0..%u\n",
               (unsigned int)(SYNTH_SE_SLOT_COUNT - 1u));
        return;
    }
    uint32_t slot;
    uint32_t velocity = SE_DEFAULT_VELOCITY;
    char *token = strtok(arguments, " \t");
    if (token == NULL ||
        !parse_number(token, 10, SYNTH_SE_SLOT_COUNT - 1u, &slot)) {
        printf("ERR slot must be 0..%u\n",
               (unsigned int)(SYNTH_SE_SLOT_COUNT - 1u));
        return;
    }
    token = strtok(NULL, " \t");
    if (token != NULL &&
        (!parse_number(token, 10, 127u, &velocity) || velocity == 0u)) {
        printf("ERR velocity must be 1..127\n");
        return;
    }
    if (strtok(NULL, " \t") != NULL) {
        printf("ERR too many arguments\n");
        return;
    }
    const uint8_t data[] = {
        CYD_PACKET_CMD_MIDI,
        (uint8_t)(0x90u | MIDI_SE_CHANNEL),
        (uint8_t)slot,
        (uint8_t)velocity,
    };
    if (midi_dispatch_packet_data(data, sizeof(data))) {
        printf("OK\n");
    } else {
        printf("ERR rejected\n");
    }
}

static void console_submit_line(void) {
    if (console_line_overflow) {
        printf("ERR line too long\n");
    } else {
        char *command = strtok(console_line, " \t");
        if (command == NULL) {
            // Empty line: no reply.
        } else if (strcmp(command, "PKT") == 0) {
            console_cmd_pkt(strtok(NULL, ""));
        } else if (strcmp(command, "SE") == 0) {
            console_cmd_se(strtok(NULL, ""));
        } else if (strcmp(command, "RESET") == 0) {
            const uint8_t data[] = {CYD_PACKET_CMD_RESET};
            midi_dispatch_packet_data(data, sizeof(data));
            printf("OK\n");
        } else {
            printf("ERR unknown command '%s'\n", command);
        }
    }

    console_line_length = 0u;
    console_line_overflow = false;
    console_line[0] = '\0';
}

static void console_poll(void) {
    int character;
    while ((character = stdio_getchar_timeout_us(0u)) >= 0) {
        if (character == '\r') {
            console_submit_line();
            console_ignore_lf = true;
            continue;
        }
        if (character == '\n') {
            if (!console_ignore_lf) {
                console_submit_line();
            }
            console_ignore_lf = false;
            continue;
        }

        console_ignore_lf = false;
        if (console_line_length < CONSOLE_LINE_MAX) {
            console_line[console_line_length++] = (char)character;
            console_line[console_line_length] = '\0';
        } else {
            console_line_overflow = true;
        }
    }
}

int main(void) {
    gpio_init(EXPANSION_SD_CS_PIN);
    gpio_put(EXPANSION_SD_CS_PIN, true);
    gpio_set_dir(EXPANSION_SD_CS_PIN, GPIO_OUT);

    stdio_init_all();

    printf("\nXIAO RP2040 wavetable synthesizer\n");
    printf("sysclk: %" PRIu32 " Hz\n", clock_get_hz(clk_sys));
    printf("I2S: %u Hz, 16-bit stereo, "
           "BCK=D8/GPIO%u, LRCK=D10/GPIO%u, DATA=D9/GPIO%u\n",
           SYNTH_SAMPLE_RATE_HZ,
           I2S_BCK_PIN,
           I2S_LRCK_PIN,
           I2S_DATA_PIN);
    printf("SD slot disabled: D2/GPIO%u CS=high; remove the microSD card\n",
           EXPANSION_SD_CS_PIN);
    printf("CYD packets: UART0 RX=D7/GPIO%u, %u baud, DST 0x%02X, "
           "pitch bend +/- %u semitones\n",
           MIDI_UART_RX_PIN,
           MIDI_UART_BAUD_RATE,
           (unsigned int)CYD_PACKET_ADDR_SYNTH,
           MIDI_DEFAULT_PITCH_BEND_RANGE_SEMITONES);
    printf("drums: MIDI channel 10; notes 36,37,38,42,45,46,47,50\n");
    printf("pcm: %u samples, %" PRIu32 " of %u bytes\n", pcm_sample_count(),
           pcm_total_bytes(), PCM_MAX_TOTAL_BYTES);
    printf("console: PKT <hex bytes...> | SE <slot> [velocity] | RESET\n");
    printf("console response: OK or ERR <reason>\n");

    audio_i2s_init();
    midi_init();

    absolute_time_t next_status_time = make_timeout_time_ms(STATUS_PERIOD_MS);
    while (true) {
        midi_poll();
        console_poll();

        if (time_reached(next_status_time)) {
            const audio_i2s_status_t status = audio_i2s_get_status();
            const midi_status_t midi_status = midi_get_status();
            audio_i2s_reset_render_max();
            printf("status: packets=%" PRIu32 " packet_err=%" PRIu32
                   " uart_err=%" PRIu32 " rx_overflow=%" PRIu32
                   " voices=%u percussion=%u notes=%u logical=%u stolen=%u"
                   " se=%u se_played=%" PRIu32 " se_dropped=%" PRIu32
                   " se_pcm_skipped=%" PRIu32
                   " underrun=%" PRIu32
                   " limited=%" PRIu32 " clipped=%" PRIu32
                   " render_us max=%" PRIu32
                   " avg=%" PRIu32 " budget=%" PRIu32 "\n",
                   midi_status.packets,
                   midi_status.packet_errors,
                   midi_status.uart_errors,
                   midi_status.rx_overflows,
                   status.active_voice_count,
                   status.active_percussion_count,
                   midi_status.active_note_count,
                   midi_status.logical_note_count,
                   midi_status.stolen_note_count,
                   midi_status.active_se_count,
                   midi_status.se_played,
                   midi_status.se_dropped,
                   midi_status.se_pcm_skipped,
                   status.underrun_count,
                   status.limited_block_count,
                   status.clipped_frame_count,
                   status.render_us_max,
                   status.render_us_avg,
                   status.render_budget_us);
            next_status_time = delayed_by_ms(next_status_time,
                                             STATUS_PERIOD_MS);
        }

        sleep_ms(2);
    }
}
