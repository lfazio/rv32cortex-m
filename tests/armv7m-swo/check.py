#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""
check.py - the emulator's trace pin, read by GdbTrace as it would a board's.

    tests/armv7m-swo/check.py EMU GUEST.elf [emulator's options...]

GdbTrace connects to `--gdb`, sets the trace up in the guest part's registers by
itself (`--swo-config`, `--etm-config`, `--var-trace`), reads the pin at `--swo` and is
asked what it saw: the DWT's and the ITM's (session.py), and with them every
instruction that the ETM tells of (instructions.py). On a port as the program runs,
from a file that the emulator wrote, and of the parallel port (`--trace-port`). Each
part is a GdbTrace of its own and an emulator of its own, and they run beside each
other: a replay after what it reads.

GDBTRACE says where GdbTrace is, tools/gdbtrace unless given, with the virtualenv
its README has one make (.venv). Exits 77, a skip, where there is none.
"""
import os
import re
import socket
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
CHECKS = {"live": 7, "record": 1, "replay": 6,
          "etm": 8, "etm-port": 8, "etm-record": 1, "etm-replay": 8}
CHAINS = (("live",), ("record", "replay"), ("etm",), ("etm-port",),
          ("etm-record", "etm-replay"))


def free_ports(n):
    held = [socket.socket() for _ in range(n)]
    for s in held:
        s.bind(("127.0.0.1", 0))
    ports = [s.getsockname()[1] for s in held]
    for s in held:
        s.close()
    return ports


def part(name, tool, emu, elf, options, pin, ports):
    """One emulator, one GdbTrace. True if all of its checks passed."""
    gdb, swo = ports
    etm = name.startswith("etm")
    emu_cmd = [emu, "--frontend", "armv7m", "--gdb", str(gdb)]
    gt_cmd = [os.path.join(tool, ".venv", "bin", "python"), "-m", "gdbtrace", elf,
              "--remote", "127.0.0.1:%d" % gdb, "--no-load", "--batch",
              "--script", os.path.join(HERE, "instructions.py" if etm else "session.py"),
              "--cpu-hz", "1000000", "--var-trace", "g_level:write+pc"]
    if etm:
        gt_cmd += ["--etm-config"]
    if etm and name != "etm-port":
        gt_cmd += ["--etm-port", "swo", "--etm-stall"]
    if name == "etm-port":
        emu_cmd += ["--trace-port", str(swo)]
        gt_cmd += ["--trace", "127.0.0.1:%d" % swo, "--swo-config"]
    elif name == "etm-record":
        # It asks for a port to read, whoever reads: nobody is at this one.
        emu_cmd += ["--swo", pin]
        gt_cmd += ["--swo", "127.0.0.1:%d" % swo]
    elif name == "etm":
        emu_cmd += ["--swo", str(swo)]
        gt_cmd += ["--swo", "127.0.0.1:%d" % swo]
    elif name == "live":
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
    if "replay" not in name and "SWOTRACE-HEARD" not in said:
        ok = False
    if not ok:
        print("-- %s: GdbTrace, exit %s\n%s\n-- the emulator\n%s" %
              (name, status, out[-6000:], said[-1500:]))
    print("%s %s: %d checks" % ("PASS" if ok else "FAIL", name, CHECKS[name]), flush=True)
    return bool(ok)


def main():
    emu, elf = (os.path.abspath(p) for p in sys.argv[1:3])
    options = sys.argv[3:]
    tool = os.path.abspath(os.environ.get("GDBTRACE") or
                           os.path.join(ROOT, "tools", "gdbtrace"))
    if not os.path.exists(os.path.join(tool, ".venv", "bin", "python")):
        print("SKIP: no GdbTrace with a .venv at %s (GDBTRACE)" % tool)
        sys.exit(77)
    ports = free_ports(2 * len(CHECKS))  # together: none is given twice
    ports = {p: ports[2 * i:2 * i + 2] for i, p in enumerate(CHECKS)}
    with tempfile.TemporaryDirectory() as d, ThreadPoolExecutor(len(CHAINS)) as pool:
        def chain(parts):
            pin = os.path.join(d, parts[0] + ".swo")
            return [part(p, tool, emu, elf, options, pin, ports[p]) for p in parts]

        ok = sum(pool.map(chain, CHAINS), [])
    print("armv7m-swo: %d parts, %d failed" % (len(ok), ok.count(False)))
    sys.exit(0 if all(ok) else 1)


if __name__ == "__main__":
    main()
