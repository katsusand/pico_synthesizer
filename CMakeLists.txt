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
        pico_synthesizer.c
        audio_i2s.c
        ima_adpcm.c
        midi.c
        midi_parser.c
        midi_synth.c
        cyd_packet.c
        mml_parser.c
        percussion_samples.c
        synth_adsr.c
        synth_engine.c
        synth_patches.c
        synth_pitch.c
        waveforms.c
)

# UART input protocol: OFF = plain MIDI IN at 31250 bps, ON = sound packets
# from the CYD game engine at 115200 bps (see synth_config.h, cyd_packet.h).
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
pico_generate_pio_header(pico_synthesizer ${CMAKE_CURRENT_LIST_DIR}/i2s_tx.pio)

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
        ${CMAKE_CURRENT_LIST_DIR}
)

# Add any user requested libraries
target_link_libraries(pico_synthesizer 
        hardware_dma
        hardware_pio
        hardware_clocks
        hardware_uart
)

pico_add_extra_outputs(pico_synthesizer)
