#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""
draw-vectors.py - inputs for fuzz-ir that are mostly vector operations.

    draw-vectors.py DIR COUNT [SEED]

Writes COUNT files into DIR, a new directory, for scripts/ir-board.sh. The
corpus grows by what the x86-64 lowering covers, and Thumb-2's has paths of
its own -- a whole group's elements in the block, by kind, width and size,
and what is left to a call -- that nothing there asks for: of the corpus's
inputs few hold a vector operation whose count is a register's.

An input is read a byte at a time (build() and one(), fuzz_ir.c): 35 bytes
of configuration, registers and a count of instructions, then each
instruction's kind and what that draws, as many as it likes. So nothing
here says where an instruction begins: one byte in three is a kind's of
vectors with their counts from a register, and the rest are random.
"""
import os
import random
import sys


def draw(rnd):
    # a window on RAM for three in four, and no input that is a kernel's
    cfg = rnd.randrange(256)
    if rnd.random() < 0.75:
        cfg = (cfg & ~0x0C) | rnd.choice((4, 12))
    head = [cfg, rnd.randrange(240)]
    head += [rnd.randrange(256) for _ in range(32)]
    # 1 to 14 instructions, or more than a lowering's tables hold parts of
    many = rnd.random() < 0.1
    head.append(rnd.randrange(24, 40) if many else rnd.randrange(14))
    body = [rnd.randrange(240, 243) if rnd.random() < 0.33 else rnd.randrange(256)
            for _ in range(rnd.randrange(24, 220) * (3 if many else 1))]
    # the first is one: its kind, and no SETPC to miss
    return bytes(head + [rnd.randrange(240, 243)] + body)


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__.split("\n\n")[1])
    out, count = sys.argv[1], int(sys.argv[2])
    rnd = random.Random(int(sys.argv[3]) if len(sys.argv) > 3 else 1)
    os.makedirs(out)  # refuses one that is there
    for i in range(count):
        with open(os.path.join(out, "v%05d" % i), "wb") as f:
            f.write(draw(rnd))


if __name__ == "__main__":
    main()
