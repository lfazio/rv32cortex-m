#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""A directory given to --floppy is the disks in it, in the order a person
would put them, and nothing else that is there; and a file that is no disk,
or not that one, is refused and why is said.

usage: disk-directory.py RUNNER

The machine is a ROM of one instruction that branches to itself: what is
asked is what the runner makes of the option, and says as it starts.
"""

import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from disk import to_msa, to_stx  # noqa: E402

SIZE = 80 * 2 * 9 * 512
WANT = ["b (Disk 1 of 10).st", "B (Disk 2 of 10).ST", "b (disk 10 of 10).stx",
        "save 9.st", "Save 10.MSA", "save 11.adf"]


def msa(sectors=1, sides=0, first=0, last=1, tracks=(b"\xe5\0\2\0",) * 2):
    """A small .MSA, with whatever is wrong with it."""
    return (struct.pack(">5H", 0x0E0F, sectors, sides, first, last) +
            b"".join(struct.pack(">H", len(t)) + t for t in tracks))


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
            (games / name).write_bytes(
                to_msa(bytes(SIZE)) if name.endswith("MSA") else bytes(SIZE))
        (games / "b (disk 10 of 10).stx.changed").write_bytes(b"not a disk")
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
            args = [x for f in floppies for x in
                    (("--floppy-ro",) if f == "--ro" else ("--floppy", str(f)))]
            r = subprocess.run(
                [runner, "--frontend", "atari-st", "--warp", "--max-insn",
                 "1000", *args, str(rom)],
                stdin=subprocess.DEVNULL, capture_output=True, timeout=60)
            text = (r.stdout + r.stderr).decode("latin-1").replace("\r", "")
            return r.returncode, re.findall(
                r"^emu: drive A: disk (\d+) of (\d+), (.*)$", text, re.M), text

        def in_place_of_the_rom(machine, data):
            image = tmp / "TOS on a disk.st"
            image.write_bytes(data)
            r = subprocess.run([runner, "--frontend", machine, "--ram", "0x400000", "--warp",
                                "--max-insn", "1000", str(image)],
                               stdin=subprocess.DEVNULL, capture_output=True, timeout=60)
            text = (r.stdout + r.stderr).decode("latin-1").replace("\r", "")
            if "no frontend" in text:
                return None  # not in this runner
            return re.findall(r"^emu: core 0 stopped: (.*)$", text, re.M)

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
        ask("no disk", (code != 0, "no .st, .stx, .msa or .adf in" in text), (True, True))
        code, disks, text = run(many)
        ask("33 disks", (code != 0, "32 disks are the most" in text), (True, True))
        code, disks, text = run(tmp / "nothing")
        ask("no such file", (code != 0, "No such file" in text), (True, True))

        # a disk where the ROM goes: no picture would ever come
        disk = bytearray(SIZE)
        disk[0x0B:0x0D] = struct.pack("<H", 512)
        disk[0x13:0x15] = struct.pack("<H", SIZE // 512)
        machines = {m: in_place_of_the_rom(m, disk) for m in
                    ("atari-st", "atari-tt", "atari-falcon")}
        ask("an ST", machines["atari-st"] is None, False)
        for machine, said in machines.items():
            if said is not None:
                ask(f"a disk as the ROM of {machine}", said,
                    ["that is the image of a floppy, for --floppy, and not of a ROM"])
                ask(f"zeros as the ROM of {machine}", in_place_of_the_rom(machine, bytes(SIZE)),
                    [])

        # what is wrong with a file, and what the runner says of it
        zeros = b"\xe5\0\2\0"
        refused = {
            "a header alone": (msa(tracks=()), "it ends before the disk does"),
            "a track short": (msa()[:-6], "it ends before the disk does"),
            "a byte short": (msa()[:-1], "it ends before the disk does"),
            "half a length": (msa()[:-5], "it ends before the disk does"),
            "no header": (msa()[:9], "not a .MSA"),
            "no sectors": (msa(sectors=0), "describes no disk"),
            "256 sectors": (msa(sectors=256), "describes no disk"),
            "three sides": (msa(sides=2), "describes no disk"),
            "257 tracks": (msa(last=256), "describes no disk"),
            "tracks from the last": (msa(first=2), "describes no disk"),
            "the second half": (msa(first=1), "the end of a disk"),
            "a long run": (msa(tracks=(zeros, b"\xe5\0\2\1")), "longer"),
            "a byte too many": (msa(tracks=(zeros, zeros + b"a")), "longer"),
            "a short run": (msa(tracks=(b"\xe5\0\1\xff", zeros)), "shorter"),
            "an empty track": (msa(tracks=(zeros, b"")), "shorter"),
            "a run cut": (msa(tracks=(zeros, b"\xe5\0\2")), "cut short"),
            "a mark alone": (msa(tracks=(zeros, b"\xe5")), "cut short"),
        }
        disk = tmp / "disk.msa"
        for what, (data, why) in refused.items():
            disk.write_bytes(data)
            code, _, text = run(disk)
            ask(what, (code != 0, "cannot unpack" in text, why in text),
                (True, True, True))
        for what, data in {
                "two tracks": msa(),
                "two sides": msa(sides=1, tracks=(zeros,) * 4),
                "one as it is": msa(tracks=(b"\xe5" * 512, zeros)),
                "a run of none": msa(tracks=(zeros + b"\xe5\1\0\0", zeros)),
                "more after it": msa() + b"padding"}.items():
            disk.write_bytes(data)
            code, _, text = run(disk)
            ask(what, (code, "cannot" in text), (0, False))

        # the file beside: the disk's size or refused; and only once there
        for name, data in (("a.msa", to_msa(bytes(SIZE))),
                           ("a.stx", to_stx(bytes(SIZE)))):
            disk = tmp / name
            beside = tmp / (name + ".changed")
            size = SIZE if name == "a.msa" else len(data)
            disk.write_bytes(data)
            code, _, text = run(disk)
            ask(name, (code, "as it was left" in text, beside.exists()),
                (0, False, False))
            for n in (size - 1, size + 1, 0):
                beside.write_bytes(bytes(n))
                code, _, text = run(disk)
                ask(f"{name}, {n} bytes beside it",
                    (code != 0, "not that disk, changed" in text), (True, True))
            beside.write_bytes(bytes(size))
            code, _, text = run(disk)
            ask(f"{name}, left", (code, "as it was left" in text), (0, True))
            beside.chmod(0o444)
            code, _, text = run("--ro", disk)
            ask(f"{name}, left, to read",
                (code, "as it was left" in text), (0, True))
    if bad:
        sys.exit("disk-directory: " + "\n".join(bad))
    print(f"disk-directory: {len(WANT)} disks in order, alone and between two "
          f"others, {len(refused)} files refused as .MSA, what is beside one, and a "
          f"disk that is no ROM of {sum(s is not None for s in machines.values())} machines")


if __name__ == "__main__":
    main()
