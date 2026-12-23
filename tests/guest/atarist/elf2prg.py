#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""An ELF linked at zero with --emit-relocs, as a GEMDOS program.

A program file is a 28-byte header, its text and data, and the list of the
longs in them that hold an address, so that the loader can add where it put
them: the first as an offset, the rest each as the distance from the last,
a byte, with 1 for "254 further on, and nothing there".
"""

import struct
import sys

R_68K_32 = 1
PC_RELATIVE = {4, 5, 6}  # PC32, PC16, PC8: nothing to move


def main():
    if len(sys.argv) != 3:
        sys.exit("usage: elf2prg.py IN.elf OUT.prg")
    elf = open(sys.argv[1], "rb").read()
    if elf[:6] != b"\x7fELF\x01\x02":
        sys.exit("elf2prg: not a big-endian ELF32")
    shoff = struct.unpack_from(">I", elf, 32)[0]
    shentsize, shnum, shstrndx = struct.unpack_from(">HHH", elf, 46)
    sections = [struct.unpack_from(">10I", elf, shoff + i * shentsize)
                for i in range(shnum)]
    strings = sections[shstrndx][4]

    def name(s):
        at = strings + s[0]
        return elf[at:elf.index(b"\0", at)].decode()

    by_name = {name(s): s for s in sections}
    text, data, bss = by_name[".text"], by_name[".data"], by_name.get(".bss")
    image = elf[text[4]:text[4] + text[5]] + elf[data[4]:data[4] + data[5]]
    if text[3] != 0 or data[3] != text[5]:
        sys.exit("elf2prg: the text is not at zero with the data behind it")
    if bss is not None and bss[5] != 0 and bss[3] != len(image):
        sys.exit("elf2prg: the bss does not follow the data")

    places = []
    for s in sections:
        if s[1] != 4 or not elf[strings + s[0]:].startswith((b".rela.text", b".rela.data")):
            continue
        for at in range(s[4], s[4] + s[5], 12):
            offset, info, _ = struct.unpack_from(">IIi", elf, at)
            kind = info & 0xFF
            if kind == R_68K_32:
                places.append(offset)
            elif kind not in PC_RELATIVE:
                sys.exit(f"elf2prg: relocation type {kind} at {offset:#x}: only a "
                         "long can be moved")
    places.sort()
    if any(p & 1 for p in places):
        sys.exit("elf2prg: an address at an odd place")

    fixups = struct.pack(">I", places[0] if places else 0)
    last = places[0] if places else 0
    for p in places[1:]:
        gap = p - last
        while gap > 254:
            fixups += b"\x01"
            gap -= 254
        fixups += bytes([gap])
        last = p
    if places:
        fixups += b"\0"
    header = struct.pack(">HIIIIIIH", 0x601A, text[5], data[5],
                         bss[5] if bss is not None else 0, 0, 0, 0, 0)
    open(sys.argv[2], "wb").write(header + image + fixups)


if __name__ == "__main__":
    main()
