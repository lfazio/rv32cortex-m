#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""pmu_words.inc: an instruction of each row of the MVE table in each of its sizes,
signed and not, at the top of a pair and at its bottom, for pmu.c to have counted.
Three registers in none of which another is, and r0 to r9 alone."""

import random
import sys

import mvegen

mve = mvegen.mve


def words(rng):
    for row in mve.TABLE:
        if row.op == "VPST":
            continue  # pmu.S has it, with something in its block
        seen = set()
        for _ in range(600):
            w = row.random(rng, False)
            if mve.decode(w) is not row:
                continue
            if row.op in ("VCMP", "VCMPF"):
                w &= ~0x0040E000  # a compare, and not a VPT
            if any(n > 9 for _, n in mvegen.core_regs(row, w)):
                continue
            q = [w >> n & 7 for n in (13, 17, 1)]
            if len(set(q)) < 3 and row.op not in ("VMOVRR", "VMOVQQ"):
                continue
            if row.op[:4] in ("VLD2", "VLD4", "VST2", "VST4") and q[0] > 4:
                continue
            addresses = "H" in mvegen.letters(row)
            what = (row.lane(w), w >> 28 & 1, w >> (21 if addresses else 12) & 1)
            if what not in seen:
                seen.add(what)
                yield w, addresses, row.op
            if len(seen) >= 4:
                break


def main(path):
    with open(path, "w", encoding="ascii") as f:
        f.write("/* Written by pmugen.py. */\n"
                "static const struct {\n    uint32_t w;\n    uint8_t addresses;\n"
                "} k_words[] = {\n")
        for w, addresses, op in words(random.Random(5)):
            f.write("    {0x%08Xu, %du}, /* %s */\n" % (w, addresses, op))
        f.write("};\n")


if __name__ == "__main__":
    main(sys.argv[1])
