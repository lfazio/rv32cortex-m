#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# rp2350-openocd.sh - the RP2350 board through its CMSIS-DAP probe.
#
#   scripts/rp2350-openocd.sh [--probe SERIAL] flash ELF    program, verify, run
#   scripts/rp2350-openocd.sh [--probe SERIAL] reset        restart what is there
#   scripts/rp2350-openocd.sh [--probe SERIAL] server       gdb on :3333 and :3334
#   scripts/rp2350-openocd.sh [--probe SERIAL] rescue       a core SWD cannot reach
#   scripts/rp2350-openocd.sh [--probe SERIAL] exec ARGS... OpenOCD with ARGS
#
# The part needs Raspberry Pi's OpenOCD: the released 0.12.0 knows neither
# its ADIv6 debug port nor its flash, which is programmed by the boot
# ROM's own functions. gdbtrace (tools/gdbtrace, a submodule) builds that
# OpenOCD -- tools/build_openocd_rp.sh, BSD and GPL sources fetched there,
# nothing of it here -- and has the board's configuration,
# configs/rp2350-zero.cfg; this finds both.
#
# Environment:
#   GDBTRACE         the gdbtrace checkout (default: tools/gdbtrace)
#   OPENOCD_RP2350   the OpenOCD (default: gdbtrace's own, .cache/openocd-rp)
#   RP2350_CFG       the board's configuration (default: gdbtrace's)
#
# SERIAL is the probe's USB serial, or VID:PID:serial as EMU_PROBE has it
# for the other boards; without one, the first CMSIS-DAP probe is taken.

set -eu

ROOT=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd)
GT=${GDBTRACE:-$ROOT/tools/gdbtrace}
OCD=${OPENOCD_RP2350:-$GT/.cache/openocd-rp/bin/openocd}
CFG=${RP2350_CFG:-$GT/configs/rp2350-zero.cfg}

PROBE=
if [ "${1:-}" = --probe ]; then
    PROBE=${2-}
    shift 2
fi

if [ ! -x "$OCD" ]; then
    echo "rp2350-openocd: no OpenOCD for the RP2350 at $OCD: run gdbtrace's tools/build_openocd_rp.sh, or set GDBTRACE or OPENOCD_RP2350" >&2
    exit 2
fi
if [ ! -f "$CFG" ]; then
    echo "rp2350-openocd: no $CFG: git submodule update --init tools/gdbtrace, or set GDBTRACE" >&2
    exit 2
fi
if [ -n "$PROBE" ]; then
    CMSIS_DAP_SERIAL=${PROBE##*:}
    export CMSIS_DAP_SERIAL
fi

# No ports for a command that ends: another OpenOCD may hold them.
quiet() {
    exec "$OCD" -c "gdb_port disabled" -c "telnet_port disabled" \
        -c "tcl_port disabled" "$@"
}

# "reset halt" and then a resume, never "reset run": the configuration
# says why (core 1 is put back in the boot ROM behind core 0).
case ${1:-} in
flash)
    ELF=${2:?usage: rp2350-openocd.sh [--probe SERIAL] flash ELF}
    [ -f "$ELF" ] || { echo "rp2350-openocd: no $ELF" >&2; exit 2; }
    quiet -f "$CFG" -c "program {$ELF} verify" -c "reset halt" -c resume \
        -c shutdown
    ;;
reset)
    quiet -f "$CFG" -c init -c "reset halt" -c resume -c shutdown
    ;;
rescue)
    quiet -c "set RESCUE 1" -f "$CFG" -c shutdown
    ;;
server)
    exec "$OCD" -f "$CFG"
    ;;
exec)
    shift
    exec "$OCD" -f "$CFG" "$@"
    ;;
*)
    sed -n '5,9s/^# \{0,1\}//p' "$0" >&2
    exit 2
    ;;
esac
