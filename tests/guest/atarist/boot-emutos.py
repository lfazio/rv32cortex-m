#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Boot EmuTOS on the emulated Atari ST, TT or Falcon and run a program from
its disk.

usage: boot-emutos.py RUNNER ROM.img PROGRAM.PRG [--tt|--falcon]
                      [--disk=msa|stx[,left|,nowhere]] [RUNNER OPTION...]

The disk is made here, with the program in its AUTO folder and a file for
it to read. What the program printed on the serial port is checked, then
the file it left on the disk: that one never went through the program's own
reading of it. EmuTOS is fetched by scripts/fetch-emutos.sh.

--disk= gives the machine that disk as a .MSA or a .STX, which the runner
does not write on: what the program left is in NAME.changed, beside it. With
",left" it starts from such a file, and the .MSA or .STX is an empty disk;
with ",nowhere" the directory cannot be written in, the program sees no
difference, and the runner says that nothing is kept.

--tt is an Atari TT, and --falcon a Falcon, with a hard disk that has the
same file on it, and what the program left on that one is looked at too.
PROGRAM is autotest.c's, or for a Falcon falcon.c's, which leaves nothing.
"""

import os
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from disk import Disk, HardDisk, from_stx, to_msa, to_stx  # noqa: E402

BEGIN, END = "ATARI-ST-AUTOTEST\n", "ATARI-ST-AUTOTEST-END\n"
FALCON_BEGIN, FALCON_END = "FALCON-TEST\n", "FALCON-TEST-END\n"
CHECKS = 16
FALCON_CHECKS = 16
ON_STE = 4  # more, of its sound
ON_FALCON = 3  # which has all but a volume control
ON_FPU = 6  # and of a coprocessor, which the ROM has to have found
ON_DISK = 5  # and of the files on a hard disk


def stream(x, n):
    """autotest.c's next(), which is Marsaglia's 32-bit xorshift."""
    out = bytearray()
    for _ in range(n):
        x ^= x << 13 & 0xFFFFFFFF
        x ^= x >> 17
        x ^= x << 5 & 0xFFFFFFFF
        out.append(x & 0xFF)
    return bytes(out)


def main():
    if len(sys.argv) < 4:
        sys.exit(__doc__)
    runner, rom, program, *options = sys.argv[1:]
    # one with a hard disk, and how much RAM
    big = {"--tt": ("atari-tt", 8), "--falcon": ("atari-falcon", 4)}.get(
        options[0] if options else "")
    if big:
        options.pop(0)
    kind, how = "st", ""
    if options and options[0].startswith("--disk="):
        kind, _, how = options.pop(0)[len("--disk="):].partition(",")
    # what the file of each kind is, and the one it leaves
    pack, keep, unkeep = {
        "st": (bytes, bytes, bytes), "msa": (to_msa, bytes, bytes),
        "stx": (to_stx, to_stx, from_stx)}[kind]
    machine = ",".join(options).split(",")
    checks = CHECKS + (ON_FALCON if big and big[0] == "atari-falcon" else
                        ON_STE if big or "model=ste" in machine else 0) + \
        (ON_DISK if big else 0) + \
        (ON_FPU if any(o.startswith("fpu") for o in machine) else 0)
    begin, end = BEGIN, END
    its_own = Path(program).stem.endswith("falcon")
    if its_own:
        begin, end, checks = FALCON_BEGIN, FALCON_END, FALCON_CHECKS
    if not Path(rom).exists():
        print(f"boot-emutos: no {rom}: scripts/fetch-emutos.sh gets it")
        sys.exit(77)
    disk = Disk()
    disk.mkdir("AUTO")
    disk.write("AUTO/AUTOTEST.PRG", Path(program).read_bytes())
    disk.write("DATA.BIN", stream(2463534242, 100003))
    hard = HardDisk()  # which a system that knows it starts from
    hard.mkdir("AUTO")
    hard.write("AUTO/AUTOTEST.PRG", Path(program).read_bytes())
    hard.write("DATA.BIN", stream(2463534242, 100003))

    with tempfile.TemporaryDirectory() as tmp:
        image = Path(tmp) / f"disk.{kind}"
        changed = image if kind == "st" else Path(f"{image}.changed")
        given = pack(Disk().image if how == "left" else disk.image)
        image.write_bytes(given)
        if how == "left":
            changed.write_bytes(keep(disk.image))
        drive_c = Path(tmp) / "hard.img"
        drive_c.write_bytes(hard.whole())
        if how == "nowhere":
            os.chmod(tmp, 0o555)
            if os.access(tmp, os.W_OK):
                print("boot-emutos: this user writes where nobody may")
                sys.exit(77)
        which = ([big[0], "--ram", str(big[1] << 20), "--disk", str(drive_c)]
                 if big else ["atari-st"])
        run = subprocess.run(
            [runner, "--frontend", *which, "--warp", "--floppy", str(image),
             "--max-insn", "400000000", *options, rom],
            stdin=subprocess.DEVNULL, capture_output=True,
            timeout=600)  # a TT's is three minutes of a build with no -O
        os.chmod(tmp, 0o755)
        after = unkeep(changed.read_bytes()) if changed.exists() else b""
        same = kind == "st" or image.read_bytes() == given
        hard = HardDisk(drive_c.read_bytes())

    text = run.stdout.decode("latin-1").replace("\r\n", "\n").replace("\r", "\n")
    report = run.stderr.decode("latin-1") + text
    print(text)
    bad = []
    if run.returncode != 0:
        bad.append(f"the runner exited with {run.returncode}")
        print(run.stderr.decode("latin-1"))
    if begin not in text or end not in text:
        bad.append("the program did not run to its end")
    else:
        lines = text[text.index(begin):text.index(end)].splitlines()
        ok = sum(line.startswith("  ok ") for line in lines)
        if ok != checks or any("FAIL" in line for line in lines):
            bad.append(f"{ok} checks passed of {checks}")
    if not same:
        bad.append(f"the .{kind} itself was written on")
    if how != "nowhere" and "emu: cannot" in report:
        bad.append("the runner could not do something")
    if "capped=1" in report:
        bad.append("the run was stopped by its cap")

    try:
        if its_own:
            pass
        elif how == "nowhere":
            if after or "cannot keep what is written in" not in report:
                bad.append("that nothing is kept was not said")
        elif Disk(after).read("OUT.BIN") != stream(88172645, 37768):
            bad.append("OUT.BIN on the disk is not what the program wrote")
        if big and not its_own and hard.read("OUT.BIN") != stream(88172645, 37768):
            bad.append("OUT.BIN on the hard disk is not what the program wrote")
    except (IndexError, KeyError, ValueError) as e:
        bad.append(f"the disk afterwards: {e!r}")
    if bad:
        sys.exit("boot-emutos: " + "; ".join(bad))
    print(f"boot-emutos: {checks} checks" +
          ("" if its_own else f", and the file on the .{kind} disk"))


if __name__ == "__main__":
    main()
