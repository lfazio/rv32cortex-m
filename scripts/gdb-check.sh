#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
#
# gdb-check.sh - attach a real gdb to the stub, once per frontend, and
# check what it sees.
#
# Usage:
#   scripts/gdb-check.sh [BUILD_DIR]        (default build/host)
#
# Runs every frontend the runner in BUILD_DIR was built with and that
# has a guest image there, and skips the others by name. Needs
# gdb-multiarch. Exits 0 if every frontend it ran passed, 1 if one
# failed, and 77 -- ctest's skip -- if it could run nothing at all.
#
# Each check is chosen so that it can fail. A register written through
# gdb and read back cannot -- a byte-swapped encoding is swapped both
# ways and round-trips perfectly -- so the things compared here are each
# against something the stub did not produce:
#
#   pc at a breakpoint   against the ELF's own symbol, which gdb reads
#                        from the file in the file's byte order. This
#                        is what catches the register byte order.
#   the stop reply       carries the pc ("expedites" it) so gdb need not
#                        ask. The number it is sent under is compared
#                        with gdb's own remote number for `pc`, from
#                        `maint print remote-registers`. Comparing the
#                        register's value before and after a cache flush
#                        does *not* work: gdb 17, given a register it did
#                        not need, fetches the whole `g` packet anyway and
#                        overwrites it, so the stub sent the pc as `fp` to
#                        every G4MH session and nothing looked wrong.
#   a written register   read back after a flush, so it has really gone
#                        through P and come back through p/g.
#   stepi                the pc moves to the next instruction, which
#                        gdb's own disassembler names (`$_` after
#                        `x/2i`) -- not merely somewhere else.
#   a breakpoint ahead   two instructions further on, which under the
#                        JIT is inside a block: hit, at that address.
#   memory at the pc     read from the target and from the file, which
#                        `trust-readonly-sections` switches between.
#
# The flat G4MH image has no symbols and no file for gdb to compare
# with, so its breakpoint is an address and its memory is compared with
# the image's bytes read here.
#
# **Every frontend twice when the runner has a JIT: once interpreted,
# once with --jit.** The stub runs whatever backend the session chose,
# and for as long as this script ran only the interpreter it could not
# see that under the JIT `stepi` ran a whole block and `continue` ran
# through breakpoints -- the step hook was run(cpu, 1), and a block
# backend's unit is a block. The last two checks above are the ones
# that failed.

set -u

ROOT=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd)
BUILD=${1:-$ROOT/build/host}
case "$BUILD" in /*) ;; *) BUILD="$ROOT/$BUILD" ;; esac
EMU="$BUILD/emu-host"
GDB=${GDB:-gdb-multiarch}
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT

command -v "$GDB" >/dev/null 2>&1 || { echo "gdb-check: $GDB not found" >&2; exit 77; }
[ -x "$EMU" ] || { echo "gdb-check: no runner at $EMU" >&2; exit 77; }

have=$("$EMU" --help 2>&1 | sed -n 's/.*This build has: //p' | tr -d ' ')
modes="interp"
"$EMU" --help 2>&1 | grep -q -- '--jit ' && modes="interp jit"
port=$((20000 + $$ % 20000))
failed=0
ran=0

# hex value of a "TAG v1 v2 ..." line in the gdb log, field N (1-based)
field() { awk -v t="$1" -v n="$2" '$1 == t { print $(n + 1); exit }' "$3"; }

expect_eq() { # name got want
    if [ -n "$2" ] && [ "$2" = "$3" ]; then
        printf '    ok    %-26s %s\n' "$1" "$2"
    else
        printf '    FAIL  %-26s got %s want %s\n' "$1" "${2:-<none>}" "${3:-<none>}"
        bad=1
    fi
}

expect_ne() { # name a b
    if [ -n "$2" ] && [ -n "$3" ] && [ "$2" != "$3" ]; then
        printf '    ok    %-26s %s -> %s\n' "$1" "$2" "$3"
    else
        printf '    FAIL  %-26s %s -> %s\n' "$1" "${2:-<none>}" "${3:-<none>}"
        bad=1
    fi
}

# one_frontend NAME IMAGE "EMU ARGS" SETUP BREAK REG [MEM]
#   SETUP  gdb commands before connecting (a `file`, or an architecture)
#   BREAK  a breakpoint location gdb accepts after `break`, or empty
#   REG    a general register to write, without the `$`
#   MEM    the word expected at the pc before the step, for an image gdb
#          has no file for; otherwise the file is asked
one_frontend() {
    local mode
    for mode in $modes; do
        one_frontend_in "$mode" "$@"
    done
}

one_frontend_in() {
    local mode=$1 name=$2 image=$3 args=$4 setup=$5 brk=$6 reg=$7
    local mem_want=${8:-}
    local log="$TMP/$name.$mode.gdb.log" emulog="$TMP/$name.$mode.emu.log"

    [ "$mode" = jit ] && args="$args --jit"

    case ",$have," in
    *,"$name",*) ;;
    *) echo "  $name: not in this build -- skipped"; return ;;
    esac
    if [ ! -f "$image" ]; then
        echo "  $name: no image at ${image#"$ROOT"/} -- skipped"
        return
    fi
    ran=$((ran + 1))
    bad=0

    # A port may be somebody else's, another of these for one: then the next.
    local emu_pid
    for _ in 1 2 3 4 5; do
        port=$((port + 1))
        # shellcheck disable=SC2086
        "$EMU" $args --gdb "$port" "$image" >"$emulog" 2>&1 &
        emu_pid=$!
        for _ in $(seq 100); do
            grep -Eq "waiting for a connection|stub failed to start" \
                "$emulog" 2>/dev/null && break
            sleep 0.1
        done
        grep -q "stub failed to start" "$emulog" || break
        kill "$emu_pid" 2>/dev/null
        wait "$emu_pid" 2>/dev/null
    done

    {
        echo "set pagination off"
        echo "set confirm off"
        printf '%s\n' "$setup"
        echo "target remote :$port"
        echo 'printf "ATTACH_PC %x\n", $pc'
        if [ -n "$brk" ]; then
            echo "break *$brk"
            echo "continue"
            echo "printf \"AT_BREAK %x %x\\n\", \$pc, $brk"
        fi
        echo "maint print remote-registers"
        echo "set \$saved = \$$reg"
        echo "set \$$reg = 0x12345678"
        echo "maint flush register-cache"
        echo "printf \"REG_READBACK %x\\n\", \$$reg"
        echo "set \$$reg = \$saved"
        if [ "$name" = ppc ]; then
            # gdb's own ev3, made from r3 and the SPE feature's ev3h:
            # written whole, its halves must land where gdb reads them.
            echo 'printf "EV_SIZE %d\n", sizeof($ev3)'
            echo 'set $sev = $ev3.uint64'
            echo 'set $ev3.uint64 = 0x1122334455667788'
            echo "maint flush register-cache"
            echo 'printf "EV_SPLIT %x %x\n", $r3, $ev3.v2_int32[0]'
            echo 'set $ev3.uint64 = $sev'
            # An SPR, which is past the end of the `g` packet: written and
            # read back by its name. Not by `printf`: a register that gdb
            # does not know is a variable of its own, which reads back too.
            echo 'set $dear = 0x1234ABCD'
            echo "maint flush register-cache"
            echo "info registers dear"
            echo 'set $dear = 0'
            echo "maint flush register-cache"
            echo "info registers spr"
        fi
        echo 'set $before = $pc'
        echo 'x/2i $pc'
        echo 'set $next = $_'
        echo "set debug remote 1"
        echo "stepi"
        echo "set debug remote 0"
        echo 'printf "STEP %x %x %x\n", $before, $pc, $next'
        if [ -n "$brk" ]; then
            echo 'x/3i $pc'
            echo 'set $ahead = $_'
            echo 'break *$ahead'
            echo "continue"
            echo 'printf "AHEAD %x %x\n", $pc, $ahead'
        fi
        echo 'set trust-readonly-sections off'
        echo 'printf "MEM_TARGET %x\n", *(unsigned int *)$before'
        echo 'set trust-readonly-sections on'
        echo 'printf "MEM_FILE %x\n", *(unsigned int *)$before'
        echo "detach"
    } >"$TMP/$name.cmd"

    timeout 60 "$GDB" -batch -nx -x "$TMP/$name.cmd" >"$log" 2>&1
    # Detaching resumes the guest; let it finish, then make sure.
    for _ in $(seq 100); do
        kill -0 "$emu_pid" 2>/dev/null || break
        sleep 0.1
    done
    kill "$emu_pid" 2>/dev/null
    wait "$emu_pid" 2>/dev/null

    echo "  $name, $mode: $(grep -m1 '^emu: ' "$emulog" | sed 's/^emu: //')"
    if [ -n "$brk" ]; then
        expect_eq "pc at breakpoint" "$(field AT_BREAK 1 "$log")" \
                  "$(field AT_BREAK 2 "$log")"
    fi
    # gdb's remote number for pc, and the one the stop reply used.
    local pc_rmt sent
    pc_rmt=$(awk '$1 == "pc" && $7 ~ /^[0-9]+$/ { print $7; exit }' "$log")
    sent=$(grep -o 'Packet received: T[0-9a-f][0-9a-f][0-9a-f]*:' "$log" |
           head -n 1 | sed 's/.*T..\([0-9a-f]*\):/\1/')
    [ -n "$sent" ] && sent=$((16#$sent))
    expect_eq "stop reply names pc" "$sent" "$pc_rmt"
    expect_eq "\$$reg written" "$(field REG_READBACK 1 "$log")" "12345678"
    if [ "$name" = ppc ]; then
        expect_eq "\$ev3 is 64 bits" "$(field EV_SIZE 1 "$log")" "8"
        expect_eq "\$ev3 low is r3" "$(field EV_SPLIT 1 "$log")" "55667788"
        expect_eq "\$ev3 high is ev3h" "$(field EV_SPLIT 2 "$log")" "11223344"
        # a value has its 0x: `maint print` has a row of each name too
        expect_eq "\$dear written" \
                  "$(awk '$1 == "dear" && $2 ~ /^0x/ { print $2; exit }' "$log")" \
                  "0x1234abcd"
        expect_eq "info registers spr" \
                  "$(grep -c '^\(srr[01]\|ivor[0-9]*\|mas[0-9]\|svr\)  *0x' "$log")" "29"
    fi
    expect_ne "stepi moves the pc" "$(field STEP 1 "$log")" \
              "$(field STEP 2 "$log")"
    if [ -n "$brk" ]; then
        # At a breakpoint gdb chose, so a prologue: no branch, and the
        # next instruction is the one after. The flat G4MH image steps
        # from its reset vector, which is a jump.
        expect_eq "stepi is one instruction" "$(field STEP 2 "$log")" \
                  "$(field STEP 3 "$log")"
        expect_eq "breakpoint ahead hit" "$(field AHEAD 1 "$log")" \
                  "$(field AHEAD 2 "$log")"
    fi
    if [ -n "$mem_want" ]; then
        expect_eq "memory at the pc" "$(field MEM_TARGET 1 "$log")" \
                  "$mem_want"
    else
        expect_eq "memory at the pc" "$(field MEM_TARGET 1 "$log")" \
                  "$(field MEM_FILE 1 "$log")"
    fi
    if [ "$bad" -ne 0 ]; then
        failed=$((failed + 1))
        echo "    gdb said:"
        grep -vE '^(ATTACH_PC|AT_BREAK|AHEAD|LAST_|REG_|STEP|MEM_|EV_)' "$log" |
            head -n 12 | sed 's/^/      /'
        echo "    the runner said:"
        grep -vE '^\s*$' "$emulog" | head -n 8 | sed 's/^/      /'
    fi
}

echo "gdb-check: $($GDB --version | head -n 1) against ${EMU#"$ROOT"/}"

one_frontend rv32 "$BUILD/guest/hello.elf" "" \
    "file $BUILD/guest/hello.elf" main a3
one_frontend armv7m "$BUILD/guest/armv7m-alu.elf" "" \
    "file $BUILD/guest/armv7m-alu.elf" main r3
one_frontend armv6m "$BUILD/guest/armv6m-alu.elf" "--frontend armv6m" \
    "file $BUILD/guest/armv6m-alu.elf" main r3
one_frontend armv8m "$BUILD/guest/armv8m-alu.elf" "--frontend armv8m" \
    "file $BUILD/guest/armv8m-alu.elf" main r3
one_frontend armv8m-tz "$BUILD/guest/armv8m-alu.elf" "--frontend armv8m-tz" \
    "file $BUILD/guest/armv8m-alu.elf" main r3
one_frontend armv81m "$BUILD/guest/armv81m-alu.elf" "--frontend armv81m" \
    "file $BUILD/guest/armv81m-alu.elf" main r3
one_frontend armv81m-tz "$BUILD/guest/armv81m-alu.elf" "--frontend armv81m-tz" \
    "file $BUILD/guest/armv81m-alu.elf" main r3
one_frontend ppc "$BUILD/guest/ppc-alu.elf" "" \
    "file $BUILD/guest/ppc-alu.elf" main r3

one_frontend m68k "$BUILD/guest/m68k-sys.elf" "" \
    "file $BUILD/guest/m68k-sys.elf" main d3

# G4MH: a flat image, so no symbols, no breakpoint by name and no file
# for gdb to read. The step starts at the reset pc, which is where the
# image is loaded, so the word there is the image's first: read here,
# little-endian as the guest is (od reads in host order; the check is
# only run on little-endian hosts, which is every host this builds on).
G4_IMG="$ROOT/tests/guest/g4mh/guest.bin"
G4_WORD=$(od -An -tx4 -N4 "$G4_IMG" 2>/dev/null | tr -d ' ' | sed 's/^0*//')
one_frontend g4mh "$G4_IMG" "--frontend g4mh" \
    "set architecture v850:rh850" "" r6 "$G4_WORD"

if [ "$ran" -eq 0 ]; then
    echo "gdb-check: nothing to run"
    exit 77
fi
echo "gdb-check: $((ran - failed)) of $ran sessions passed"
[ "$failed" -eq 0 ]
