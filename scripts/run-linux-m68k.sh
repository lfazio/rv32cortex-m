#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# run-linux-m68k.sh - Linux on the emulated Amiga 4000 with a 68040.
#
#   scripts/run-linux-m68k.sh [emu-binary]
#
# Builds, in $LINUX_WORK/m68k: a first process (boot/initramfs/init-m68k.c),
# the kernel round it, a ROM that starts a kernel from the hard disk
# (boot/amiga) and that hard disk; then runs them. No Kickstart is needed,
# and there is no device tree: docs/linux.md says what there is instead.
#
# LINUX_WORK        where all of it goes; build/linux
# LINUX_SRC         a kernel's sources, used for this one alone since it is
#                   built in place. By default $LINUX_WORK/linux-m68k, made
#                   out of $LINUX_WORK/linux, run-linux.sh's, by a git
#                   worktree of the same commit
# LINUX_ROOT        an ext4 image to put in a second partition and start
#                   from, in place of the first process here
# LINUX_BOOTARGS    the kernel's command line
# LINUX_RAM         bytes of memory: 2 MB of chip memory and then what the
#                   board has, 16 MB at the most, which is the default
# LINUX_JIT=0       interprets
# LINUX_MAXINSN     when to stop
# LINUX_EMU_ARGS    more options for the runner
#
# Needs a compiler for the m68k: gcc-m68k-linux-gnu, or
# scripts/fetch-m68k-tools.sh, which wants no root.

set -eu

ROOT=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd)
EMU=${1:-$ROOT/build/host/emu-host}
WORK=${LINUX_WORK:-$ROOT/build/linux}
SRC=${LINUX_SRC:-$WORK/linux-m68k}
OUT=$WORK/m68k
LOG=$OUT/kbuild.log
CROSS=m68k-linux-gnu-

command -v "${CROSS}gcc" >/dev/null 2>&1 ||
    PATH=$ROOT/build/m68k-tools/bin:$PATH
command -v "${CROSS}gcc" >/dev/null 2>&1 || {
    echo "error: no ${CROSS}gcc: apt install gcc-m68k-linux-gnu, or" >&2
    echo "       scripts/fetch-m68k-tools.sh" >&2
    exit 1
}
[ -x "$EMU" ] || {
    echo "error: no emulator at $EMU" >&2
    exit 1
}
if [ -n "${LINUX_ROOT:-}" ] && [ ! -f "$LINUX_ROOT" ]; then
    echo "error: no root file system at $LINUX_ROOT" >&2
    exit 1
fi
if [ ! -d "$SRC" ]; then
    [ -e "$WORK/linux/.git" ] || {
        echo "error: no kernel source at $SRC, nor one at $WORK/linux to" >&2
        echo "       make it from; set LINUX_SRC, or clone one there" >&2
        exit 1
    }
    echo "==> $SRC, of the same commit as $WORK/linux"
    git -C "$WORK/linux" worktree add --detach "$SRC" HEAD >/dev/null 2>&1
fi
mkdir -p "$OUT"
echo "runner: $(ls -la "$EMU" | tr -s ' ' | cut -d' ' -f6-)"

# A program, a ROM: what neither has is a library.
BARE="-m68040 -nostdlib -Wall -Wextra -ffreestanding -fno-builtin
      -fno-stack-protector -fno-strict-aliasing -fno-common -fno-pie -no-pie
      -fno-tree-loop-distribute-patterns -Wl,--build-id=none
      -Wl,--no-warn-rwx-segments"

echo "==> init, the ROM"
# shellcheck disable=SC2086 # many options
"${CROSS}gcc" $BARE -static -s -Os -o "$OUT/init" \
    "$ROOT/boot/initramfs/init-m68k.c"
# shellcheck disable=SC2086
"${CROSS}gcc" $BARE -msoft-float -O2 -g --param=min-pagesize=0 \
    -Wa,--register-prefix-optional -T "$ROOT/boot/amiga/rom.ld" \
    "$ROOT/boot/amiga/rom.S" "$ROOT/boot/amiga/loadlinux.c" -o "$OUT/rom.elf"
"${CROSS}objcopy" -O binary --gap-fill 0xff --pad-to 0x1000000 \
    "$OUT/rom.elf" "$OUT/linux.rom"

cat >"$OUT/initramfs.list" <<EOF
dir /dev 0755 0 0
dir /proc 0755 0 0
nod /dev/console 0600 0 0 c 5 1
nod /dev/tty1 0600 0 0 c 4 1
nod /dev/fb0 0600 0 0 c 29 0
nod /dev/sda1 0600 0 0 b 8 1
file /init $OUT/init 0755 0 0
EOF

# ---------------------------------------------------------------------
# the kernel
# ---------------------------------------------------------------------
#
# amiga_defconfig, without its modules, which are most of it: there is nowhere
# to load one from, and a kernel that has them built in, which is what turning
# MODULES off alone does, is 15 MB for a machine of 16. What it leaves to them
# and this machine has is put back.
#
echo "==> kernel"
make_kernel() {
    make -C "$SRC" ARCH=m68k CROSS_COMPILE="$CROSS" -j"$(nproc)" "$@" \
        </dev/null >>"$LOG" 2>&1 || {
        echo "error: make $* failed; see $LOG" >&2
        exit 1
    }
}
: >"$LOG"
if [ ! -f "$SRC/.config" ]; then
    make_kernel amiga_defconfig
    sed -i '/=m$/d' "$SRC/.config"
fi
grep -q '^CONFIG_AMIGA=y' "$SRC/.config" || {
    echo "error: $SRC/.config is not an Amiga's: remove it" >&2
    exit 1
}
BUILTIN=$OUT/initramfs.list
[ -z "${LINUX_ROOT:-}" ] || BUILTIN= # which would win over root=
"$SRC/scripts/config" --file "$SRC/.config" \
    --disable MODULES --enable MOUSE_AMIGA --enable INPUT_EVDEV \
    --enable INPUT_MOUSEDEV --enable DEVTMPFS --enable DEVTMPFS_MOUNT \
    --enable LOGO --disable NETFILTER --disable SOUND --disable WIRELESS \
    --set-str INITRAMFS_SOURCE "$BUILTIN"
make_kernel olddefconfig
make_kernel vmlinux
"${CROSS}objcopy" -S "$SRC/vmlinux" "$OUT/vmlinux"
echo "kernel: $OUT/vmlinux ($(wc -c <"$OUT/vmlinux") bytes," \
     "$(date -r "$OUT/vmlinux" '+%F %T'))"

# ---------------------------------------------------------------------
# the disk, and the run
# ---------------------------------------------------------------------
#
# The serial port is the runner's console and the last `console=`, which is
# /dev/console's; tty0 is the screen, whose mode is one a 4000 shows on the
# monitor it was sold with.
#
ARGS="console=tty0 console=ttyS0,115200 video=amifb:pal-lace"
[ -z "${LINUX_ROOT:-}" ] || ARGS="$ARGS root=/dev/sda2 rw rootwait"
ARGS=${LINUX_BOOTARGS:-$ARGS}
python3 "$ROOT/boot/amiga/mkdisk.py" "$OUT/disk.img" "$OUT/vmlinux" "$ARGS" \
    ${LINUX_ROOT:+"$LINUX_ROOT"}

JITARG=--jit
[ "${LINUX_JIT:-1}" != "0" ] || JITARG=
# shellcheck disable=SC2086 # several options in each
exec "$EMU" --frontend amiga $JITARG --machine model=4000/040 \
    --ram "${LINUX_RAM:-0x1200000}" --disk "$OUT/disk.img" \
    --max-insn "${LINUX_MAXINSN:-0}" ${LINUX_EMU_ARGS:-} "$OUT/linux.rom"
