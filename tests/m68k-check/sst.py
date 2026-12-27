#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""
The 68000 against SingleStepTests' cases, by both backends.

    tests/m68k-check/sst.py M68K-SST [--tests DIR] [--jit]
    tests/m68k-check/sst.py M68K-SST [--tests DIR] [--jit] --later 68020|68030|68040

scripts/fetch-m68000-tests.sh fetches the cases: 127 files, 2,500 times an
instruction in each, with the state before and after it, its clock periods
and every access it makes. Without them this exits 77, which is ctest's
"skipped".

They come from MAME's model of the processor's microcode and not from a
processor: a second reading, and one made from the part's own insides. What
they do not have is in docs/frontend/m68k.md.

Every case is to be the same in everything: registers, SR, memory, periods,
the order, size and data on the bus, and when in the instruction each access
starts. There is no list of exceptions; a
line that differs is printed with the first of its cases.

With --jit the translator runs them too, once with a device around the
instruction and once with memory, and has to have run most itself: a run
that went to the interpreter would agree as well.

With --later the cases are asked of a 68020, a 68030 or a 68040, of registers, flags
and memory, but for those on which the two are not to agree: m68k_sst.c has
the list, and each reason's count is printed.
"""

import os
import subprocess
import sys

FILES = 127
CASES = 2500
JOBS = 4
# Of each run's 317,500: what a block did without the interpreter. 172,625
# with a device around and 189,881 with memory, on x86-64.
LOWERED = 160000
# What is left for the later processors, of the 317,500: 237,850 when this was
# written, the rest most of all address errors and indexes only a 68000 reads so.
LATER = 237000
LATER_LOWERED = 180000 # and of those, by a block alone

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))


def find():
    """The directory of the cases fetch-m68000-tests.sh left, or None."""
    top = os.path.join(ROOT, "build", "m68000-tests")
    if not os.path.isdir(top):
        return None
    for name in sorted(os.listdir(top)):
        path = os.path.join(top, name, "v1")
        if name.startswith("m68000-") and os.path.isdir(path):
            return path
    return None


def fields(line):
    """A line of m68k-sst: its file, and the number after each word."""
    words = line.split()
    out = {}
    for key, value in zip(words[1:], words[2:]):
        if value.isdigit() and not key.isdigit():
            # `wrong A of B` twice: the second is `odd`'s
            out["of_odd" if key == "of" and "of" in out else key] = int(value)
    return words[0], out


def run(tool, options, files):
    """Every file, JOBS at a time; what the tool said, a line a file."""
    parts = [files[i::JOBS] for i in range(JOBS)]
    at = [subprocess.Popen([tool, *options, *part], stdout=subprocess.PIPE, text=True)
          for part in parts if part]
    text = [p.communicate()[0] for p in at]
    if any(p.returncode != 0 for p in at):
        sys.exit(f"sst: {tool} {' '.join(options)} ended with "
                 f"{[p.returncode for p in at]}")
    return sorted(line for t in text for line in t.splitlines() if " ran " in line)


def check(tool, options, files):
    """One way of running them all. True if every case is the same."""
    how = " ".join(options) or "interpreted"
    lines = run(tool, options, files)
    ran = odd = lowered = 0
    bad = []
    for line in lines:
        name, n = fields(line)
        ran += n["ran"]
        odd += n["of_odd"]
        lowered += n.get("lowered", 0)
        if n["ran"] != CASES or n["out"] or n["wrong"] or n["odd"] or \
           n["of"] + n["of_odd"] != CASES:
            bad.append((name, line))
    print(f"{how}: {ran} cases in {len(lines)} files, {odd} of them an address "
          f"error; {len(bad)} files differ" +
          (f"; {lowered} run in translated code" if "--jit" in options else ""))
    for name, line in bad[:8]:
        print("  " + line)
        path = next(f for f in files if os.path.basename(f) == name + ".json.bin")
        for only in ([], ["--odd"]):
            shown = subprocess.run([tool, *options, *only, "--show", "1", path],
                                   stdout=subprocess.PIPE, text=True, check=False)
            print("\n".join("  " + s for s in shown.stdout.splitlines()
                            if " ran " not in s))
    if len(lines) != len(files):
        print(f"  {len(files)} files and {len(lines)} lines")
        return False
    if "--jit" in options and lowered < LOWERED:
        print(f"  the translator has to run {LOWERED} of them")
        return False
    return not bad


def later(tool, how, cpu, files):
    """The cases a later processor is to answer as the 68000 does."""
    options = [*how, "--later", cpu]
    lines = run(tool, options, files)
    total = {}
    bad = []
    for line in lines:
        name, n = fields(line)
        for key, v in n.items():
            total[key] = total.get(key, 0) + v
        if n["wrong"] or sum(v for k, v in n.items()
                             if k not in ("wrong", "trapped", "lowered")) != CASES:
            bad.append((name, line))
    print(" ".join([cpu, *how]) + ": " + ", ".join(f"{v} {k}" for k, v in total.items()) +
          f"; {len(bad)} files differ")
    for name, line in bad[:12]:
        print("  " + line)
        path = next(f for f in files if os.path.basename(f) == name + ".json.bin")
        shown = subprocess.run([tool, *options, "--show", "1", path],
                               stdout=subprocess.PIPE, text=True, check=False)
        print("\n".join("  " + s for s in shown.stdout.splitlines() if " ran " not in s))
    if how and total["lowered"] < LATER_LOWERED:
        print(f"  the translator has to run {LATER_LOWERED} of them")
        return False
    return not bad and len(lines) == len(files) and total["ran"] >= LATER


def main(argv):
    if not argv:
        sys.exit(__doc__)
    tool, rest = argv[0], argv[1:]
    where = find()
    if "--tests" in rest:
        where = rest[rest.index("--tests") + 1]
    if where is None:
        print("sst: no cases; scripts/fetch-m68000-tests.sh fetches them")
        return 77
    files = sorted(os.path.join(where, f) for f in os.listdir(where)
                   if f.endswith(".json.bin"))
    if len(files) != FILES:
        print(f"sst: {len(files)} files in {where}, and there are {FILES}")
        return 1
    if "--later" in rest:
        cpu = rest[rest.index("--later") + 1]
        good = [later(tool, how, cpu, files) for how in ([], ["--jit"])[:1 + ("--jit" in rest)]]
        return 0 if all(good) else 1
    ways = [[]]
    if "--jit" in rest:
        ways += [["--jit"], ["--jit", "--ram"]]
    good = [check(tool, way, files) for way in ways]
    return 0 if all(good) else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
