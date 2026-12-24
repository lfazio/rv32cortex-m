#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""A directory given to --floppy is the disks in it, in the order a person
would put them, and nothing else that is there.

usage: disk-directory.py RUNNER

The machine is a ROM of one instruction that branches to itself: what is
asked is what the runner makes of the option, and says as it starts.
"""

import re
import subprocess
import sys
import tempfile
from pathlib import Path

SIZE = 80 * 2 * 9 * 512
WANT = ["b (Disk 1 of 10).st", "B (Disk 2 of 10).ST", "b (disk 10 of 10).stx",
        "save 9.st"]


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    runner = sys.argv[1]
    bad = []

    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        rom = tmp / "rom.img"
        rom.write_bytes(bytes.fromhex("0000800000e00008" "60fe") + bytes(246))
        games = tmp / "a game"
        games.mkdir()
        for name in reversed(WANT):
            (games / name).write_bytes(bytes(SIZE))
        (games / "readme.txt").write_text("not a disk")
        (games / ".hidden.st").write_bytes(bytes(SIZE))
        (games / "older").mkdir()
        (games / "older" / "Disk 0.st").write_bytes(bytes(SIZE))
        empty = tmp / "empty"
        empty.mkdir()
        many = tmp / "many"
        many.mkdir()
        for i in range(33):
            (many / f"{i}.st").write_bytes(bytes(SIZE))

        def run(*floppies):
            args = [x for f in floppies for x in ("--floppy", str(f))]
            r = subprocess.run(
                [runner, "--frontend", "atari-st", "--warp", "--max-insn",
                 "1000", *args, str(rom)],
                stdin=subprocess.DEVNULL, capture_output=True, timeout=60)
            text = (r.stdout + r.stderr).decode("latin-1").replace("\r", "")
            return r.returncode, re.findall(
                r"^emu: drive A: disk (\d+) of (\d+), (.*)$", text, re.M), text

        def ask(what, got, want):
            if got != want:
                bad.append(f"{what}: {got!r}, not {want!r}")

        def listed(names):
            return [(str(i + 1), str(len(names)), n) for i, n in enumerate(names)]

        code, disks, text = run(games)
        ask("a directory", (code, disks), (0, listed(WANT)))
        code, disks, text = run(games / WANT[3], games, games / WANT[0])
        ask("with others", (code, disks),
            (0, listed([WANT[3], *WANT, WANT[0]])))
        code, disks, text = run(games / WANT[0])
        ask("one disk", (code, disks), (0, []))
        code, disks, text = run(empty)
        ask("no disk", (code != 0, "no .st or .stx in" in text), (True, True))
        code, disks, text = run(many)
        ask("33 disks", (code != 0, "32 disks are the most" in text), (True, True))
        code, disks, text = run(tmp / "nothing")
        ask("no such file", (code != 0, "No such file" in text), (True, True))
    if bad:
        sys.exit("disk-directory: " + "\n".join(bad))
    print("disk-directory: 4 disks in order, alone and between two others, "
          "and three refusals")


if __name__ == "__main__":
    main()
