#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Run romtest.c's ROM on the emulated Amiga, interpreted and translated.

usage: romtest.py RUNNER ROM MODEL[,OPTION=VALUE...] [--no-jit] [RUNNER OPTION...]

The disk is made here: 1,760 sectors, each of Marsaglia's xorshift from a seed
of its own, which the program reads through its own reading of the cells. It
writes a track, and that one is looked at here. Both backends must print the
same, their figures of time with it, take the same number of instructions and
periods, and leave the same disk. What depends on the model the program only
says, and it is held here to what that model has.
"""

import re
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

BEGIN, END = "AMIGA-ROM-TEST\n", "AMIGA-ROM-TEST-END\n"
CHECKS = 40
SECTORS = 11

# What the Hardware Reference Manual, its appendix C on the ECS, and Commodore's
# description of Lisa say of the chips; Gayle's numbers are the A600's and the
# A1200's (NetBSD's), and every bit is one where nothing answers. The times are
# in E clocks, for 1,500 turns of a loop: a 68000's by its manual, for which the
# loop is 28 periods and four of its five words are read at even slots; from a
# 68020 on they are this emulator's, a range that a wrong bus would leave.
SLOW = {"with no planes": (5900, 6300), "with 4 of low resolution": (5900, 6300),
        "with 5": (6600, 7400), "with 6": (7600, 8900), "with 2 of high": (5900, 6300),
        "with 4 of high": (12500, 16500), "from the other memory, with those": (5900, 6200),
        "how far into one": (100, 125)}


def faster(most, by, into, high=(1500, 5000)):
    """The same of a processor that takes 1/by of the time, to 1/most."""
    return {k: (lo // most, hi // by + 1) for k, (lo, hi) in SLOW.items()} | \
        {"with 4 of high": high, "how far into one": into}


MODELS = {
    # chip KB, slow KB, chips repeated, its board, by the processor, Agnus,
    # Denise, Gayle; the times
    "500": (512, 512, 1, True, 0, 0x00, 0xFF, 0xFF, SLOW),
    "500+": (1024, 0, 1, True, 0, 0x20, 0xFC, 0xFF, SLOW),
    "600": (1024, 0, 0, True, 0, 0x20, 0xFC, 0xD0, SLOW),
    "1000": (512, 512, 1, True, 0, 0x00, 0xFF, 0xFF, SLOW),
    "2000": (512, 512, 1, True, 0, 0x00, 0xFF, 0xFF, SLOW),
    "1200": (2048, 0, 0, True, 0, 0x23, 0xF8, 0xD1, faster(8, 4, (20, 40))),
    # where a Gayle would say what it is there is a register of Gary's, at nought
    "3000": (2048, 0, 0, False, 2, 0x20, 0xFC, 0x00, faster(14, 7, (12, 30))),
    "4000": (2048, 0, 0, False, 2, 0x23, 0xF8, 0x00, faster(14, 7, (12, 30))),
    "4000/040": (2048, 0, 0, False, 2, 0x23, 0xF8, 0x00, faster(30, 18, (6, 20), (600, 2000))),
}


# The chips' memory, the slow, and 2 MB more.
RAM = {m: v[0] + v[1] + 2048 for m, v in MODELS.items()}


def expected(model):
    chip, slow, again, board, near, agnus, denise, gayle, times = MODELS[model]
    want = {"KB of chip memory": chip, "KB of the slow": slow,
            "whether the chips are where there is no more of it": again,
            "a board of memory": 0xE6 if board else 0xFF,
            "its maker": 2011 if board else 0, "MB there": 2 if board else 0,
            "MB by the processor": near, "Agnus": agnus, "Denise": denise,
            "Gayle": gayle}
    return {k: (v, v) for k, v in want.items()} | times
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


def run(runner, rom, model, options):
    with tempfile.TemporaryDirectory() as tmp:
        adf = Path(tmp) / "disk.adf"
        adf.write_bytes(disk(False))
        p = subprocess.run(
            [runner, "--frontend", "amiga", "--warp", "--machine", "model=" + model,
             "--ram", str(RAM[model.split(",")[0]] << 10), "--floppy", str(adf),
             "--max-insn", "60000000", *options, rom],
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
    want = expected(model.split(",")[0])
    are = dict(re.findall(r"^  is (.+): (\d+)$", said, re.M))
    bad += [f"{k}: {are.get(k, 'not said')}, not {lo} to {hi}"
            for k, (lo, hi) in want.items() if not lo <= int(are.get(k, -1)) <= hi]
    bad += [f"{k} is not expected" for k in are if k not in want]
    if after != disk(True):
        bad.append(f"track {WRITTEN} of the disk is not what the program wrote")
    counts = [re.search(e, text) for e in (r"retired=(\d+)", r"clock periods (\d+)")]
    if None in counts or "capped=0" not in text:
        bad.append("no counts of a run that ended")
    return text, said, [c and c.group(1) for c in counts], bad


def main():
    if len(sys.argv) < 4 or sys.argv[3].split(",")[0] not in MODELS:
        sys.exit(__doc__)
    runner, rom, model, *options = sys.argv[1:]
    how = [[], ["--jit"]]
    if "--no-jit" in options:
        options.remove("--no-jit")
        how.pop()
    elif MODELS[model.split(",")[0]][-1] is not SLOW:
        how.pop()  # nothing translates for a 68020 or a later one
    with ThreadPoolExecutor() as pool:
        runs = list(pool.map(lambda h: run(runner, rom, model, options + h), how))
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
