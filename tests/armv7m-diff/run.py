#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""run.py - the ARMv7-M frontend against a real Cortex-M7, ARMv8-M's
against a Cortex-M33 (--board rp2350) and ARMv8.1-M's against a Cortex-M55
(--board n6), whose vector unit's cases are `--suite mve` (mve.py).

Generates cases, builds them twice -- an emulator guest and native
Nucleo-F746ZG firmware -- runs both, and compares what each printed.
The board is the reference: a line that differs is the emulator's to
explain.

    tests/armv7m-diff/run.py --seed 1 --count 2000 [--classes dpimm,ldst]
    tests/armv7m-diff/run.py --no-board ...     # build and run the emulator only
    tests/armv7m-diff/run.py --reuse ...        # compare the last outputs again
    tests/armv7m-diff/run.py --rerun ...        # the emulator again, the
                                                # board's answers as stored
    tests/armv7m-diff/run.py --self ...         # no board: the JIT against
                                                # the interpreter
    tests/armv7m-diff/run.py --suite raw --count 0 --regs 300 --from x.elf
                                                # sp and pc in register fields
    tests/armv7m-diff/run.py --suite raw --count 0 --resume \
        --from-fuzz build/fuzz/corpus/armv7m-jit  # a fuzzer's encodings,
                                                # past any case the board
                                                # does not survive

`--rerun` is what makes the board's answers a regression suite: once a
directory holds `emu.bin` and `board.out`, any later emulator -- or the
same one under `--emu-args=--jit` -- is checked against the silicon
without the silicon being attached.

`--pack` keeps such a directory in one file, and `--answers` unpacks one
and does `--rerun` with it. The committed ones are in answers/, asked by
ctest `armv7m-board-*` on both backends:

    tests/armv7m-diff/run.py --suite sys --out DIR --port ... --probe ...
    tests/armv7m-diff/run.py --suite sys --out DIR --pack answers/sys.tar.xz
    tests/armv7m-diff/run.py --suite sys --answers answers/sys.tar.xz \
        --emu EMU --emu-args=--jit

The system suite's last test locks the core up, after DIFF-END: run.py
waits for LOCKUP-BEGIN and reads DHCSR, CFSR, HFSR and FPCCR through
the probe, with no reset, into a `t lazy-lockup` line -- the emulator's
from its state dump. `--define NAME` builds both sides with a macro:
SYS_LOCKUP_PLAIN, _MPU, _NMI, _HOLE and _HFRDY choose other lockups
(sys.c says which).

Needs arm-none-eabi-gcc, probe-rs and pyserial on the host, and the
board's ST-LINK virtual COM port (USART3, 460800 baud).
"""

import argparse
import io
import os
import re
import subprocess
import sys
import tarfile
import time
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
GUEST = os.path.join(ROOT, "tests", "guest", "armv7m")

CFLAGS = ["-mthumb", "-mfloat-abi=soft", "-O1", "-g",
          "-ffreestanding", "-nostdlib", "-fno-builtin", "-fno-common",
          "-Wall", "-Wextra", "-I", HERE]


class Board:
    """Which processor is asked, and which of the emulator's answers."""

    def __init__(self, cpu, frontend, ram, srcs, ld, emu_ld="emu.ld",
                 cflags=(), asm_cpu=None, tz=None, etm=None, two=False):
        self.cpu = cpu              # -mcpu= for both builds
        self.asm_cpu = asm_cpu      # ...and the cases', where it is another
        self.frontend = frontend    # the emulator's --frontend
        self.ram = ram              # ...and its --ram: what the part has
        self.srcs = srcs
        self.ld = ld
        self.emu_ld = emu_ld        # and the emulator's image's
        self.cflags = list(cflags)
        self.tz = tz                # --suite tz's part of it
        self.etm = etm              # --suite etm's, where the part has no SWO
        self.two = two              # a second core, which --suite mp asks


class Tz:
    """What the Security Extension's suite is on a board: the frontend that
    answers it, where its RAM is and where the probe writes that, and what
    is the board's own of the image."""

    def __init__(self, frontend, srcs, ram=0x20000000, load=0, defines=(),
                 more=(), part=None, debug=()):
        self.frontend = frontend
        self.srcs = srcs
        self.more = list(more)      # questions only it is asked
        self.part = part            # the emulator's --part
        self.debug = list(debug)    # what tz_dbg.c needs there
        self.ram = ram
        self.load = load            # from an address to where it is loaded
        self.defines = ["TZ_RAM=0x%xu" % ram] + list(defines)


class Kept:
    """What etm.c is on a part that takes its own trace into its memory (pin.h): where
    that is written, the image's linker script, and where there is no memory. It runs in
    the Secure state, which may have a name of its own for the RAM."""

    def __init__(self, src, ld, hole, ram):
        self.src = src
        self.ld = ld
        self.hole = "-DHOLE=0x%xu" % hole
        self.flags = ["-DDIFF_SECURE", "-DDIFF_PIN"]
        self.ram = ram


BOARDS = {
    # The board's 320 KiB behind the ITCM's 16. The runner's default is
    # 1 MiB, where the accesses past the end that sys.c makes are RAM.
    "f746": Board("cortex-m7", "armv7m", 0x54000,
                  ["board_start.S", "board_con.c"], "board.ld"),
    # An RP2350's Cortex-M33 in its Non-secure state (rp2350_start.S).
    # All 520 KiB of its RAM, and no TCM below it; the harness's data has
    # one address in both images.
    "rp2350": Board("cortex-m33", "armv8m", 0x82000,
                    ["rp2350_start.S", "rp2350_con.c"], "rp2350.ld",
                    "rp2350_emu.ld", ["-fdata-sections"],
                    tz=Tz("armv8m-tz", ["rp2350_con.c"],
                          defines=["TZ_IDAU"], more=["tz_idau.c"],
                          part="rp2350", debug=["TZ_HOLD=0x20040000u"]),
                    etm=Kept("rp2350_pin.c", "rp2350.ld", 0x21000000, 0x20000000),
                    two=True),
    # The STM32N6's Cortex-M55, Non-secure as well (n6_start.S). RAM is
    # its DTCM: 128 KiB, and nothing after it. The harness is an M33's
    # code: GCC makes an M55's loops with DLS and LE, which are under test
    # and which a case leaves FPSCR.LTPSIZE unfit for.
    "n6": Board("cortex-m33", "armv81m", 0x20000,
                ["n6_start.S", "n6_con.c"], "n6.ld", "n6_emu.ld",
                ["-fdata-sections", "-DDIFF_LTPSIZE", "-DDIFF_MPU",
                 "-DDIFF_V81M"],
                "cortex-m55",
                # In AXISRAM2 and not in the DTCM: n6_tz.S.
                tz=Tz("armv81m-tz", ["n6_tz.S", "n6_con.c"], 0x24100000,
                      0x10000000, ["TZ_V81M", "HOLE=0x24500000u"],
                      ["tz_v81.c"]),
                etm=Kept("n6_pin.c", "n6_s.ld", 0x24500000, 0x30000000)),
}
BOARD = BOARDS["f746"]

FIELDS = (["r%d" % i for i in range(13)] + ["apsr", "mem"] +
          ["s%d" % i for i in range(32)] + ["fpscr", "cfsr", "fault-pc"] +
          ["vpr", "lr", "eci"])


# --define: macros for both builds, the emulator's and the board's.
DEFINES = []

# --not: tests of the system suite that are not to be compared.
NOT_ASKED = []


def sh(cmd, **kw):
    r = subprocess.run(cmd, **kw)
    if r.returncode != 0:
        sys.exit("failed: %s" % " ".join(cmd))
    return r


def build_tz(out, target, suite):
    """The Security Extension's suite: one image for both but for the
    console, linked at the part's RAM (tz.ld)."""
    elf = os.path.join(out, target + ".elf")
    tz = BOARD.tz
    objs = []
    debug = suite == "tzdbg"
    for src in (["tz.S", "tz.c", "tz_ns.c"] +
                (["tz_dbg.c"] if debug else
                 ["tz_state.c", "tz_exc.c", "tz_corners.c"] + tz.more) +
                (["emu_con.c"] if target == "emu" else tz.srcs)):
        objs.append(os.path.join(out, src.replace(".", "_") + ".o"))
        sh(["arm-none-eabi-gcc", "-mcpu=" + BOARD.cpu] + CFLAGS +
           ["-fno-jump-tables", "-fno-tree-loop-distribute-patterns"] +
           ["-D" + d for d in tz.defines + DEFINES + (["TZ_DEBUG"] + tz.debug if debug else [])] +
           ["-Wa,-I" + HERE, "-c", os.path.join(HERE, src), "-o", objs[-1]])
    sh(["arm-none-eabi-gcc", "-mcpu=" + BOARD.cpu, "-mthumb", "-nostdlib",
        "-Wl,--no-warn-rwx-segments", "-Wl,--build-id=none",
        "-Wl,--defsym=TZ_RAM=0x%x" % tz.ram,
        "-Wl,--defsym=TZ_LOAD=0x%x" % (tz.load if target != "emu" else 0),
        "-T", os.path.join(HERE, "tz.ld")] + objs + ["-o", elf])
    sh(["arm-none-eabi-objcopy", "-O", "binary", elf, elf[:-4] + ".bin"])
    return elf


def build(out, target, suite="cases"):
    if suite in ("tz", "tzdbg"):
        return build_tz(out, target, suite)
    elf = os.path.join(out, target + ".elf")
    if target == "emu":
        srcs = [os.path.join(GUEST, "start.S"), os.path.join(HERE, "emu_con.c"),
                "-T", os.path.join(HERE, BOARD.emu_ld)]
    else:
        srcs = ([os.path.join(HERE, s) for s in BOARD.srcs] +
                ["-T", os.path.join(HERE, BOARD.ld)])
    if suite == "swo" and BOARD.etm:
        body = [os.path.join(HERE, s) for s in ("swo8.c", "swo8.S", "swo.S")]
    elif suite in ("sys", "swo", "etm", "dbg"):
        body = [os.path.join(HERE, suite + ".c"), os.path.join(HERE, suite + ".S")]
    elif suite in ("mp", "reset"):
        body = [os.path.join(HERE, suite + ".c")]
    elif suite == "pmu":
        sh([sys.executable, os.path.join(HERE, "pmugen.py"),
            os.path.join(out, "pmu_words.inc")])
        obj = os.path.join(out, "pmu.o")
        sh(["arm-none-eabi-gcc", "-march=armv8.1-m.main+mve.fp+fp.dp", "-mthumb",
            "-mfloat-abi=softfp", "-mcmse", "-c", os.path.join(HERE, "pmu.S"),
            "-o", obj])
        body = ["-I", out, os.path.join(HERE, "pmu.c"), obj]
    else:
        body = [os.path.join(HERE, "harness.c"), os.path.join(out, "cases.S")]
        if BOARD.asm_cpu:
            obj = os.path.join(out, "cases.o")
            sh(["arm-none-eabi-gcc", "-mcpu=" + BOARD.asm_cpu, "-mthumb",
                "-mfloat-abi=soft", "-I", HERE, "-c", body[1], "-o", obj])
            body[1] = obj
    flags = (["-mcpu=" + BOARD.cpu] + CFLAGS + BOARD.cflags +
             ["-D" + d for d in DEFINES])
    if suite in PINS and BOARD.etm:
        flags.append(BOARD.etm.hole)
    if suite in PINS and BOARD.etm and target != "emu":
        srcs = ([os.path.join(HERE, s) for s in BOARD.srcs + [BOARD.etm.src]] +
                ["-T", os.path.join(HERE, BOARD.etm.ld)])
        flags += BOARD.etm.flags
    if suite == "mp" and target != "emu":
        flags.append("-DDIFF_SECURE")
    if target == "emu":
        flags += ["-D" + d for d in NO_PROBE]
    if suite == "dbg" and target != "emu":
        flags.append("-DDIFF_BOARD")
    if suite in MONITOR and target != "emu":
        flags.append("-DDIFF_MONITOR")
    if suite in ("sys", "swo", "etm", "reset", "pmu", "dbg"):
        # sys.c moves values through s0 itself; floats still travel in core
        # registers, so nothing else about the build changes.
        flags[flags.index("-mfloat-abi=soft")] = "-mfloat-abi=softfp"
        flags.append("-mfpu=fpv5-sp-d16")
    sh(["arm-none-eabi-gcc"] + flags + srcs + body + ["-o", elf])
    sh(["arm-none-eabi-objcopy", "-O", "binary", elf, elf[:-4] + ".bin"])
    return elf


# --behind-gate: tz_gate.S in front of the harness, and where it goes.
GATE = False
GATE_AT = 0x080FF000


def behind_gate(out):
    """emu.bin and tz_gate.S as one ELF, whose entry is the gate: the
    harness is then the Non-secure half of a program for `armv8m-tz`."""
    obj, elf = os.path.join(out, "gate.o"), os.path.join(out, "gated.elf")
    sh(["arm-none-eabi-gcc", "-mcpu=cortex-m33", "-mthumb", "-nostdlib",
        "-Wl,--section-start=.secure=0x%x" % GATE_AT,
        "-Wl,--defsym=__secure_end=0x%x" % (GATE_AT + 0x1000),
        "-Wl,--defsym=__ram_end=0x%x" % (0x20000000 + BOARD.ram),
        "-Wl,--build-id=none", "-Wl,--no-warn-rwx-segments", "-e", "Secure_Start",
        os.path.join(HERE, "tz_gate.S"), "-o", obj])
    gate = os.path.join(out, "gate.bin")
    sh(["arm-none-eabi-objcopy", "-O", "binary", "-j", ".secure", obj, gate])
    import struct
    nm = subprocess.run(["arm-none-eabi-nm", obj], stdout=subprocess.PIPE,
                        universal_newlines=True).stdout
    entry = [int(l.split()[0], 16) for l in nm.splitlines()
             if l.endswith(" Secure_Start")][0]
    parts = [(0x08000000, open(os.path.join(out, "emu.bin"), "rb").read()),
             (GATE_AT, open(gate, "rb").read())]
    at = 52 + 32 * len(parts)
    head = struct.pack("<16sHHIIIIIHHHHHH", b"\x7fELF\x01\x01\x01", 2, 40, 1,
                       entry | 1, 52, 0, 0x05000000, 52, 32, len(parts), 40, 0,
                       0)
    body = b""
    for addr, data in parts:
        data += b"\0" * (-len(data) % 4)
        head += struct.pack("<8I", 1, at + len(body), addr, addr, len(data),
                            len(data), 5, 4)
        body += data
    with open(elf, "wb") as f:
        f.write(head + body)
    return elf


def run_emu(out, emu, extra=()):
    # A flat binary carries no architecture, so a runner built with more
    # than one frontend would run it as its default -- RV32 -- and every
    # case would "differ". Name the frontend.
    # --dump: the state a lockup leaves is read from it (emu_lockup).
    r = subprocess.run([emu, "--frontend", BOARD.frontend,
                        "--max-insn", "400000000",
                        "--ram", hex(BOARD.ram), "--dump"] + list(extra) +
                       [behind_gate(out) if GATE else
                        os.path.join(out, "emu.bin")],
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    text = r.stdout.decode("latin1")
    with open(os.path.join(out, "emu.out"), "w") as f:
        f.write(text)
    return text


# The suites whose answers come by the SWO as well, each with the module of its
# name to read them, and whether the TPIU's formatter is on.
PINS = {"swo": 0, "etm": 1}

# Those that ask an ARMv8-M about DebugMonitor, which the harness's state is then given.
MONITOR = ("sys", "dbg", "tzdbg")

# The turns that they wait to believe that no debugger is there (DBG-WAIT), where none can
# be. Not tz_dbg.c's: it logs addresses, and the constant's length would move them.
NO_PROBE = ["DBG_QUIET=0x20u"]

# Those that print a line a question and not one a case.
LINES = ("sys", "tz", "tzdbg", "mp", "reset", "pmu", "dbg") + tuple(PINS)


def whole(a, text):
    """What the emulator printed, and what a suite has from elsewhere."""
    if a.suite == "sys":
        text += emu_lockup(text)
    if a.suite in PINS:
        with open(os.path.join(a.out, "emu.swo"), "rb") as f:
            raw = f.read()
        text += "\n" + pin_lines(a.suite, raw, text)
    if a.suite == "swo" and a.frontend in ("armv8m", "armv81m"):
        # A frame's loads have the pc of EXC_RETURN, in which a core of one state has
        # no stack of the Secure one's, where the part was asked.
        text = re.sub(r"=ffffff([ab])8\b",
                      lambda m: "=ffffff%x8" % (int(m.group(1), 16) | 4), text)
    if a.suite == "etm" and BOARD.etm:
        # The runner has its screen at 0x30000000, so there its RAM is not; what is
        # not ours or a gate has the other state's name on the part too (etm8.h).
        text = re.sub(r"\b2000(?!58|6|7)([0-9a-f]{4})\b",
                      r"%04x\1" % (BOARD.etm.ram >> 16), text)
        text = lengthened(text)
    return text


def lengthened(text):
    """An address is said whole where its upper half is not the last one's, and those of
    the part's two states are not where the emulator's are."""
    pool = int(re.search(r"^t code (\w+)", text, re.M).group(1), 16) - 0x400
    out = []
    for line in text.splitlines():
        last = None
        words = line.split(" ") if line.startswith("t etm-") else [line]
        for i, w in enumerate(words):
            m = "=" in w and re.match(
                r"(exc[^:]*:)?(?:(short7|short15)|long|long/ctx\w+|match\d)="
                r"(\+[0-9a-f]+|[0-9a-f]{8})$", w)
            if not m:
                continue
            at = m.group(3)
            at = pool + int(at, 16) if at[0] == "+" else int(at, 16)
            if m.group(2) and last is not None and (at ^ last) >> 16:
                words[i] = "%slong=%s" % (m.group(1) or "", m.group(3))
            last = at
        out.append(" ".join(words))
    return "\n".join(out) + "\n"


def pin_lines(suite, raw, text):
    """A line a question of etm.c's, or of swo.c's; and of swo8.c's, which come in frames."""
    if suite == "etm":
        return etm_lines(raw, text)
    import swo

    return swo.lines(swo.unframed(raw) if BOARD.etm else raw)


def etm_lines(raw, text):
    """etm.py's, whose addresses are from etm.c's `pool`, as the image says it; and of
    a core that has something to commit, or none."""
    import etm

    code = re.search(r"^t code (\w+)", text, re.M)
    if not code:
        sys.exit("etm.c did not say where its code is")
    return etm.lines(raw, int(code.group(1), 16) - 0x400,
                     commits=BOARD.cpu == "cortex-m7")


def ask_emu(a, extra):
    if a.suite in PINS:
        pin = os.path.join(a.out, "emu.swo")
        if os.path.exists(pin):
            os.remove(pin)      # not the run before's, if there is none
        extra = list(extra) + ["--swo", pin]
    return whole(a, run_emu(a.out, a.emu, extra))


# DHCSR, CFSR, HFSR, FPCCR: what the lazy save's lockup leaves, read
# with the core locked up -- attached without a reset, which would clear
# them. S_LOCKUP is DHCSR bit 19.
LOCKUP_REGS = (0xE000EDF0, 0xE000ED28, 0xE000ED2C, 0xE000EF34)


def probe_read(probe, addr):
    cmd = ["probe-rs", "read", "--chip", "STM32F746ZGTx"]
    if probe:
        cmd += ["--probe", probe]
    out = subprocess.run(cmd + ["b32", "0x%x" % addr, "1"],
                         stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                         universal_newlines=True).stdout
    for line in out.splitlines():
        f = line.replace(":", " ").split()
        if len(f) >= 2 and f[0].lower().endswith("%x" % addr):
            return int(f[1], 16)
    return None


def lockup_line(lockup, cfsr, hfsr, fpccr):
    return "t lazy-lockup %d %08x %08x %08x\n" % (lockup, cfsr, hfsr, fpccr)


def board_lockup(probe):
    v = [probe_read(probe, a) for a in LOCKUP_REGS]
    if None in v:
        return "t lazy-lockup (the probe read nothing)\n"
    return lockup_line((v[0] >> 19) & 1, v[1], v[2], v[3])


def emu_lockup(text):
    """The same line from the emulator's state dump, once it got there."""
    import re

    if "LOCKUP-BEGIN" not in text:
        return ""
    m = re.search(r"cfsr ([0-9a-f]{8})  hfsr ([0-9a-f]{8})", text)
    f = re.search(r"fpccr ([0-9a-f]{8})", text)
    if not m or not f:
        return "t lazy-lockup (no state dump)\n"
    return lockup_line(1 if "  LOCKUP" in text else 0, int(m.group(1), 16),
                       int(m.group(2), 16), int(f.group(1), 16))


def board_run_module():
    """scripts/board-run.py, whose Rp2350 is an OpenOCD and a console."""
    import importlib.util

    spec = importlib.util.spec_from_file_location(
        "board_run", os.path.join(ROOT, "scripts", "board-run.py"))
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m


def run_rp2350(out, probe, timeout, cut=False, hold=False):
    """The harness loaded into the RP2350's SRAM and started there: its
    flash is neither read nor written, and a reset brings back whatever
    program it holds -- which is how this leaves the board."""
    def rescue():           # DAUTHCTRL, as run_n6 has it
        sh([os.path.join(ROOT, "scripts", "rp2350-openocd.sh")] +
           (["--probe", probe] if probe else []) + ["rescue"],
           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    br = board_run_module()
    elf = os.path.abspath(os.path.join(out, "board.elf"))
    if cut:
        rescue()            # one that was broken off has left it
    b = br.Rp2350(out, probe, elf)
    if not b.start(flash=False):
        why = b.why()
        b.close()       # or it keeps the probe from the next run
        sys.exit("the RP2350 did not start:\n" + why)
    buf = b""
    t0 = last = time.time()
    # A case prints a line, so silence is the end: a case that took the
    # stack or the vectors with it leaves nothing to print the next.
    there = True
    while time.time() - t0 < timeout and time.time() - last < 5.0:
        got = b.read(65536)
        if got:
            buf += got
            last = time.time()
        if there and LET_GO in buf:
            b.cmd(NO_DEBUGGER)
            if hold:    # it may not look: tz_dbg.c has the Secure state closed
                b.cmd("rtt stop")
                time.sleep(4.0)
                b.cmd("rtt start")
                last = time.time()
            there = False
        if b"DIFF-END" in buf:
            t1 = time.time()
            while time.time() - t1 < 0.2:
                buf += b.read(65536)
            break
    else:
        # Nothing more came: say where the core is, and what a Secure
        # fault left (rp2350_start.S).
        b.cmd("halt")
        print("the board stopped printing:")
        print(b.cmd("reg pc") + b.cmd("reg xPSR") + b.cmd("reg sp"))
        print(b.cmd("mdw 0x%x 6" % b.symbol("secure_why")))
        print(b.cmd("mdw 0xe002ed28 5"))
    b.cmd("reset halt")
    b.cmd("resume")
    b.close()
    if cut:
        rescue()
    text = buf.decode("latin1").replace("\r", "")
    with open(os.path.join(out, "board.out"), "w") as f:
        f.write(text)
    return text


def n6_tools():
    """ST's gdbserver, its programmer's directory and a gdb: what the N6
    firmware's `flash` target finds (src/platform/stm32n6/CMakeLists.txt),
    or as EMU_ST_GDBSERVER, EMU_ST_TOOLS and EMU_GDB say."""
    import glob
    import shutil

    p = "/opt/st/stm32cubeide_*/plugins/*"
    pick = lambda g: (sorted(glob.glob(p + g)) or [""])[-1]
    return [os.environ.get("EMU_ST_GDBSERVER") or
            pick("stlink-gdb-server*/tools/bin/ST-LINK_gdbserver"),
            os.environ.get("EMU_ST_TOOLS") or
            pick("externaltools.cubeprogrammer.linux64*/tools/bin"),
            os.environ.get("EMU_GDB") or shutil.which("gdb-multiarch") or
            shutil.which("arm-none-eabi-gdb") or ""]


def st_openocd(board, serial):
    """ST's OpenOCD, from its IDE, with one of its boards: the command."""
    import glob

    ide = os.environ.get("CUBEIDE") or sorted(
        glob.glob("/opt/st/stm32cubeide_*"))[-1]
    ocd = sorted(glob.glob(ide + "/plugins/*externaltools.openocd."
                           "linux64*/tools/bin/openocd"))[-1]
    st = sorted(glob.glob(ide + "/plugins/*mcu.debug.openocd_*/"
                          "resources/openocd/st_scripts"))[-1]
    return ([ocd, "-s", st, "-c", "source [find interface/stlink-dap.cfg]",
             "-c", "transport select dapdirect_swd"] +
            (["-c", "adapter serial " + serial] if serial else []) +
            ["-c", "source [find target/%s.cfg]" %
             {"f746": "stm32f7x", "n6": "stm32n6x"}[board]])


# What dbg.c prints once it waits for the probe to leave it alone, and what a
# probe writes for that: DHCSR, its key and no C_DEBUGEN. probe-rs puts the bit
# back as it goes; the N6's gdbserver has taken it away by itself.
LET_GO = b"DBG-WAIT"
NO_DEBUGGER = "poll off; mww 0xE000EDF0 0xA05F0000"


def let_go(probe):
    sh(st_openocd("f746", (probe or "").split(":")[-1]) +
       ["-c", "gdb_port disabled", "-c", "telnet_port disabled", "-c",
        "tcl_port disabled", "-c", "init; %s; shutdown" % NO_DEBUGGER],
       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def run_n6(out, port, probe, timeout, cut=False):
    """The harness loaded into the N6's AXISRAM and started there, as its
    firmware is. The console is read from before the load: the core runs
    from the moment gdb detaches."""
    import serial

    elf = os.path.join(out, "board.elf")
    tools = n6_tools()
    # The reset pin first. A case that reads the external memories' windows
    # stops the bus for good, their clocks being off, and after one the
    # reset n6-load.sh asks of the core does nothing: every run then printed
    # nothing, behind a load that said it had worked.
    def again(how):
        subprocess.run([os.path.join(tools[1], "STM32_Programmer_CLI"), "-q", "-c",
                        "port=SWD"] +
                       (["sn=" + probe.split(":")[-1]] if probe else []) + how,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    again(["mode=POWERDOWN"] if cut else ["mode=UR", "reset=HWrst"])
    ser = serial.Serial(port, 921600, timeout=0.05)
    ser.reset_input_buffer()
    load = subprocess.Popen(
        [os.path.join(ROOT, "scripts", "n6-load.sh")] + tools +
        [elf] + ([probe.split(":")[-1]] if probe else []),
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    buf = b""
    t0 = last = time.time()
    while time.time() - t0 < timeout:
        got = ser.read(65536)
        if got:
            buf += got
            last = time.time()
        if b"DIFF-END" in buf:
            time.sleep(0.1)
            buf += ser.read(65536)
            break
        if load.poll() is None:
            last = time.time()
        elif load.returncode != 0:
            sys.exit("the N6 did not load:\n" +
                     load.stdout.read().decode("latin1"))
        elif time.time() - last > 5.0:
            print("the board stopped printing")
            break
    load.wait()
    ser.close()
    if cut:
        # DAUTHCTRL outlives every reset, and shuts a debugger out of the Secure
        # state, which is the one that an image is loaded in.
        again(["mode=POWERDOWN"])
    # What came before the harness is the last program's.
    at = max(buf.rfind(b"DIFF-BEGIN"), buf.rfind(b"SYS-BEGIN"))
    text = buf[max(at, 0):].decode("latin1").replace("\r", "")
    with open(os.path.join(out, "board.out"), "w") as f:
        f.write(text)
    return text


def run_board(out, port, baud, probe, timeout, lockup=False, cut=False, hold=False):
    if BOARD is BOARDS["rp2350"]:
        return run_rp2350(out, probe, timeout, cut, hold)
    if BOARD is BOARDS["n6"]:
        return run_n6(out, port, probe, timeout, cut)
    import serial  # pyserial; only the board run needs it

    elf = os.path.join(out, "board.elf")
    chip = ["--chip", "STM32F746ZGTx", "--connect-under-reset"]
    if probe:
        chip += ["--probe", probe]
    ser = serial.Serial(port, baud, timeout=0.2)
    ser.reset_input_buffer()
    # The flash and the reset are retried: attaching to a part that never
    # idles races it, and a failed flash leaves the *previous* firmware
    # running, which would be compared as though it were this one.
    for attempt in range(3):
        if subprocess.run(["probe-rs", "download"] + chip + [elf]).returncode == 0:
            break
        time.sleep(1)
    else:
        sys.exit("probe-rs could not flash the board")
    ser.reset_input_buffer()
    subprocess.run(["probe-rs", "reset"] + chip)
    buf = b""
    t0 = time.time()
    there = True
    while time.time() - t0 < timeout:
        buf += ser.read(65536)
        if there and LET_GO in buf:
            let_go(probe)
            there = False
        if b"DIFF-END" in buf:
            buf += ser.read(4096)
            break
    if lockup and b"DIFF-END" in buf:
        # The last test locks the core up after DIFF-END; give it the
        # time to say it is about to, then ask the core.
        t1 = time.time()
        while b"LOCKUP-BEGIN" not in buf and time.time() - t1 < 3.0:
            buf += ser.read(4096)
        time.sleep(0.5)
        buf += ser.read(4096)
    ser.close()
    text = buf.decode("latin1").replace("\r", "")
    if lockup and "LOCKUP-BEGIN" in text:
        text += board_lockup(probe)
    with open(os.path.join(out, "board.out"), "w") as f:
        f.write(text)
    return text


def run_swo(out, port, baud, probe, timeout, suite):
    """swo.c or etm.c on the F746, by OpenOCD, which has the ST-LINK read the pin: the
    console's lines, and swo.py's or etm.py's of the pin's bytes."""
    import serial

    pin = os.path.join(out, "board.swo")
    if os.path.exists(pin):
        os.remove(pin)
    ser = serial.Serial(port, baud, timeout=0.2)
    ser.reset_input_buffer()
    ocd = subprocess.Popen(
        ["openocd", "-c", "source [find interface/stlink.cfg]", "-c",
         "transport select hla_swd"] +
        (["-c", "adapter serial " + probe.split(":")[-1]] if probe else []) +
        ["-c", "source [find target/stm32f7x.cfg]", "-c",
         "reset_config srst_only srst_nogate connect_assert_srst", "-c",
         "init; reset halt; program %s verify; reset halt" %
         os.path.join(out, "board.elf"), "-c",
         "stm32f7x.tpiu configure -protocol uart -traceclk 16000000 "
         "-pin-freq 2000000 -formatter %d -output %s; stm32f7x.tpiu enable; "
         "resume" % (PINS[suite], pin)],
        stdout=open(os.path.join(out, "openocd.log"), "w"), stderr=subprocess.STDOUT)
    buf, t0 = b"", time.time()
    try:
        while time.time() - t0 < timeout and b"DIFF-END" not in buf:
            buf += ser.read(65536)
            if ocd.poll() is not None:
                sys.exit("openocd ended: see %s/openocd.log" % out)
        time.sleep(1.0)
    finally:
        ocd.terminate()
        ocd.wait()
        ser.close()
    text = buf.decode("latin1").replace("\r", "")
    text = (text[text.rfind("DIFF-BEGIN"):] +
            __import__(suite).lines(open(pin, "rb").read()))
    with open(os.path.join(out, "board.out"), "w") as f:
        f.write(text)
    return text


def kept(suite, out, text):
    """etm.c's or swo8.c's answers from a part that printed its trace: the words as a
    file, as a probe would have written the pin's bytes, and the lines in their place."""
    words = "".join(l[4:] for l in text.splitlines() if l.startswith("PIN "))
    raw = b"".join(bytes.fromhex(words[i:i + 8])[::-1]
                   for i in range(0, len(words), 8))
    if not raw:
        sys.exit("the board gave no trace: " +
                 "; ".join(l for l in text.splitlines()
                           if not l.startswith(("t ", "PIN", "DIFF")))[:200])
    with open(os.path.join(out, "board.swo"), "wb") as f:
        f.write(raw)
    text = "".join(l + "\n" for l in text.splitlines()
                   if not l.startswith("PIN"))
    text += pin_lines(suite, raw, text)
    with open(os.path.join(out, "board.out"), "w") as f:
        f.write(text)
    return text


# What --rerun needs, and what a fixture holds: the image the board ran as
# the emulator loads it, what the board answered, and the cases' text.
PACKED = ("emu.bin", "board.out", "cases.txt")


def pack(out, path):
    """The answers in `out`, as one file that is the same for the same
    answers: no dates and no owner."""
    with tarfile.open(path, "w:xz", preset=9) as tar:
        for name in PACKED:
            src = os.path.join(out, name)
            if not os.path.exists(src):
                if name == "cases.txt":
                    continue    # the system suite has none
                sys.exit("--pack: no %s in %s" % (name, out))
            data = open(src, "rb").read()
            if name == "board.out" and b"DIFF-END" not in data:
                sys.exit("--pack: the board did not finish")
            info = tarfile.TarInfo(name)
            info.size = len(data)
            tar.addfile(info, io.BytesIO(data))
    print("%s: %d bytes" % (path, os.path.getsize(path)))


def unpack(path, out):
    with tarfile.open(path, "r:xz") as tar:
        for name in PACKED:
            try:
                data = tar.extractfile(name).read()
            except KeyError:
                continue
            with open(os.path.join(out, name), "wb") as f:
                f.write(data)


def parse(text):
    cases, extra = {}, []
    for line in text.splitlines():
        if line.startswith("c "):
            f = line.split()
            cases[int(f[1], 16)] = f[2:]
        elif line.startswith(("DIFF-FAULT", "DIFF-BEGIN", "DIFF-END")):
            extra.append(line)
    return cases, extra


# What the emulator says otherwise than the F746, on purpose: its answer, and why.
# Anything else than this answer is a difference like any other.
PERMITTED = {
    "slept": ("00000000", "WFI ends at once here, and nothing is slept"),
    "swo-126": ("0-for-2147483648", "nor a sample taken asleep"),
    "swo-130": ("stim0.1=9", "with TXENA off the part keeps the DWT's packets "
                "for when it is on again, those it has room for"),
}


# A trace the emulator makes otherwise, line by line: tests/armv7m-diff/etm-permitted.txt,
# "frontend line why crc", the crc32 of what the emulator says. An answer of its that is not
# that one any more is a difference again. --permit adds those for which etm_why finds a
# reason; one of another reason is added by hand, once it has been read.
ETM_PERMITTED = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                             "etm-permitted.txt")
PERMIT = False
ETM_WHY = {
    "sync": "a synchronization where the part's trace port asks for one",
    "later": "an exception the part takes some instructions later",
    "past": "the same past a branch, or behind another exception",
    "end": "the last of a trace, lost with the unit switched off",
    "pair": "two instructions done at once, and what stops or starts between them",
}


def etm_why(emu, brd):
    """Which of ETM_WHY makes one of the other, or None: and no more than that."""
    ATOMS = re.compile(r"[EN]+$")

    def plain(t, again=False):
        """Without what a synchronization in the middle repeats, the atoms on each side
        of it run together; `again`: nor the address said once more behind it."""
        out, seen = [], False
        for x in t:
            if x == "async" and out:
                seen = again or "once"
            elif seen is True and x.startswith("long/ctx"):
                seen = "once"
            elif seen and x.startswith("info="):
                pass
            elif seen and out and ATOMS.match(x) and ATOMS.match(out[-1]):
                out[-1] += x
            else:
                out.append(x)
        return out

    def path(t, leave):
        return [x for x in t if not ATOMS.match(x) and not x.startswith(leave)]

    def where(x):
        """An address, by its lower half: it is +low or whole."""
        return int(re.sub(r".*=\+?", "", x)[-4:], 16)

    def atoms(t):
        return sum(len(x) for x in t if ATOMS.match(x))

    def parts(t):
        """The trace, and what is said behind it of a longer one: the synchronizations
        after the first, the timestamps and counts there are, and the results."""
        i = t.index(";") if ";" in t else len(t)
        rest, again = " ".join(t[i + 1:]), []
        m = re.match(r"again (.*?)(, |$)", rest)
        if m:
            again, rest = m.group(1).split(), rest[m.end():]
        got = "".join(re.sub(".*=", "", x) for x in again if x.startswith("cond="))
        m = re.search(r"results ([FP.]*)", rest)
        if m:
            got += m.group(1)
            rest = rest[:m.start(1)] + rest[m.end(1):]
        return ([x for x in t[:i] if x != "cond-flush"], rest,
                sorted(got.replace(".", "")))

    e, b = parts(emu), parts(brd)
    if e[1:] != b[1:]:
        return None
    said = plain(b[0], True)
    e, b = plain(e[0]), plain(b[0])
    form = re.compile(r"^(exc\w+(/\d)?:)?(short|long|match)\w*(/ctx\w*)?")
    if e in (b, said) or ("async" in brd[1:] and
                          [form.sub(r"\1", q) for q in e] ==
                          [form.sub(r"\1", q) for q in b]):
        return "sync"
    if e == b + ["discard"]:
        return "end"
    # The same path, with an exception's return address, and where it goes back to,
    # further on: what was behind it has been done, a branch or two among it.
    x, y = ([form.sub(r"\1", q) for q in path(t, "ctx=")] for t in (e, b))
    if len(x) == len(y) and x != y:
        for i, (p, q) in enumerate(zip(x, y)):
            if p == q:
                continue
            if not (p.startswith("exc") or i and x[i - 1] == "ret"):
                break
            if re.sub("=.*", "", p) != re.sub("=.*", "", q) or \
               not 0 < where(q) - where(p) <= 16:
                break
        else:
            return "later"
    # The same path, but for where a window opens and closes and an event is said.
    def windows(t):
        t = path(t, "event=")
        return [q for i, q in enumerate(t)
                if q != "on" and not (i and t[i - 1] == "on")]

    if windows(e) == windows(b) and abs(atoms(e) - atoms(b)) <= 2:
        return "pair"
    return None


def etm_permitted(core):
    d = {}
    if os.path.exists(ETM_PERMITTED):
        with open(ETM_PERMITTED) as f:
            for l in f:
                w = l.split()
                if w and w[0] == core:
                    d[w[1]] = (w[2], w[3])
    return d


def crc(words):
    return "%08x" % zlib.crc32(" ".join(words).encode())


def compare_sys(emu_text, board_text):
    """The system suite: one line per test, compared by name -- and by
    which of that name it is: a table asked in a loop prints one each."""
    def lines(t):
        d, seen = {}, {}
        for l in t.splitlines():
            if l.startswith("t "):
                f = l.split()
                n = seen[f[1]] = seen.get(f[1], 0) + 1
                d[f[1] if n == 1 else "%s#%d" % (f[1], n)] = f[2:]
        return d
    emu, brd = lines(emu_text), lines(board_text)
    for l in board_text.splitlines():
        if l.startswith("DIFF-FAULT"):
            print("board: " + l)
    bad = 0
    left = [n for n in brd if any(n.split("#")[0] == x for x in NOT_ASKED)]
    if len(set(n.split("#")[0] for n in left)) != len(NOT_ASKED):
        sys.exit("--not: no such test")
    for name in left:
        print("not compared: %s" % name)
        del brd[name]
    may = etm_permitted(BOARD.frontend) if "etm-1" in brd else {}
    why = {}
    if PERMIT and "etm-1" in brd:
        with open(ETM_PERMITTED, "a") as f:
            for name in brd:
                w = emu.get(name) != brd[name] and name not in may and \
                    etm_why(emu.get(name, []), brd[name])
                if w:
                    may[name] = (w, crc(emu[name]))
                    f.write("%s %s %s %s\n" % ((BOARD.frontend, name) + may[name]))
    for name in brd:
        if emu.get(name) != brd[name] and name in may and \
           may[name][1] == crc(emu.get(name, [])):
            why[may[name][0]] = why.get(may[name][0], 0) + 1
            continue
        if name in PERMITTED and emu.get(name) == [PERMITTED[name][0]] != brd[name]:
            print("permitted: %s: %s" % (name, PERMITTED[name][1]))
            continue
        if emu.get(name) != brd[name]:
            bad += 1
            print("test %s" % name)
            print("    emu   %s" % " ".join(emu.get(name, ["(missing)"])))
            print("    board %s" % " ".join(brd[name]))
    for w in sorted(why):
        print("permitted: %d: %s" % (why[w], ETM_WHY[w]))
    # What a probe reads from a core that is locked up is asked of the F746 alone.
    more = [n for n in emu if n not in brd and n not in left and
            (n != "lazy-lockup" or BOARD.frontend == "armv7m")]
    if more:
        print("the board did not say: %s" % " ".join(more[:8]))
    print("tests %d, differ %d, board ran %d" % (len(brd), bad, len(brd)))
    return bad == 0 and len(brd) > 0 and not more


def compare(out, emu_text, board_text, limit):
    texts = {}
    with open(os.path.join(out, "cases.txt")) as f:
        for line in f:
            i, _, t = line.rstrip("\n").partition("\t")
            texts[int(i)] = t
    emu, emu_x = parse(emu_text)
    brd, brd_x = parse(board_text)
    for line in brd_x:
        if line.startswith("DIFF-FAULT"):
            print("board: " + line)
    if "DIFF-END" not in emu_text:
        print("emulator stopped early:")
        print("\n".join(emu_text.splitlines()[-6:]))
    bad = 0
    missing = 0
    shown = 0
    for n in sorted(brd):
        if n not in emu:
            missing += 1
            continue
        if emu[n] != brd[n]:
            bad += 1
            if shown < limit:
                shown += 1
                diffs = ["%s emu %s board %s" % (FIELDS[i], a, b)
                         for i, (a, b) in enumerate(zip(emu[n], brd[n]))
                         if a != b]
                print("case %d: %s" % (n, texts.get(n, "?")))
                for d in diffs:
                    print("    " + d)
    print("compared %d, differ %d, missing from emulator %d, board ran %d"
          % (len(brd) - missing, bad, missing, len(brd)))
    return bad == 0 and missing == 0 and len(brd) > 0


def resume_raw(a, gen, extra):
    """The raw suite, carried on past a case after which the board said
    nothing more.

    An encoding the M7 executes may move sp or pc where the harness cannot
    come back from, and it then prints nothing for that case or any after
    it: the fuzz corpus's first board run stopped at 1,557 of 4,000. That
    case is an answer -- the board did *something* the harness did not
    survive -- so it is recorded, and the cases after it are run again
    from a new image, until every case has run or been the one that
    stopped the board. Each part is a directory under --out.
    """
    skip = 0
    part = 0
    stops = []
    ok = True
    while True:
        out = os.path.join(a.out, "part%d" % part)
        os.makedirs(out, exist_ok=True)
        sh(gen + ["--out", out, "--skip", str(skip)])
        with open(os.path.join(out, "cases.txt")) as f:
            texts = [l.rstrip("\n").partition("\t")[2] for l in f]
        if not texts:
            break
        build(out, "emu", "cases")
        emu_text = run_emu(out, a.emu, extra)
        build(out, "board", "cases")
        board_text = run_board(out, a.port, a.baud, a.probe, a.timeout)
        emu, _ = parse(emu_text)
        brd, _ = parse(board_text)
        ok = compare(out, emu_text, board_text, a.limit) and ok
        ran = len(brd)
        if ran >= len(texts):
            break
        n = skip + ran
        said = ("emulator: cfsr %s fault-pc %s" % tuple(emu[ran][-2:])
                if ran in emu else "emulator: stopped too")
        stops.append((n, texts[ran], said))
        print("board stopped at case %d: %s (%s)" % (n, texts[ran], said))
        if ran in emu:
            ok = False
        skip = n + 1
        part += 1
    print("resumed %d time(s); the board stopped at %d case(s)%s"
          % (part, len(stops), ":" if stops else ""))
    for n, t, said in stops:
        print("    %d: %s -- %s" % (n, t, said))
    return ok


def self_check(out, emu, extra):
    """
    The same image interpreted and translated, line for line.

    The interpreter is the half that was checked against the board, so
    this is the board's verdict at one remove -- and unlike the board it
    is always attached. What it cannot do is notice both being wrong in
    the same way, which is what --rerun against stored board output is
    for.

    **A JIT that translated nothing would pass**, since it would *be* the
    interpreter. So the run's own statistics are read, and a translated
    run with no block entries is a failure whatever the output says.
    """
    import re
    interp = run_emu(out, emu, extra)
    jit = run_emu(out, emu, extra + ["--jit"])
    keep = lambda t: [l for l in t.splitlines()
                      if l.startswith(("c ", "t ", "DIFF-", "SYS-"))]
    a, b = keep(interp), keep(jit)
    bad = [(x, y) for x, y in zip(a, b) if x != y]
    for x, y in bad[:8]:
        print("interp " + x[:150])
        print("jit    " + y[:150])
    m = re.search(r"blk entr\s+(\d+)", jit)
    entries = int(m.group(1)) if m else 0
    m = re.search(r"lowered\s+(\d+)\s+helper\s+(\d+)\s+declined\s+(\d+)", jit)
    print("lines %d, differ %d, jit block entries %d%s"
          % (len(a), len(bad) + abs(len(a) - len(b)), entries,
             ", lowered %s helper %s declined %s" % m.groups() if m else ""))
    if "backend jit" not in jit:
        print("the --jit run did not use a JIT backend")
        return False
    return (not bad and len(a) == len(b) and len(a) > 2 and entries > 0
            and "DIFF-END" in interp)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--seed", default="1")
    ap.add_argument("--count", type=int, default=2000)
    ap.add_argument("--classes", default="")
    ap.add_argument("--out", default=os.path.join(ROOT, "build", "armv7m-diff"))
    ap.add_argument("--emu", default=os.path.join(ROOT, "build", "m7f",
                                                  "emu-host"))
    ap.add_argument("--port", default="/dev/ttyACM0")
    ap.add_argument("--baud", type=int, default=460800)
    ap.add_argument("--probe", default=os.environ.get("EMU_PROBE", ""))
    ap.add_argument("--timeout", type=float, default=120.0)
    ap.add_argument("--limit", type=int, default=20)
    ap.add_argument("--no-board", action="store_true")
    ap.add_argument("--no-emu", action="store_true",
                    help="ask the board and keep what it says: of units that "
                         "the emulator has not got, an M33's or an M55's ETM")
    ap.add_argument("--suite", choices=["cases", "sys", "raw", "mve", "tz", "tzdbg", "swo",
                                        "etm", "mp", "reset", "pmu", "dbg"],
                    default="cases",
                    help="raw: encodings rather than instructions, see "
                         "rawgen.py; tz: the Security Extension, from the "
                         "Secure state (tz.c); mp: two cores (mp.c)")
    ap.add_argument("--mve", default="",
                    help="--suite mve: arguments for mvegen.py, such as "
                         "'--ops VLDRG,VSTRG' or --odd")
    ap.add_argument("--from", dest="src", action="append", default=[],
                    help="raw: an ELF whose instructions are mutated")
    ap.add_argument("--enc", default="",
                    help="raw: encodings to run unfiltered, hex[:rN],...")
    ap.add_argument("--enc-file", metavar="FILE",
                    help="raw: --enc's encodings, one a line (forms.py)")
    ap.add_argument("--repeat", type=int, default=4,
                    help="raw: how many times each --enc encoding runs")
    ap.add_argument("--from-fuzz", dest="fuzz", action="append", default=[],
                    help="raw: a fuzz-armv7m-jit corpus directory, whose "
                         "32-bit encodings are asked of the board")
    ap.add_argument("--resume", action="store_true",
                    help="raw: when the board stops printing partway, "
                         "record the case it stopped at and run the rest "
                         "from a new image (one directory per part)")
    ap.add_argument("--fuzz-max", type=int, default=3000,
                    help="raw: with --from-fuzz, at most this many cases")
    ap.add_argument("--regs", type=int, default=0,
                    help="raw: corpus instructions to rerun with sp or pc "
                         "in their register fields (needs --from)")
    ap.add_argument("--regs-sp", action="store_true",
                    help="raw: with --regs, sp as a destination as well, "
                         "where the decoder calls the encoding UNDEFINED")
    ap.add_argument("--reuse", action="store_true",
                    help="compare the outputs already in --out")
    ap.add_argument("--rerun", action="store_true",
                    help="run the emulator on the emu.bin already in --out "
                         "and compare with the board.out stored beside it")
    ap.add_argument("--pack", metavar="FILE",
                    help="keep the answers already in --out as FILE")
    ap.add_argument("--answers", metavar="FILE",
                    help="unpack FILE, made by --pack, into --out, then as "
                         "--rerun")
    ap.add_argument("--emu-args", default="",
                    help="extra arguments for the emulator, e.g. --jit")
    ap.add_argument("--define", action="append", default=[],
                    help="a macro for both builds, e.g. SYS_LOCKUP_PLAIN "
                         "(sys.c's other lockup)")
    ap.add_argument("--self", dest="self_check", action="store_true",
                    help="no board: run the cases interpreted and through "
                         "the JIT, and require identical output")
    ap.add_argument("--board", choices=sorted(BOARDS), default="f746",
                    help="the processor asked: the F746's Cortex-M7, "
                         "the RP2350's Cortex-M33 (--probe is then its "
                         "CMSIS-DAP probe's serial, and --port unused) or "
                         "the STM32N6's Cortex-M55")
    ap.add_argument("--frontend", default="",
                    help="the emulator's, where it is not the board's own")
    ap.add_argument("--not", dest="leave", action="append", default=[],
                    metavar="TEST",
                    help="with --suite sys: leave this one out, and say so")
    ap.add_argument("--permit", action="store_true",
                    help="add what differs, and why is known, to etm-permitted.txt")
    ap.add_argument("--behind-gate", action="store_true",
                    help="the harness in the Non-secure state of --frontend "
                         "armv8m-tz or armv81m-tz, behind tz_gate.S")
    a = ap.parse_args()
    global BOARD, GATE, PERMIT
    BOARD = BOARDS[a.board]
    GATE = a.behind_gate
    if a.suite in ("tz", "tzdbg"):
        if BOARD.tz is None:
            sys.exit("--suite tz: this board has no Security Extension")
        BOARD.frontend = BOARD.tz.frontend
        a.emu_args += " --ram-base 0x%x --load 0x%x" % ((BOARD.tz.ram,) * 2)
        if BOARD.tz.part and not a.frontend:
            a.emu_args += " --part " + BOARD.tz.part
    if a.suite in PINS and BOARD.etm:
        BOARD.frontend = BOARD.tz.frontend  # the Secure state's answers
    if a.suite == "mp":
        if not BOARD.two:
            sys.exit("--suite mp: this board has one core")
        BOARD.frontend = BOARD.tz.frontend
        a.emu_args += " --cores 2"
    if a.frontend:
        BOARD.frontend = a.frontend
    DEFINES.extend(a.define)
    NOT_ASKED.extend(a.leave)
    PERMIT = a.permit
    os.makedirs(a.out, exist_ok=True)

    cmp = (lambda e, b: compare_sys(e, b)) if a.suite in LINES else \
        (lambda e, b: compare(a.out, e, b, a.limit))

    extra = a.emu_args.split()

    if a.pack:
        pack(a.out, a.pack)
        return
    if a.answers:
        unpack(a.answers, a.out)
        a.rerun = True

    if a.rerun:
        # The answers are only the board's if the image is the one the
        # board ran, so nothing here regenerates or rebuilds anything.
        for need in ("emu.bin", "board.out"):
            if not os.path.exists(os.path.join(a.out, need)):
                sys.exit("--rerun: no %s in %s" % (need, a.out))
        emu_text = ask_emu(a, extra)
        board_text = open(os.path.join(a.out, "board.out"),
                          encoding="latin1").read()
        sys.exit(0 if cmp(emu_text, board_text) else 1)

    if a.reuse:
        emu_text = whole(a, open(os.path.join(a.out, "emu.out")).read())
        board_text = open(os.path.join(a.out, "board.out"),
                          encoding="latin1").read()
        sys.exit(0 if cmp(emu_text, board_text) else 1)

    if a.suite == "cases":
        gen = [sys.executable, os.path.join(HERE, "gen.py"), "--seed", a.seed,
               "--count", str(a.count), "--out", a.out]
        if a.classes:
            gen += ["--classes", a.classes]
        sh(gen)
    elif a.suite == "raw":
        gen = [sys.executable, os.path.join(HERE, "rawgen.py"), "--seed",
               a.seed, "--count", str(a.count), "--out", a.out, "--dis",
               os.path.join(os.path.dirname(a.emu), "armv7m-dis")]
        if BOARD.frontend != "armv7m":
            gen.append("--v81" if BOARD.frontend.startswith("armv81m")
                       else "--v8")
        for src in a.src:
            gen += ["--from", src]
        if a.enc_file:
            a.enc = ",".join([a.enc] * bool(a.enc) +
                             open(a.enc_file).read().split())
        if a.enc:
            gen += ["--enc", a.enc, "--repeat", str(a.repeat)]
        for d in a.fuzz:
            gen += ["--from-fuzz", d]
        if a.fuzz:
            gen += ["--fuzz-max", str(a.fuzz_max)]
        if a.regs:
            gen += ["--regs", str(a.regs)]
        if a.regs_sp:
            gen += ["--regs-sp"]
        if a.resume:
            if a.no_board or a.self_check:
                sys.exit("--resume is for a run on the board")
            gen = [x for x in gen if x not in ("--out", a.out)]
            sys.exit(0 if resume_raw(a, gen, extra) else 1)
        sh(gen)
        a.suite = "cases"   # the same harness; only the cases differ
    elif a.suite == "mve":
        gen = [sys.executable, os.path.join(HERE, "mvegen.py"), "--seed",
               a.seed, "--count", str(a.count), "--out", a.out] + a.mve.split()
        sh(gen)
        a.suite = "cases"
    build(a.out, "emu", a.suite)
    if a.self_check:
        sys.exit(0 if self_check(a.out, a.emu, extra) else 1)
    emu_text = "" if a.no_emu else ask_emu(a, extra)
    if a.no_board:
        if a.suite in LINES:
            print("\n".join(l for l in emu_text.splitlines()
                            if l.startswith(("t ", "SYS"))))
        else:
            lines = sum(1 for l in emu_text.splitlines() if l.startswith("c "))
            print("emulator ran %d cases" % lines)
        if "DIFF-END" not in emu_text:
            print("\n".join(emu_text.splitlines()[-6:]))
        return
    build(a.out, "board", a.suite)
    if a.suite in PINS and BOARD.etm:
        board_text = kept(a.suite, a.out, run_board(a.out, a.port, a.baud, a.probe,
                                                    a.timeout))
    elif a.suite in PINS:
        board_text = run_swo(a.out, a.port, a.baud, a.probe, a.timeout, a.suite)
    else:
        board_text = run_board(a.out, a.port, a.baud, a.probe, a.timeout,
                               lockup=(a.suite == "sys"), cut=(a.suite in MONITOR),
                               hold=(a.suite == "tzdbg"))
    if a.no_emu:
        print("the board said %d lines" % sum(l.startswith(("c ", "t "))
                                              for l in board_text.splitlines()))
        sys.exit(0 if "DIFF-END" in board_text else 1)
    sys.exit(0 if cmp(emu_text, board_text) else 1)


if __name__ == "__main__":
    main()
