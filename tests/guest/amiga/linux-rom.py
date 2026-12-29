#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""The ROM that starts Linux on an Amiga 4000, with a kernel that is not one.

    linux-rom.py RUNNER LINUX.rom BOOTINFO.elf [--no-jit]

bootinfo.c says where it was put and what it was told, on machines of several
memories; and a disk that has nothing to start is refused in words. With both
backends.
"""
import os
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
MKDISK = os.path.join(HERE, "..", "..", "..", "boot", "amiga", "mkdisk.py")
LINE = "console=ttyS0 a=line of=its own"
MB = 1 << 20

runner, rom, elf = sys.argv[1:4]
BACKENDS = ((),) if "--no-jit" in sys.argv[4:] else ((), ("--jit",))
bad = []


def run(disk, ram, machine="", *options):
    # Bounded by its instructions; the seconds are for a runner that hangs. The
    # disk that is not there is waited for through 100 million of them, 97 s of
    # a Debug build, and 100 were allowed.
    command = [runner, "--frontend", "amiga", "--warp", "--ram", str(ram),
               "--machine", "model=4000/040" + machine, "--max-insn", "200000000",
               *options, *(["--disk", disk] if disk else []), rom]
    r = subprocess.run(command, capture_output=True, stdin=subprocess.DEVNULL,
                       timeout=900, check=False)
    return r.returncode, r.stdout.decode("latin-1").replace("\r", "")


def expect(what, text, wanted):
    for w in wanted:
        if w not in text:
            bad.append(what)
            print(f"FAIL {what}: no {w!r} in\n{text}")
            return
    print(f"ok {what}")


def told(board, chip, pal):
    """What the kernel says it was told, of so much memory."""
    base = 0x08000000 - board * MB
    hz = (50 if pal else 60) << 24
    return "\n".join([
        "BOOTINFO", f"base {base:08x}", "empty 00000000", "data loaded and read",
        "tag 00000001 00000001", "tag 00000002 00000004", "tag 00000003 00000004",
        "tag 00000004 00000004", "tag 00008000 0000000b", "tag 00008006 00000003",
        f"tag 00008002 {chip * 1024:08x}", f"tag 00008003 {hz:08x}",
        f"tag 00008004 {hz:08x}", f"tag 00008005 {709379 if pal else 715909:08x}",
        "tag 00008007 001e0000", f"tag 00000005 {base:08x} {board * MB:08x}",
        f"tag 00000007 {LINE}", "END", ""])


with tempfile.TemporaryDirectory() as tmp, ThreadPoolExecutor(1) as beside:
    no_disk = beside.submit(run, None, 18 * MB)  # a long wait: beside the rest
    disk, other = os.path.join(tmp, "disk.img"), os.path.join(tmp, "other.img")
    root = os.path.join(tmp, "root.img")
    with open(root, "wb") as f:
        f.write(bytes(range(256)) * 4096)
    subprocess.run([sys.executable, MKDISK, disk, elf, LINE, root], check=True)
    whole = open(disk, "rb").read()
    if whole.count(bytes(range(256)) * 4096) != 1:
        bad.append("the root file system is on the disk")

    OVER = "loadlinux: the machine was started again, and stops here\n"
    for name, ram, machine, board, chip, pal in (
            ("16 MB", 18 * MB, "", 16, 2048, True),
            ("4 MB, NTSC", 6 * MB, ",ntsc", 4, 2048, False),
            ("8 MB and a board's", 14 * MB, "", 12, 2048, True),
            ("chip memory of 1 MB", 9 * MB, ",chip=1024", 8, 1024, True)):
        for backend in BACKENDS:
            code, text = run(disk, ram, machine, *backend)
            expect(f"{name}{' ' + backend[0] if backend else ''}", text,
                   [told(board, chip, pal), OVER])
            if code != 0:
                bad.append(f"{name} ends with {code}")

    def refused(name, change, why, ram=18 * MB):
        data = bytearray(whole)
        change(data)
        with open(other, "wb") as f:
            f.write(data)
        code, text = run(other, ram)
        expect(name, text, [f"loadlinux: {why}\n"])
        if "BOOTINFO" in text or code != 0:
            bad.append(f"{name}: {code}")

    PART = 2 * 4 * 32 * 512  # the first partition
    refused("no partition table", lambda d: d.__setitem__(0, 0),
            "the hard disk has no partition")
    refused("a table with no partition", lambda d: d.__setitem__(512, 0),
            "the hard disk has no partition")
    refused("no kernel in it", lambda d: d.__setitem__(PART, 0),
            "the first partition has no kernel in it")
    refused("no ELF", lambda d: d.__setitem__(PART + 512, 0),
            "what is on the disk is no kernel for this processor")
    refused("another processor's", lambda d: d.__setitem__(PART + 512 + 19, 0xF3),
            "what is on the disk is no kernel for this processor")
    refused("too large for the memory", lambda d: None,
            "there is not the memory for this kernel", 3 * MB)

    code, text = no_disk.result()
    expect("no disk", text, ["loadlinux: the hard disk does not answer\n"])
    # the same table further down, which is where some programs put it
    data = bytearray(whole)
    data[5 * 512:6 * 512] = data[:512]
    data[:512] = bytes(512)
    with open(other, "wb") as f:
        f.write(data)
    code, text = run(other, 18 * MB)
    expect("a table in the sixth block", text, [told(16, 2048, True), OVER])

if bad:
    sys.exit(f"{len(bad)} wrong: " + "; ".join(bad))
print("LINUX-ROM-END")
