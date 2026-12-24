#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# gdbtrace-rp2350.sh - the RP2350 firmware under GdbTrace, as
# gdbtrace-f746.sh has the F746's: that script's header has the options.
#
#   scripts/gdbtrace-rp2350.sh [BUILD] [gdbtrace options...]
#
# BUILD is an RP2350 build directory (default build/rp2350), configured
# and built as needed, then programmed and verified. The console is in
# gdbtrace's Terminal view (--rtt), which also sends what is typed there
# to the guest; the peripherals are decoded from the SVD beside the
# headers the build fetched.
#
# The board has no debugger: a CMSIS-DAP probe is wired to its SWD pads
# (docs/rp2350/README.md), and the part needs Raspberry Pi's OpenOCD,
# which gdbtrace's tools/build_openocd_rp.sh builds.
#
# Environment:
#   GDBTRACE         the gdbtrace checkout (default: tools/gdbtrace)
#   EMU_PROBE        the probe's serial, with more than one attached
#   OPENOCD_RP2350   the OpenOCD (default: gdbtrace's .cache/openocd-rp)
#   RP2350_CFG       the board's configuration (default: gdbtrace's)
#   GDBTRACE_SVD     another SVD

exec "$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)/gdbtrace-board.sh" rp2350 "$@"
