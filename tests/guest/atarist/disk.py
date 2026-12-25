# SPDX-License-Identifier: Apache-2.0
"""Atari disks with files on them, and what is on one: a floppy disk of
720 KB, and a hard disk with a partition.

The floppy is FAT12 as an Atari ST formats it: 9 sectors a track, two sides,
80 tracks, clusters of 1 KB. The hard disk has the root sector Atari's own
driver, AHDI, describes, and FAT16 behind it. For the tests that boot an
operating system and look at what a program left behind.
"""

import re
import struct

SECTOR = 512


def _entry_name(name):
    stem, _, ext = name.upper().partition(".")
    if not 0 < len(stem) <= 8 or len(ext) > 3:
        raise ValueError(name)
    return stem.ljust(8).encode() + ext.ljust(3).encode()


class Volume:
    """A FAT file system of 12 or 16 bits: `image`, from its first sector."""

    def __init__(self, image, wide, reserved, fat, root, cluster):
        self.image = image
        self.wide = wide
        self.reserved = reserved
        self.fat = fat
        self.root = root
        self.cluster = cluster
        self.data = reserved + 2 * fat + root
        self.last = 0xFFFF if wide else 0xFFF

    def format(self, start, media):
        """The boot sector's first bytes, and the tables' first two."""
        self.image[:len(start)] = start
        for copy in range(2):
            at = (self.reserved + copy * self.fat) * SECTOR
            first = bytes((media, 0xFF, 0xFF)) + b"\xff" * self.wide
            self.image[at:at + len(first)] = first

    # --- the table ---
    def _at(self, n, copy=0):
        return ((self.reserved + copy * self.fat) * SECTOR +
                (2 * n if self.wide else n * 3 // 2))

    def _get(self, n):
        v = struct.unpack_from("<H", self.image, self._at(n))[0]
        return v if self.wide else v >> 4 if n & 1 else v & 0xFFF

    def _set(self, n, v):
        for copy in range(2):
            at = self._at(n, copy)
            if not self.wide:
                old = struct.unpack_from("<H", self.image, at)[0]
                v16 = (old & 0x000F) | v << 4 if n & 1 else (old & 0xF000) | v
            struct.pack_into("<H", self.image, at, v if self.wide else v16)

    def _cluster_at(self, n):
        return (self.data + (n - 2) * self.cluster) * SECTOR

    def _allocate(self, data):
        size = self.cluster * SECTOR
        count = max(1, (len(data) + size - 1) // size)
        clusters = (len(self.image) // SECTOR - self.data) // self.cluster
        free = []
        for n in range(2, clusters + 2):
            if self._get(n) == 0:
                free.append(n)
                if len(free) == count:
                    break
        if len(free) != count:
            raise ValueError("the disk is full")
        for i, n in enumerate(free):
            self._set(n, free[i + 1] if i + 1 < count else self.last)
            at = self._cluster_at(n)
            part = data[i * size:(i + 1) * size]
            self.image[at:at + len(part)] = part
        return free[0]

    def _chain(self, first):
        out = bytearray()
        n = first
        while 2 <= n < self.last - 0xF:
            at = self._cluster_at(n)
            out += self.image[at:at + self.cluster * SECTOR]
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
        at = (self.reserved + 2 * self.fat) * SECTOR
        return range(at, at + self.root * SECTOR, 32)

    def _inside(self, name):
        for at in self._root():
            e = self.image[at:at + 32]
            if e[:11] == _entry_name(name) and e[11] & 0x10:
                n = struct.unpack_from("<H", e, 26)[0]
                start = self._cluster_at(n)
                return range(start, start + self.cluster * SECTOR, 32)
        raise KeyError(name)

    def _where(self, path):
        folder, _, name = path.rpartition("/")
        return (self._inside(folder) if folder else self._root()), name

    def mkdir(self, name):
        first = self._allocate(b"\0" * (self.cluster * SECTOR))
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


def _parameters(sectors, cluster, reserved, root, media, fat):
    """What a boot sector begins with."""
    return (b"\x60\x38" + b"rv32cm" + b"\x12\x34\x56" +
            struct.pack("<HBHBHHBHHHH", SECTOR, cluster, reserved, 2,
                        root * SECTOR // 32, sectors, media, fat, 9, 2, 0))[:0x1E]


class Disk(Volume):
    """The floppy: a new one, or what `image` has."""

    SECTORS = 1440

    def __init__(self, image=None):
        super().__init__(bytearray(image if image is not None else
                                   self.SECTORS * SECTOR),
                         wide=False, reserved=1, fat=5, root=7, cluster=2)
        if image is None:
            self.format(_parameters(self.SECTORS, 2, 1, 7, 0xF9, 5), 0xF9)


class HardDisk(Volume):
    """The hard disk's one partition; whole() is the disk round it."""

    START = 2
    SECTORS = 16 * 1024  # 8 MB, which is a GEM partition and not a BGM

    def __init__(self, whole=None):
        at = self.START * SECTOR
        image = (bytearray(self.SECTORS * SECTOR) if whole is None else
                 bytearray(whole[at:at + self.SECTORS * SECTOR]))
        super().__init__(image, wide=True, reserved=1, fat=32, root=16, cluster=2)
        if whole is None:
            self.format(_parameters(self.SECTORS, 2, 1, 16, 0xF8, 32), 0xF8)

    def whole(self):
        root = bytearray(SECTOR)
        struct.pack_into(">I", root, 0x1C2, self.START + self.SECTORS)
        struct.pack_into(">B3sII", root, 0x1C6, 1, b"GEM", self.START, self.SECTORS)
        return bytes(root) + bytes((self.START - 1) * SECTOR) + bytes(self.image)


# --- the same disk in the two formats that are not its sectors in order ---

TRACK = 9 * SECTOR


def _pack(track):
    """As the archiver does: runs of four, and every E5."""
    out = bytearray()
    for run in re.finditer(rb"\xe5{1,65535}|([^\xe5])\1{3,65534}|.", track, re.S):
        n = len(run[0])
        out += (struct.pack(">BBH", 0xE5, run[0][0], n)
                if n >= 4 or run[0][0] == 0xE5 else run[0])
    return bytes(out) if len(out) < len(track) else track


def to_msa(image):
    """A .MSA: each track packed by itself, if that makes it any shorter."""
    out = [struct.pack(">5H", 0x0E0F, 9, 1, 0, 79)]
    for at in range(0, len(image), TRACK):
        packed = _pack(bytes(image[at:at + TRACK]))
        out += [struct.pack(">H", len(packed)), packed]
    return b"".join(out)


def to_stx(image):
    """A .STX that says of each track no more than its sectors."""
    out = [b"RSY\0" + struct.pack("<HHHBBI", 3, 0xCC, 0, 160, 2, 0)]
    for n in range(160):
        out += [struct.pack("<IIHHHBB", 16 + TRACK, 0, 9, 0, 6250,
                            n // 2 | n % 2 << 7, 0),
                bytes(image[n * TRACK:(n + 1) * TRACK])]
    return b"".join(out)


def from_stx(stx):
    """The sectors in what to_stx made."""
    return b"".join(stx[at + 16:at + 16 + TRACK]
                    for at in range(16, len(stx), 16 + TRACK))
