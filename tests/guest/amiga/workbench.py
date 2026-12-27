#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Run a Workbench's own commands on each machine that it is for.

usage: workbench.py RUNNER KICKSTARTS WORKBENCHES [--no-jit] [--keep=DIRECTORY]
                    [RUNNER OPTION...]

Both directories are their owner's: Commodore's ROMs, and its disks as .ADF, in
directories of their own or not. Those known here by their names are used, and
with no pair of them the test is skipped.

The machine starts from a disk of amigados.py's, with the Workbench's in the
second drive, and what its commands say goes into files on the first: which
processor there is, a product, a listing, a program copied from one drive to the
other. That is looked at here, and both backends must leave the same files.
A Kickstart 3.1.4 has no Workbench in it, nor has a disk of 3.0, so there is no
desktop to see; the commands and the libraries of 3.0 work all the same, and
with its Install disk the 4000/040 is given Commodore's 68040.library.
"""

import re
import struct
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
import amigados  # noqa: E402

MB = 1 << 20
V46 = r"^kick\.a{}\.4\d\.\d+(\.rom)?$"
# the ROM's name, the model, its memory, the Workbench's, what CPU says there is
MACHINES = [
    (r"1\.3 .*A500.*\.rom", "500", 1, r"v1\.3", None),
    (r"1\.3 .*A500.*\.rom", "1000,slow=512", 1, r"v1\.3", None),
    (r"1\.3 .*A500.*\.rom", "2000", 1, r"v1\.3", None),
    (r"2\.04 .*A500\+.*\.rom", "500+", 1, r"v2\.1", "68000"),
    (r"2\.05 .*A600.*\.rom", "600", 1, r"v2\.1", "68000"),
    (r"2\.04 .*A3000.*\.rom", "3000", 6, r"v2\.1", "68030 68882"),
    (V46.format(500), "500", 1, r"v3\.0", "68000"),
    (V46.format(600), "600", 1, r"v3\.0", "68000"),
    (V46.format(2000), "2000", 1, r"v3\.0", "68000"),
    (V46.format(1200), "1200", 2, r"v3\.0", "68020"),
    (V46.format(1200), "1200,fpu", 2, r"v3\.0", "68020 68882"),
    (V46.format(3000), "3000", 6, r"v3\.0", "68030 68882"),
    (V46.format(4000), "4000", 6, r"v3\.0", "68030"),
    (V46.format(4000), "4000/040", 6, r"v3\.0", "68040( 68882)?"),
]
FRAMES = 4500  # more than any of them takes
SAID = "version", "eval", "avail", "info", "list", "ed", "cpu", "patch", "end"


def script(volume, old, library):
    """1.3 has no command in its ROM, nor more than one directory a name."""
    lines = [f"{volume}:c/assign C: {volume}:c", f"assign LIBS: {volume}:libs",
             f"assign L: {volume}:l", f"assign DEVS: {volume}:devs", "failat 50"]
    if library:
        lines.append("assign LIBS: Test:libs add")
    lines += ["setpatch >Test:patch", "version >Test:version", "eval >Test:eval 355 * 113",
              "avail >Test:avail", f"list >Test:list {volume}:c", f"copy {volume}:c/ed Test:ed"]
    if not old:
        lines.append("cpu >Test:cpu")
    lines += ["info >Test:info", 'echo >Test:end "over"']
    return "".join(line + "\n" for line in lines).encode("latin-1")


def volume_of(disk):
    """The name of what is on a floppy, which is in its root."""
    root = disk[880 * amigados.SIZE:881 * amigados.SIZE]
    if disk[:3] != b"DOS" or struct.unpack(">I", root[:4])[0] != amigados.T_HEADER:
        return None
    return root[433:433 + root[432]].decode("latin-1")


def find(where, version, what):
    for path in sorted(Path(where).rglob("*.adf")) if Path(where).is_dir() else ():
        if re.search(version, path.name) and re.search(rf"\({what}\)", path.name):
            disk = path.read_bytes()
            if volume_of(disk):
                return disk
    return None


def start(runner, rom, model, ram, disks, cpu, how, options, keep):
    workbench, library = disks
    files = {"S/Startup-Sequence": script(volume_of(workbench), cpu is None, library)}
    if library:
        files["libs/68040.library"] = library
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        (tmp / "test").write_bytes(amigados.floppy("Test", files))
        (tmp / "workbench").write_bytes(workbench)
        p = subprocess.run(
            [runner, "--frontend", "amiga", "--warp", "--machine", f"model={model},drives=2",
             "--ram", str(ram * MB), "--floppy", str(tmp / "test"), "--floppy-b",
             str(tmp / "workbench"), "--fb-dump", str(tmp / "last.ppm"),
             "--keys", f"{FRAMES}:quit"] + ([how] if how else []) + options + [str(rom)],
            stdin=subprocess.DEVNULL, capture_output=True, timeout=600)
        text = (p.stdout + p.stderr).decode("latin-1")
        left = (tmp / "test").read_bytes()
        if keep:
            name = f"{model}-{rom.name[-20:]}{how}".replace(" ", "_").replace("/", "-")
            (Path(keep) / (name + ".adf")).write_bytes(left)
            if (tmp / "last.ppm").exists():
                (Path(keep) / (name + ".ppm")).write_bytes((tmp / "last.ppm").read_bytes())
    said = {}
    bad = []
    try:
        said = {name: amigados.read_file(left, name, False) for name in SAID}
    except ValueError as e:
        bad.append(f"the volume it left: {e}")
    said = {name: data for name, data in said.items() if data is not None}
    if p.returncode != 0 or (how and "backend jit" not in text):
        bad.append(f"exit {p.returncode}\n{text}")
    if said.get("end") != b"over\n":
        bad.append(f"it did not come to the end: {sorted(said)}")
    if said.get("eval", b"").strip() != b"40115":
        bad.append(f"355 * 113 is {said.get('eval')}")
    if said.get("ed") != amigados.read_file(workbench, "c/ed", False):
        bad.append("the program that it copied is another")
    if cpu and not re.match(rf"System: {cpu} *(\(|$)", said.get("cpu", b"").decode("latin-1")):
        bad.append(f"it takes the processor for {said.get('cpu')}")
    if library and b"68040 Support Code Loaded" not in said.get("patch", b""):
        bad.append(f"no 68040.library: {said.get('patch')}")
    return f"{rom.name[:40]} on a {model}, {how or 'interpreted'}", bad, said


def main():
    if len(sys.argv) < 4:
        sys.exit(__doc__)
    runner, roms, disks, *options = sys.argv[1:]
    keep = [o[7:] for o in options if o.startswith("--keep=")]
    no_jit = "--no-jit" in options
    options = [o for o in options if o != "--no-jit" and not o.startswith("--keep=")]
    jobs = []
    with ThreadPoolExecutor(8) as pool:
        for name, model, ram, version, cpu in MACHINES:
            workbench = find(disks, version, "Workbench")
            library = None
            if model.endswith("/040"):
                install = find(disks, version, "Install")
                library = install and amigados.read_file(install, "Libs/68040.library", False)
            for rom in sorted(Path(roms).iterdir()) if Path(roms).is_dir() and workbench else ():
                if not re.search(name, rom.name) or rom.stat().st_size > MB:
                    continue
                for how in [""] if no_jit else ["", "--jit"]:
                    jobs.append(pool.submit(start, runner, rom, model, ram, (workbench, library),
                                            cpu, how, options, keep and keep[0]))
        done = [j.result() for j in jobs]
    if not done:
        print(f"workbench: no Kickstart in {roms} with a Workbench in {disks}")
        sys.exit(77)
    first = {}
    failed = 0
    for what, bad, said in done:
        other = first.setdefault(what.rpartition(",")[0], said)
        bad += [f"{name}: {said.get(name)}, and {other.get(name)} interpreted"
                for name in SAID if said.get(name) != other.get(name)]
        print(f"{'FAIL' if bad else 'ok  '} {what}{': ' if bad else ''}{'; '.join(bad)}")
        failed += bool(bad)
    print(f"workbench: {len(done)} runs, {failed} failed")
    sys.exit(failed != 0)


if __name__ == "__main__":
    main()
