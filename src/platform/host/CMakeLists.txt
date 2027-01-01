# SPDX-License-Identifier: Apache-2.0
#
# Host runner: the same core the firmware runs, on a development machine.

#
# The IP stack on the host, over a pty.
#
# Off by default, unlike the F746 where it is on: a board's console is a
# wire it can give away, and a runner's is a terminal a person is reading.
# What this buys is that the same lwIP, the same PPPoS, the same telnet
# and TFTP servers become debuggable with the tools a development machine
# already has -- every network defect this project has had needed a board,
# a flash cycle and a UART to find.
option(EMU_NET "IP/TFTP/telnet/gdb transport over a pty, or a TAP device" OFF)
option(EMU_SDL "show the guest framebuffer in an SDL3 window" OFF)

add_executable(emu-host
    # board.c is this platform's "hardware": the console wire, the clock,
    # two counters. Unconditional, because the shared console reaches the
    # wire through board_console_putc whether or not there is a network --
    # having it under if(EMU_NET) broke every host build without one.
    board.c
    #
    # The host's own instruction and cycle counters, for the rate line.
    # Separate from board.c because it is the one part that is about the
    # machine the emulator *runs on* rather than the one it presents.
    #
    host_perf.c
    sdl_display.c
    sdl_audio.c
    # What a whole emulated machine is lent: its disks, keys and sound.
    host_machine.c
    host_disk.c
    host_msa.c

    # The command line and the file it names: 188 of main()'s 477 lines,
    # and the half emu_session.h calls acquisition -- the one thing a
    # runner and a board genuinely cannot share.
    # The gdb stub's transport. The protocol and the register map are in
    # emucore; only the sockets are platform.
    host_gdb.c
    host_pins.c
    host_swo.c

    # The guest execution loop, shared with the firmware -- see
    # src/platform/common/emu_run.c. What a CLI and a board differ in is
    # four hooks, not a loop each.
    "${CMAKE_SOURCE_DIR}/src/platform/common/emu_run.c"

    # Bringing a guest up and reporting what it did -- the middle of both
    # runners, which was the same code twice. See emu_session.h.
    "${CMAKE_SOURCE_DIR}/src/platform/common/emu_args.c"
    "${CMAKE_SOURCE_DIR}/src/platform/common/emu_image.c"
    "${CMAKE_SOURCE_DIR}/src/platform/common/emu_session.c"

    # The run summary and the framework's JIT counters, which the shared
    # report prints. emu_console.c is deliberately *not* here: this runner
    # has two sinks where a board has one, so it supplies the console
    # primitives itself -- see emu_console_puts below.
    "${CMAKE_SOURCE_DIR}/src/platform/common/emu_stats.c"

    # The guest's address space, which is the same four regions on every
    # platform plus whatever that platform adds -- see emu_board.h. This
    # file had its own copy under the name build_buses.
    "${CMAKE_SOURCE_DIR}/src/platform/common/emu_address_space.c"
    "${CMAKE_SOURCE_DIR}/src/platform/common/emu_main.c"
    # The runner as FreeRTOS tasks, one per emulated core -- emu_os.h.
    "${CMAKE_SOURCE_DIR}/src/platform/common/emu_os.c"
    "${CMAKE_SOURCE_DIR}/src/platform/common/emu_debug.c"
    "${CMAKE_SOURCE_DIR}/src/platform/common/emu_pinout.c"
    "${CMAKE_SOURCE_DIR}/src/platform/common/emu_console.c"

    # The newlib write(64)/exit(93) pair, also shared. This file had its
    # own copy of the same ABI until it did not need to.
    "${CMAKE_SOURCE_DIR}/src/platform/common/emu_syscall.c"

    # The one jit-diff reporter, so a divergence reported from here and
    # from a board are the same text.
    "${CMAKE_SOURCE_DIR}/src/platform/common/emu_diag.c"
)

target_include_directories(emu-host PRIVATE
    "${CMAKE_SOURCE_DIR}/src/platform/common")

# This directory unconditionally: the shared console reaches the wire
# through board.h, and it did this only under if(EMU_NET) -- so every
# host build *without* a network stopped finding it.
target_include_directories(emu-host PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")

target_link_libraries(emu-host PRIVATE emucore emu_freertos)

#
# EMU_NET is defined either way, never left undefined. `#if` on a macro
# that does not exist is 0 without a word, which is how the JIT statistics
# block silently stopped printing -- and -Wundef only catches it because
# the macro is expected to exist. Defining it 0 here is what makes that
# warning meaningful rather than noise.
if(EMU_NET)
    include(${CMAKE_SOURCE_DIR}/cmake/emu_net.cmake)
    emu_net_attach(emu-host)
    if(EMU_NET_LINK STREQUAL "eth")
        target_sources(emu-host PRIVATE host_ether.c)
    endif()
else()
    target_compile_definitions(emu-host PRIVATE EMU_NET=0)
endif()

# The guest's USB device, over USB/IP (--usb): where the virtio devices are.
if(EMU_VIRTIO_BUILT)
    target_sources(emu-host PRIVATE host_usbip.c)
    target_compile_definitions(emu-host PRIVATE EMU_USBD=1)
endif()

#
# The display, on the same terms as the network above: defined either
# way so `#if EMU_SDL` is meaningful and -Wundef can catch a typo.
#
# **Off by default, and that is not timidity.** A host without SDL3 must
# still build -- CI has none -- and the framebuffer is deliberately
# usable headless, the guest drawing and counting frames into memory
# nobody looks at. Turning this on adds a window; it does not add the
# device.
#
if(EMU_SDL)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(SDL3 REQUIRED IMPORTED_TARGET sdl3)
    target_link_libraries(emu-host PRIVATE PkgConfig::SDL3)
    target_compile_definitions(emu-host PRIVATE EMU_SDL=1)
else()
    target_compile_definitions(emu-host PRIVATE EMU_SDL=0)
endif()

target_compile_definitions(emu-host PRIVATE EMU_CONSOLE_CRLF=0)

target_compile_options(emu-host PRIVATE
    -Wall -Wextra -Wshadow -Wundef
)

# Native CoreMark baseline: the same sources the guest runs, compiled for
# this machine.
#
# **The host had no such block at all** while the option existed and the
# two boards used it, so -DEMU_NATIVE_COREMARK=ON here quietly built the
# ordinary runner. That is not just tidiness: the baseline is what turns
# the emulator's figures into a ratio, and being unable to produce one on
# the machine where the x86-64 backend runs made the whole option
# board-only for no stated reason.
option(EMU_NATIVE_COREMARK "Run CoreMark natively instead of the emulator" OFF)
if(EMU_NATIVE_COREMARK)
    include(${CMAKE_SOURCE_DIR}/cmake/coremark_native.cmake)
    emu_coremark_native_attach(emu-host)
endif()

# The test scripts look for the binary at a stable path.
set_target_properties(emu-host PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")

# ---------------------------------------------------------------------
# Linux
# ---------------------------------------------------------------------
#
# Two targets, because there are two very different guests behind the
# same kernel.
#
#   linux         the built-in initramfs: a static -nostdlib init that
#                 prints and exits. Fast, self-contained, and what
#                 proves Sv32 and the U-mode boundary.
#
#   linux-shell   a real root filesystem on virtio-blk, booted to a
#                 login prompt you can type at.
#
# **USES_TERMINAL is what makes the second one work at all.** Without
# it the build tool gives the command a pipe for stdin, and the console
# needs a terminal: raw mode is skipped for anything that is not one, so
# the line arrives assembled and echoed instead of keystroke by
# keystroke, and a getty sees nothing until Enter.
#
# Ctrl-C ends the emulator rather than reaching the guest -- ISIG is
# deliberately left on, see console_pump in board.c.
set(EMU_LINUX_ROOTFS "" CACHE PATH
    "Root filesystem image for the linux-shell target (ext4)")

#   linux-m68k    another machine: an Amiga 4000 with a 68040, and an init
#                 of its own (docs/linux.md, "Linux on the m68k").
#
# A runner with a window gets a machine with a screen
# (boot/rv32-emu-display.dtsi).
add_custom_target(linux
    COMMAND ${CMAKE_COMMAND} -E env
            LINUX_DISPLAY=$<BOOL:${EMU_SDL}>
            "${CMAKE_SOURCE_DIR}/scripts/run-linux.sh"
            $<TARGET_FILE:emu-host>
    DEPENDS emu-host
    USES_TERMINAL
    COMMENT "Booting Linux on the built-in initramfs")

add_custom_target(linux-shell
    COMMAND ${CMAKE_COMMAND} -E env
            LINUX_INITRAMFS=0
            LINUX_DISPLAY=$<BOOL:${EMU_SDL}>
            "LINUX_BOOTARGS=earlycon=sbi console=ttyS0 root=/dev/vda rw rootwait"
            "LINUX_DISK=${EMU_LINUX_ROOTFS}"
            "${CMAKE_SOURCE_DIR}/scripts/run-linux.sh"
            $<TARGET_FILE:emu-host>
    DEPENDS emu-host
    USES_TERMINAL
    COMMENT "Booting a root filesystem to a login prompt")

if(EMU_GUEST_ARCH_M68K AND M68K_AMIGA AND M68K_020)
    add_custom_target(linux-m68k
        COMMAND "${CMAKE_SOURCE_DIR}/scripts/run-linux-m68k.sh"
                $<TARGET_FILE:emu-host>
        DEPENDS emu-host
        USES_TERMINAL
        COMMENT "Booting Linux on an Amiga 4000")
endif()
