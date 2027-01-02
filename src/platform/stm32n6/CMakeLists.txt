# SPDX-License-Identifier: Apache-2.0
#
# Nucleo-N657X0-Q firmware.
#
# **It runs.** A debug session stops in main at emu_debug.c:306, which is
# inside emu_board_after_run's park loop (inlined by LTO) -- so
# board_hw_init, clock_init, console_init, the guest's bring-up, the
# guest itself and emu_session_report have all completed and the firmware
# is waiting for an upload.
#
# Five things had to be right, and each was wrong at some point:
#
#   the FSBL link address    0x34180400, from ST's AXISRAM2_fsbl.ld --
#                            *not* LRUN.ld, which is for the application
#                            an FSBL loads
#   _estack above the code   RAM below ROM put the initial stack pointer
#                            underneath the image's own first byte
#   HAL_PWREx_ConfigSupply   before touching an oscillator
#   access port 1            the Cortex-M55 is behind AP 1
#   no reset after download  the image is in AXISRAM; a reset returns the
#                            core to the boot ROM
#
# Console output on the VCP is still missing, which is now an ordinary
# bug in a running system.
#
# The vendor driver pack supplies the startup code, the device headers,
# system_stm32n6xx_fsbl.c and the HAL drivers; only the emulator glue is
# local.
#
# Three things differ from the F4/F7 platforms, and each is a fact about
# this part rather than a preference. They are called out where they
# happen.

# Which vendor pack to fetch. Stated by every platform rather than left to
# the default in stm32cube.cmake: the failure mode of getting it wrong is a
# pack whose headers do not match the part, which surfaces as a wall of
# unrelated compile errors.
#
# It has to be set *before* the include -- that is when the pack is chosen
# and fetched. Setting it afterwards is a no-op that reads like a fix.
#
# **Not Release.** -O3 does not build here, two ways: GCC 15's MVE
# auto-vectoriser emits vector loads whose offsets the assembler rejects
# ("co-processor offset out of range", 30 of them), and with the
# vectoriser off the image is 237 KB against the 207 KB the boot ROM
# loads. Both were true before anything recent changed, and README.md
# had told people to pass Release. The default, RelWithDebInfo, and
# MinSizeRel both fit; say so at configure time rather than at the link.
#
if(CMAKE_BUILD_TYPE STREQUAL "Release")
    message(FATAL_ERROR
        "The N6 cannot be built Release (-O3): GCC's MVE vectoriser emits "
        "out-of-range loads, and without it the image overflows the 207 KB "
        "the boot ROM loads. Use the default (RelWithDebInfo) or MinSizeRel.")
endif()

set(STM32CUBE_FAMILY "n6")
include(${CMAKE_SOURCE_DIR}/cmake/stm32cube.cmake)

include(${CMAKE_SOURCE_DIR}/cmake/guest-image.cmake)
emu_stage_guest_image(guest_bin)

# ---------------------------------------------------------------------
# Vendor sources
# ---------------------------------------------------------------------

set(hal_src
    stm32n6xx_hal.c
    stm32n6xx_hal_cortex.c
    stm32n6xx_hal_dma.c
    stm32n6xx_hal_exti.c
    stm32n6xx_hal_gpio.c
    stm32n6xx_hal_pwr.c
    stm32n6xx_hal_pwr_ex.c
    stm32n6xx_hal_rcc.c
    stm32n6xx_hal_rcc_ex.c
    stm32n6xx_hal_rif.c
    stm32n6xx_hal_uart.c
    stm32n6xx_hal_rng.c
    stm32n6xx_hal_uart_ex.c
)
list(TRANSFORM hal_src PREPEND "${STM32_HAL_DIR}/Src/")

#
# **The FSBL variants, not the application ones.** This part has no
# internal flash: the boot ROM loads an image into AXISRAM and jumps to
# it, so what runs here is a first-stage boot loader by the pack's
# reckoning even though it is the whole firmware by ours. The pack ships a
# *separate* system_stm32n6xx_fsbl.c and startup_stm32n657xx_fsbl.s for
# that case, so this cannot point at Templates/system_stm32n6xx.c the way
# the F4 and F7 platforms point at theirs -- there is no such file.
#
# What the FSBL variant does that the others do not: it sets VTOR to where
# the boot ROM placed us, clears the eight SAU regions, applies the
# compensation-cell settings from errata ES0620, and resets the RNG and
# XSPI blocks the boot ROM left running.
#
add_library(stm32cube STATIC
    ${hal_src}
    #
    # **Our copy, not the pack's.** It is the vendor file plus one
    # block: bringing up AXISRAM3..6, which the boot ROM leaves powered
    # down and which .bss and the stack now live in. That has to happen
    # inside SystemInit, before the startup code copies .data into
    # memory that is not yet answering -- so it cannot be a call from
    # board_hw_init.
    #
    system_stm32n6xx_fsbl.c
    "${CMSIS_DEVICE_DIR}/Source/Templates/gcc/startup_stm32n657xx_fsbl.s"
)

target_include_directories(stm32cube PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}"          # our stm32n6xx_hal_conf.h
    "${CMSIS_CORE_DIR}/Include"
    "${CMSIS_DEVICE_DIR}/Include"
    "${STM32_HAL_DIR}/Inc"
)

target_compile_definitions(stm32cube PUBLIC
    STM32N657xx
    USE_HAL_DRIVER
)

#
# **-mcmse is required, and it must be PUBLIC.**
#
# Required because system_stm32n6xx_fsbl.c reaches SAU and SCB_NS, which
# CMSIS only declares when __ARM_FEATURE_CMSE == 3. Without it the build
# stops at "'SAU' undeclared", which at least says so.
#
# PUBLIC because of the part that would *not* say so. stm32n657xx.h
# defines CPU_IN_SECURE_STATE off __ARM_FEATURE_CMSE, and that macro
# decides whether `USART1` means the non-secure alias at 0x5200_1000 or
# the secure one at 0x4200_1000. Compiling the vendor half with -mcmse and
# our own board.c without it would leave the HAL configuring one USART
# while board_console_putc wrote to the other -- a console that is silent
# with every register correct, which is a failure this project has already
# spent a day on for a different reason. PUBLIC propagates the flag to
# emu-stm32n6's own sources, so both halves agree by construction.
#
# Do *not* also define CPU_IN_SECURE_STATE here: the device header defines
# it itself, and doing both is a redefinition warning at best.
#
# emucore is unaffected -- it does not link stm32cube and never includes a
# device header, which is the src/emu/ rule holding.
#
target_compile_options(stm32cube PUBLIC -mcmse)

# Vendor code is not warning-clean under our flags and is not ours to fix,
# so it is compiled without the strict set applied to the emulator.
target_compile_options(stm32cube PRIVATE -Wno-unused-parameter)

# ---------------------------------------------------------------------
# Firmware
# ---------------------------------------------------------------------

add_executable(emu-stm32n6
    platform.c
    board.c
    stm32n6xx_it.c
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
target_include_directories(emu-stm32n6 PRIVATE
    # This directory too: the part's own hal_conf.h lives here. board.h
    # is src/platform/mcu's, shared by every microcontroller here -- the
    # shared console reaches the wire through it.
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_SOURCE_DIR}/src/platform/mcu"
    "${CMAKE_SOURCE_DIR}/src/platform/common")

target_link_libraries(emu-stm32n6 PRIVATE emucore emu_freertos stm32cube)

# ---------------------------------------------------------------------
# Network transport
# ---------------------------------------------------------------------
#
# **Off by default here, where it is on for the F746**: it is 64 KiB of the
# 511 that the boot ROM loads, which a build with every vector lowering has
# nothing like to spare. What arrives goes to AXISRAM3 to 6 (board.c), this part
# having no flash.
#
# And over its own Ethernet unless told otherwise, the UART left to the
# console.
option(EMU_NET "IP/TFTP/telnet/gdb transport, over EMU_NET_LINK" OFF)
set(EMU_NET_LINK "eth" CACHE STRING
    "What carries the network: ppp or slip, over the console's UART, eth or usb")
# Over USB each board is a network of its own with the PC, and two of them may
# be there at once: this one's is not the F746's.
if(EMU_NET_LINK STREQUAL "usb")
    set(EMU_NET_ADDR "192.168.8.2" CACHE STRING "Board IP address")
    set(EMU_NET_PEER "192.168.8.1" CACHE STRING "Host IP address")
endif()

# EMU_NET is defined either way, never left undefined. `#if` on a macro
# that does not exist is 0 without a word, which is how the JIT statistics
# block silently stopped printing.
if(EMU_NET)
    include(${CMAKE_SOURCE_DIR}/cmake/emu_net.cmake)
    emu_net_attach(emu-stm32n6)
    if(EMU_NET_LINK STREQUAL "eth")
        # The part's own controller, and the PHY beside it.
        target_sources(emu-stm32n6 PRIVATE
            eth.c
            "${CMAKE_SOURCE_DIR}/src/platform/stm32/mac.c"
            "${CMAKE_SOURCE_DIR}/src/platform/stm32/phy.c")
        target_include_directories(emu-stm32n6 PRIVATE
            "${CMAKE_SOURCE_DIR}/src/platform/stm32")
    elseif(EMU_NET_LINK STREQUAL "usb")
        # And its USB device, on the board's CN8.
        include(${CMAKE_SOURCE_DIR}/cmake/tinyusb.cmake)
        tinyusb_attach(emu-stm32n6 OPT_MCU_STM32N6 NET)
        target_sources(emu-stm32n6 PRIVATE
            usb.c "${CMAKE_SOURCE_DIR}/src/platform/stm32/mac.c")
    endif()
else()
    target_compile_definitions(emu-stm32n6 PRIVATE EMU_NET=0)
endif()

# The guest's own USB device (virtio-usb), on the connector that the network is
# not on.
if(EMU_VIRTIO_BUILT AND NOT (EMU_NET AND EMU_NET_LINK STREQUAL "usb"))
    set(EMU_USBD 1)
    include(${CMAKE_SOURCE_DIR}/cmake/tinyusb.cmake)
    tinyusb_attach(emu-stm32n6 OPT_MCU_STM32N6 DEVICE)
    target_sources(emu-stm32n6 PRIVATE usb.c)
else()
    set(EMU_USBD 0)
endif()
target_compile_definitions(emu-stm32n6 PRIVATE EMU_USBD=${EMU_USBD})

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
add_dependencies(emu-stm32n6 guest-image-staged)

# A terminal on a serial line expects CRLF; a host's stdout does not, and
# putting \r into guest output there would break the two suites that
# compare it. See emu_console_putchar.
target_compile_definitions(emu-stm32n6 PRIVATE EMU_CONSOLE_CRLF=1)
# Where the guest runs, when it is not in place -- cmake/guest-image.cmake.
if(EMU_GUEST_LOAD_ADDR)
    target_compile_definitions(emu-stm32n6 PRIVATE
        EMU_GUEST_LOAD=${EMU_GUEST_LOAD_ADDR}u)
endif()


# -Wundef with the rest, and it earns its place: it is the warning that
# catches a capability macro read without including what defines it,
# which #if silently treats as 0.
target_compile_options(emu-stm32n6 PRIVATE -Wall -Wextra -Wundef)

# Native CoreMark baseline: the same sources the guest runs, compiled for
# the ARM host, so the emulated figure has something to be read against.
# A quarter of a second of WFI timed from inside on the first park, with
# DBGMCU_CR cleared at boot as a power-on would: board.c's wfi_check,
# scripts/check-wfi-attach.sh. Off by default.
option(EMU_WFI_CHECK "Time a WFI from inside the firmware on its first park" OFF)
target_compile_definitions(emu-stm32n6 PRIVATE
    EMU_WFI_CHECK=$<BOOL:${EMU_WFI_CHECK}>)

# A PC profile from the tick, printed on the console after the run, as
# the F746's (stm32n6xx_it.c, board.c): probe-rs cannot reach the M55's
# access port, so scripts/board-pc-profile.py --capture reads the print.
set(EMU_PC_PROFILE 0 CACHE STRING
    "pc samples to take at 1 kHz and print after the run (0: none)")
target_compile_definitions(emu-stm32n6 PRIVATE
    EMU_PC_PROFILE=${EMU_PC_PROFILE})

option(EMU_NATIVE_COREMARK "Run CoreMark natively instead of the emulator" OFF)
if(EMU_NATIVE_COREMARK)
    include(${CMAKE_SOURCE_DIR}/cmake/coremark_native.cmake)
    emu_coremark_native_attach(emu-stm32n6)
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
#
# **This firmware links picolibc's size variant**, which the others no
# longer do (cmake/arm-none-eabi.cmake): an -Os on the link line selects
# the `space` multilib, whatever the build type compiled with. The speed
# variant's memset, memcpy and printf are 6.2 KB more, and this image had
# 672 bytes left of the 207 KB the boot ROM loads -- 5,568 over with it.
#
# The build type's level is said again after it, because under LTO the
# last -O on the link line still decides something: alone, the -Os gave
# the same code in every function and a layout 256 bytes shorter, which
# on these parts is a performance change of its own. RelWithDebInfo is
# the only type here whose level is not -Os (Release is refused above).
#
#
# Where ROM ends and RAM begins in AXISRAM2's 511 KiB (the linker
# script's note), by what the build holds: 280 with RV32's vector unit
# (278 KiB of code with the MVE lowering, 209 of RAM used), 240 with RV32
# (233 KiB, 209), 220 without (G4MH's firmware: 172 KiB of code, 267 of
# RAM -- at 240 it had 1.4% left). A setting, so that a build short of
# one can move it. RV32 was 220 and the vector unit 272 until
# 2026-11-20: the loop kernels and their recogniser, on for this board
# since 3fb2264, put the default build 8,096 bytes over, and the next
# day's JIT work 13,536 -- unnoticed, because the N6 runs those days
# linked Dhrystone, a smaller guest than the default isatest.
#
# Since 2026-11-28 the JIT's 128 KB buffer is not in that RAM but at the
# top of the guest's AXISRAM (`.jitram`, the link script), so every share
# is 40 KiB more, and the network's lwIP and SLIP 64 KiB more again: the
# network build is 298.5 KiB of code and 112 KiB of RAM, which with the
# buffer here had been 549,096 bytes against 511 KiB.
#
# The vector unit's was 320 until 2026-12-23, when the rest of its
# lowerings put the build with the default guest 1,472 bytes over: 321
# KiB of code, 329 with Zve32f, 82 of RAM. With the network as well, 390
# and 111, 10 to spare in the whole 511. The permutations and the widening
# as instructions (abfe4322) made it 413, and 10 over: the network's own 24
# KiB of buffers went to the top of the guest's too (`.netram`), and it is
# 413 and 85, 13 to spare (build-matrix's n6-zve32f-net).
#
# ARMv8.1-M's frontend has the vector lowerings as well, and MVE's own
# decoder and helpers: 317 KiB of code and 80 of RAM, so the same line.
# With TrustZone, 32 more, the two halves of its default guest with it:
# 368 of code and 80 of RAM.
#
# Helium's floats (2027-01-01) are 3.6 KiB of lowering, and put the vector
# unit's build 416 bytes past 352 KiB and the network's 3,424 past 420, with
# 1.6 KiB of RAM to give. The table of the JIT's blocks went up below its
# buffer (`.jittab`), 18 KiB, and the vector unit's line is 368. ARMv8.1-M's
# with TrustZone had linked with 160 bytes to spare on 2026-12-31, and was
# 4,736 over from the flags' work of the same day (92c74046) and 9,024 with
# this: 393 KiB of code and 66 of RAM, 416 (build-matrix's n6-armv81m-tz).
# With the network as well it is 455 and 71, which these 511 do not hold.
#
# Its vector instructions run as themselves (EMU_IR_NATIVE_V, 2027-01-02) leave
# the IR's own vectors to RISC-V: 72 KiB less of code for ARMv8.1-M, which the
# trace units took 17 of, left out here until then. So the one with TrustZone
# links with the network too; and ARMv8-M's with TrustZone has its units at
# 291 KiB.
#
# Breakpoints and DebugMonitor are 5 KiB (the next day): 374 KiB of code with
# TrustZone, and with the network 436 and 73, of which these 511 hold no more
# than 2 KiB of anything else.
#
if(EMU_GUEST_ARCH_ARMV81M_TZ)
    set(_n6_rom_kib 384)
    if(EMU_NET)
        set(_n6_rom_kib 373)
    endif()
elseif((RV32_EXT_ZVE32X AND EMU_GUEST_ARCH_RV32) OR _any_armv81m)
    set(_n6_rom_kib 368)
elseif(EMU_GUEST_ARCH_ARMV8M_TZ)
    set(_n6_rom_kib 310)
elseif(EMU_GUEST_ARCH_RV32)
    set(_n6_rom_kib 280)
else()
    set(_n6_rom_kib 260)
endif()
if(EMU_NET)
    math(EXPR _n6_rom_kib "${_n6_rom_kib} + 64")
endif()
set(EMU_N6_ROM_KIB "${_n6_rom_kib}" CACHE STRING
    "N6: KiB of AXISRAM2 for the firmware's ROM, the rest of 511 its RAM")
# And the buffer's KiB at the guest's top: none where it is in ITCM
# (32 KB or less, `.jitcode`) or there is no JIT.
if(EMU_JIT AND EMU_JIT_CODE_BYTES GREATER 32768)
    math(EXPR _n6_jit_kib "${EMU_JIT_CODE_BYTES} / 1024")
else()
    set(_n6_jit_kib 0)
endif()
# And below it the table of its blocks, 72 bytes each and 80 with the byte
# statistics, and the network's buffers. Nothing zeroes any of them.
set(_n6_top_kib ${_n6_jit_kib})
if(EMU_JIT)
    math(EXPR _n6_top_kib "${_n6_top_kib} + (${EMU_JIT_BLOCKS} * 80 + 1023) / 1024")
endif()
if(EMU_NET)
    math(EXPR _n6_top_kib "${_n6_top_kib} + 28")
    if(EMU_NET_LINK STREQUAL "eth")
        math(EXPR _n6_top_kib "${_n6_top_kib} + 19") # its rings and buffers
    elseif(EMU_NET_LINK STREQUAL "usb")
        math(EXPR _n6_top_kib "${_n6_top_kib} + 14") # tinyusb's transfers
    endif()
    target_compile_definitions(lwip PRIVATE MEMP_MEM_INIT=1)
endif()
if(EMU_USBD)
    math(EXPR _n6_top_kib "${_n6_top_kib} + 12") # usb_dev.c's transfers
endif()
target_link_options(emu-stm32n6 PRIVATE
    -Os $<$<CONFIG:RelWithDebInfo>:-O2>
    -Wl,--defsym=__emu_rom_k=${EMU_N6_ROM_KIB}
    -Wl,--defsym=__emu_top_k=${_n6_top_kib}
    -T${CMAKE_CURRENT_SOURCE_DIR}/stm32n657xx_lrun.ld
    -Wl,-Map=${CMAKE_BINARY_DIR}/emu-stm32n6.map
    -Wl,--print-memory-usage
)

set_target_properties(emu-stm32n6 PROPERTIES
    OUTPUT_NAME "emu-stm32n6"
    SUFFIX ".elf"
    LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/stm32n657xx_lrun.ld")

# LTO across emu_main.c and the core lets the run loop inline the bus fast
# paths and the interrupt check, which is where the interpreter's time goes.
if(RV32_LTO AND CMAKE_BUILD_TYPE MATCHES "Release|RelWithDebInfo|MinSizeRel")
    set_property(TARGET emu-stm32n6 PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
endif()

# ---------------------------------------------------------------------
# Artefacts
# ---------------------------------------------------------------------

add_custom_command(TARGET emu-stm32n6 POST_BUILD
    COMMAND ${CMAKE_OBJCOPY} -O binary $<TARGET_FILE:emu-stm32n6>
            "${CMAKE_BINARY_DIR}/emu-stm32n6.bin"
    COMMENT "Generating .bin")

if(CMAKE_SIZE)
    add_custom_command(TARGET emu-stm32n6 POST_BUILD
        COMMAND ${CMAKE_SIZE} $<TARGET_FILE:emu-stm32n6>)
endif()

# ---------------------------------------------------------------------
# Flash
# ---------------------------------------------------------------------
#
# **The board must be in development boot**, and that is a physical
# change no tool can make. UM3417 table 11, for this board (MB1940):
#
#     BOOT0   BOOT1   boot source
#       -       1     development boot
#       0       0     flash boot
#       1       0     serial boot
#
# and "BOOT0 and BOOT1 might be configured manually by pushing the
# mechanical parts: JP1 (BOOT0) and JP2 (BOOT1)". So BOOT1 has to go
# high; BOOT0 does not matter once it is.
#
# **The board ships in the wrong position for this**, which is why it
# looks broken out of the box. UM3417 figure 3, "Default board
# configuration", is JP1 [1-2] and JP2 [1-2], and the jumper table spells
# JP2 [1-2] as "Boot in flash mode" -- BOOT1 = 0. Moving JP2 off [1-2] is
# the change; the manual does not name the other position in prose, but
# the [1-2] notation is a three-pin block.
#
# What the wrong position looks like, measured rather than guessed --
# every one of these was seen on this board in flash boot:
#
#   probe-rs, plain attach     JtagNoDeviceConnected
#   probe-rs --connect-under-reset
#                              SwdApWdataError
#   CubeProgrammer HOTPLUG     "Unable to get core ID / No STM32 target
#                              found! If your product embeds Debug
#                              Authentication..."  -- which sends you
#                              looking at debug authentication, and it is
#                              not that
#   CubeProgrammer mode=UR     *works*: reports STM32N6xx, Cortex-M55 --
#                              the DAP is open before the boot ROM closes
#                              it -- but AXISRAM is not powered yet, so
#                              reading 0x34080000 fails and a download
#                              dies with "failed to download Sector[0]"
#
# That last pair is the tell, and it is why "the debug port is broken" is
# the wrong reading: the port is fine, the *memory* is not up. Only the
# boot ROM enables AXISRAM, and only development boot leaves it enabled
# with the port still open.
#
# probe-rs 0.32 does list five STM32N6 targets, so this could move to it;
# what is shown to reach the core today is ST-LINK_gdbserver on access
# port 1, which is what `flash` below uses.
#
# gdb's `load` writes each section at its own address, so the ELF is
# loaded directly. A programmer that went by the *segment* headers would
# not do: the linker aligns the first LOAD segment down to its 64 KB page
# size, so the ELF advertises a load address below .isr_vector's.
#
set(EMU_ST_TOOLS
    "/opt/st/stm32cubeide_2.1.0/plugins/com.st.stm32cube.ide.mcu.externaltools.cubeprogrammer.linux64_2.2.400.202601091506/tools/bin"
    CACHE PATH "STM32CubeProgrammer / SigningTool directory")

#
# **The image needs a boot-ROM header, and that is what the 0x400 in the
# link script is for.** The ROM does not jump to a bare vector table: it
# validates a header and takes the entry point from it. So the payload is
# signed -- `-nk`, an empty header with no keys, which is what an OPEN
# part accepts -- with `-hv 2.3` and `-align`, the latter documented as
# "align the payload to the 0x400 offset ... applicable only with header
# v2.3 for MCUs (STM32N6)".
#
# The tool reads the entry point out of the vector table by itself and
# says so: "Entry point value : 0x340167d1". Header plus payload goes to
# 0x34000000, which puts our .isr_vector at 0x34000400 exactly where the
# link script placed it.
#
# **This gets as far as "File download complete" and the guest does not
# run.** Verified as far as it goes: the memory regions match ST's own
# STM32N657XX_LRUN.ld, every symbol its startup copies with resolves
# sanely (_sdata 0x34080000, _sidata 0x34020c08, 0x3c bytes), the vector
# table reads back correctly from RAM, and the signing tool finds the
# right entry point. What does not happen is execution: after every
# start, .data at its destination is still zero and USART1's registers
# are still zero, so the reset handler has not run. Starting the ROM's
# way (-g 0x34000000) and by hand (-g at the reset handler) both report
# success and both leave it unexecuted.
#
# What is missing is ST's documented development-boot start sequence, and
# it is not in any package installed here -- CubeIDE ships no STM32N6
# example projects and the CubeN6 firmware package is not present. The
# next step is that package's FSBL example, not more guessing at the
# tools.
#
#
# **Read the Voltage line before the error text.** With the target
# unpowered CubeProgrammer says "Unable to get core ID / No STM32 target
# found! If your product embeds Debug Authentication..." -- word for word
# what it says for a wrong boot mode, and for a part that is genuinely
# locked. The only line that tells them apart is `Voltage`, which reads
# 0,22V for a dark board and 3,28V for a live one. CN9 selects where the
# 5V comes from and [1-2] is "5V from STLINK-V3EC"; move it and the
# ST-LINK keeps enumerating and keeps printing "Board :
# NUCLEO-N657X0-Q", so everything looks connected while the MCU has no
# power at all.
#
# **JP3 (STLK_RST) is not the answer, and fitting it makes things worse.**
# The name is ST-LINK reset: fitting it holds the *on-board debugger* in
# reset and the probe disappears from USB entirely. It is OFF by default
# for that reason. This comment previously recommended fitting it, on the
# reasoning below, which is wrong about the jumper and right about the
# symptom:
#
#   ST-LINK_gdbserver   "Target not halted after reset. Force halt /
#                       Failed to halt target / Error in initializing
#                       ST-LINK device. Reason: Target not halted."
#   mode=HWRSTPULSE     ST-LINK error (DEV_CONNECT_ERR) -- the mode that
#                       drives NRST cannot connect at all
#   mode=UR             connects and reads memory, because the AHB-AP
#                       works; it is the core debug that does not
#
# So -g reports success and nothing runs, and reads of the core's private
# peripheral bus come back as nonsense -- VTOR as 0x18, which is not a
# legal value, because bits 6:0 of VTOR are reserved. Both live access
# ports answer identically, so it is not an AP selection problem either.
#
# Fit JP3 before concluding anything else about this board.
#
#
# **The core debug is locked, and that is the wall this stops at.**
#
# What works: memory. AXISRAM reads and writes, the external flash
# programs through MX25UM51245G_STM32N6570-NUCLEO.stldr and reads back
# byte-correct, and CubeProgrammer reports Voltage 3,28V with
# "Device name : ST32N657, Rev B, Cortex-M55".
#
# What does not: anything touching the core.
#
#   -w32 0xE000EDF0 0xA05F0003   "Failed to download data!" -- that is
#                                DHCSR, an ordinary core register with no
#                                flash behind it, refusing a halt request
#   -r32 0xE000ED08              0x18, which is not a legal VTOR: bits
#                                6:0 are reserved. Both live access ports
#                                answer the same, so it is not an AP
#                                selection problem
#   ST-LINK_gdbserver            "Failed to halt target" in development
#                                boot with power confirmed
#
# So -g reports "Start operation achieved successfully" and nothing runs,
# because there is no halt-and-start to be had. That signature -- AHB-AP
# alive, core debug dead -- is what Debug Authentication looks like, and
# CubeProgrammer says so in its own error text on every failed connect.
# An earlier note here dismissed that message; the DHCSR write is the
# evidence that it was probably right.
#
# Unresolved. What would settle it is `-c port=SWD debugauth=2` succeeding
# against a board whose product state is known, or the same image loaded
# from CubeIDE, which drives a sequence this file does not reproduce.
#
#
# **ST's own template does not run here either, which is what settles
# whose bug this is.** Their Templates/Template FSBL, built from their
# sources against the same packs and loaded with the same command, stamps
# a witness as the first statement of main(). Written 0xDEADBEEF
# beforehand, read back after `-g`: still 0xDEADBEEF. Neither their code
# nor this port is reached.
#
# So `-w ... -g <entry>` reports "Start operation achieved successfully"
# and starts nothing, which fits the locked core debug above: DHCSR
# refuses a halt, and there is no halt-and-release to be had.
#
# **Two false positives were reported before that witness existed**, both
# from reading registers the boot ROM had already written:
#
#   GPIOG MODER FFDFFFFF   read as "led_init() ran". It reads FFDFFFFF
#                          before anything is started -- the ROM sets the
#                          LEDs up itself.
#   GPIOG ODR 0x400/0x000  read as "ST's control is blinking". Two reads
#                          of ROM-driven state, and it is static once the
#                          ROM settles.
#
# Any observable this port is judged by has to be one nothing else
# writes. 0x341FFFF0 is the top of the guest's RAM bank: ours from reset,
# outside .bss, cleared by no startup code.
#
#
# **What was tried against the halting problem, so nobody repeats it:**
#
#   -k / --initialize-reset   "initialize the device under reset" -- the
#                             option CubeIDE uses. Same "Failed to halt
#                             target".
#   --halt, --attach          same.
#   -el <the right .stldr>    same. The stldr-mismatch theory from a
#                             widely-cited write-up does not apply here.
#   ap=0..3                   0 and 1 answer identically, 2 and 3 do not
#                             exist. Not an access-port problem.
#   debugauth=2               "The target is unable to boot on RSS_DA or
#                             is in OPEN mode" -- so not locked by Debug
#                             Authentication either.
#   -psrss displ              "not recognized for such device"
#   -ob displ                 "Option Bytes commands are not supported
#                             for STM32N6 devices"
#
# And the start really is inert rather than merely unobservable: in a
# *single* CubeProgrammer session -- write witness, write image, -g, read
# witness, no reconnect anywhere -- the witness comes back untouched.
#
# Reads are selectively trustworthy, which is what made this slow.
# RCC CR reads 0x00000009 (HSION|HSIRDY), a real value; AXISRAM holds
# what is written to it across sessions; but DBGMCU IDC reads 0, BSEC
# reads 0, and VTOR reads 0x18. The core's private peripheral bus and the
# secure debug block are what answer wrongly, which is consistent with
# the halt being refused.
#
#
# **UM3234 says what the boot ROM actually does, and it is not a jump.**
# Section 3.2.1: "The start of the vector table is executed when the reset
# of the Arm Cortex-M55 core is released. It means that it sets the MSP
# and then executes the ResetHandler exception."
#
# The ROM *releases the core from reset*. It does not set a PC. So
# `-g <entry>` is asking a core that has never been released to start
# executing, which is consistent with everything measured: the halt is
# refused, the witness is untouched, and ST's own template behaves
# identically. Getting this running is about arranging the release the
# ROM performs, not about finding the right address to jump to.
#
# UM3234 table 3 is also worth reading before assuming a lock: development
# boot is available in every CLOSED life-cycle state, which matches
# debugauth reporting OPEN mode.
#
#
# **CubeIDE's own gdbserver invocation, which does start**, taken from
# the IDE's console:
#
#   ST-LINK_gdbserver -p 61234 -l 1 -d -s -i <stlink serial> \
#       -cp <cubeprogrammer bin dir> -m 0 -g
#
# The two that matter are `-d` (SWD) and `-g` (*attach to running
# target*, not halt). Every invocation tried before this one asked for a
# halt -- --halt, -k, the default -- and got "Failed to halt target". With
# -g the server comes up and listens, which it had never done.
#
# It still does not give a session from the command line: gdb connects and
# the server answers "Session manager. Fail starting session", because
# attach wants a target that is *already running* and nothing here starts
# one. In the IDE the launch loads and runs the image first; that half is
# what remains to be reproduced.
#
#
# **The Cortex-M55 is behind access port 1, and that is the whole of it.**
#
# ST's own OpenOCD config says so in one line --
# `target create ... cortex_m ... -ap-num 1` in stm32n6x.cfg -- and the
# VS Code guide passes `-m 1` to the gdbserver for the same reason. Every
# tool here defaults to AP 0, including STM32_Programmer_CLI.
#
# AP 0 does not fail. It answers, plausibly and wrongly:
#
#            AP 0          AP 1
#   DHCSR    0x00000000    0x00190001   C_DEBUGEN set, S_HALT clear
#            (writes refused)           -- the core is running
#   VTOR     0x18          0x34187480   0x18 is not a legal VTOR; bits
#                                       6:0 are reserved
#
# So "the core debug is locked", "DHCSR refuses a halt" and "-g starts
# nothing" were all conclusions drawn through the wrong access port. With
# -m 1 the gdbserver comes up and stays up *with* --halt, which it never
# managed on AP 0.
#
# Two rules this cost, both of which this tree already states in other
# words: an instrument that answers has still to be shown to be answering
# about the right thing, and a value that is architecturally impossible
# (VTOR with low bits set) is the instrument telling you so.
#
# .vscode/launch.json has a working Cortex-Debug configuration, and a
# second one for ST's Template FSBL as a control.
#
#
# **Cortex-Debug builds part of the server command line itself.** It adds
# `--swd` from `"interface": "swd"` and `--halt`, so a serverArgs copied
# wholesale from CubeIDE's console collides with them:
#
#   PARSE ERROR: Argument: -d (--swd)  Argument already set!
#
# and the session dies before gdb connects, surfacing as "GDB Server Quit
# Unexpectedly" with the real reason only in the TERMINAL tab. Only the
# *extra* arguments belong there: `-m 1` (the access port, the one that
# matters), `-i <serial>`, `-el <loader>`, and `-s` if flash verify is
# wanted.
#
#
# **A debugger reset undoes the load, and the proof is the PC.** Pausing
# a stalled session shows PC 0x18003518 with every stack frame in
# 0x18003xxx -- BOOTROM_BASE_S is 0x18000000 and the ROM is 128 KB, so
# that is 3.4 KB into the boot ROM. The core is alive and spinning there,
# having never reached the image at 0x34180400.
#
# Cortex-Debug's default launch is reset, download, **reset**, halt,
# break at the entry, continue. The second reset is fatal on a part with
# no internal flash: the image is in AXISRAM, put there by the download,
# and a system reset returns the core to the ROM -- which in development
# boot loads nothing. UM3234 3.2.1 again: the ROM *releases the core*, it
# does not jump.
#
# The launch has to end by doing what the ROM would have done -- take the
# initial SP and the reset vector from the vector table and set them:
#
#   monitor halt
#   load
#   set $sp = *(unsigned int *)0x34180400
#   set $pc = *(unsigned int *)0x34180404
#
# which is overrideLaunchCommands in .vscode/launch.json.
#
#
# **CubeIDE's own .launch agrees about the reset, and disagrees about the
# access port.** Comparing emu-stm32n6.launch against what this port
# arrived at independently:
#
#   doReset            false      agree -- do not reset after loading
#   doHalt             false      equivalent to a leading `monitor halt`
#   setStopAt/stopAt   true/main  equivalent to a breakpoint
#   setPcRegister      false      the option *exists*, which is ST
#                                 anticipating exactly this: on a part
#                                 where the ROM releases rather than
#                                 jumps, something has to set the PC
#   access_port_id     0          **wrong** -- the Cortex-M55 is on AP 1
#
# doReset=false is the useful confirmation: two routes, one conclusion,
# and it is the opposite of what Cortex-Debug does by default. The
# access port is the one to fix in any .launch generated by the IDE; at
# 0 it reads plausible nonsense rather than failing.
#
#
# Which ST-LINK, when more than one is attached: EMU_PROBE, in the
# VID:PID:serial form the other boards' probe-rs targets take. Without it
# the tools take whichever enumerates first -- with the F746 also plugged
# in, that can be the wrong board.
#
set(EMU_PROBE "" CACHE STRING "probe selector (VID:PID:serial); the serial is passed as sn=")
set(_n6_sn "")
if(EMU_PROBE)
    string(REGEX REPLACE "^.*:" "" _n6_sn "${EMU_PROBE}")
endif()

#
# **`flash` loads and starts the firmware, through ST's gdbserver.**
#
# It used to sign the image and hand it to STM32_Programmer_CLI with
# `-w ... 0x34000000 -g 0x34000000`, which reported "Start operation
# achieved successfully" and left the core in the boot ROM (pc
# 0x18003514) every time. Two reasons, either sufficient:
#
#   - the CLI connects on access port 0, which reaches the bus and not
#     the Cortex-M55 -- a core register read there is DEV_TARGET_CMD_ERR,
#     and with ap=1 the CLI cannot identify the device at all;
#   - in development boot the ROM loads nothing and jumps nowhere, so the
#     *signed* image -- a boot-ROM header for flash boot -- was written
#     0x180400 below where the code is linked.
#
# ST-LINK_gdbserver with -m 1 does reach the core, and gdb then does what
# the IDE's launch does: load at the link address, take sp and pc from
# the vector table. scripts/n6-load.sh holds the sequence, including the
# reset that returns a crashed core to the ROM first.
#
get_filename_component(_st_plugins "${EMU_ST_TOOLS}/../../.." ABSOLUTE)
file(GLOB _st_gdbserver
    "${_st_plugins}/*stlink-gdb-server*/tools/bin/ST-LINK_gdbserver")
set(_st_gdbserver_first "")
if(_st_gdbserver)
    # The newest, when an IDE update has left several side by side.
    list(SORT _st_gdbserver)
    list(REVERSE _st_gdbserver)
    list(GET _st_gdbserver 0 _st_gdbserver_first)
endif()
set(EMU_ST_GDBSERVER "${_st_gdbserver_first}"
    CACHE FILEPATH "ST-LINK_gdbserver, from STM32CubeIDE")
find_program(EMU_GDB NAMES gdb-multiarch arm-none-eabi-gdb
    DOC "a gdb that speaks ARM, for the N6's flash target")

add_custom_target(flash
    COMMAND ${CMAKE_COMMAND} -E echo
            "N6: JP2 (BOOT1) at 2-3 = development boot. See UM3417 table 11."
    COMMAND "${CMAKE_SOURCE_DIR}/scripts/n6-load.sh"
            "${EMU_ST_GDBSERVER}" "${EMU_ST_TOOLS}" "${EMU_GDB}"
            "$<TARGET_FILE:emu-stm32n6>" ${_n6_sn}
    DEPENDS emu-stm32n6
    USES_TERMINAL
    # VERBATIM, or the echo's "(BOOT1)" reaches /bin/sh unquoted and the
    # target dies on a syntax error -- which it did, every time, until a
    # board was flashed through it.
    VERBATIM
    COMMENT "Loading the Nucleo-N657X0-Q into AXISRAM and starting it")

#
# The image with its boot-ROM header, for flash boot -- programming the
# external flash, which `flash` does not do. The signing tool asks before
# overwriting its output, on a stdin nobody is typing into, and spins
# there; the previous one is removed first.
#
add_custom_target(signed-image
    COMMAND ${CMAKE_COMMAND} -E rm -f "${CMAKE_BINARY_DIR}/emu-stm32n6-signed.bin"
    COMMAND ${EMU_ST_TOOLS}/STM32_SigningTool_CLI
            -bin "${CMAKE_BINARY_DIR}/emu-stm32n6.bin"
            -nk -t fsbl -hv 2.3 -align
            -o "${CMAKE_BINARY_DIR}/emu-stm32n6-signed.bin"
    DEPENDS emu-stm32n6
    VERBATIM
    COMMENT "Signing the Nucleo-N657X0-Q image for flash boot")
