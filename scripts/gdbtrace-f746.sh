#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# gdbtrace-f746.sh - the F746 firmware under GdbTrace, a Cortex-M
# debugger with trace, on gdb (github.com/lfazio/gdbtrace, the submodule at
# tools/gdbtrace): run-control, breakpoints, registers, memory, the STM32F746's
# peripherals decoded from ST's SVD, and FreeRTOS's tasks -- read live,
# through OpenOCD's TCL port, while the firmware runs.
#
#   scripts/gdbtrace-f746.sh [BUILD] [gdbtrace options...]
#
# BUILD is an F746 build directory (default build/f746). It is brought up
# to date first -- configured by the README's firmware recipe if it has
# never been, built either way -- so the ELF is this tree's, not a stale
# one; and gdbtrace programs it when it connects (--program: reset,
# write, verify, reset, the core stopped at the reset vector). Anything
# after BUILD goes to gdbtrace:
#
#   --no-load          attach to the firmware already there, programming
#                      nothing
#   --go               run it once programmed
#   --batch            no window: with --script FILE, run the script;
#                      without, program and quit -- a flasher, rc 1 if the
#                      verification fails (with --go, left running)
#   --rtos, --swo-config, ...
#
# In the window, after rebuilding (cmake --build build/f746), Ctrl+R
# reprograms the same ELF without leaving the session.
#
# This debugs the *emulator*. To debug the guest, the firmware's own RSP
# stub is the way (docs/gdb.md).
#
# Environment:
#   GDBTRACE      the gdbtrace checkout (default: tools/gdbtrace, the
#                 submodule; its virtualenv is made on first use)
#   EMU_PROBE     VID:PID:serial, as everywhere in this tree: its serial
#                 picks the board's ST-LINK when several are attached
#   GDBTRACE_SVD  the STM32F746 SVD (default: STM32CubeIDE's, if installed)

exec "$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)/gdbtrace-board.sh" f746 "$@"
