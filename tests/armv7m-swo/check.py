#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""
check.py - the emulator's trace pin, read by GdbTrace as it would a board's.

    tests/armv7m-swo/check.py EMU GUEST.elf [emulator's options...]

GdbTrace connects to `--gdb`, sets the trace up in the guest part's registers by
itself (`--swo-config`, `--var-trace`), reads the pin at `--swo` and is asked what
it saw (session.py): on a port as the program runs, and from a file that the
emulator wrote. Each part is a GdbTrace of its own and an emulator of its own.

GDBTRACE says where GdbTrace is, tools/gdbtrace unless given, with the virtualenv
its README has one make (.venv). Exits 77, a skip, where there is none.
"""
import os
import re
import socket
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
CHECKS = {"live": 7, "record": 1, "replay": 6}


def free_ports(n):
    held = [socket.socket() for _ in range(n)]
    for s in held:
        s.bind(("127.0.0.1", 0))
    ports = [s.getsockname()[1] for s in held]
    for s in held:
        s.close()
    return ports


def part(name, tool, emu, elf, options, pin):
    """One emulator, one GdbTrace. True if all of its checks passed."""
    gdb, swo = free_ports(2)
    emu_cmd = [emu, "--frontend", "armv7m", "--gdb", str(gdb)]
    gt_cmd = [os.path.join(tool, ".venv", "bin", "python"), "-m", "gdbtrace", elf,
              "--remote", "127.0.0.1:%d" % gdb, "--no-load", "--batch",
              "--script", os.path.join(HERE, "session.py"),
              "--cpu-hz", "1000000", "--var-trace", "g_level:write+pc"]
    if name == "live":
        emu_cmd += ["--swo", str(swo)]
        gt_cmd += ["--swo", "127.0.0.1:%d" % swo, "--swo-config"]
    elif name == "record":
        emu_cmd += ["--swo", pin]
        gt_cmd += ["--swo-config"]
    else:
        gt_cmd += ["--swo-file", pin]
    env = dict(os.environ, SWO_SESSION=name, PYTHONDONTWRITEBYTECODE="1")
    with tempfile.TemporaryFile() as log:
        runner = subprocess.Popen(emu_cmd + options + [elf], stdout=log,
                                  stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL)
        try:
            r = subprocess.run(gt_cmd, cwd=tool, env=env, timeout=90, text=True,
                               stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                               stdin=subprocess.DEVNULL)
            out, status = r.stdout, r.returncode
            runner.wait(timeout=20)
        except subprocess.TimeoutExpired as e:
            out, status = "timed out: %s\n" % e, -1
        finally:
            runner.kill()
            runner.wait()
        log.seek(0)
        said = log.read().decode("latin1")
    ok = status == 0 and re.search(r"^SESSION-END %s %d checks, 0 failed$" %
                                   (name, CHECKS[name]), out, re.M)
    if name != "replay" and "SWOTRACE-HEARD" not in said:
        ok = False
    if not ok:
        print("-- %s: GdbTrace, exit %s\n%s\n-- the emulator\n%s" %
              (name, status, out[-6000:], said[-1500:]))
    print("%s %s: %d checks" % ("PASS" if ok else "FAIL", name, CHECKS[name]))
    return bool(ok)


def main():
    emu, elf = (os.path.abspath(p) for p in sys.argv[1:3])
    options = sys.argv[3:]
    tool = os.path.abspath(os.environ.get("GDBTRACE") or
                           os.path.join(ROOT, "tools", "gdbtrace"))
    if not os.path.exists(os.path.join(tool, ".venv", "bin", "python")):
        print("SKIP: no GdbTrace with a .venv at %s (GDBTRACE)" % tool)
        sys.exit(77)
    with tempfile.TemporaryDirectory() as d:
        pin = os.path.join(d, "pin.swo")
        ok = [part(p, tool, emu, elf, options, pin)
              for p in ("live", "record", "replay")]
    print("armv7m-swo: %d parts, %d failed" % (len(ok), ok.count(False)))
    sys.exit(0 if all(ok) else 1)


if __name__ == "__main__":
    main()
