#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# Build and run a 32-bit Linux kernel on the emulator, under OpenSBI.
#
# What this proves that run-opensbi.sh does not
# ---------------------------------------------
# OpenSBI exercises M-mode: the CLINT, PMP, medeleg/mideleg and an
# NS16550. It stops where a payload would start. Linux is the payload,
# and it exercises the half nothing else here reaches -- **Sv32**, the
# S-mode trap path, and the virtio devices behind the APLIC. A kernel
# that reaches userspace has walked page tables for every access it has
# made since early boot.
#
# The pieces, and why each is where it is
# ---------------------------------------
#   boot/rv32-emu.dts        the machine. OpenSBI and Linux both read
#                            their world out of this, so it is the one
#                            description and the emulator must agree
#                            with it -- see the warning below about
#                            devices.
#   boot/initramfs/init.c    userspace. -nostdlib, because there is no
#                            rv32 libc in this toolchain.
#   boot/initramfs.list      the cpio manifest, generated here.
#
# **The device nodes are why there is a manifest.** Pointing
# CONFIG_INITRAMFS_SOURCE at a *directory* archives what is in it, and a
# device node cannot be created without root -- so /dev/console was
# simply absent, the kernel said "unable to open an initial console",
# and everything userspace printed went to a file descriptor that was
# never opened. It ran correctly and proved nothing. gen_init_cpio
# writes the node as a cpio record instead, which needs no privilege.
#
# **Every virtio node in the device tree needs a device behind it.**
# Nothing checks that the two agree, and the failure is not a driver
# quietly finding nothing: virtio_mmio_probe reads the magic, the bus
# refuses an unmapped address, and the kernel takes a load access fault
# and panics inside driver_attach. That is why this script passes
# --disk, --net and --virtio-console -- one per node.
#
#   scripts/run-linux.sh [emu-binary]
#
# LINUX_DISPLAY=1 gives the machine a screen, a keyboard and a mouse --
# boot/rv32-emu-display.dtsi -- and makes them the kernel's console beside
# the serial line: a -DEMU_SDL=ON runner shows it in a window.
# LINUX_CPUS=N gives it N processors, `--cores N` of a runner whose
# RV32_HART_COUNT is that or more: the tree's one, N times.
# LINUX_EMU_ARGS is more options for the runner.
#
# Needs gcc-riscv64-linux-gnu (the bare-metal riscv64-unknown-elf- one
# will not do for OpenSBI: its linker cannot make PIEs), dtc and cpio.

set -eu

ROOT=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd)
EMU=${1:-$ROOT/build/host/emu-host}
WORK=${LINUX_WORK:-$ROOT/build/linux}
SRC=${LINUX_SRC:-$WORK/linux}
OPENSBI_SRC=${OPENSBI_SRC:-$ROOT/build/opensbi/opensbi}
CROSS=riscv64-linux-gnu-

# How long to let it run. A kernel reaches userspace in about 1.5e9
# instructions interpreted; the default is generous rather than tight,
# because the failure this guards against is an emulator that never
# stops, not one that is slightly slow.
MAXINSN=${LINUX_MAXINSN:-20000000000}

# The backend. `LINUX_JIT=0` interprets, which is what to do when a boot
# misbehaves and the question is whether the translator is why.
JITARG=
[ "${LINUX_JIT:-1}" = "0" ] || JITARG=--jit

if [ ! -x "$EMU" ]; then
    echo "error: no emulator at $EMU" >&2
    echo "       cmake -B build/host && cmake --build build/host" >&2
    exit 1
fi

#
# ls -la the runner before believing a result: this script defaults to a
# path no other workflow rebuilds, which is how a whole session's
# figures once came from a three-day-old binary -- and how the kernel
# below came to be run with an init binary six hours newer than the
# image it was supposedly inside.
#
echo "runner: $(ls -la "$EMU" | tr -s ' ' | cut -d' ' -f6-)"

for t in "${CROSS}gcc" dtc cpio; do
    command -v "$t" >/dev/null 2>&1 || {
        echo "error: $t not found" >&2
        case "$t" in
        "${CROSS}gcc")
            echo "       sudo apt install gcc-riscv64-linux-gnu" >&2 ;;
        esac
        exit 1
    }
done

[ -d "$SRC" ] || {
    echo "error: no kernel source at $SRC" >&2
    echo "       set LINUX_SRC, or clone one there" >&2
    exit 1
}
[ -d "$OPENSBI_SRC" ] || {
    echo "error: no OpenSBI at $OPENSBI_SRC; run scripts/run-opensbi.sh first" >&2
    exit 1
}

#
# The root filesystem is checked *here*, with the other prerequisites,
# and not beside the run it is needed for.
#
# Everything below this rebuilds init, the kernel and OpenSBI: minutes of
# work. A missing file discovered afterwards is a prerequisite failure
# reported at the end of the work it should have prevented -- and the
# build output scrolls it off the screen, so what the user sees is a
# five-minute wait ending in a boot that never happens.
#
# Only a scratch image is ever created. A *root* filesystem is not
# something this build can produce, and inventing an empty one boots to
# "Waiting for root device" for ever, which reads as an emulator fault
# rather than as a missing file.
#
if [ -n "${LINUX_DISK+set}" ] && [ -z "$LINUX_DISK" ]; then
    echo "error: LINUX_DISK is set but empty." >&2
    echo "       The linux-shell target needs a root filesystem:" >&2
    echo "         cmake -B build/host -DEMU_LINUX_ROOTFS=/path/rootfs.ext4" >&2
    exit 1
fi
if [ -n "${LINUX_DISK:-}" ] && [ ! -f "$LINUX_DISK" ]; then
    echo "error: no root filesystem at $LINUX_DISK" >&2
    echo "       Build one with Yocto (poky scarthgap):" >&2
    echo "         MACHINE=qemuriscv32 bitbake core-image-minimal" >&2
    echo "       and point EMU_LINUX_ROOTFS at the .ext4 it produces." >&2
    exit 1
fi

mkdir -p "$WORK"

# ---------------------------------------------------------------------
# userspace
# ---------------------------------------------------------------------
#
# **The Linux-targeting compiler, not the bare-metal one.** Both can
# generate rv32 code and init is -nostdlib either way, so the bare-metal
# riscv64-unknown-elf- looks equivalent -- and is not. Its default
# linker script is for bare metal: it packs .rodata, .data and .bss into
# one segment, which strip then refuses to rewrite and which the kernel
# loads into a process that immediately takes SIGSEGV. The kernel
# reports that as `exitcode=0x0000000b` from a panic about killing init,
# with no other clue.
#
# riscv64-linux-gnu- ships no rv32 runtime, which is why this is
# -nostdlib, but its linker script is the one that produces a loadable
# Linux binary.
#
echo "==> init"
"${CROSS}gcc" -march=rv32ima -mabi=ilp32 -static -nostdlib -s \
    -Os -ffreestanding -fno-stack-protector \
    -o "$WORK/init" "$ROOT/boot/initramfs/init.c"

# ---------------------------------------------------------------------
# benchmarks, if asked for
# ---------------------------------------------------------------------
#
# LINUX_BENCH=coremark puts CoreMark in the initramfs as /bench/coremark,
# and init runs it as a process after its checks and before it powers
# off -- so the run ends with its figures, in U-mode under Sv32 with the
# kernel's tick, where the bare-metal guest has the machine to itself.
#
# Built with the bare-metal guest's -march (RV_GUEST_MARCH's default in
# tests/guest/CMakeLists.txt) and its port, so the two figures differ by
# the operating system and not by the compiler. LINUX_BENCH_ITERATIONS
# sets the count; CoreMark wants at least ten seconds for a valid run,
# and the guest's clock is the wall clock.
#
BENCH_MANIFEST=""
case " ${LINUX_BENCH:-} " in
*" coremark "*)
    CM=${COREMARK_DIR:-$ROOT/build/host/coremark-src}
    if [ ! -f "$CM/core_main.c" ]; then
        echo "error: no CoreMark at $CM; set COREMARK_DIR, or configure a" >&2
        echo "       host build, which fetches it." >&2
        exit 1
    fi
    BENCH_MARCH=${LINUX_BENCH_MARCH:-rv32imafc_zicsr_zifencei_zicbom_zicboz_zba_zbb_zbc_zbs_zacas}
    echo "==> coremark (${LINUX_BENCH_ITERATIONS:-3000} iterations, $BENCH_MARCH)"
    "${CROSS}gcc" -march="$BENCH_MARCH" -mabi=ilp32 -static -nostdlib -s \
        -O2 -ffreestanding -fno-builtin -fno-stack-protector \
        -fno-tree-loop-distribute-patterns \
        -Wno-unused-parameter -Wno-sign-compare -Wno-implicit-fallthrough \
        -I "$CM" -I "$ROOT/tests/guest/coremark" \
        -DCOREMARK_LINUX -DPERFORMANCE_RUN=1 \
        -DITERATIONS="${LINUX_BENCH_ITERATIONS:-3000}" \
        -o "$WORK/coremark" \
        "$CM/core_main.c" "$CM/core_list_join.c" "$CM/core_matrix.c" \
        "$CM/core_state.c" "$CM/core_util.c" \
        "$ROOT/tests/guest/coremark/core_portme.c"
    BENCH_MANIFEST="dir /bench 0755 0 0
file /bench/coremark $WORK/coremark 0755 0 0"
    ;;
esac

# ---------------------------------------------------------------------
# the initramfs manifest
# ---------------------------------------------------------------------
#
# Generated rather than committed, because the `file` lines carry
# absolute paths. See the note at the top about why the device nodes
# cannot come from a directory.
#
cat >"$WORK/initramfs.list" <<EOF
dir /dev 0755 0 0
nod /dev/console 0600 0 0 c 5 1
nod /dev/null 0666 0 0 c 1 3
nod /dev/tty 0666 0 0 c 5 0
nod /dev/ttyS0 0600 0 0 c 4 64
nod /dev/kmsg 0600 0 0 c 1 11
file /init $WORK/init 0755 0 0
$BENCH_MANIFEST
EOF

# ---------------------------------------------------------------------
# the kernel
# ---------------------------------------------------------------------
echo "==> kernel"
#
# **A fresh tree starts from rv32_defconfig.** olddefconfig with no
# .config takes the architecture's default, and RISC-V's is 64-bit: a
# fresh clone built an rv64 kernel, which this core cannot run, and it
# hung after OpenSBI without printing a line for 20e9 instructions. The
# tree that had always booted had been given a 32-bit .config by hand,
# once, and nothing said so. A 64-bit .config is refused, not rebuilt.
#
if [ ! -f "$SRC/.config" ]; then
    echo "    no .config: rv32_defconfig"
    make -C "$SRC" ARCH=riscv CROSS_COMPILE="$CROSS" rv32_defconfig \
        >"$WORK/kbuild.log" 2>&1 ||
        { echo "error: rv32_defconfig failed; see $WORK/kbuild.log" >&2; exit 1; }
fi
if grep -q '^CONFIG_64BIT=y' "$SRC/.config"; then
    echo "error: $SRC/.config is a 64-bit kernel, which RV32 cannot run;" >&2
    echo "       remove it (a fresh one is rv32_defconfig) or make rv32_defconfig" >&2
    exit 1
fi
make -C "$SRC" ARCH=riscv CROSS_COMPILE="$CROSS" \
    -j"$(nproc)" olddefconfig >>"$WORK/kbuild.log" 2>&1 ||
    { echo "error: kernel configure failed; see $WORK/kbuild.log" >&2; exit 1; }

#
# The manifest has to be in .config as well as on the command line: the
# kernel records it, and a stale value there silently rebuilds the old
# initramfs -- which is exactly the failure this script exists to stop.
#
#
# LINUX_INITRAMFS=0 builds a kernel with *no* built-in initramfs, which
# is what booting a real distribution needs.
#
# **A built-in initramfs containing /init wins over `root=`.** The
# kernel unpacks it, finds /init and runs it, and never looks at the
# root device -- so pointing root= at a filesystem while the initramfs
# is still compiled in boots the initramfs and ignores the disk. There
# is no warning; the rootfs simply does not appear.
#
if [ "${LINUX_INITRAMFS:-1}" = "0" ]; then
    "$SRC/scripts/config" --file "$SRC/.config" \
        --set-str CONFIG_INITRAMFS_SOURCE ""
else
    "$SRC/scripts/config" --file "$SRC/.config" \
        --set-str CONFIG_INITRAMFS_SOURCE "$WORK/initramfs.list"
fi

#
# Zbb, and this is a *test* rather than a speed setting.
#
# `olddefconfig` leaves CONFIG_RISCV_ISA_ZBB unset, so the kernel never
# patches its Zbb string routines in and the extension goes unexercised
# however the device tree describes the core. Enabled, the alternatives
# mechanism can rewrite strlen, strcmp and memchr at boot, and those run
# constantly -- the only thing in this tree that would drive the Zbb
# lowerings in both backends from a real program rather than from an
# architecture test.
#
# **It is evidence now, and for a while it was not.** With this on, the
# DT declaring zbb and the kernel carrying 1227 Zbb instructions, the
# guest boots to userspace and exits cleanly -- which is consistent with
# the alternatives patching, and equally with nothing being patched at
# all, because a boot that never executes one cannot fail on it. What
# tells them apart is a count of Zbb instructions *executed*, and a
# -DEMU_PAIR_STATS=ON runner prints one: **331,550 in one boot**, with
# 36,225 cbo.zero and 3,270 clmul beside them.
#
# Run that count under --jit, not interpreted. It counts the
# instructions the interpreter executes, and the translator declines
# all of Zbb but rori -- so under the JIT that is every one of them,
# and the boot takes twenty seconds instead of most of an hour.
#
# LINUX_ZBB=0 turns it off, which is the bisection the paragraph above
# would otherwise only describe: a kernel that boots without it and not
# with it accuses the bit-manipulation path directly.
#
if [ "${LINUX_ZBB:-1}" = "0" ]; then
    "$SRC/scripts/config" --file "$SRC/.config" --disable CONFIG_RISCV_ISA_ZBB
else
    "$SRC/scripts/config" --file "$SRC/.config" --enable CONFIG_RISCV_ISA_ZBB
fi

#
# The display's driver, and evdev, through which a process has the keyboard
# and the mouse. On whether or not there is a display to find: a kernel is a
# kernel, and without a node in the tree this is a driver nothing binds to.
#
"$SRC/scripts/config" --file "$SRC/.config" \
    --enable CONFIG_FB --enable CONFIG_FB_SIMPLE \
    --enable CONFIG_FRAMEBUFFER_CONSOLE --enable CONFIG_LOGO \
    --enable CONFIG_INPUT_EVDEV

#
# And settle what those edits made new: an initramfs source brings
# INITRAMFS_ROOT_UID and _GID with it, and the build's own syncconfig
# *asks* for a NEW symbol -- on a fresh tree it waited at the prompt
# for an hour. The tree that had always worked had answered it once, by
# hand. No stdin either, so a prompt fails rather than waits.
#
make -C "$SRC" ARCH=riscv CROSS_COMPILE="$CROSS" olddefconfig \
    </dev/null >>"$WORK/kbuild.log" 2>&1 ||
    { echo "error: kernel configure failed; see $WORK/kbuild.log" >&2; exit 1; }
# Image, and not everything: with no target the build goes on to every
# module of rv32_defconfig, graphics cards and tuners, which nothing here
# loads and which take several times as long as the kernel.
make -C "$SRC" ARCH=riscv CROSS_COMPILE="$CROSS" -j"$(nproc)" Image \
    </dev/null >>"$WORK/kbuild.log" 2>&1 ||
    { echo "error: kernel build failed; see $WORK/kbuild.log" >&2; exit 1; }

IMAGE=$SRC/arch/riscv/boot/Image
echo "kernel: $IMAGE ($(wc -c <"$IMAGE") bytes, $(date -r "$IMAGE" '+%F %T'))"

# ---------------------------------------------------------------------
# OpenSBI, with the kernel as its payload
# ---------------------------------------------------------------------
echo "==> opensbi"
make -C "$OPENSBI_SRC" -j"$(nproc)" PLATFORM=generic \
    CROSS_COMPILE="$CROSS" \
    PLATFORM_RISCV_XLEN=32 \
    PLATFORM_RISCV_ISA=rv32imafdc_zicsr_zifencei \
    PLATFORM_RISCV_ABI=ilp32d \
    FW_TEXT_START=0x80000000 \
    FW_PAYLOAD_PATH="$IMAGE" >"$WORK/sbi.log" 2>&1 ||
    { echo "error: OpenSBI build failed; see $WORK/sbi.log" >&2; exit 1; }

FW=$OPENSBI_SRC/build/platform/generic/firmware/fw_payload.bin
DTB=$WORK/rv32-emu.dtb

#
# The kernel command line lives in the device tree's chosen/bootargs,
# because that is where a kernel reads it from -- so overriding it means
# rewriting the tree, not passing another option to the emulator.
#
# LINUX_BOOTARGS is what makes one script serve two very different
# guests: the initramfs above, which needs no root device, and a real
# distribution on virtio-blk, which needs `root=/dev/vda`.
#
# **The last `console=` is /dev/console's**, and the others get the kernel's
# lines alone. tty0 goes in front, so that init is still read and answered on
# the serial line, which is where whoever runs this script is; a distribution
# puts a login on the screen's terminal besides.
#
DISPLAY_ARGS=
BOOTARGS=${LINUX_BOOTARGS:-earlycon=sbi console=ttyS0}
if [ "${LINUX_DISPLAY:-0}" != "0" ]; then
    DISPLAY_ARGS="--fb 1024x768x32@60 --virtio-input"
    BOOTARGS="console=tty0 $BOOTARGS"
fi
sed -e "s|bootargs = \"[^\"]*\";|bootargs = \"$BOOTARGS\";|" \
    "$ROOT/boot/rv32-emu.dts" > "$WORK/rv32-emu.dts"
if [ -n "$DISPLAY_ARGS" ]; then
    cat "$ROOT/boot/rv32-emu-display.dtsi" >> "$WORK/rv32-emu.dts"
fi

#
# More processors: cpu@0 again for each, with its number, and each one's
# lines after the first's in the CLINT and in the APLIC, whose place in that
# list is the number of its delivery control.
#
CPUS=${LINUX_CPUS:-1}
if [ "$CPUS" -gt 1 ]; then
    awk -v n="$CPUS" '
        /^        cpu@0 \{/ { inside = 1 }
        inside { cpu = cpu $0 "\n" }
        /interrupts-extended/ {
            m = split($0, w, /[<>]/)
            for (k = 1; k < n; k++) {
                one = w[2]
                gsub(/cpu0_intc/, "cpu" k "_intc", one)
                w[2 "all"] = w[2 "all"] " " one
            }
            $0 = w[1] "<" w[2] w[2 "all"] ">" w[3]
            delete w
        }
        { print }
        inside && /^        \};/ {
            inside = 0
            for (k = 1; k < n; k++) {
                one = cpu
                sub(/cpu@0/, "cpu@" k, one)
                sub(/reg = <0>/, "reg = <" k ">", one)
                sub(/cpu0_intc/, "cpu" k "_intc", one)
                printf "\n%s", one
            }
        }' "$WORK/rv32-emu.dts" > "$WORK/rv32-emu-smp.dts"
    mv "$WORK/rv32-emu-smp.dts" "$WORK/rv32-emu.dts"
fi
echo "bootargs: $BOOTARGS"
echo "processors: $CPUS"
dtc -I dts -O dtb -o "$DTB" "$WORK/rv32-emu.dts" 2>"$WORK/dtc.log" ||
    { echo "error: the device tree does not compile; see $WORK/dtc.log" >&2; exit 1; }

echo "payload: $FW ($(wc -c <"$FW") bytes)"
echo

# ---------------------------------------------------------------------
# run
# ---------------------------------------------------------------------
#
# A disk image, so the third virtio node has something behind it and so
# vda exists. Created if absent; never overwritten, because a guest that
# wrote to it should find what it wrote.
#
DISK=${LINUX_DISK:-$WORK/disk.img}
[ -f "$DISK" ] || dd if=/dev/zero of="$DISK" bs=1M count=16 2>/dev/null

if [ -n "${LINUX_BOOTARGS:-}" ]; then
    case "$LINUX_BOOTARGS" in
    *root=/dev/vda*)
        echo
        echo "Booting to a login prompt. Measured at 48 s of wall time,"
        echo "translated; udev is about 11 s of it. (It was over 15 minutes"
        echo "until the JIT stopped flushing on every FP-state flip and"
        echo "virtio-blk started answering GET_ID -- see docs/linux.md.)"
        echo
        echo "  login: root   (no password)"
        echo "  Ctrl-C ends the emulator; it does not reach the guest."
        echo
        ;;
    esac
fi

#
# --supervisor is not optional and fails silently without: the APLIC
# raises MEIP by default, which is right for every bare-metal guest here
# and invisible to a kernel running in S-mode under OpenSBI. Without it
# every virtio driver waits for ever on a queue that already completed.
#
# 256 MiB, matching the device tree's memory node. The keyboard and the
# mouse come after the console whatever the order here: virtio_attach's.
# shellcheck disable=SC2086 # several options in each
exec "$EMU" --ram 0x10000000 --load 0x80000000 --dtb "$DTB" \
     --supervisor $JITARG --cores "$CPUS" \
     --disk "$DISK" --net loop --virtio-console \
     $DISPLAY_ARGS ${LINUX_EMU_ARGS:-} \
     --max-insn "$MAXINSN" "$FW"
