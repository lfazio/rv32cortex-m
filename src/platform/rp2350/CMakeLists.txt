# SPDX-License-Identifier: Apache-2.0
#
# RP2350 firmware, for a Waveshare RP2350-Zero.
#
# No vendor pack: the Pico SDK gives its register headers and nothing
# else (cmake/pico-sdk.cmake), and the start-up code, the clock tree and
# the console are this directory's.
#
# The board has no debugger of its own. It is flashed, reset and read
# through a CMSIS-DAP probe by Raspberry Pi's OpenOCD with gdbtrace's
# configuration for it: scripts/rp2350-openocd.sh finds both.

include(${CMAKE_SOURCE_DIR}/cmake/pico-sdk.cmake)
include(${CMAKE_SOURCE_DIR}/cmake/guest-image.cmake)
emu_stage_guest_image(guest_bin)

set(_t emu-rp2350)

add_executable(${_t}
    startup.c
    platform.c
    board.c
    "${CMAKE_SOURCE_DIR}/src/platform/mcu/guest_image.S")

# The shared runner pieces -- see src/platform/common/emu_console.h.
target_sources(${_t} PRIVATE
    "${CMAKE_SOURCE_DIR}/src/platform/common/emu_main.c"
    # The runner as FreeRTOS tasks, one per emulated core -- emu_os.h.
    "${CMAKE_SOURCE_DIR}/src/platform/common/emu_os.c"
    "${CMAKE_SOURCE_DIR}/src/platform/common/emu_debug.c"
    "${CMAKE_SOURCE_DIR}/src/platform/common/emu_pinout.c"
    "${CMAKE_SOURCE_DIR}/src/platform/mcu/board.c"
    "${CMAKE_SOURCE_DIR}/src/platform/mcu/cache.c"
    "${CMAKE_SOURCE_DIR}/src/platform/common/emu_console.c"
    "${CMAKE_SOURCE_DIR}/src/platform/common/emu_syscall.c"
    "${CMAKE_SOURCE_DIR}/src/platform/common/emu_stats.c"
    "${CMAKE_SOURCE_DIR}/src/platform/common/emu_diag.c"
    "${CMAKE_SOURCE_DIR}/src/platform/common/emu_address_space.c"
    "${CMAKE_SOURCE_DIR}/src/platform/common/emu_args.c"
    "${CMAKE_SOURCE_DIR}/src/platform/common/emu_image.c"
    "${CMAKE_SOURCE_DIR}/src/platform/common/emu_session.c"
    "${CMAKE_SOURCE_DIR}/src/platform/common/emu_run.c")

target_include_directories(${_t} PRIVATE
    # board_cmsis.h is this part's, board.h is every microcontroller's.
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_SOURCE_DIR}/src/platform/mcu"
    "${CMAKE_SOURCE_DIR}/src/platform/common")
# The vendor's headers are not warning-clean under our flags.
target_include_directories(${_t} SYSTEM PRIVATE ${PICO_SDK_INCLUDES})

target_link_libraries(${_t} PRIVATE emucore emu_freertos)

# Both cores at work: cmake/freertos.cmake, -DEMU_OS_SMP=ON.
if(EMU_SMP_RP2350)
    target_sources(${_t} PRIVATE smp.c)
    target_include_directories(emu_freertos PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_include_directories(emu_freertos SYSTEM PRIVATE ${PICO_SDK_INCLUDES})
    target_link_options(${_t} PRIVATE -Wl,--defsym=EMU_TLS_CORE1=1)
endif()

# guest_image.S pulls the binary in with .incbin.
set_source_files_properties(
    "${CMAKE_SOURCE_DIR}/src/platform/mcu/guest_image.S" PROPERTIES
    COMPILE_DEFINITIONS "EMU_GUEST_IMAGE=${guest_bin}"
    OBJECT_DEPENDS "${guest_bin}")
add_dependencies(${_t} guest-image-staged)
# Where the guest runs, when it is not in place -- cmake/guest-image.cmake.
if(EMU_GUEST_LOAD_ADDR)
    target_compile_definitions(${_t} PRIVATE
        EMU_GUEST_LOAD=${EMU_GUEST_LOAD_ADDR}u)
endif()

target_compile_definitions(${_t} PRIVATE
    # The console is memory a program reads, not a terminal on a line.
    EMU_CONSOLE_CRLF=0
    # And so there is no wire for an IP link: SLIP and PPP go over a
    # UART here, and this board's is not brought out. 0 rather than
    # undefined, which -Wundef then has something to say about.
    EMU_NET=0)
target_compile_options(${_t} PRIVATE -Wall -Wextra -Wundef)

# A PC profile from the tick, printed after the run: startup.c.
set(EMU_PC_PROFILE 0 CACHE STRING
    "pc samples to take at 1 kHz and print after the run (0: none)")
target_compile_definitions(${_t} PRIVATE EMU_PC_PROFILE=${EMU_PC_PROFILE})

# Native CoreMark baseline: the same sources the guest runs, compiled for
# the ARM host, so the emulated figure has something to be read against.
option(EMU_NATIVE_COREMARK "Run CoreMark natively instead of the emulator" OFF)
if(EMU_NATIVE_COREMARK)
    include(${CMAKE_SOURCE_DIR}/cmake/coremark_native.cmake)
    emu_coremark_native_attach(${_t})
endif()

# ---------------------------------------------------------------------
# Link
# ---------------------------------------------------------------------

# Move one part of the image by N bytes to tell layout from code: flash's
# code, the hot section's, the firmware's data, the guest's RAM.
foreach(_pad IN ITEMS EMU_LAYOUT_PAD EMU_LAYOUT_PAD_HOT EMU_LAYOUT_PAD_BSS
                      EMU_LAYOUT_PAD_RAM)
    set(${_pad} 0 CACHE STRING
        "bytes to shift that part of the image by, to measure layout (0: none)")
    if(${_pad})
        target_link_options(${_t} PRIVATE -Wl,--defsym=${_pad}=${${_pad}})
    endif()
endforeach()

target_link_options(${_t} PRIVATE
    -T${CMAKE_CURRENT_SOURCE_DIR}/rp2350.ld
    -Wl,-Map=${CMAKE_BINARY_DIR}/emu-rp2350.map
    -Wl,--print-memory-usage
    # .data holds code too (.ramfunc, .hot): said once, here.
    -Wl,--no-warn-rwx-segments)

set_target_properties(${_t} PROPERTIES
    OUTPUT_NAME "emu-rp2350"
    SUFFIX ".elf"
    LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/rp2350.ld")

# LTO across emu_main.c and the core lets the run loop inline the bus fast
# paths and the interrupt check, which is where the interpreter's time goes.
if(RV32_LTO AND CMAKE_BUILD_TYPE MATCHES "Release|RelWithDebInfo|MinSizeRel")
    set_property(TARGET ${_t} PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
endif()

add_custom_command(TARGET ${_t} POST_BUILD
    COMMAND ${CMAKE_OBJCOPY} -O binary $<TARGET_FILE:${_t}>
            "${CMAKE_BINARY_DIR}/emu-rp2350.bin"
    COMMENT "Generating .bin")
if(CMAKE_SIZE)
    add_custom_command(TARGET ${_t} POST_BUILD
        COMMAND ${CMAKE_SIZE} $<TARGET_FILE:${_t}>)
endif()

# ---------------------------------------------------------------------
# Flash and debug
# ---------------------------------------------------------------------

# Which probe: its USB serial number, or VID:PID:serial as the ST-LINK
# boards have it. Empty takes the first CMSIS-DAP probe there is.
set(EMU_PROBE "" CACHE STRING "CMSIS-DAP probe (its serial, or VID:PID:serial)")

add_custom_target(flash
    COMMAND "${CMAKE_SOURCE_DIR}/scripts/rp2350-openocd.sh" --probe "${EMU_PROBE}"
            flash $<TARGET_FILE:${_t}>
    DEPENDS ${_t}
    USES_TERMINAL
    COMMENT "Flashing the RP2350 through OpenOCD")

# GDB servers on :3333 (core 0) and :3334 (core 1).
add_custom_target(gdbserver
    COMMAND "${CMAKE_SOURCE_DIR}/scripts/rp2350-openocd.sh" --probe "${EMU_PROBE}"
            server
    USES_TERMINAL
    COMMENT "Starting OpenOCD's GDB servers on ports 3333 and 3334")
