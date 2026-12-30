#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# n6-free.sh - reset the Nucleo-N657X0-Q's debug logic, for a core that no probe
# reaches any more.
#
#   scripts/n6-free.sh [STLINK_SERIAL]      CUBEIDE=/opt/st/stm32cubeide_X.Y.Z
#
# The reset pin leaves the part's debug logic as it was: a trace that a program cut
# short was flushing stays in progress, and after that the gdbserver says "Unable to get
# core ID" whatever is reset or plugged again. The debug port has a request of its own
# for it, CDBGRSTREQ in CTRL/STAT, which none of ST's tools makes; their OpenOCD, told to
# write the register, does. Then the pin, for the boot ROM to start the core again.

set -eu

ide=${CUBEIDE:-$(ls -d /opt/st/stm32cubeide_* 2>/dev/null | tail -n 1)}
ocd=$(ls "$ide"/plugins/*externaltools.openocd.linux64*/tools/bin/openocd \
    2>/dev/null | tail -n 1)
scripts=$(ls -d "$ide"/plugins/*mcu.debug.openocd_*/resources/openocd/st_scripts \
    2>/dev/null | tail -n 1)
cli=$(ls "$ide"/plugins/*externaltools.cubeprogrammer.linux64*/tools/bin/STM32_Programmer_CLI \
    2>/dev/null | tail -n 1)
if [ -z "$ocd" ] || [ -z "$scripts" ] || [ -z "$cli" ]; then
    echo "n6-free: no STM32CubeIDE in '${ide:-/opt/st}': set CUBEIDE" >&2
    exit 2
fi

out=$("$ocd" -s "$scripts" -c "source [find interface/stlink-dap.cfg]" \
    ${1:+-c "adapter serial $1"} \
    -c "transport select dapdirect_swd; adapter speed 1000
        swd newdap n6 cpu -expected-id 0
        dap create n6.dap -chain-position n6.cpu
        gdb_port disabled; tcl_port disabled; telnet_port disabled
        init
        n6.dap dpreg 4 0x54000000
        sleep 50
        set asked [n6.dap dpreg 4]
        n6.dap dpreg 4 0x50000000
        sleep 50
        echo \"n6-free: \$asked, core [n6.dap apreg 1 0xFC]\"
        shutdown" 2>&1) || true
if ! printf '%s\n' "$out" | grep 'n6-free: .*core 0x[0-9a-f]*[1-9a-f]'; then
    printf '%s\n' "$out" | tail -n 8 >&2
    echo "n6-free: the debug port did not answer" >&2
    exit 1
fi
"$cli" -q -c port=SWD ${1:+sn=$1} mode=UR reset=HWrst >/dev/null
