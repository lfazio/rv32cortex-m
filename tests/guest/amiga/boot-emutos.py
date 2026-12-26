#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Boot EmuTOS's ROM for an Amiga, and use its desktop.

usage: boot-emutos.py RUNNER ROM [MODEL [COPYFILE.PRG]] [--no-jit]
                      [RUNNER OPTION...]

scripts/fetch-emutos.sh fetches the ROM. Three runs a backend, each looked at
by its last picture: the desktop, with its four menus and its three icons; the
menu that drops where the mouse is moved to; and what a key brings, the alert
that no disk is in the drive. Both backends must give the same pictures at the
same moment of the same frame.

With copyfile.c's program there is a hard disk too, which EmuTOS knows behind a
Gayle: a 600's and a 1200's, and not a 4000's, whose port is elsewhere. It is run from there, and what it left is looked at
here.
"""

import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "atarist"))
from disk import HardDisk  # noqa: E402

W, H = 720, 568
MENU = range(91, 103)  # the rows of its letters
DESK = range(40, 680), range(107, 484)
RUNS = {
    "desktop": "1:f10",
    "menu": "1700:@-468x-404",
    "alert": "1700:alt+,1702:a,1712:alt-",
}
# MB, and millions of instructions to the desktop and to what is asked of it
MODELS = {"500": (1, 9, 11), "500+": (1, 9, 11), "600": (1, 9, 11),
          "1000": (1, 9, 11), "2000": (1, 9, 11), "1200": (2, 16, 19),
          "3000": (4, 20, 23), "4000": (4, 20, 23),
          "4000/040": (4, 20, 23)}
LATER = "1200", "3000", "4000", "4000/040"  # whose processors nothing translates for
FILE = bytes((i * 167 + i // 251) & 0xFF for i in range(100001))


def boot(runner, rom, model, program, options, what):
    ram, first, then = MODELS[model]
    insns = first if what == "desktop" else then
    with tempfile.TemporaryDirectory() as tmp:
        ppm, image = Path(tmp) / "last.ppm", Path(tmp) / "disk"
        if program:
            disk = HardDisk()
            disk.mkdir("AUTO")
            disk.write("AUTO/COPYFILE.PRG", Path(program).read_bytes())
            disk.write("IN.BIN", FILE)
            disk.write("GONE.BIN", FILE)
            image.write_bytes(disk.whole())
            options = ["--disk", str(image), *options]
        p = subprocess.run(
            [runner, "--frontend", "amiga", "--warp", "--fb-dump", str(ppm),
             "--machine", "model=" + model, "--ram", str(ram << 20),
             "--max-insn", str(insns * 1000000), "--keys", RUNS[what],
             *options, rom],
            stdin=subprocess.DEVNULL, capture_output=True, timeout=300)
        text = (p.stdout + p.stderr).decode("latin-1")
        data = ppm.read_bytes() if ppm.exists() else b""
        if program:
            left = HardDisk(image.read_bytes())
            try:
                if left.read("IN.BIN") != FILE or left.read("OUT.BIN") != FILE:
                    sys.exit(f"boot-emutos: {what}: the file and its copy differ")
            except KeyError as e:
                sys.exit(f"boot-emutos: {what}: there is no {e} on the disk\n{text}")
            try:
                left.read("GONE.BIN")
                sys.exit(f"boot-emutos: {what}: GONE.BIN is still there")
            except KeyError:
                pass
    head = b"P6\n%d %d\n255\n" % (W, H)
    if p.returncode != 0 or not data.startswith(head):
        sys.exit(f"boot-emutos: {what}: no picture, exit {p.returncode}\n{text}")
    clocks = [s for s in text.splitlines() if "clock periods" in s]
    return data[len(head)::3], clocks, "backend jit" in text


def words(picture, rows, columns, gap=10):
    """Where there is black in those rows, columns `gap` apart being words."""
    out = []
    for x in columns:
        if any(picture[y * W + x] < 128 for y in rows):
            if out and x - out[-1][1] < gap:
                out[-1][1] = x
            else:
                out.append([x, x])
    return out


def box(a, b):
    """The smallest that has all that differs between two pictures."""
    at = [i for i in range(W * H) if a[i] != b[i]]
    if not at:
        return None
    xs = [i % W for i in at]
    return min(xs), at[0] // W, max(xs), at[-1] // W


def look(pictures):
    bad = []
    desk = pictures["desktop"]
    found = words(desk, MENU, range(W))
    if [round((b - a) / 8) for a, b in found] != [4, 4, 4, 7]:
        bad.append(f"the menus' words are at {found}, not Desk File View Options")
    grey = [desk[y * W + x] for y in DESK[1] for x in DESK[0]]
    if not 0.45 < sum(v < 128 for v in grey) / len(grey) < 0.55:
        bad.append("the desktop is not half black, half white")
    menu = box(desk, pictures["menu"])
    if menu is None or found and not (
            abs(menu[0] - found[1][0]) < 24 and menu[1] < 105 and
            200 < menu[3] < 400 and menu[2] < 400):
        bad.append(f"no menu where the mouse is, but {menu}")
    alert = box(desk, pictures["alert"])
    if alert is None or not (200 < alert[0] < 260 and 400 < alert[2] < 520 and
                             220 < alert[1] < 260 and 330 < alert[3] < 380):
        bad.append(f"no alert that the drive is empty, but {alert}")
    return bad, menu, alert


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    runner, rom, *options = sys.argv[1:]
    if not Path(rom).exists():
        print(f"boot-emutos: no {rom}: scripts/fetch-emutos.sh gets it")
        sys.exit(77)
    model = options.pop(0) if options and options[0] in MODELS else "500"
    program = options.pop(0) if options and options[0].endswith(".prg") else None
    how = [[], ["--jit"]]
    if "--no-jit" in options or model in LATER:
        options = [o for o in options if o != "--no-jit"]
        how.pop()
    with ThreadPoolExecutor(4) as pool:
        jobs = {(what, len(h)): pool.submit(boot, runner, rom, model, program,
                                            options + h, what)
                for h in how for what in RUNS}
    got = {k: j.result() for k, j in jobs.items()}
    bad, menu, alert = look({what: got[what, 0][0] for what in RUNS})
    for what in RUNS:
        if len(how) == 2:
            if not got[what, 1][2]:
                bad.append("the --jit run did not use the JIT")
            if got[what, 0][0] != got[what, 1][0]:
                bad.append(f"{what}: another picture under the JIT")
    if bad:
        sys.exit("boot-emutos: " + "; ".join(bad))
    print(f"boot-emutos: {model}: the desktop, a menu in {menu}, an alert in"
          f" {alert}, {'a file copied, ' if program else ''}{len(how)} backends")


if __name__ == "__main__":
    main()
