#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Run romtest.c's ROM on the emulated Amiga, interpreted and translated.

usage: romtest.py RUNNER ROM [--no-jit] [RUNNER OPTION...]

The disk is made here: 1,760 sectors, each of Marsaglia's xorshift from a seed
of its own, which the program reads through its own reading of the cells. It
writes a track, and that one is looked at here. Both backends must print the
same, their figures of time with it, take the same number of instructions and
periods, and leave the same disk.
"""

import re
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

BEGIN, END = "AMIGA-ROM-TEST\n", "AMIGA-ROM-TEST-END\n"
CHECKS = 54
SECTORS = 11
WRITTEN, SEED = 159, 5000  # the track, and its first sector's


def stream(x):
    """128 words of romtest.c's next()."""
    out = bytearray()
    for _ in range(128):
        x ^= x << 13 & 0xFFFFFFFF
        x ^= x >> 17
        x ^= x << 5 & 0xFFFFFFFF
        out += x.to_bytes(4, "big")
    return bytes(out)


def disk(written):
    seeds = [1 + i for i in range(160 * SECTORS)]
    if written:
        seeds[WRITTEN * SECTORS:] = [SEED + s for s in range(SECTORS)]
    return b"".join(map(stream, seeds))


def run(runner, rom, options):
    with tempfile.TemporaryDirectory() as tmp:
        adf = Path(tmp) / "disk.adf"
        adf.write_bytes(disk(False))
        p = subprocess.run(
            [runner, "--frontend", "amiga", "--warp", "--ram", str(3 << 20),
             "--floppy", str(adf), "--max-insn", "60000000", *options, rom],
            stdin=subprocess.DEVNULL, capture_output=True, timeout=300)
        after = adf.read_bytes()
    text = (p.stdout + p.stderr).decode("latin-1").replace("\r", "")
    bad = []
    if p.returncode != 0:
        bad.append(f"the runner exited with {p.returncode}")
    if BEGIN not in text or END not in text:
        bad.append("the program did not run to its end")
    said = text[text.find(BEGIN):text.find(END)] if not bad else text
    ok = len(re.findall(r"^(?:track \d+)?  ok ", said, re.M))
    if ok != CHECKS or "FAIL" in said or "\nfailures 0\n" not in said:
        bad.append(f"{ok} checks passed of {CHECKS}")
    if after != disk(True):
        bad.append(f"track {WRITTEN} of the disk is not what the program wrote")
    counts = [re.search(e, text) for e in (r"retired=(\d+)", r"clock periods (\d+)")]
    if None in counts or "capped=0" not in text:
        bad.append("no counts of a run that ended")
    return text, said, [c and c.group(1) for c in counts], bad


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    runner, rom, *options = sys.argv[1:]
    how = [[], ["--jit"]]
    if "--no-jit" in options:
        options.remove("--no-jit")
        how.pop()
    with ThreadPoolExecutor() as pool:
        runs = list(pool.map(lambda h: run(runner, rom, options + h), how))
    bad = []
    for h, (text, said, counts, wrong) in zip(how, runs):
        same = h != [] and said == runs[0][1] and not wrong
        print("--jit: the same" if same else text if wrong else said)
        bad += [f"{' '.join(h) or 'interpreted'}: {w}" for w in wrong]
        if h and "backend jit" not in text:
            bad.append("the --jit run did not use the JIT")
        if said != runs[0][1] or counts != runs[0][2]:
            bad.append(f"the backends differ: {counts}, {runs[0][2]}")
    if bad:
        sys.exit("romtest: " + "; ".join(bad))
    print(f"romtest: {CHECKS} checks, {len(runs)} backends,"
          f" {runs[0][2][0]} instructions, {runs[0][2][1]} periods")


if __name__ == "__main__":
    main()
