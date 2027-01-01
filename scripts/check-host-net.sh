#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# check-host-net.sh - the board's network checks, against the host
# runner, with no root.
#
#   scripts/check-host-net.sh [build-dir]    # default build/hnet
#   scripts/check-host-net.sh --board DEV build-dir
#   scripts/check-host-net.sh [--board DEV] build-dir -- CMD [ARG...]
#
# The build must be -DEMU_NET=ON -DEMU_NET_LINK=slip, or =eth: then the
# wire is a TAP device, and everything is asked twice, where nobody gives
# an address and the board takes its own, and where a DHCP server of ours
# (scripts/dhcp-one.py) gives another. The checks are
# scripts/check-board-net.sh's: ping, a guest uploaded over TFTP and
# graded from the telnet console, and gdb. What this adds is the other
# end of the wire.
#
# With --board the build is a board's: it is flashed, and the bridge
# runs to DEV, the board's UART -- open it by /dev/serial/by-id/, since
# the ttyACM numbers swap. EMU_PROBE names the probe when there are two.
#
# With `-- CMD`, CMD runs in the namespace instead of the checks, with
# EMU_NET_ADDR set and nothing flashed: a suite through the upload shim,
#
#   scripts/check-host-net.sh --board DEV build/f746slip -- \
#       env EMU_HOST=scripts/emu-board scripts/run-riscv-tests.sh
#
# The host runner is started on build/guest/hello.bin, or on what
# EMU_NET_GUEST says, a guest with the options it needs:
#
#   EMU_NET_GUEST='--frontend g4mh --load 0x80000000 tests/guest/g4mh/pins.bin' \
#       scripts/check-host-net.sh build/hnet -- \
#       tests/guest/g4mh/pins-check.py --listen 5850
#
# Why this exists
# ---------------
# docs/network.md said the host's copy of the stack was built by the
# matrix and run by nothing, "because pppd needs root". So the one place
# lwIP could be debugged with a debugger was never exercised, and the
# recipe documented for it -- `emu-host --ppp <guest>` -- did not work:
# --ppp took the guest for a device name and printed the usage.
#
# Neither half of a link needs root inside a namespace of its own.
# `unshare -rn` gives a network namespace, and in it a TUN device;
# scripts/slip-tun.py bridges that to the runner's pty, as it bridges
# the board's UART. PPP would need pppd, which wants the real root, so
# this is SLIP -- the stack, the telnet console, TFTP and the gdb stub
# are the same code either way, and src/net/ is what is under test.
#
# Exit 77 where namespaces are not available, so a caller can tell
# "skipped" from "failed".

set -eu

ROOT=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd)
DEV=
if [ "${1:-}" = --board ]; then
    DEV=${2:?usage: check-host-net.sh --board DEV build-dir}
    shift 2
fi
BUILD=${1:-$ROOT/build/hnet}
BUILD=$(CDPATH='' cd -- "$BUILD" && pwd)
[ $# -gt 0 ] && shift
if [ "${1:-}" = -- ]; then
    shift
fi

cache() {
    sed -n "s/^$1:[A-Z]*=\(.*\)$/\1/p" "$BUILD/CMakeCache.txt"
}

if [ -z "$DEV" ] && [ ! -x "$BUILD/emu-host" ]; then
    echo "check-host-net: no $BUILD/emu-host" >&2
    exit 1
fi
LINK=$(cache EMU_NET_LINK)
if [ "$(cache EMU_NET)" != ON ] || { [ "$LINK" != slip ] &&
    { [ "$LINK" != eth ] || [ -n "$DEV" ]; }; }; then
    echo "check-host-net: $BUILD is not -DEMU_NET=ON -DEMU_NET_LINK=slip," \
         "or =eth without --board" >&2
    exit 1
fi

ADDR=$(cache EMU_NET_ADDR)
PEER=$(cache EMU_NET_PEER)

#
# Into a namespace of our own, once. Root inside it is root over its
# network only; nothing here can touch the machine's interfaces.
#
if [ "${CHECK_HOST_NET_INSIDE:-}" != 1 ]; then
    if ! unshare -rn true 2>/dev/null; then
        echo "check-host-net: cannot create a user and network namespace;" \
             "skipped" >&2
        exit 77
    fi
    if [ -n "$DEV" ]; then
        exec env CHECK_HOST_NET_INSIDE=1 unshare -rn "$0" --board "$DEV" \
            "$BUILD" -- "$@"
    fi
    exec env CHECK_HOST_NET_INSIDE=1 unshare -rn "$0" "$BUILD" -- "$@"
fi

work=$(mktemp -d)
emu_pid=
slip_pid=
dhcp_pid=
# shellcheck disable=SC2329 # invoked by the trap below
cleanup() {
    [ -n "$slip_pid" ] && kill "$slip_pid" 2>/dev/null
    [ -n "$dhcp_pid" ] && kill "$dhcp_pid" 2>/dev/null
    [ -n "$emu_pid" ] && kill "$emu_pid" 2>/dev/null
    wait 2>/dev/null
    rm -rf "$work"
}
trap cleanup EXIT

ip link set lo up

#
# Over Ethernet. Twice, one after the other on a device each: first nobody
# answers the board, which waits six seconds and is $ADDR; then the server
# gives it an address that is not in the build, and its console has to say
# so before it is used.
#
if [ "$LINK" = eth ]; then
    net=${PEER%.*}
    rc=0
    for given in "" "$net.77"; do
        tap=emu0
        [ -n "$given" ] && tap=emu1
        ip tuntap add mode tap name "$tap"
        ip addr add "$PEER/24" dev "$tap"
        ip link set "$tap" up
        want=$ADDR
        if [ -n "$given" ]; then
            want=$given
            python3 "$ROOT/scripts/dhcp-one.py" "$tap" "$PEER" "$given" \
                >"$work/dhcp.out" 2>&1 &
            dhcp_pid=$!
        fi
        virtio=
        [ "$(cache EMU_VIRTIO)" = ON ] && virtio=--virtio-console
        # shellcheck disable=SC2086
        "$BUILD/emu-host" --tap "$tap" --dump --max-insn 100000000 $virtio \
            ${EMU_NET_GUEST:-"$BUILD/guest/hello.bin"} \
            >"$work/emu.out" 2>"$work/emu.err" </dev/null &
        emu_pid=$!
        n=0
        while ! grep -q "^net    $want" "$work/emu.out" && [ $n -lt 150 ]; do
            n=$((n + 1))
            sleep 0.1
        done
        line=$(grep "^net    $want" "$work/emu.out" || true)
        case "$given|$line" in
        "|"*"no DHCP server answers"*) echo "check-host-net: $line" ;;
        "$net.77|net    $net.77;"*) echo "check-host-net: $line" ;;
        *)
            echo "check-host-net: the runner did not take $want" >&2
            sed 's/^/    /' "$work/emu.out" "$work/emu.err" | tail -20 >&2
            [ -n "$given" ] && sed 's/^/    dhcp: /' "$work/dhcp.out" >&2
            exit 1
            ;;
        esac
        if [ $# -gt 0 ]; then
            EMU_NET_ADDR=$want "$@" || rc=$?
        else
            EMU_BOARD_BUILD=$BUILD EMU_NET_ADDR=$want \
                EMU_NET_VIRTIO=$([ -n "$virtio" ] && echo 1 || echo 0) \
                "$ROOT/scripts/check-board-net.sh" --no-flash || rc=$?
        fi
        # And the port that a serial link takes is a console here.
        if [ $# -eq 0 ] && ! grep -q "running uploaded image" "$work/emu.out"; then
            echo "check-host-net: the run is not on the console itself" >&2
            rc=1
        fi
        kill "$emu_pid" 2>/dev/null
        wait "$emu_pid" 2>/dev/null || true
        emu_pid=
        ip link del "$tap" 2>/dev/null || true
    done
    exit "$rc"
fi

ip tuntap add mode tun name emu0
ip addr add "$PEER" peer "$ADDR" dev emu0
ip link set emu0 up

#
# Any guest to start with: check-board-net.sh uploads the one it grades.
# The runner keeps serving the link once the guest has finished, which
# is the state a harness finds a board in.
#
: >"$work/emu.err"
if [ -n "$DEV" ]; then
    pty=$DEV
else
    # As a board runs: its cap, EMU_MAX_INSN, and the state dump every
    # run ends with -- where run-riscv-tests.sh reads a parked verdict.
    # And with a virtio console where the build has virtio, which a
    # board does not: check-board-net.sh then uploads a guest that
    # drives it, which is what shows a reload keeps the devices.
    virtio=
    if [ "$(cache EMU_VIRTIO)" = ON ]; then
        virtio=--virtio-console
    fi
    # shellcheck disable=SC2086
    "$BUILD/emu-host" --ppp --dump --max-insn 100000000 $virtio \
        ${EMU_NET_GUEST:-"$BUILD/guest/hello.bin"} \
        >"$work/emu.out" 2>"$work/emu.err" &
    emu_pid=$!

    pty=
    n=0
    while [ -z "$pty" ] && [ $n -lt 50 ]; do
        pty=$(sed -n 's/^emu: slip on \(.*\)$/\1/p' "$work/emu.err")
        n=$((n + 1))
        [ -z "$pty" ] && sleep 0.1
    done
    if [ -z "$pty" ]; then
        echo "check-host-net: the runner named no pty" >&2
        sed 's/^/    /' "$work/emu.err" "$work/emu.out" | head -20 >&2
        exit 1
    fi
fi

python3 "$ROOT/scripts/slip-tun.py" "$pty" --iface emu0 \
    --host "$PEER" --board "$ADDR" >"$work/slip.out" 2>&1 &
slip_pid=$!

rc=0
if [ $# -gt 0 ]; then
    n=0
    while ! ping -c1 -W1 "$ADDR" >/dev/null 2>&1 && [ $n -lt 20 ]; do
        n=$((n + 1))
    done
    EMU_NET_ADDR=$ADDR "$@" || rc=$?
    exit "$rc"
fi

# A board is flashed first; the bridge keeps the UART open across it.
flash=--no-flash
[ -n "$DEV" ] && flash=

# shellcheck disable=SC2086
EMU_BOARD_BUILD=$BUILD EMU_NET_ADDR=$ADDR \
    EMU_NET_VIRTIO=$([ -n "${virtio:-}" ] && echo 1 || echo 0) \
    "$ROOT/scripts/check-board-net.sh" $flash || rc=$?

if [ "$rc" -ne 0 ]; then
    echo "--- runner stderr ---"
    sed 's/^/    /' "$work/emu.err" | head -20
    echo "--- bridge ---"
    sed 's/^/    /' "$work/slip.out" | head -20
fi
exit "$rc"
