#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# gdbtrace-board.sh - a board's firmware under GdbTrace. Run it as
# scripts/gdbtrace-f746.sh or scripts/gdbtrace-rp2350.sh, which say what
# each board needs; this is what they share.
#
#   scripts/gdbtrace-board.sh BOARD [BUILD] [gdbtrace options...]

set -eu

BOARD=${1:?usage: gdbtrace-board.sh f746|rp2350 [BUILD] [gdbtrace options...]}
shift
ME=gdbtrace-$BOARD
case $BOARD in
f746) PLATFORM=stm32f746 HZ=216000000 ;;
rp2350) PLATFORM=rp2350 HZ=150000000 ;;
*) echo "gdbtrace-board: no board $BOARD: f746 or rp2350" >&2; exit 2 ;;
esac

ROOT=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd)
GT=${GDBTRACE:-$ROOT/tools/gdbtrace}
if [ ! -f "$GT/gdbtrace/__main__.py" ]; then
    echo "$ME: no gdbtrace at $GT: git submodule update --init --recursive tools/gdbtrace, or set GDBTRACE" >&2
    exit 2
fi
GT=$(CDPATH='' cd -- "$GT" && pwd)

BUILD=$ROOT/build/$BOARD
case "${1:-}" in
-*|"") ;;
*) BUILD=$1; shift ;;
esac
if [ ! -f "$BUILD/CMakeCache.txt" ]; then
    echo "$ME: configuring $BUILD (README.md, Firmware)"
    cmake -S "$ROOT" -B "$BUILD" -DEMU_PLATFORM="$PLATFORM" \
        -DCMAKE_TOOLCHAIN_FILE="$ROOT/cmake/arm-none-eabi.cmake" >/dev/null || {
        echo "$ME: configure failed: cmake -S $ROOT -B $BUILD -DEMU_PLATFORM=$PLATFORM ..." >&2
        exit 1
    }
fi
echo "$ME: building $BUILD"
cmake --build "$BUILD" -j >/dev/null || {
    echo "$ME: build failed: cmake --build $BUILD" >&2
    exit 1
}
ELF=$BUILD/src/platform/$PLATFORM/emu-$PLATFORM.elf
[ -f "$ELF" ] || {
    echo "$ME: $BUILD built no $ELF -- is it a $PLATFORM build?" >&2
    exit 2
}

# gdbtrace's own virtualenv, made on first use as its README says.
PY=$GT/.venv/bin/python
if [ ! -x "$PY" ]; then
    echo "$ME: making gdbtrace's virtualenv in $GT/.venv"
    python3 -m venv "$GT/.venv" && "$PY" -m pip install -q -e "${GT}[dev]" || {
        echo "$ME: could not make $GT/.venv (python3 -m venv, then pip install -e '${GT}[dev]')" >&2
        exit 1
    }
fi

# The peripherals' description: ST's comes with STM32CubeIDE, Raspberry
# Pi's with the SDK's headers this build fetched (cmake/pico-sdk.cmake).
SVD=${GDBTRACE_SVD:-}
if [ -z "$SVD" ]; then
    case $BOARD in
    f746)
        for f in /opt/st/stm32cubeide*/plugins/*productdb.debug*/resources/cmsis/STMicroelectronics_CMSIS_SVD/STM32F746.svd; do
            [ -f "$f" ] && SVD=$f
        done
        ;;
    rp2350)
        f=$(sed -n 's/^PICO_SDK_DIR:[A-Z]*=//p' "$BUILD/CMakeCache.txt")/src/rp2350/hardware_regs/RP2350.svd
        [ -f "$f" ] && SVD=$f
        ;;
    esac
fi
if [ -z "$SVD" ]; then
    echo "$ME: no SVD for the $PLATFORM (set GDBTRACE_SVD): no peripheral view" >&2
fi

ELF=$(CDPATH='' cd -- "$(dirname -- "$ELF")" && pwd)/$(basename -- "$ELF")

# Programmed and verified at connection, unless the caller attaches with
# --no-load to what is already running -- and then without the config's
# connection under reset, which would catch the core before its first
# instruction (pc 0, no stack, no tasks): CONNECT_UNDER_RESET=0.
PROGRAM="--program"
CONNECT_UNDER_RESET=1
for a in "$@"; do
    case $a in --no-load) PROGRAM="" CONNECT_UNDER_RESET=0 ;; esac
done
export CONNECT_UNDER_RESET

# How the board is reached. EMU_PROBE's third field is the probe's serial;
# gdbtrace's configurations read it under the name of its kind.
SERIAL=
if [ -n "${EMU_PROBE:-}" ]; then
    SERIAL=${EMU_PROBE##*:}
fi
case $BOARD in
f746)
    STLINK_SERIAL=$SERIAL
    export STLINK_SERIAL
    set -- --openocd "$GT/configs/nucleo-f746zg.cfg" "$@"
    ;;
rp2350)
    OCD=${OPENOCD_RP2350:-$GT/.cache/openocd-rp/bin/openocd}
    CFG=${RP2350_CFG:-$GT/configs/rp2350-zero.cfg}
    if [ ! -x "$OCD" ] || [ ! -f "$CFG" ]; then
        echo "$ME: needs $CFG and Raspberry Pi's OpenOCD at $OCD (gdbtrace's tools/build_openocd_rp.sh)" >&2
        exit 2
    fi
    CMSIS_DAP_SERIAL=$SERIAL
    export CMSIS_DAP_SERIAL
    set -- --openocd "$CFG" --openocd-bin "$OCD" --rtt "$@"
    ;;
esac
if [ -n "$SVD" ]; then
    set -- --svd "$SVD" "$@"
fi

mkdir -p "$ROOT/build"
export PYTHONPATH="$GT${PYTHONPATH:+:$PYTHONPATH}"
# shellcheck disable=SC2086 # PROGRAM is empty or a word
exec "$PY" -m gdbtrace $PROGRAM "$ELF" \
    --cpu-hz "$HZ" --layout "$ROOT/build/gdbtrace-layout.json" "$@"
