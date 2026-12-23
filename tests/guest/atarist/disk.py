# SPDX-License-Identifier: Apache-2.0
"""A 720 KB floppy disk with files on it, and what is on one.

FAT12 as an Atari ST formats it: 9 sectors a track, two sides, 80 tracks,
clusters of 1 KB. For the tests that boot EmuTOS and look at what a program
left behind.
"""

import struct

SECTOR = 512
SECTORS = 1440
RESERVED = 1
FAT = 5
ROOT = 7
CLUSTER = 2
DATA = RESERVED + 2 * FAT + ROOT


def _entry_name(name):
    stem, _, ext = name.upper().partition(".")
    if not 0 < len(stem) <= 8 or len(ext) > 3:
        raise ValueError(name)
    return stem.ljust(8).encode() + ext.ljust(3).encode()


class Disk:
    def __init__(self, image=None):
        if image is not None:
            self.image = bytearray(image)
            return
        self.image = bytearray(SECTORS * SECTOR)
        # jump, name, serial, then the BIOS parameter block
        self.image[0:0x1E] = (
            b"\x60\x38" + b"rv32cm" + b"\x12\x34\x56" +
            struct.pack("<HBHBHHBHHHH", SECTOR, CLUSTER, RESERVED, 2,
                        ROOT * SECTOR // 32, SECTORS, 0xF9, FAT, 9, 2, 0))[:0x1E]
        for copy in range(2):
            at = (RESERVED + copy * FAT) * SECTOR
            self.image[at:at + 3] = b"\xf9\xff\xff"

    # --- the table ---
    def _get(self, n):
        at = RESERVED * SECTOR + n * 3 // 2
        v = self.image[at] | self.image[at + 1] << 8
        return v >> 4 if n & 1 else v & 0xFFF

    def _set(self, n, v):
        for copy in range(2):
            at = (RESERVED + copy * FAT) * SECTOR + n * 3 // 2
            old = self.image[at] | self.image[at + 1] << 8
            new = (old & 0x000F) | v << 4 if n & 1 else (old & 0xF000) | v
            self.image[at:at + 2] = struct.pack("<H", new)

    def _allocate(self, data):
        size = CLUSTER * SECTOR
        count = max(1, (len(data) + size - 1) // size)
        free = [n for n in range(2, (SECTORS - DATA) // CLUSTER + 2)
                if self._get(n) == 0][:count]
        if len(free) != count:
            raise ValueError("the disk is full")
        for i, n in enumerate(free):
            self._set(n, free[i + 1] if i + 1 < count else 0xFFF)
            at = (DATA + (n - 2) * CLUSTER) * SECTOR
            part = data[i * size:(i + 1) * size]
            self.image[at:at + len(part)] = part
        return free[0]

    def _chain(self, first):
        out = bytearray()
        n = first
        while 2 <= n < 0xFF0:
            at = (DATA + (n - 2) * CLUSTER) * SECTOR
            out += self.image[at:at + CLUSTER * SECTOR]
            n = self._get(n)
            if len(out) > len(self.image):
                raise ValueError("a chain that does not end")
        return bytes(out)

    # --- directories: the root, or one level below it ---
    def _put_entry(self, where, entry):
        for at in where:
            if self.image[at] in (0, 0xE5):
                self.image[at:at + 32] = entry
                return
        raise ValueError("the directory is full")

    def _root(self):
        at = (RESERVED + 2 * FAT) * SECTOR
        return range(at, at + ROOT * SECTOR, 32)

    def _inside(self, name):
        for at in self._root():
            e = self.image[at:at + 32]
            if e[:11] == _entry_name(name) and e[11] & 0x10:
                n = struct.unpack_from("<H", e, 26)[0]
                start = (DATA + (n - 2) * CLUSTER) * SECTOR
                return range(start, start + CLUSTER * SECTOR, 32)
        raise KeyError(name)

    def _where(self, path):
        folder, _, name = path.rpartition("/")
        return (self._inside(folder) if folder else self._root()), name

    def mkdir(self, name):
        first = self._allocate(b"\0" * (CLUSTER * SECTOR))
        self._put_entry(self._root(), _entry_name(name) + b"\x10" + bytes(14) +
                        struct.pack("<HI", first, 0))
        inside = self._inside(name)
        for dots, at in ((b".", first), (b"..", 0)):
            self._put_entry(inside, dots.ljust(11) + b"\x10" + bytes(14) +
                            struct.pack("<HI", at, 0))

    def write(self, path, data):
        where, name = self._where(path)
        first = self._allocate(data)
        self._put_entry(where, _entry_name(name) + b"\0" + bytes(14) +
                        struct.pack("<HI", first, len(data)))

    def read(self, path):
        where, name = self._where(path)
        for at in where:
            e = self.image[at:at + 32]
            if e[0] not in (0, 0xE5) and e[:11] == _entry_name(name):
                first, size = struct.unpack_from("<HI", e, 26)
                return self._chain(first)[:size]
        raise KeyError(path)
