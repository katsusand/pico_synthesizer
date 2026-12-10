# Generated Cmake Pico project file

cmake_minimum_required(VERSION 3.13)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Initialise pico_sdk from installed location
# (note this can come from environment, CMake cache etc)

# == DO NOT EDIT THE FOLLOWING LINES for the Raspberry Pi Pico VS Code Extension to work ==
if(WIN32)
    set(USERHOME $ENV{USERPROFILE})
else()
    set(USERHOME $ENV{HOME})
endif()
set(sdkVersion 2.3.0)
set(toolchainVersion 15_2_Rel1)
set(picotoolVersion 2.3.0)
set(picoVscode ${USERHOME}/.pico-sdk/cmake/pico-vscode.cmake)
if (EXISTS ${picoVscode})
    include(${picoVscode})
endif()
# ====================================================================================
set(PICO_BOARD seeed_xiao_rp2040 CACHE STRING "Board type")

# Pull in Raspberry Pi Pico SDK (must be before project)
include(pico_sdk_import.cmake)

project(pico_synthesizer C CXX ASM)

# Initialise the Raspberry Pi Pico SDK
pico_sdk_init()

# Add executable. Default name is the project name, version 0.1

add_executable(pico_synthesizer
        src/main.c
        src/platform/audio_i2s.c
        src/platform/midi_uart.c
        src/input/cyd_packet.c
        src/input/midi_parser.c
        src/input/midi_synth.c
        src/input/mml_parser.c
        src/synth/ima_adpcm.c
        src/synth/percussion_samples.c
        src/synth/synth_adsr.c
        src/synth/synth_engine.c
        src/synth/synth_patches.c
        src/synth/synth_pitch.c
        src/synth/waveforms.c
)

# UART input protocol: OFF = plain MIDI IN at 31250 bps, ON = sound packets
# from the CYD game engine at 115200 bps (see src/platform/board_config.h, src/input/cyd_packet.h).
option(SYNTH_INPUT_CYD_PACKETS "Receive CYD sound packets instead of plain MIDI" OFF)
if(SYNTH_INPUT_CYD_PACKETS)
    target_compile_definitions(pico_synthesizer PRIVATE SYNTH_INPUT_CYD_PACKETS=1)
endif()

pico_set_program_name(pico_synthesizer "pico_synthesizer")
pico_set_program_version(pico_synthesizer "0.1")

target_compile_options(pico_synthesizer PRIVATE
        -Wall
        -Wextra
)

# Generate PIO header
pico_generate_pio_header(pico_synthesizer ${CMAKE_CURRENT_LIST_DIR}/src/platform/i2s_tx.pio)

# Keep the hardware UART available for 31.25 kbit/s MIDI. The console uses
# USB CDC and does not wait for a host connection during stdio_init_all().
pico_enable_stdio_uart(pico_synthesizer 0)
pico_enable_stdio_usb(pico_synthesizer 1)

# Add the standard library to the build
target_link_libraries(pico_synthesizer
        pico_stdlib
)

# Add the standard include files to the build
target_include_directories(pico_synthesizer PRIVATE
        ${CMAKE_CURRENT_LIST_DIR}/src/platform
        ${CMAKE_CURRENT_LIST_DIR}/src/synth
        ${CMAKE_CURRENT_LIST_DIR}/src/input
)

# Add any user requested libraries
target_link_libraries(pico_synthesizer 
        hardware_dma
        hardware_pio
        hardware_clocks
        hardware_uart
)

pico_add_extra_outputs(pico_synthesizer)
