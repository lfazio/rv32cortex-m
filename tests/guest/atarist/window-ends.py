#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""window-ends.py EMU - an emulator with a window can be stopped.

Ctrl-C at its terminal, SIGTERM, and the window's close button. SDL takes
the first two for itself unless told not to and makes them the third, which
left the guest running: from the first window until 2026-12-24 nothing but
SIGQUIT and SIGKILL stopped it.

SDL's dummy drivers, so no display is needed. Nobody can press the close
button of a window that is not there, so SDL is given its signals back by
its own variable, and SIGTERM is that button.
"""

import os
import pty
import select
import signal
import struct
import sys
import tempfile
import time

QUIT = b"emu: window closed"


def rom(path):
    """192 KB at FC0000: a stack, a pc, and a branch to itself there."""
    with open(path, "wb") as f:
        f.write(struct.pack(">IIH", 0x8000, 0xFC0008, 0x60FE).ljust(192 << 10, b"\0"))


def run(emu, image, how, env):
    """Its wait status and what it printed; None if it had to be killed."""
    pid, tty = pty.fork()
    if pid == 0:
        os.environ.update(SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy", **env)
        os.execv(emu, [emu, "--frontend", "atari-st", image])
    out = b""
    start = time.monotonic()
    told = False
    while time.monotonic() - start < 20:
        if select.select([tty], [], [], 0.05)[0]:
            try:
                out += os.read(tty, 65536)
            except OSError:
                pass
        # A second after it says it runs: the window opens with a frame.
        if not told and b"backend" in out and time.monotonic() - start > 1:
            told = True
            if how == "ctrl-c":
                os.write(tty, b"\x03")
            else:
                os.kill(pid, signal.SIGTERM)
        done, status = os.waitpid(pid, os.WNOHANG)
        if done:
            return (status if told else None), out
    os.kill(pid, signal.SIGKILL)
    os.waitpid(pid, 0)
    return None, out


def main():
    emu = os.path.abspath(sys.argv[1])
    bad = 0
    with tempfile.TemporaryDirectory() as d:
        image = os.path.join(d, "loop.img")
        rom(image)
        for name, how, env, want in (
            ("Ctrl-C", "ctrl-c", {}, lambda s: os.WIFSIGNALED(s) and os.WTERMSIG(s) == 2),
            ("SIGTERM", "term", {}, lambda s: os.WIFSIGNALED(s) and os.WTERMSIG(s) == 15),
            ("the close button", "term", {"SDL_NO_SIGNAL_HANDLERS": "0"},
             lambda s: os.WIFEXITED(s) and os.WEXITSTATUS(s) == 0),
        ):
            status, out = run(emu, image, how, env)
            ok = status is not None and want(status)
            ok = ok and (QUIT in out) == (name == "the close button")
            print(f"{name}: {'ended it' if ok else 'DID NOT END IT'} (status {status})")
            if not ok:
                bad += 1
                print(out.decode(errors="replace")[-600:])
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
