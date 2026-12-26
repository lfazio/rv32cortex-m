#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Start each Kickstart there is from a floppy and from a hard disk.

usage: boot-kickstart.py RUNNER DIRECTORY [--no-jit] [--keep=DIRECTORY]
                         [RUNNER OPTION...]

DIRECTORY has the ROMs, which are Commodore's and Hyperion's and are nobody's to
have but their owners': the ones known here by the size of the image, the
version and the model in their names are used, and with none the test is skipped.

The disks are amigados.py's. A Kickstart of 2.04 or later has a shell and its
ECHO, so a Startup-Sequence makes it write a file on the disk that it started
from, a line at a time, and what is in that file is looked at here. Then, at
its prompt, a command is typed, which has to leave another.
1.3 has neither: it is asked for the picture of a hand and a disk, by its
colours. Both backends must do it in the same number of periods, but for the
block that the JIT is in when the count of instructions is reached.
"""

import re
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
import amigados  # noqa: E402

MB = 1 << 20
# the ROM's name, the model, its memory, whether it has a port for a hard disk
MACHINES = [
    (r"1\.3 .*A500.*\.rom", "500", 1, False), (r"1\.3 .*A500.*\.rom", "1000,slow=512", 1, False),
    (r"1\.3 .*A500.*\.rom", "2000", 1, False),
    (r"2\.04 .*A500\+.*\.rom", "500+", 1, False), (r"2\.05 .*A600.*\.rom", "600", 1, True),
    (r"2\.04 .*A3000.*\.rom", "3000", 6, True),
    (r"kick\.a500\.4\d\.\d+(\.rom)?$", "500", 1, False), (r"kick\.a600\.4\d\.\d+(\.rom)?$", "600", 1, True),
    (r"kick\.a2000\.4\d\.\d+(\.rom)?$", "2000", 1, False), (r"kick\.a1200\.4\d\.\d+(\.rom)?$", "1200", 2, True),
    (r"kick\.a3000\.4\d\.\d+(\.rom)?$", "3000", 6, True), (r"kick\.a4000\.4\d\.\d+(\.rom)?$", "4000", 6, True),
    (r"kick\.a4000\.4\d\.\d+(\.rom)?$", "4000/040", 6, True),
]
LATER = "1200", "3000", "4000", "4000/040"  # whose processors nothing translates for
# lines, remarks between them, and millions of instructions that both take
LONG = {"floppy": (12, 200, 7), "disk": (60, 900, 13)}
TYPED = 'echo >typed "It is 2 + 3"\n'
AT = 1500  # the frame in which it begins, when each has been waiting for a while


def said(lines):
    return "hello\n" + "".join(f"line {n} of what a Kickstart wrote\n" for n in range(lines))


def script(lines, remarks):
    return ('echo >said "hello"\n' + "; a remark, so that this is a long file ......\n" * remarks +
            "".join(f'echo >>said "line {n} of what a Kickstart wrote"\n' for n in range(lines)) +
            "echo done\n")


def keys(text, frame):
    """What --keys takes for it, on a keyboard as an American has it."""
    shifted = {">": ".", '"': "'", "+": "="}
    named = {" ": "space", "\n": "enter"}
    out = []
    for c in text:
        key = shifted.get(c, c.lower())
        steps = [named.get(key, key)]
        if key != c and c not in named:
            steps = ["shift+", *steps, "shift-"]
        for s in steps:
            out.append(f"{frame}:{s}")
            frame += 4
    return ",".join(out)


BLOCK = 1000  # periods that one may take
# of 1.3's hand and disk: white, black, blue-grey and the disk's blue
HAND = {(255, 255, 255), (0, 0, 0), (119, 119, 204), (187, 187, 187)}


def start(runner, rom, model, ram, disk, how, options, keep):
    what = f"{rom.name[:40]} on a {model}, {disk or 'no disk'}, {how or 'interpreted'}"
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        args = [runner, "--frontend", "amiga", "--warp", "--machine", "model=" + model,
                "--ram", str(ram * MB), "--fb-dump", str(tmp / "last.ppm")]
        insns = 8
        if disk:
            make = amigados.floppy if disk == "floppy" else amigados.hard_disk
            lines, remarks, insns = LONG[disk]
            files = {"S/Startup-Sequence": script(lines, remarks).encode()}
            (tmp / disk).write_bytes(make("Test", files))
            args += ["--" + disk, str(tmp / disk), "--keys", keys(TYPED, AT)]
        p = subprocess.run(args + ["--max-insn", str(insns * 1000000)] +
                           ([how] if how else []) + options + [str(rom)],
                           stdin=subprocess.DEVNULL, capture_output=True, timeout=600)
        text = (p.stdout + p.stderr).decode("latin-1")
        picture = (tmp / "last.ppm").read_bytes() if (tmp / "last.ppm").exists() else b""
        if keep:
            name = f"{model}-{rom.name[-20:]}-{disk}{how}".replace(" ", "_").replace("/", "-")
            (Path(keep) / (name + ".ppm")).write_bytes(picture)
        clock = re.search(r"clock periods (\d+)", text)
        bad = None
        if p.returncode != 0 or not picture or not clock:
            bad = f"exit {p.returncode}\n{text}"
        elif how and "backend jit" not in text:
            bad = "the JIT was not used"
        elif not disk:
            data = picture[-720 * 568 * 3:]
            colours = {tuple(data[i:i + 3]) for i in range(0, len(data), 3)}
            if not HAND <= colours or len(colours) > 5:
                bad = f"not the picture of a hand and a disk: {sorted(colours)}"
        else:
            try:
                left = (tmp / disk).read_bytes()
                for name, want in ("said", said(lines)), ("typed", TYPED.split('"')[1] + "\n"):
                    got = amigados.read_file(left, name, disk == "disk")
                    if got != want.encode():
                        bad = f"it left {got if got is None else len(got)} of {len(want)} bytes " \
                              f"in {name}, {re.findall(r'frames [0-9]+', text)}"
            except ValueError as e:
                bad = f"the volume it left: {e}"
    return what, bad, clock and clock[1]


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    runner, where, *options = sys.argv[1:]
    keep = [o[7:] for o in options if o.startswith("--keep=")]
    no_jit = "--no-jit" in options
    options = [o for o in options if o != "--no-jit" and not o.startswith("--keep=")]
    jobs = []
    with ThreadPoolExecutor(8) as pool:
        for rom in sorted(Path(where).iterdir()) if Path(where).is_dir() else ():
            for name, model, ram, hard in MACHINES:
                if not re.search(name, rom.name) or rom.stat().st_size > MB:
                    continue
                old = "v1.3" in rom.name
                for disk in [None] if old else ["floppy", "disk"] if hard else ["floppy"]:
                    for how in [""] if no_jit or model in LATER else ["", "--jit"]:
                        jobs.append(pool.submit(start, runner, rom, model, ram, disk, how,
                                                options, keep and keep[0]))
        done = [j.result() for j in jobs]
    if not done:
        print(f"boot-kickstart: no Kickstart in {where}")
        sys.exit(77)
    clocks = {}
    failed = 0
    for what, bad, clock in done:
        first = clocks.setdefault(what.rpartition(",")[0], clock)
        if not bad and abs(int(clock) - int(first)) > BLOCK:
            bad = f"{clock} periods, {first} interpreted"
        print(f"{'FAIL' if bad else 'ok  '} {what}{': ' + bad if bad else ''}")
        failed += bad is not None
    print(f"boot-kickstart: {len(done)} runs, {failed} failed")
    sys.exit(failed != 0)


if __name__ == "__main__":
    main()
