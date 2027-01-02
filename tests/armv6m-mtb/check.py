#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""
check.py - the emulated Cortex-M0+'s trace buffer, read by GdbTrace as a board's.

    tests/armv6m-mtb/check.py EMU GUEST.elf [emulator's options...]

GdbTrace connects to `--gdb`, finds the MTB by the ROM table, sets it up with the
program's buffer and has it stop the core each time that is full (`--mtb
--mtb-autohalt`); session.py asks what it made of the packets.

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
CHECKS = 8


def main():
    emu, elf = (os.path.abspath(p) for p in sys.argv[1:3])
    tool = os.path.abspath(os.environ.get("GDBTRACE") or
                           os.path.join(ROOT, "tools", "gdbtrace"))
    python = os.path.join(tool, ".venv", "bin", "python")
    if not os.path.exists(python):
        print("SKIP: no GdbTrace with a .venv at %s (GDBTRACE)" % tool)
        sys.exit(77)
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        port = s.getsockname()[1]
    with tempfile.TemporaryFile() as log:
        runner = subprocess.Popen(
            [emu, "--frontend", "armv6m", "--gdb", str(port)] + sys.argv[3:] + [elf],
            stdout=log, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL)
        try:
            r = subprocess.run(
                [python, "-m", "gdbtrace", elf, "--remote", "127.0.0.1:%d" % port,
                 "--no-load", "--batch", "--script", os.path.join(HERE, "session.py"),
                 "--cpu-hz", "1000000", "--mtb", "--mtb-autohalt"],
                cwd=tool, env=dict(os.environ, PYTHONDONTWRITEBYTECODE="1"), timeout=150,
                text=True, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT)
            out, status = r.stdout, r.returncode
            runner.wait(timeout=20)
        except subprocess.TimeoutExpired as e:
            out, status = "timed out: %s\n" % e, -1
        finally:
            runner.kill()
            runner.wait()
        log.seek(0)
        said = log.read().decode("latin1")
    # And that the program ran to its end, once it was let go.
    ok = (status == 0 and "MTB-END" in said and
          re.search(r"^SESSION-END %d checks, 0 failed$" % CHECKS, out, re.M))
    if not ok:
        print("-- GdbTrace, exit %s\n%s\n-- the emulator\n%s" %
              (status, out[-6000:], said[-1500:]))
    print("%s armv6m-mtb: %d checks" % ("PASS" if ok else "FAIL", CHECKS))
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
