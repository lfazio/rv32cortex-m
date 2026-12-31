#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""lock.py - a fault where none can be taken: what each core leaves.

    lock.py --board f746|rp2350|n6 --emu build/.../emu-host --out DIR
            [--one-state] [--probe SERIAL] [--jit]
            [--answers FILE | --keep FILE] [CASE...]

lock.c's cases, one a run: a core that has locked up is so until a reset.
Each is `place << 8 | code << 7 | what`, all of those that there are if none
is named. On the part the probe loads the image into RAM, writes the case,
lets the core go, and reads DHCSR.S_LOCKUP before it halts it, then the
fault registers of each state and what the program logged; the emulator says
the same at the end of a run (--dump). --keep writes the part's answers, into
those that were kept if it was asked for some cases only, and
--answers compares with those that were kept, and needs no board. --one-state
asks a part with the Security Extension in its Secure state alone, for the
frontend that has not got one: the M7's cases, and the stack's limit.

The part's flash is left alone, and a reset brings back what it holds.
"""

import argparse
import concurrent.futures
import glob
import lzma
import os
import re
import socket
import struct
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)
import run  # noqa: E402  the boards, their images and their consoles

PLACES = ["thread", "hardfault", "nmi", "faultmask", "thread+1", "hardfault+1",
          "faultmask+1", "ns-thread", "ns-faultmask", "ns-thread+1",
          "ns-hardfault+1", "ns-nmi+1", "ns-faultmask+1"]
ACTS = ["udf", "svc", "bus-load", "bus-load-ign", "bus-store", "bus-store-ign",
        "mpu-store", "fetch-hole", "fetch-hole-ign", "fetch-xn", "divide",
        "unaligned", "nocp", "invstate", "limit", "nmi-stack", "nmi-stack-ign",
        "nmi-vector", "fault-stack", "fault-vector", "unstack", "bad-return",
        "secure", "secure-entry", "loads-ign", "svc-vector",
        "nmi-mpu-ign", "ret-vector", "ret-vector-uf"]
NLOG = 2048
ONE = False     # one state asked: the M7, or --one-state
TOLD = ["icsr", "shcsr", "cfsr", "hfsr", "mmfar", "bfar"]


def name(n):
    return "%s/%s%s" % (PLACES[n >> 8], "other:" if n & 0x80 else "",
                        ACTS[n & 0x7F])


def cases(tz, v8=None):
    v8 = tz if v8 is None else v8
    out = []
    for p in range(len(PLACES) if tz else 4):
        ns = p >= 7
        thread = p in (0, 3, 4, 6, 7, 8, 9, 12)
        for other in (0, 1) if tz else (0,):
            here_ns = ns != bool(other)
            for a, what in enumerate(ACTS):
                if what == "limit" and not v8:
                    continue
                if what in ("unstack", "bad-return", "ret-vector",
                            "ret-vector-uf") and (thread or other):
                    continue
                if what == "secure" and not tz:
                    continue
                if what == "secure-entry" and not here_ns:
                    continue
                # lock_ns.c has the code's bit the other way round
                out.append(p << 8 | (int(here_ns) << 7 if ns else other << 7) | a)
    return out


def tidy(n):
    """The case's name, `other:` meaning the state that is not the place's."""
    ns = n >> 8 >= 7
    other = ((n >> 7) & 1) != int(ns)
    return "%s/%s%s" % (PLACES[n >> 8], "other:" if other else "",
                        ACTS[n & 0x7F])


# ---------------------------------------------------------------- the image

def build(out, target):
    board = run.BOARD
    elf = os.path.join(out, target + ".elf")
    if ONE:
        ram = board.tz.ram if board.tz else 0x20010000
        load = board.tz.load if board.tz and target != "emu" else 0
        run.sh(["arm-none-eabi-gcc", "-mcpu=" + board.cpu] + run.CFLAGS +
               ["-DLOCK_ONE", "-DTZ_RAM=0x%xu" % ram,
                "-fno-jump-tables", "-fno-tree-loop-distribute-patterns"] +
               ["-D" + d for d in (board.tz.defines if board.tz else
                                   ["HOLE=0x20050000u"])] +
               ["-Wl,--build-id=none", "-Wl,--no-warn-rwx-segments",
                "-Wl,--defsym=LOCK_RAM=0x%x" % ram,
                "-Wl,--defsym=LOCK_LOAD=0x%x" % load,
                "-T", os.path.join(HERE, "lock7.ld"),
                os.path.join(HERE, "lock7.S"), os.path.join(HERE, "lock.c"),
                "-o", elf])
        return elf
    tz = board.tz
    objs = []
    os.makedirs(os.path.join(out, target), exist_ok=True)
    for src in (["tz.S", "lock.c", "lock_ns.c"] +
                (["emu_con.c"] if target == "emu" else tz.srcs)):
        objs.append(os.path.join(out, target, src.replace(".", "_") + ".o"))
        run.sh(["arm-none-eabi-gcc", "-mcpu=" + board.cpu] + run.CFLAGS +
               ["-fno-jump-tables", "-fno-tree-loop-distribute-patterns"] +
               ["-D" + d for d in tz.defines] +
               ["-Wa,-I" + HERE, "-c", os.path.join(HERE, src), "-o", objs[-1]])
    run.sh(["arm-none-eabi-gcc", "-mcpu=" + board.cpu, "-mthumb", "-nostdlib",
            "-Wl,--no-warn-rwx-segments", "-Wl,--build-id=none",
            "-Wl,--defsym=TZ_RAM=0x%x" % tz.ram,
            "-Wl,--defsym=TZ_LOAD=0x%x" % (tz.load if target != "emu" else 0),
            "-T", os.path.join(HERE, "tz.ld")] + objs + ["-o", elf])
    return elf


def symbols(elf):
    nm = subprocess.run(["arm-none-eabi-nm", elf], stdout=subprocess.PIPE,
                        universal_newlines=True).stdout
    return {f[2]: int(f[0], 16) for f in map(str.split, nm.splitlines())
            if len(f) == 3}


def in_file(b, addr):
    """Where the file `b` has what is at `addr`, or None."""
    phoff, = struct.unpack_from("<I", b, 28)
    size, count = struct.unpack_from("<HH", b, 42)
    for i in range(count):
        kind, off, va, _, filesz = struct.unpack_from("<5I", b, phoff + i * size)
        if kind == 1 and va <= addr < va + filesz:
            return off + addr - va
    return None


def with_case(elf, addr, n, path):
    """The image with a case's number in it, and that it is the emulator's."""
    b = bytearray(open(elf, "rb").read())
    struct.pack_into("<II", b, in_file(b, addr), n, 1)
    with open(path, "wb") as f:
        f.write(b)


def insn_at(elf, sym, pc):
    """What is told of a pc: not where a compiler has put it."""
    if 0 <= pc - sym["s_l_buf"] < 0x440:
        return "s_l_buf+%x" % (pc - sym["s_l_buf"])
    b = open(elf, "rb").read()
    at = in_file(b, pc)
    return "%08x" % pc if at is None else "a %04x" % struct.unpack_from("<H", b, at)


# -------------------------------------------------------------- an answer

def answer(elf, sym, locked, pc, ipsr, log, s, ns, sfsr, sfar):
    """What is compared: an address only where its valid bit says so, of ICSR
    which exception pends and is active, and where the core is if it stopped:
    halted in a lockup the M7 says the instruction that it cannot get past,
    and the others 0xEFFFFFFE."""
    out = ["lockup" if locked else "runs", "ipsr %d" % (ipsr & 0x1FF)]
    if locked and run.BOARD.tz is None:     # ONE, and an M7
        out.append("at " + insn_at(elf, sym, pc))
    for who, r in (("", s), ("ns:", ns)):
        if r is None:
            continue
        for k, v in zip(TOLD, r):
            if k == "icsr":
                v &= 0xD41FF1FF
            if k == "mmfar" and not r[2] & 0x80:
                continue
            if k == "bfar" and not r[2] & 0x8000:
                continue
            for buf in ("s_l_buf", "ns_l_buf"):     # not where it was linked
                if k == "mmfar" and 0 <= v - sym.get(buf, 1 << 32) < 0x440:
                    out.append("%s%s %s+%x" % (who, k, buf, v - sym[buf]))
                    v = 0
            if v:
                out.append("%s%s %08x" % (who, k, v))
    if sfsr:
        out.append("sfsr %08x" % sfsr)
        if sfsr & 0x40:
            out.append("sfar %08x" % sfar)
    return out + ["log " + " ".join("%08x" % v for v in log)]


# ------------------------------------------------------------ the emulator

def ask_emu(a, elf, sym, n):
    path = os.path.join(a.out, "case-%d.elf" % n)
    with_case(elf, sym["lock_ask"], n, path)
    tz = run.BOARD.tz
    cmd = [a.emu, "--frontend", run.BOARD.frontend if ONE else tz.frontend,
           "--max-insn", "60000", "--dump", "--ram", hex(run.BOARD.ram)]
    if tz:
        cmd += ["--ram-base", hex(tz.ram), "--load", hex(tz.ram)]
    text = subprocess.run(cmd + (["--jit"] if a.jit else []) + [path],
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                          timeout=60).stdout.decode("latin1")
    os.unlink(path)
    log = [int(v, 16) for v in re.findall(r"^l ([0-9a-f]{8})\r?$", text, re.M)]

    def words(who):
        m = re.search(r"^  %s +(icsr .*)$" % who, text, re.M)
        return [int(v, 16) for v in re.findall(r"[0-9a-f]{8}", m[1])] if m else None

    ipsr = re.search(r"  ipsr ([0-9a-f]{8})", text)
    if ipsr is None:
        return ["the emulator said nothing: " + text[-300:]]
    sf = re.search(r"sfsr ([0-9a-f]{8})  sfar ([0-9a-f]{8})", text)
    at = re.search(r"last fault at ([0-9a-f]{8})", text)
    return answer(elf, sym, "  LOCKUP" in text, int(at[1], 16), int(ipsr[1], 16), log,
                  words("SCS:") or words("S:"), words("NS:"),
                  int(sf[1], 16) if sf else 0, int(sf[2], 16) if sf else 0)


# ---------------------------------------------------------------- the part

class Part:
    """A board behind OpenOCD, asked over its Tcl port."""

    def __init__(self, a, elf):
        self.elf = os.path.abspath(elf)
        self.sym = symbols(elf)
        self.board = a.board
        s = socket.socket()
        s.bind(("127.0.0.1", 0))
        port = s.getsockname()[1]
        s.close()
        tail = ["-c", "gdb_port disabled", "-c", "telnet_port disabled",
                "-c", "tcl_port %d" % port, "-c", "init"]
        serial = (a.probe or "").split(":")[-1]
        if a.board == "rp2350":
            cmd = [os.path.join(ROOT, "scripts", "rp2350-openocd.sh")]
            cmd += (["--probe", serial] if serial else []) + ["exec"]
        else:
            ide = os.environ.get("CUBEIDE") or sorted(
                glob.glob("/opt/st/stm32cubeide_*"))[-1]
            ocd = sorted(glob.glob(ide + "/plugins/*externaltools.openocd."
                                   "linux64*/tools/bin/openocd"))[-1]
            st = sorted(glob.glob(ide + "/plugins/*mcu.debug.openocd_*/"
                                  "resources/openocd/st_scripts"))[-1]
            cmd = [ocd, "-s", st, "-c", "source [find interface/stlink-dap.cfg]",
                   "-c", "transport select dapdirect_swd"]
            cmd += ["-c", "adapter serial " + serial] if serial else []
            cmd += ["-c", "source [find target/%s.cfg]" %
                    {"f746": "stm32f7x", "n6": "stm32n6x"}[a.board]]
            if a.board == "f746":   # a program that sleeps shuts a probe out
                cmd += ["-c", "reset_config srst_only srst_nogate "
                              "connect_assert_srst"]
        self.log = open(os.path.join(a.out, "openocd.log"), "w+")
        self.proc = subprocess.Popen(cmd + tail, stdout=self.log,
                                     stderr=subprocess.STDOUT)
        t0 = time.time()
        while True:
            try:
                self.tcl = socket.create_connection(("127.0.0.1", port), 1.0)
                break
            except OSError:
                if self.proc.poll() is not None or time.time() - t0 > 20:
                    self.log.seek(0)
                    sys.exit("lock: no OpenOCD:\n" + self.log.read()[-1500:])
                time.sleep(0.1)
        if a.board == "rp2350":
            self.cmd("targets rp2350.cm0")
        self.cmd("cortex_m vector_catch none")
        # Nobody but this is to look at the core: OpenOCD that finds one
        # locked up halts it, and S_LOCKUP is gone.
        self.cmd("poll off")

    def cmd(self, text, timeout=30.0):
        self.tcl.settimeout(timeout)
        self.tcl.sendall(b"catch {capture {%s}} out; set out\x1a" % text.encode())
        r = b""
        while not r.endswith(b"\x1a"):
            d = self.tcl.recv(65536)
            if not d:
                raise OSError("OpenOCD went away in: " + text)
            r += d
        return r[:-1].decode("latin1")

    def words(self, addr, n):
        out = []
        text = self.cmd("mdw 0x%x %d" % (addr, n))
        for line in text.splitlines():
            m = re.match(r"0x([0-9a-f]{8}): ((?:[0-9a-f]{8} ?)+)", line.strip())
            if m:
                out += [int(v, 16) for v in m[2].split()]
        if len(out) != n:
            raise OSError("no %d words at %08x: %s" % (n, addr, text[-200:]))
        return out

    def reg(self, what):
        text = self.cmd("reg %s force" % what)
        m = re.search(r"0x([0-9a-f]+)", text)
        if m is None:
            raise OSError("no %s: %s" % (what, text[-200:]))
        return int(m[1], 16)

    def ask(self, n):
        y = self.sym
        self.cmd("poll on; reset halt")
        if self.board == "n6":  # the boot ROM first, which wakes the RAM
            self.cmd("resume; sleep 60; halt; wait_halt 500")
        out = self.cmd("load_image {%s}" % self.elf)
        if "downloaded" not in out:
            raise OSError("not loaded: " + out[-300:])
        load = 0x10000000 if self.board == "n6" else 0
        self.cmd("mww 0x%x 0x%x" % (y["lock_ask"] + load, n))
        self.cmd("mww 0x%x 0" % (y["ns_nlog"] + load))
        self.cmd("mww 0x%x 0" % (y["ns_log"] + load + 4 * (NLOG - 1)))
        entry = y.get("Part_Start", y["Secure_Start"])
        top = y.get("part_stack", y["__secure_stack"])
        self.cmd("reg pc 0x%x; reg xpsr 0x01000000; reg sp 0x%x" % (entry, top))
        self.cmd("poll off; resume")
        time.sleep(0.02)
        dhcsr = self.words(0xE000EDF0, 1)[0]
        self.cmd("poll on; halt; wait_halt 500")
        xpsr, pc = self.reg("xpsr"), self.reg("pc")

        def read(view):
            # A probe sees the registers of the state that the core is in, or
            # of the one that DSCSR says.
            if view is not None:
                self.cmd("mww 0xE000EE08 %d" % view)
            return (self.words(0xE000ED04, 1) + self.words(0xE000ED24, 3) +
                    self.words(0xE000ED34, 2))

        tz = None if ONE else run.BOARD.tz
        ns = read(1) if tz else None
        s = read(3) if tz else read(None)
        sf = self.words(0xE000EDE4, 2) if tz else [0, 0]
        if tz:
            self.cmd("mww 0xE000EE08 0")
        try:
            count = self.words(y["ns_nlog"] + load, 1)[0]
        except OSError:     # halted in the Non-secure state, OpenOCD asks as it
            load = 0
            count = self.words(y["ns_nlog"], 1)[0]
        log = self.words(y["ns_log"] + load, count) if 0 < count < 64 else []
        locked = bool(dhcsr & (1 << 19))
        if tz and locked and pc != 0xEFFFFFFE:
            log.append(pc)      # never seen: said in the line
        return answer(self.elf, y, locked, pc, xpsr, log, s, ns, *sf)

    def close(self):
        try:
            self.cmd("poll on; reset run; shutdown")
        except OSError:
            pass
        try:
            self.proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            self.proc.kill()    # or it keeps the probe from the next run


# ------------------------------------------------------------------ main

def kept(path):
    out = {}
    with (lzma.open if path.endswith(".xz") else open)(path, "rt") as f:
        for line in f:
            k, _, v = line.rstrip("\n").partition("\t")
            out[k] = v.split("  ")
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--board", choices=sorted(run.BOARDS), required=True)
    ap.add_argument("--emu", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--probe")
    ap.add_argument("--jit", action="store_true")
    ap.add_argument("--answers", help="what the part answered, kept")
    ap.add_argument("--keep", help="ask the part, and write its answers there")
    ap.add_argument("--emu-only", action="store_true")
    ap.add_argument("--one-state", action="store_true")
    ap.add_argument("case", nargs="*", help="numbers, or parts of names")
    a = ap.parse_args()
    run.BOARD = run.BOARDS[a.board]
    os.makedirs(a.out, exist_ok=True)
    global ONE
    ONE = a.one_state or run.BOARD.tz is None
    every = cases(not ONE, run.BOARD.tz is not None)
    todo = [n for n in every if not a.case or str(n) in a.case or
            any(c in tidy(n) for c in a.case if not c.isdigit())]

    elf = build(a.out, "emu")
    sym = symbols(elf)
    with concurrent.futures.ThreadPoolExecutor(8) as pool:
        mine = dict(zip(todo, pool.map(lambda n: ask_emu(a, elf, sym, n), todo)))
    if a.emu_only:
        for n in todo:
            print("%-40s %s" % (tidy(n), "  ".join(mine[n])))
        return 0

    theirs = {}
    if a.answers:
        theirs = kept(a.answers)
    else:
        elf = build(a.out, "board")
        part = Part(a, elf)
        stuck = 0
        try:
            for n in todo:
                try:
                    theirs[tidy(n)] = part.ask(n)
                except OSError as why:
                    # An access that never ends takes the probe's way in with
                    # it: that is the answer, and the next is asked of a part
                    # that has been reset by its pin.
                    print("%s: %s" % (tidy(n), str(why).split("\n")[0]), flush=True)
                    theirs[tidy(n)] = ["does not answer"]
                    stuck += 1
                    part.close()
                    if stuck > 40:
                        sys.exit("lock: the part has gone")
                    if a.board == "n6":
                        subprocess.run([os.path.join(ROOT, "scripts", "n6-free.sh")] +
                                       ([a.probe.split(":")[-1]] if a.probe else []),
                                       stdout=subprocess.DEVNULL)
                    part = Part(a, elf)
        finally:
            part.close()
        if a.keep and a.case and os.path.exists(a.keep):
            old = kept(a.keep)
            old.update(theirs)
            with (lzma.open if a.keep.endswith(".xz") else open)(a.keep, "wt") as f:
                for n in every:
                    if tidy(n) in old:
                        f.write("%s\t%s\n" % (tidy(n), "  ".join(old[tidy(n)])))
        elif a.keep:
            with (lzma.open if a.keep.endswith(".xz") else open)(a.keep, "wt") as f:
                for n in todo:
                    f.write("%s\t%s\n" % (tidy(n), "  ".join(theirs[tidy(n)])))
    apart = missing = 0
    for n in todo:
        t = theirs.get(tidy(n))
        if t is None:
            missing += 1
        elif t != mine[n]:
            apart += 1
            print("%s (%d)\n   part %s\n   here %s" %
                  (tidy(n), n, "  ".join(t), "  ".join(mine[n])))
    print("lock: %d cases, %d locked up on the part, %d differ, %d not asked" %
          (len(todo), sum(theirs.get(tidy(n), [""])[0] == "lockup" for n in todo),
           apart, missing))
    return 1 if apart or missing else 0


if __name__ == "__main__":
    sys.exit(main())
