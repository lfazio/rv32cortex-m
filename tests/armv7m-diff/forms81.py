#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""forms81.py - the scalar instructions ARMv8.1-M adds, and what is a bit
away from each.

forms.py asks after the choices the manual names. Here every bit of every
instruction's second halfword is turned over, and those of the first that
leave it in its own space, so what is asked is also which words are no
instruction at all. Prints one word a line for `mvegen.py --enc-file`:

    forms81.py > words
    run.py --suite mve --board n6 --mve '--enc-file words'

Left out: what only Secure code has (VSCCLRM, VLLDM, VLSTM, the FPCXT
registers), since an N6 out of reset is Secure and the emulator is not
anything.
"""

import sys

LOW = 0x000FFFFF        # the operands of the first halfword, all the second
SECOND = 0x0000FFFF

FORMS = [
    # the conditional selects
    (0xEA528103, LOW), (0xEA529103, LOW), (0xEA52A103, LOW), (0xEA52B103, LOW),
    # shifts of two registers by a constant: LSLL and its kind, then the
    # saturating and rounding ones, then those of one register
    (0xEA52130F, LOW), (0xEA52131F, LOW), (0xEA52132F, LOW), (0xEA52133F, LOW),
    (0xEA53130F, LOW), (0xEA53131F, LOW), (0xEA53132F, LOW), (0xEA53133F, LOW),
    (0xEA521F0F, LOW), (0xEA521F1F, LOW), (0xEA521F2F, LOW), (0xEA521F3F, LOW),
    # and by a register
    (0xEA52430D, LOW), (0xEA52432D, LOW), (0xEA53430D, LOW), (0xEA53432D, LOW),
    (0xEA53438D, LOW), (0xEA5343AD, LOW), (0xEA524F0D, LOW), (0xEA524F2D, LOW),
    # CLRM; its other bits are other instructions
    (0xE89F000F, SECOND), (0xE89F9000, SECOND), (0xE89F0000, 0),
    (0xE8BF000F, 0),
    # the system registers of the FP unit, in memory and in a register
    (0xED912F80, 0x00C0FFFF), (0xED914F80, 0x00C0FFFF),
    (0xEDD18F80, 0x00C0FFFF), (0xEDD1AF80, 0x00C0FFFF),
    (0xEDA12F81, 0x00C0FFFF), (0xEC618F81, 0x00C0FFFF),
    (0xEDC1AF80, 0x00C0FFFF), (0xED814F80, 0x00C0FFFF),
    (0xEEF11A10, SECOND), (0xEEF21A10, SECOND), (0xEEFC1A10, SECOND),
    (0xEEFD1A10, SECOND), (0xEEE12A10, SECOND), (0xEEE22A10, SECOND),
    (0xEEEC2A10, SECOND), (0xEEED2A10, SECOND),
    # the FP instructions, in the widths FPv5-SP does without
    (0xEE022910, LOW | 0xF00000), (0xEE122910, LOW | 0xF00000),
    (0xED912901, 0x0070FFFF), (0xED812901, 0x0070FFFF),
    (0xEC912902, 0x0070FFFF), (0xEC812902, 0x0070FFFF),
    (0xFEB02AE2, LOW | 0xF00000), (0xFEB02A62, LOW | 0xF00000),
    (0xEE322983, LOW | 0xF00000), (0xEE354B06, LOW | 0xF00000),
    (0xEEA22983, LOW | 0xF00000), (0xEE854B06, LOW | 0xF00000),
    (0xEEB129E2, LOW), (0xEEB04BC5, LOW), (0xEEB42962, LOW), (0xEEB54BC0, LOW),
    (0xEEB32A62, LOW), (0xEEB24BE2, LOW), (0xEEB72BC5, LOW), (0xEEB84BE2, LOW),
    (0xEEBD2BC5, LOW), (0xEEB829E2, LOW), (0xEEBA4BED, LOW), (0xEEBA2A65, LOW),
    (0xFEBC2BC5, LOW), (0xFEB84B45, LOW), (0xEEB72962, LOW),
    (0xFE054B06, LOW | 0xF00000), (0xFE322983, LOW | 0xF00000),
    (0xFE854B06, LOW | 0xF00000), (0xFE8229C3, LOW | 0xF00000),
    (0xEEB74B00, LOW), (0xEEB72900, LOW), (0xEEB04B45, LOW),
    (0xEC432B14, LOW), (0xEC532B14, LOW), (0xEE242B10, LOW | 0xF00000),
    (0xEE342B10, LOW | 0xF00000),
    # starting a loop: not its offsets, which go somewhere
    (0xF042E001, 0x003F27FE), (0xF002E001, 0x003F27FE), (0xF00FE001, 0x003027FE),
    (0xF012E801, 0x003F27FE),
    # the branch futures, which may do nothing
    (0xF0C2C001, 0x0F7F2FFE), (0xF142E001, 0x0F7F0FFE), (0xF0EE8801 | 0x4000, 0),
]


def main():
    out = {}
    for w, flip in FORMS:
        out[w] = 1
        for b in range(32):
            if flip >> b & 1:
                out[w ^ 1 << b] = 1
    # every condition, every register number and every system register
    for op in range(4):
        for f in range(16):
            for sh in (0, 4, 8, 16):
                out[(0xEA528103 | op << 12) & ~(15 << sh) | f << sh] = 1
    for base in (0xEA52430D, 0xEA53432D, 0xEA524F0D, 0xEA524F2D):
        for f in range(16):
            for sh in (12, 16) if base & 0xE00 == 0xE00 else (12,):
                out[base & ~(15 << sh) | f << sh] = 1
    for base in (0xEEF11A10, 0xEEE12A10):
        for f in range(16):
            out[base & ~(15 << 16) | f << 16] = 1
        for f in (13, 15):
            for reg in (1, 2, 12, 13):
                out[base & ~0xFF000 | reg << 16 | f << 12] = 1
    for base in (0xED910F80, 0xED810F80):
        for f in range(16):
            out[base | (f >> 3) << 22 | (f & 7) << 13] = 1
    # the shifts by a constant, of a pair and of one
    for t in range(4):
        for f in range(16):
            out[0xEA501F0F | t << 4 | f << 16] = 1
        for f in range(8):
            out[0xEA53110F | t << 4 | f << 9] = 1
            out[0xEA51130F | t << 4 | f << 17] = 1
    # fixed point of a halfword, whose five bits say more than sixteen
    for op in (0xEEBA0840, 0xEEBB0840, 0xEEBE0840, 0xEEBF0840):
        for fmt in (1, 2, 3):
            for i in list(range(0, 32, 3)) + [15, 16, 17, 31]:
                out[op | fmt << 8 | (i & 1) << 5 | i >> 1 | 0x2000] = 1
                out[op | fmt << 8 | (i & 1) << 5 | i >> 1 | 0x2080] = 1
    # lists of FP registers by how many words, the base written back
    for op in (0xECB10A00, 0xECA10A00, 0xED310A00, 0xED210A00):
        for first in (0, 0x00400000, 0x00006000, 0x0040E000):
            for n in (1, 31, 32, 33, 63, 64, 65, 100, 128, 200, 255):
                out[op | first | n] = 1
                out[op | first | 0x100 | n] = 1
    for base in (0xF042E001, 0xF042C001, 0xF002E001, 0xF012E801):
        for f in range(16):
            if base != 0xF042C001 or f in (0, 13, 14):
                out[base & ~(15 << 16) | f << 16] = 1
    for w in out:
        secure = (
            (w & 0xFFBF0F00) == 0xEC9F0A00 or (w & 0xFFBF0F00) == 0xEC9F0B00 or
            (w & 0xFFEF0F10) in (0xEEEE0A10, 0xEEEF0A10) or
            ((w & 0xFE401F80) in (0xEC400F80,) and w >> 13 & 7 >= 6))
        if not secure:
            print("%08x:r1" % w)


if __name__ == "__main__":
    sys.exit(main())
