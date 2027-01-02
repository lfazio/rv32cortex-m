#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""fuzz-ir's corpus through the Thumb-2 lowering, on this host.

    scripts/ir-guest.py EMU [CORPUS...] [--cpu m7,m33,m55] [--jit | --both]
                        [--draw N] [--jobs J] [--slice BYTES] [--out DIR]
                        [--mutant FILE OLD NEW]
                        [--mutate FILE [--lines A[-B][,C-D]... | --changed REV]
                                       [--every N] [--log OUT] [--again LOG]]

scripts/ir-board.sh is the same replay on a real Cortex-M7. Here its firmware
-- fuzz_ir.c, the IR, the register allocator and the Thumb-2 lowering,
compiled for a Cortex-M -- is a guest of EMU's, our own emulated one: every
input is built, interpreted as built and as optimised, lowered to Thumb-2, and
what was emitted is run by the frontend. So no board is needed, twenty slices
run at once, and there are three cores to ask where the F746 is one: the M55's
has the lowerings to Helium, which no corpus had reached.

It is weaker than the board in one thing: the frontend is ours too, and a
misreading that it shares with the lowering passes here. The frontend is held
to three real cores by tests/armv7m-diff.

CORPUS is a directory of inputs (tests/fuzz/regressions/ir, always replayed as
well) or a file, by default build/fuzz/corpus/ir. A line a core, and the first
differences whole; the exit status is 0 only if every slice of every core
reached its end with every input it was given, and none differed. What each
slice printed is in DIR (build/ir-guest). --draw adds N inputs that are mostly
vector operations, N that are compares and side exits, N of vectors of odd
floats and N of a Cortex-M's own floating point (draw-vectors.py, -exits,
-floats and -native in tests/ir-board), which the corpus, grown by what x86-64
covers, has few of. --jit: under EMU's JIT, which is slower at this, each input's
code being new; --both: interpreted, and then so.

--mutant replaces the one OLD in FILE by NEW in a copy, and says whether the
replay notices. --mutate asks that of every mutant that mutate-file.py would
make of FILE; --log and --again are its too: a few inputs first, and what
survived them on the whole corpus.
"""

import argparse
import concurrent.futures
import importlib.util
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CPUS = {
    "m7": ("armv7m", ["-mcpu=cortex-m7", "-mfpu=fpv5-sp-d16"]),
    "m33": ("armv8m", ["-mcpu=cortex-m33", "-mfpu=fpv5-sp-d16"]),
    "m55": ("armv81m", ["-mcpu=cortex-m55"]),
}
# As ir-board.sh has them.
FLAGS = ["-mthumb", "-mfloat-abi=hard", "-O2", "-g", "-std=gnu11",
         "-DEMU_IR_BOARD", "-DEMU_IR_GUEST", "-DEMU_IR_VECTOR=1", "-DEMU_IR_NATIVE_ARM=1",
         "-DEMU_IR_LOOP_SHAPE=1", "-DEMU_JIT_BLOCKS=64u",
         "-ffunction-sections", "-fdata-sections", "-w",
         "--specs=picolibc.specs"]
SOURCES = ["tests/ir-board/start.S", "tests/ir-board/main.c",
           "tests/fuzz/fuzz_ir.c", "src/emu/emu_ir.c", "src/emu/emu_ir_jit.c",
           "src/emu/emu_ir_kernel.c", "src/emu/emu_ir_vfn.c",
           "src/emu/emu_jit.c", "src/emu/emu_crypto.c", "src/emu/emu_lock.c",
           "src/backend/common/interp.c", "src/backend/thumb2/encode.c",
           "src/backend/thumb2/ir_lower.c"]
GCC = "arm-none-eabi-gcc"
# An input is some 170,000 instructions, and one with vectors ten times that.
INSNS = 20000000


def run(cmd, limit=None):
    try:
        return subprocess.run(cmd, stdout=subprocess.PIPE, timeout=limit,
                              stderr=subprocess.STDOUT, check=False)
    except subprocess.TimeoutExpired:
        return None


def compile_one(cpu, src, obj, at=None):
    """`src` as `obj`; `at`: another file in its place, found beside it."""
    r = run([GCC, *CPUS[cpu][1], *FLAGS, "-I", os.path.join(ROOT, "include"),
             "-I", os.path.dirname(os.path.join(ROOT, src)), "-c",
             at or os.path.join(ROOT, src), "-o", obj])
    return None if r.returncode == 0 else r.stdout.decode(errors="replace")


def inputs(paths):
    """Every input, by name, once."""
    seen = {}
    for p in paths:
        names = [p] if os.path.isfile(p) else \
            [os.path.join(p, n) for n in sorted(os.listdir(p))]
        for n in names:
            if os.path.isfile(n):
                with open(n, "rb") as f:
                    data = f.read()
                if 0 < len(data) <= 0xFFFF:
                    seen.setdefault(data, n)
    return [(n, d) for d, n in seen.items()]


def pack(some):
    return b"".join(len(d).to_bytes(2, "little") + d for _, d in some) + \
        b"\0\0"


class Core:
    """One core's objects, and an image for each slice of the inputs."""

    def __init__(self, a, cpu):
        self.a, self.cpu = a, cpu
        self.dir = os.path.join(a.out, cpu)
        os.makedirs(self.dir, exist_ok=True)
        self.objs = {s: os.path.join(
            self.dir, os.path.basename(s).rsplit(".", 1)[0] + ".o")
            for s in SOURCES}

    def image(self, some, name, objs=None):
        """An image with these inputs in it: its path, or None."""
        base = os.path.join(self.dir, name) if os.sep not in name else name
        os.makedirs(base, exist_ok=True)
        with open(os.path.join(base, "ir-corpus.bin"), "wb") as f:
            f.write(pack(some))
        elf = os.path.join(base, "ir.elf")
        r = run([GCC, *CPUS[self.cpu][1], *FLAGS, "-nostartfiles", "-I", base,
                 "-T", os.path.join(ROOT, "tests/ir-board/board.ld"),
                 "-Wl,--gc-sections",
                 os.path.join(ROOT, "tests/ir-board/corpus.S"),
                 *(objs or self.objs).values(), "-o", elf])
        if r.returncode:
            return None, r.stdout.decode(errors="replace")
        img = os.path.join(base, "ir.bin")
        run(["arm-none-eabi-objcopy", "-O", "binary", elf, img])
        return img, ""

    def replay(self, img, n, limit=None, jit=False):
        """What a replay said: (how it ended, its text)."""
        r = run([self.a.emu, "--frontend", CPUS[self.cpu][0],
                 *(["--jit"] if jit else []),
                 "--max-insn", str(INSNS * (n + 1)), img], limit)
        if r is None:
            return "late", ""
        text = r.stdout.decode("latin1").replace("\r", "")
        with open(os.path.join(os.path.dirname(img),
                               "jit.txt" if jit else "run.txt"), "w",
                  encoding="utf-8") as f:
            f.write(text)
        m = re.search(r"^IR-BOARD inputs (\d+) differ (\d+)$", text, re.M)
        if "IR-BOARD-FAULT" in text:
            return "fault", text
        if m is None or "IR-BOARD-END" not in text or r.returncode:
            return "never ended", text
        if int(m[1]) != n:
            return "%s inputs of %d" % (m[1], n), text
        return ("" if m[2] == "0" else "%s differ" % m[2]), text


def refused(text):
    """The blocks that the lowering would not take."""
    n = sums([text], r"compared, \d+ declined by the reference, (\d+) not lowered")
    return n[0] if n else 0


def slices(some, size):
    out, now, at = [], [], 0
    for n, d in some:
        if now and at + len(d) + 2 > size:
            out.append(now)
            now, at = [], 0
        now.append((n, d))
        at += len(d) + 2
    return out + [now]


def sums(texts, pattern):
    """The numbers of one line of the statistics, added up."""
    total = None
    for t in texts:
        m = re.search(pattern, t)
        if m:
            v = [int(x) for x in m.groups()]
            total = v if total is None else [x + y for x, y in zip(total, v)]
    return total


def unbuilt(texts):
    """The plain operations that no block compared had, of those the report
    names; None where it names none."""
    n = {}
    for t in texts:
        m = re.search(r"^fuzz-ir: built, of the plain ones:(.*)$", t, re.M)
        for name, k in re.findall(r"(\w+) (\d+)", m[1]) if m else []:
            n[name] = n.get(name, 0) + int(k)
    return [x for x, k in n.items() if k == 0] if n else None


def replay_all(a, cores, some, ex):
    good = True
    modes = [False, True] if a.both else [a.jit]
    parts = slices(some, a.slice)
    jobs = []
    for c in cores:
        for k, part in enumerate(parts):
            jobs.append((c, part, ex.submit(
                lambda c=c, k=k, part=part: c.image(part, "slice%d" % k))))
    runs = []
    for c, part, j in jobs:
        img, why = j.result()
        if img is None:
            sys.exit("ir-guest: %s does not link:\n%s" % (c.cpu, why[-600:]))
        for jit in modes:
            runs.append((c, jit, part, img,
                         ex.submit(c.replay, img, len(part), None, jit)))
    for c, jit in [(c, jit) for c in cores for jit in modes]:
        ok = True
        texts = []
        for _, _, part, img, j in [r for r in runs if r[:2] == (c, jit)]:
            why, text = j.result()
            texts.append(text)
            if not why:
                continue
            ok = False
            print("%s: %s, %s" % (c.cpu, why, os.path.dirname(img)))
            shown = [s for s in text.split("\n")
                     if s.startswith(("IR-BOARD-", "fuzz-ir: the"))]
            print("\n".join(shown[:12]))
            for m in list(re.finditer(r"^IR-BOARD-(?:DIFFER|FAULT) case (\d+)",
                                      text, re.M))[:5]:
                print("  input %s" % part[int(m[1])][0])
        n = sums(texts, r"fuzz-ir: (\d+) inputs, (\d+) compared, (\d+) declined"
                 r" by the reference, (\d+) not lowered")
        n = n or [0, 0, 0, 0]
        ok = ok and n[0] == len(some) and n[1] > 0
        none = unbuilt(texts)
        if none != [] and len(some) >= 200:
            print("%s: in no block: %s" % (c.cpu, " ".join(none or ["any"])))
            ok = ok and bool(a.corpus) and not a.draw  # inputs for one thing
        print("%s%s: %d inputs of %d, %d compared, %d not lowered: %s" %
              (c.cpu, " --jit" if jit else "", n[0], len(some), n[1], n[3],
               "clean" if ok else "NOT CLEAN"))
        good = good and ok
    return good


def mutate_file():
    spec = importlib.util.spec_from_file_location(
        "mutate_file", os.path.join(ROOT, "scripts/mutate-file.py"))
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m


def judge(c, src, text, some, limit, usual=None):
    """What became of `src` with this text: None if nothing noticed. `usual`:
    how many blocks the unbroken one refuses, returned where that is None."""
    with tempfile.TemporaryDirectory() as d:
        at = os.path.join(d, os.path.basename(src))
        with open(at, "w", encoding="utf-8") as f:
            f.write(text)
        obj = os.path.join(d, "m.o")
        if compile_one(c.cpu, src, obj, at) is not None:
            return "compile"
        img, _ = c.image(some, d, {**c.objs, src: obj})
        if img is None:
            return "link"
        why, said = c.replay(img, len(some), limit)
        if why:
            return why.split()[-1]
        if usual is None:
            return refused(said)
        return "refused" if refused(said) != usual[c.cpu] else None


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("emu")
    ap.add_argument("corpus", nargs="*")
    ap.add_argument("--cpu", default="m7,m33,m55")
    ap.add_argument("--jit", action="store_true")
    ap.add_argument("--both", action="store_true")
    ap.add_argument("--draw", type=int, default=0, metavar="N")
    ap.add_argument("--jobs", type=int,
                    default=max(1, (os.cpu_count() or 2) - 4))
    ap.add_argument("--slice", type=int, default=100000)
    ap.add_argument("--out", default=os.path.join(ROOT, "build/ir-guest"))
    ap.add_argument("--mutant", nargs=3, metavar=("FILE", "OLD", "NEW"))
    ap.add_argument("--mutate", metavar="FILE")
    ap.add_argument("--lines", default="1-1000000")
    ap.add_argument("--changed", metavar="REV")
    ap.add_argument("--every", type=int, default=1)
    ap.add_argument("--log")
    ap.add_argument("--again")
    a = ap.parse_args()
    a.emu = os.path.abspath(a.emu)
    a.out = os.path.abspath(a.out)

    paths = a.corpus or \
        ([] if a.draw else [os.path.join(ROOT, "build/fuzz/corpus/ir")])
    for p in paths:
        if not os.path.exists(p):
            sys.exit("ir-guest: no corpus at %s (scripts/fuzz.sh SECS ir)" % p)
    if a.draw:
        os.makedirs(a.out, exist_ok=True)
        for what in "vectors", "exits", "floats", "native":
            drawn = os.path.join(a.out, "drawn-" + what)
            shutil.rmtree(drawn, ignore_errors=True)
            r = run([sys.executable,
                     os.path.join(ROOT, "tests/ir-board/draw-%s.py" % what),
                     drawn, str(a.draw), "1"])
            if r.returncode:
                sys.exit("ir-guest: " + r.stdout.decode())
            paths = paths + [drawn]
    some = inputs([os.path.join(ROOT, "tests/fuzz/regressions/ir")] + paths)
    cores = [Core(a, c) for c in a.cpu.split(",")]
    with concurrent.futures.ThreadPoolExecutor(a.jobs) as ex:
        built = [(c, s, ex.submit(compile_one, c.cpu, s, c.objs[s]))
                 for c in cores for s in SOURCES]
        for c, s, j in built:
            if j.result() is not None:
                sys.exit("ir-guest: %s does not compile for the %s:\n%s" %
                         (s, c.cpu, j.result()[-800:]))
        if not a.mutant and not a.mutate:
            sys.exit(0 if replay_all(a, cores, some, ex) else 1)

        src = os.path.relpath(os.path.abspath((a.mutant or [a.mutate])[0]),
                              ROOT)
        with open(os.path.join(ROOT, src), encoding="utf-8") as f:
            text = f.read()
        if src not in SOURCES:
            sys.exit("ir-guest: %s is not in the replay" % src)
        if len(slices(some, 700000)) > 1:
            sys.exit("ir-guest: a mutant has one image, of 700000 bytes")
        # The unbroken one, with as many beside it as there will be.
        began = time.time()
        usual = {}
        for k, why in enumerate(ex.map(
                lambda k: judge(cores[k % len(cores)], src, text, some, None),
                range(max(a.jobs, len(cores))))):
            if not isinstance(why, int):
                sys.exit("ir-guest: the unbroken file fails: " + why)
            usual[cores[k % len(cores)].cpu] = why
        limit = max(10, 5 * (time.time() - began))

        def ask(new):
            for c in cores:
                why = judge(c, src, new, some, limit, usual)
                if why is not None:
                    return "%s %s" % (c.cpu, why)
            return None

        if a.mutant:
            _, old, new = a.mutant
            if text.count(old) != 1:
                sys.exit("ir-guest: %d matches for the mutation in %s, want 1"
                         % (text.count(old), src))
            why = ask(text.replace(old, new))
            print("ir-guest: %s" % ("found, " + why if why else
                                    "not found: %d inputs" % len(some)))
            sys.exit(0 if why else 1)

        mf = mutate_file()
        ranges = [(int(r.split("-")[0]), int(r.split("-")[-1]))
                  for r in a.lines.split(",")]
        if a.changed:
            ranges = list(mf.changed(a.mutate, a.changed))
        lines = text.split("\n")
        todo = list(mf.mutants(lines, ranges))[::a.every]
        if a.again:
            with open(a.again, encoding="utf-8") as f:
                was = set(f.read().split("\n")) - {""}
            todo = [m for m in todo if mf.entry(*m) in was]
            if len({mf.entry(*m) for m in todo}) != len(was):
                sys.exit("ir-guest: %s is not of this file as it is" % a.again)
        count = {}
        log = open(a.log, "w", encoding="utf-8") if a.log else None
        for (n, new, what), why in zip(todo, ex.map(
                lambda m: ask("\n".join(lines[:m[0] - 1] + [m[1]] +
                                        lines[m[0]:])), todo)):
            k = why.split()[-1] if why else "survived"
            count[k] = count.get(k, 0) + 1
            if why is None:
                s = mf.entry(n, new, what)
                print(s, flush=True)
                if log:
                    log.write(s + "\n")
                    log.flush()
        print("ir-guest: %d mutants of %s: %s" %
              (len(todo), src, ", ".join("%s %d" % kv
                                         for kv in sorted(count.items()))))


if __name__ == "__main__":
    main()
