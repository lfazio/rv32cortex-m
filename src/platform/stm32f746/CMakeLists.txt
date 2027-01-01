# SPDX-License-Identifier: Apache-2.0
#
# Nucleo-F746ZG firmware.
#
# The vendor driver pack supplies the startup code, the device headers,
# system_stm32f7xx.c and the HAL drivers; only the emulator glue is local.

# Which vendor pack to fetch. Stated by every platform rather than left to
# the default in stm32cube.cmake: the failure mode of getting it wrong is a
# pack whose headers do not match the part, which surfaces as a wall of
# unrelated compile errors.
#
# It has to be set *before* the include -- that is when the pack is chosen
# and fetched. Setting it afterwards is a no-op that reads like a fix.
set(STM32CUBE_FAMILY "f7")
include(${CMAKE_SOURCE_DIR}/cmake/stm32cube.cmake)

include(${CMAKE_SOURCE_DIR}/cmake/guest-image.cmake)
emu_stage_guest_image(guest_bin)

# ---------------------------------------------------------------------
# Vendor sources
# ---------------------------------------------------------------------

set(hal_src
    stm32f7xx_hal.c
    stm32f7xx_hal_cortex.c
    stm32f7xx_hal_dma.c
    stm32f7xx_hal_exti.c
    stm32f7xx_hal_flash.c
    stm32f7xx_hal_flash_ex.c
    stm32f7xx_hal_gpio.c
    stm32f7xx_hal_pwr.c
    stm32f7xx_hal_pwr_ex.c
    stm32f7xx_hal_rcc.c
    stm32f7xx_hal_rcc_ex.c
    stm32f7xx_hal_uart.c
    stm32f7xx_hal_rng.c
)
list(TRANSFORM hal_src PREPEND "${STM32_HAL_DIR}/Src/")

add_library(stm32cube STATIC
    ${hal_src}
    "${CMSIS_DEVICE_DIR}/Source/Templates/system_stm32f7xx.c"
    "${CMSIS_DEVICE_DIR}/Source/Templates/gcc/startup_stm32f746xx.s"
)

target_include_directories(stm32cube PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}"          # our stm32f7xx_hal_conf.h
    "${CMSIS_CORE_DIR}/Include"
    "${CMSIS_DEVICE_DIR}/Include"
    "${STM32_HAL_DIR}/Inc"
)

target_compile_definitions(stm32cube PUBLIC
    STM32F746xx
    USE_HAL_DRIVER
)

# The Cortex-M7 has instruction and data caches, which is what makes the
# JIT's write-then-execute need real maintenance rather than a barrier. The
# backend cannot infer this: -mcpu=cortex-m4 and -mcpu=cortex-m7 both define
# __ARM_ARCH_7EM__, so the platform has to say so.

# Vendor code is not warning-clean under our flags and is not ours to fix,
# so it is compiled without the strict set applied to the emulator.
target_compile_options(stm32cube PRIVATE -Wno-unused-parameter)

# ---------------------------------------------------------------------
# Firmware
# ---------------------------------------------------------------------

add_executable(emu-stm32f746
    platform.c
    board.c
    stm32f7xx_it.c
    "${CMAKE_SOURCE_DIR}/src/platform/mcu/guest_image.S"

    "${CMAKE_SOURCE_DIR}/src/platform/common/emu_main.c"
    # The runner as FreeRTOS tasks, one per emulated core -- emu_os.h.
    "${CMAKE_SOURCE_DIR}/src/platform/common/emu_os.c"
    "${CMAKE_SOURCE_DIR}/src/platform/common/emu_debug.c"
    "${CMAKE_SOURCE_DIR}/src/platform/common/emu_pinout.c"
    "${CMAKE_SOURCE_DIR}/src/platform/stm32/board.c"
    "${CMAKE_SOURCE_DIR}/src/platform/stm32/pins.c"
    "${CMAKE_SOURCE_DIR}/src/platform/mcu/board.c"
    "${CMAKE_SOURCE_DIR}/src/platform/common/emu_console.c"
    "${CMAKE_SOURCE_DIR}/src/platform/mcu/cache.c"
    "${CMAKE_SOURCE_DIR}/src/platform/common/emu_syscall.c"
    "${CMAKE_SOURCE_DIR}/src/platform/common/emu_stats.c"
    "${CMAKE_SOURCE_DIR}/src/platform/common/emu_diag.c"
    "${CMAKE_SOURCE_DIR}/src/platform/common/emu_address_space.c"
    "${CMAKE_SOURCE_DIR}/src/platform/common/emu_args.c"
    "${CMAKE_SOURCE_DIR}/src/platform/common/emu_image.c"
    "${CMAKE_SOURCE_DIR}/src/platform/common/emu_session.c"
    "${CMAKE_SOURCE_DIR}/src/platform/common/emu_run.c")

# The shared runner pieces -- see src/platform/common/emu_console.h.
target_include_directories(emu-stm32f746 PRIVATE
    # This directory too: the part's own hal_conf.h lives here. board.h
    # is src/platform/mcu's, shared by every microcontroller here -- the
    # shared console reaches the wire through it.
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_SOURCE_DIR}/src/platform/mcu"
    "${CMAKE_SOURCE_DIR}/src/platform/common")

target_link_libraries(emu-stm32f746 PRIVATE emucore emu_freertos stm32cube)

# ---------------------------------------------------------------------
# Network transport
# ---------------------------------------------------------------------
#
# **On by default.** What it buys is not having to reflash between tests:
# the board takes a guest image over TFTP, reports over telnet and serves
# gdb, which is the difference between minutes and seconds per test across
# 274 of them. That is the normal way to work with this board, so it is
# the default rather than the thing to remember.
#
# Two costs, and the second is the surprising one:
#
#   - guest RAM. The link script gives the guest whatever SRAM is left
#     after the firmware's .bss, so lwIP's pools come out of the largest
#     architecture test's headroom: 282 KiB to 265 measured on the F746,
#     against the worst test's 222. Read the `ram` line in the boot banner.
#
#   - **the UART stops being a console.** emu_net_init() is a one-way
#     handover; after it the serial line carries nothing but IP and the
#     console is telnet. Text and SLIP cannot share a wire, so this
#     cannot be a fallback -- and a firmware that has given its console
#     away has no channel to report its own failure on, which is why
#     fatal_halt must not mask interrupts.
#
# Build with -DEMU_NET=OFF to get the serial console back -- or with
# -DEMU_NET_LINK=eth, and a cable in the board's RJ45, or =usb and one from CN13
# to the PC: the network is there then, and the UART a console.
option(EMU_NET "IP/TFTP/telnet/gdb transport, over EMU_NET_LINK" ON)


#
# EMU_NET is defined either way, never left undefined. `#if` on a macro
# that does not exist is 0 without a word, which is how the JIT statistics
# block silently stopped printing -- and -Wundef only catches it because
# the macro is expected to exist. Defining it 0 here is what makes that
# warning meaningful rather than noise.
if(EMU_NET)
    include(${CMAKE_SOURCE_DIR}/cmake/emu_net.cmake)
    emu_net_attach(emu-stm32f746)
    if(EMU_NET_LINK STREQUAL "eth")
        # The part's own controller, and the PHY beside it.
        target_sources(emu-stm32f746 PRIVATE
            eth.c
            "${CMAKE_SOURCE_DIR}/src/platform/stm32/mac.c"
            "${CMAKE_SOURCE_DIR}/src/platform/stm32/phy.c")
        target_include_directories(emu-stm32f746 PRIVATE
            "${CMAKE_SOURCE_DIR}/src/platform/stm32")
    elseif(EMU_NET_LINK STREQUAL "usb")
        # And its USB device, on the board's CN13.
        include(${CMAKE_SOURCE_DIR}/cmake/tinyusb.cmake)
        tinyusb_attach(emu-stm32f746 OPT_MCU_STM32F7 NET)
        target_sources(emu-stm32f746 PRIVATE
            usb.c "${CMAKE_SOURCE_DIR}/src/platform/stm32/mac.c")
    endif()
else()
    target_compile_definitions(emu-stm32f746 PRIVATE EMU_NET=0)
endif()

# The guest's own USB device (virtio-usb), on the connector that the network is
# not on.
if(EMU_VIRTIO_BUILT AND NOT (EMU_NET AND EMU_NET_LINK STREQUAL "usb"))
    set(EMU_USBD 1)
    include(${CMAKE_SOURCE_DIR}/cmake/tinyusb.cmake)
    tinyusb_attach(emu-stm32f746 OPT_MCU_STM32F7 DEVICE)
    target_sources(emu-stm32f746 PRIVATE usb.c)
else()
    set(EMU_USBD 0)
endif()
target_compile_definitions(emu-stm32f746 PRIVATE EMU_USBD=${EMU_USBD})

# guest_image.S pulls the binary in with .incbin.
set_source_files_properties("${CMAKE_SOURCE_DIR}/src/platform/mcu/guest_image.S" PROPERTIES
    COMPILE_DEFINITIONS "EMU_GUEST_IMAGE=${guest_bin}"
    OBJECT_DEPENDS "${guest_bin}")

#
# Unconditional, because the guarded version was always wrong.
# `if(TARGET guest-...)` was asked from a directory added *before*
# tests/guest, so the answer was always no and every configure warned
# that the link would fail. It never did -- guest_image.S carries an
# OBJECT_DEPENDS on the staged file, which is the dependency that
# matters. A warning that is always wrong is the one that teaches you to
# skip reading them.
#
add_dependencies(emu-stm32f746 guest-image-staged)

# -Wundef with the rest, and it earns its place here rather than being
# tidiness: it is the warning that catches a capability macro read
# without including what defines it, which #if silently treats as 0.
# emucore has had it for a while; the platform targets did not, and the
# JIT statistics block in emu_main.c stopped printing entirely the moment an
# unrelated include was removed. Nothing failed and no test could see it.
# A terminal on a serial line expects CRLF; a host's stdout does not, and
# putting \r into guest output there would break the two suites that
# compare it. See emu_console_putchar.
target_compile_definitions(emu-stm32f746 PRIVATE EMU_CONSOLE_CRLF=1)
# Where the guest runs, when it is not in place -- cmake/guest-image.cmake.
if(EMU_GUEST_LOAD_ADDR)
    target_compile_definitions(emu-stm32f746 PRIVATE
        EMU_GUEST_LOAD=${EMU_GUEST_LOAD_ADDR}u)
endif()

target_compile_options(emu-stm32f746 PRIVATE -Wall -Wextra -Wundef)

# Native CoreMark baseline: the same sources the guest runs, compiled for
# the ARM host, so the emulated figure has something to be read against.
option(EMU_NATIVE_COREMARK "Run CoreMark natively instead of the emulator" OFF)
if(EMU_NATIVE_COREMARK)
    include(${CMAKE_SOURCE_DIR}/cmake/coremark_native.cmake)
    emu_coremark_native_attach(emu-stm32f746)
endif()

# Guest RAM size is not a compile definition: the link script computes it
# from what is left over, and platform.c reads it from __guest_ram_start/end.

# ---------------------------------------------------------------------
# Link
# ---------------------------------------------------------------------
#
# CPU and float-ABI flags come from the toolchain file so they apply to
# every object, including the emulator core built in the top-level
# directory. Only the link-time specifics belong here.

# The linker script path is passed unquoted: CMake treats each list item as
# one argument already, and embedded quotes reach the driver literally.
# Shift .text by N bytes to tell layout from code; see the link script.
set(EMU_LAYOUT_PAD 0 CACHE STRING
    "bytes to shift .text by, to measure layout sensitivity (0: none)")
if(EMU_LAYOUT_PAD)
    target_link_options(emu-stm32f746 PRIVATE
        -Wl,--defsym=EMU_LAYOUT_PAD=${EMU_LAYOUT_PAD})
endif()
# The user button (B1, PC13) as the guest's NMI pin: platform.c. Off by
# default, because it takes GPIOC's line 13 and the EXTI from the guest.
option(EMU_NMI_BUTTON "The user button (PC13) as the guest's NMI pin" OFF)
target_compile_definitions(emu-stm32f746 PRIVATE
    EMU_NMI_BUTTON=$<BOOL:${EMU_NMI_BUTTON}>)
# A quarter of a second of WFI timed from inside on the first park, with
# DBGMCU_CR cleared at boot as a power-on would: board.c's wfi_check,
# scripts/check-wfi-attach.sh. Off by default.
option(EMU_WFI_CHECK "Time a WFI from inside the firmware on its first park" OFF)
target_compile_definitions(emu-stm32f746 PRIVATE
    EMU_WFI_CHECK=$<BOOL:${EMU_WFI_CHECK}>)

# A PC profile from the tick, printed after the run: stm32f7xx_it.c.
set(EMU_PC_PROFILE 0 CACHE STRING
    "pc samples to take at 1 kHz and print after the run (0: none)")
# Defined either way, so `#if EMU_PC_PROFILE` reads a value rather than
# an absent macro -- -Wundef said so on every build of this board.
target_compile_definitions(emu-stm32f746 PRIVATE
    EMU_PC_PROFILE=${EMU_PC_PROFILE})

set(EMU_LAYOUT_PAD_ITCM 0 CACHE STRING
    "bytes to shift the ITCM's code by, to measure layout sensitivity (0: none)")
if(EMU_LAYOUT_PAD_ITCM)
    target_link_options(emu-stm32f746 PRIVATE
        -Wl,--defsym=EMU_LAYOUT_PAD_ITCM=${EMU_LAYOUT_PAD_ITCM})
endif()

set(EMU_LAYOUT_PAD_BSS 0 CACHE STRING
    "bytes to shift .bss after .dtcm by, to measure layout sensitivity (0: none)")
if(EMU_LAYOUT_PAD_BSS)
    target_link_options(emu-stm32f746 PRIVATE
        -Wl,--defsym=EMU_LAYOUT_PAD_BSS=${EMU_LAYOUT_PAD_BSS})
endif()

set(EMU_LAYOUT_PAD_RAM 0 CACHE STRING
    "bytes to shift guest RAM by, to measure layout sensitivity (0: none)")
if(EMU_LAYOUT_PAD_RAM)
    target_link_options(emu-stm32f746 PRIVATE
        -Wl,--defsym=EMU_LAYOUT_PAD_RAM=${EMU_LAYOUT_PAD_RAM})
endif()

target_link_options(emu-stm32f746 PRIVATE
    -T${CMAKE_CURRENT_SOURCE_DIR}/stm32f746zgtx.ld
    -Wl,-Map=${CMAKE_BINARY_DIR}/emu-stm32f746.map
    -Wl,--print-memory-usage
)

set_target_properties(emu-stm32f746 PROPERTIES
    OUTPUT_NAME "emu-stm32f746"
    SUFFIX ".elf"
    LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/stm32f746zgtx.ld")

# LTO across emu_main.c and the core lets the run loop inline the bus fast
# paths and the interrupt check, which is where the interpreter's time goes.
if(RV32_LTO AND CMAKE_BUILD_TYPE MATCHES "Release|RelWithDebInfo|MinSizeRel")
    set_property(TARGET emu-stm32f746 PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
endif()

# ---------------------------------------------------------------------
# Artefacts
# ---------------------------------------------------------------------

add_custom_command(TARGET emu-stm32f746 POST_BUILD
    COMMAND ${CMAKE_OBJCOPY} -O binary $<TARGET_FILE:emu-stm32f746>
            "${CMAKE_BINARY_DIR}/emu-stm32f746.bin"
    COMMAND ${CMAKE_OBJCOPY} -O ihex $<TARGET_FILE:emu-stm32f746>
            "${CMAKE_BINARY_DIR}/emu-stm32f746.hex"
    COMMENT "Generating .bin and .hex")

if(CMAKE_SIZE)
    add_custom_command(TARGET emu-stm32f746 POST_BUILD
        COMMAND ${CMAKE_SIZE} $<TARGET_FILE:emu-stm32f746>)
endif()

# ---------------------------------------------------------------------
# Flash and debug
# ---------------------------------------------------------------------

# --connect-under-reset is not optional here, and the reason is this
# firmware in particular: it never idles. It runs a guest flat out and
# then parks in __WFI with interrupts arriving, so the debug port is
# contended from reset onwards and a plain attach times out --
#
#   Error: Connecting to the chip was unsuccessful.
#   Caused by: Timeout occurred during operation.
#
# which reads like a broken probe or a dead board rather than "the part
# is busy". Holding reset while the probe attaches removes the race
# entirely. It costs nothing when the board is idle, so it is the
# default rather than a flag to remember after the failure.
#
# **Name the probe when there is more than one.** probe-rs refuses to
# guess and exits non-zero listing what it found, which the build then
# reports as a make error several lines below the useful part -- and a
# failed flash leaves the *previous* firmware running, so the next test
# exercises the old image while looking like it exercised the new one.
#
# EMU_PROBE takes what `probe-rs list` prints in its VID:PID:serial
# column. Empty is right for a single-probe machine and stays the
# default, because requiring it there would be a flag to remember for no
# reason.
#
set(EMU_PROBE "" CACHE STRING "probe-rs --probe selector (VID:PID:serial)")
if(EMU_PROBE)
    set(_probe_arg --probe ${EMU_PROBE})
else()
    set(_probe_arg)
endif()

add_custom_target(flash
    COMMAND probe-rs download --chip STM32F746ZGTx --connect-under-reset
            ${_probe_arg} $<TARGET_FILE:emu-stm32f746>
    COMMAND probe-rs reset --chip STM32F746ZGTx --connect-under-reset
            ${_probe_arg}
    DEPENDS emu-stm32f746
    USES_TERMINAL
    COMMENT "Flashing the Nucleo-F746ZG over ST-LINK")

add_custom_target(flash-openocd
    COMMAND openocd -f board/st_nucleo_f7.cfg
            -c "program $<TARGET_FILE:emu-stm32f746> verify reset exit"
    DEPENDS emu-stm32f746
    USES_TERMINAL
    COMMENT "Flashing with OpenOCD")

# GDB server on :3333. Attach with the helper in scripts/gdb-attach.sh.
add_custom_target(gdbserver
    COMMAND openocd -f board/st_nucleo_f7.cfg
    USES_TERMINAL
    COMMENT "Starting OpenOCD GDB server on port 3333")
