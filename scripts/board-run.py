#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""
board-run.py - flash a firmware build onto its board and capture one run.

    scripts/board-run.py BUILD_DIR [SECONDS]

Flashes BUILD_DIR's firmware through its own `flash` target, resets the
board under reset, and reads the serial console until the run's
`emu-result` line (or SECONDS, default 90). Everything the board printed
goes to stdout, after two lines this script adds:

    flash rc=0 (and reset)
    WALL 14.01 s from the banner to done

WALL is the host's clock on the same run. The firmware reports its own
cycle count, and **a board figure is believed only when the two agree**:
a 32-bit counter once made the JIT look 5x faster while the run took
twice as long (CLAUDE.md).

Three ways a capture lies, each guarded:

  - a failed flash leaves the *previous* firmware running and printing
    plausible results: the flash is retried, and a failure exits 3
    rather than capturing anything;
  - the old firmware can print a whole run while the new one downloads:
    the console is drained after the flash and the board is reset
    explicitly, so only the new image's run is read;
  - more than one banner in the capture means more than one run: said
    on a line of its own.

Where the board is comes from the build: EMU_PROBE in its
CMakeCache.txt names the probe (set it whenever more than one is
attached, or probe-rs waits for a choice it cannot get), and
EMU_PLATFORM the chip. The console is the probe's virtual COM port,
opened by /dev/serial/by-id -- ttyACM numbers swap when a probe
re-enumerates. Override any of them with BOARD_PROBE, BOARD_CHIP and
BOARD_CONSOLE.

BOARD_AT=SECS:CMD runs the shell command CMD SECS after the banner's
`backend` line arrives, while the capture goes on -- something done to
the board in the middle of a run, as scripts/check-nmi-button.sh
presses the user button through the probe. Its exit status is reported
after WALL, as `AT SECS rc=N`, and its output goes to stderr.

The N6 loads through its build's `flash` target too, which is
scripts/n6-load.sh -- ST's gdbserver on the M55's access port, which
probe-rs cannot reach -- and that target *starts* the firmware, so
there is no reset after it: the console is drained before the flash
instead, and the run is whatever follows. Its console is the ST-LINK
V3's first interface. Needs pyserial, and probe-rs for the others.

The RP2350 has no serial port on its probe: its console is a ring in
SRAM (RTT), which one OpenOCD -- scripts/rp2350-openocd.sh finds it --
programs the board, restarts it and reads every 5 ms while the guest
runs. EMU_PROBE is that probe's serial, or empty for the only one. The
probe is that OpenOCD's until the capture ends, so a BOARD_AT command
cannot use it.
"""

import re
import os
import socket
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))

CHIPS = {
    "stm32f746": "STM32F746ZGTx",
    "stm32f446": "STM32F446RETx",
}
BAUD = 921600


# A run's banner, by its shape: "emu: <what> on <part> @ <N> MHz". Any
# line beginning "emu: " was taken for one, and a capped run's "emu:
# instruction cap reached" became the last banner -- everything before
# it, the real banner included, was dropped from the capture as an
# earlier run's, and the run was refused as two (BANNERS 2).
BANNER = re.compile(rb"\nemu: [^\r\n]* on [^\r\n]* @ [0-9]+ MHz")


def banners(buf):
    return [m.start() for m in BANNER.finditer(buf)]


def cache_var(build, name):
    try:
        with open(os.path.join(build, "CMakeCache.txt")) as f:
            for line in f:
                if line.startswith(name + ":"):
                    return line.split("=", 1)[1].strip()
    except OSError:
        pass
    return ""


class Rp2350:
    """The RP2350 behind one OpenOCD: flash, restart, and a console with
    pyserial's read()."""

    def __init__(self, build, probe, elf=None):
        self.elf = elf or os.path.join(build,
                                       "src/platform/rp2350/emu-rp2350.elf")
        self.probe = probe
        self.log = ""
        self.proc = self.tcl = self.rtt = None

    @staticmethod
    def free_ports(n):
        # Any two nobody has: another OpenOCD may be serving 6666.
        socks = [socket.socket() for _ in range(n)]
        for k in socks:
            k.bind(("127.0.0.1", 0))
        ports = [k.getsockname()[1] for k in socks]
        for k in socks:
            k.close()
        return ports

    def symbol(self, name):
        nm = subprocess.run(["arm-none-eabi-nm", self.elf],
                            stdout=subprocess.PIPE, universal_newlines=True)
        for line in nm.stdout.splitlines():
            f = line.split()
            if f[-1:] == [name]:
                return int(f[0], 16)
        sys.exit("board-run: no %s in %s" % (name, self.elf))

    def block(self):
        """The control block's address, from this ELF and no other: SRAM
        keeps the last firmware's through a reset, wherever that one had
        it, and a search by its identifier would find it."""
        return self.symbol("_SEGGER_RTT")

    def cmd(self, text, timeout=60.0):
        """One command over the Tcl port: (its error, its output)."""
        self.tcl.settimeout(timeout)
        self.tcl.sendall(b"catch {capture {%s}} out; set out\x1a" %
                         text.encode())
        r = b""
        while not r.endswith(b"\x1a"):
            d = self.tcl.recv(4096)
            if not d:
                raise OSError("OpenOCD went away in: " + text)
            r += d
        out = r[:-1].decode("latin-1")
        self.log += "> %s\n%s\n" % (text, out)
        return out

    def connect(self, port, deadline):
        while True:
            try:
                return socket.create_connection(("127.0.0.1", port), 1.0)
            except OSError:
                if (self.proc.poll() is not None or
                        time.time() > deadline):
                    raise
                time.sleep(0.05)

    def start(self, flash=True):
        """Program, verify, restart. False, with the log, if it did not.

        Not `flash`: an image linked for SRAM is loaded there and entered,
        and the flash keeps what it had (tests/armv7m-diff)."""
        addr = self.block()
        tcl, rtt = self.free_ports(2)
        self.ocd_log = open(self.elf + ".openocd.log", "w+")
        self.proc = subprocess.Popen(
            [os.path.join(HERE, "rp2350-openocd.sh"), "--probe", self.probe,
             "exec", "-c", "gdb_port disabled", "-c", "telnet_port disabled",
             "-c", "tcl_port %d" % tcl, "-c", "init"],
            stdout=self.ocd_log, stderr=subprocess.STDOUT)
        try:
            self.tcl = self.connect(tcl, time.time() + 15.0)
            if flash:
                out = self.cmd("program {%s} verify" %
                               os.path.abspath(self.elf), 120.0)
                if "Verified OK" not in out:
                    return False
            self.cmd("reset halt")
            if not flash:
                self.cmd("targets rp2350.cm0")
                # The verification's own code goes in the target's work
                # area, 0x20010000, which is the middle of the image:
                # without one it reads the memory back instead.
                self.cmd("rp2350.cm0 configure -work-area-size 0")
                self.cmd("load_image {%s}" % self.elf, 60.0)
                out = self.cmd("verify_image {%s}" % self.elf, 60.0)
                if "verified" not in out:
                    return False
                self.cmd("reg pc 0x%x" % self.symbol("Secure_Start"))
            for off in range(0, 16, 4):  # the last run's identifier
                self.cmd("mww 0x%x 0" % (addr + off))
            # There and nowhere behind it: another firmware's block is still
            # in the memory, and was found first when it was 92 bytes on.
            self.cmd('rtt setup 0x%x 16 "SEGGER RTT"' % addr)
            self.cmd("rtt polling_interval %d" % (5 if flash else 1))
            self.cmd("rtt server start %d 0" % rtt)
            self.rtt = self.connect(rtt, time.time() + 5.0)
            self.rtt.settimeout(0.01)
            self.cmd("targets rp2350.cm0")
            self.cmd("resume")
            # The block is there once the firmware has written it, some
            # milliseconds in; what it prints before that waits in the ring.
            for _ in range(100):
                if "Control block found" in self.cmd("rtt start"):
                    return True
                time.sleep(0.01)
        except OSError as e:
            self.log += "%s\n" % e
        return False

    def read(self, _n):
        try:
            return self.rtt.recv(4096)
        except (socket.timeout, OSError):
            return b""

    def reset_input_buffer(self):
        while self.read(4096):
            pass

    def close(self):
        if self.proc is None or self.proc.poll() is not None:
            return
        try:
            self.tcl.sendall(b"shutdown\x1a")
            self.proc.wait(5.0)
        except (OSError, AttributeError, subprocess.TimeoutExpired):
            self.proc.terminate()

    def why(self):
        self.ocd_log.seek(0)
        return (self.log + self.ocd_log.read())[-1500:]


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__.strip().splitlines()[2])
    build = sys.argv[1]
    secs = float(sys.argv[2]) if len(sys.argv) > 2 else 90.0

    probe = os.environ.get("BOARD_PROBE") or cache_var(build, "EMU_PROBE")
    platform = cache_var(build, "EMU_PLATFORM")
    n6 = platform == "stm32n6"
    rp = platform == "rp2350"
    chip = os.environ.get("BOARD_CHIP") or CHIPS.get(platform, "")
    if not rp and (not probe or (not chip and not n6)):
        sys.exit("board-run: %s names no probe (EMU_PROBE) or no known "
                 "platform (%r); set BOARD_PROBE / BOARD_CHIP" %
                 (build, platform))
    serialno = probe.split(":")[-1]
    console = os.environ.get("BOARD_CONSOLE") or (
        ("/dev/serial/by-id/usb-STMicroelectronics_STLINK-V3_%s-if01" if n6
         else "/dev/serial/by-id/usb-STMicroelectronics_STM32_STLink_%s-if02")
        % serialno)

    if rp:
        ser = Rp2350(build, probe)
    else:
        try:
            import serial
        except ImportError:
            sys.exit("board-run: needs pyserial (python3 -m pip install "
                     "pyserial)")
        ser = serial.Serial(console, BAUD, timeout=0.01)
    if n6:
        ser.reset_input_buffer()  # the flash target starts the run

    loader = None
    if n6:
        # In the background: the load starts the firmware before it
        # returns, and the console has to be read from that moment --
        # arrival times are the wall clock, and a tty left unread drops.
        loader = subprocess.Popen(["cmake", "--build", build, "--target",
                                   "flash"], stdout=subprocess.PIPE,
                                  stderr=subprocess.STDOUT,
                                  universal_newlines=True)
    if rp:
        # Built first, as the other boards' flash target does.
        r = subprocess.run(["cmake", "--build", build], text=True,
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        if r.returncode != 0 or not ser.start():
            print("FLASH FAILED rc=%d -- the board does not run this image" %
                  r.returncode)
            print(r.stdout[-400:] if r.returncode else ser.why())
            ser.close()
            sys.exit(3)
        print("flash rc=0 (and reset)")
    r = None
    for _ in range(0 if n6 or rp else 3):
        r = subprocess.run(["cmake", "--build", build, "--target", "flash"],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                           universal_newlines=True)
        if r.returncode == 0:
            break
        time.sleep(2)
    if r is not None and r.returncode != 0:
        print("FLASH FAILED rc=%d -- the board still runs the PREVIOUS "
              "image" % r.returncode)
        print(r.stdout[-400:])
        sys.exit(3)

    chunks = []  # (arrival time, offset into buf)
    buf = b""
    if n6 or rp:
        pass  # the N6's result is read after the capture
    else:
        time.sleep(0.5)
        ser.reset_input_buffer()
        reset = subprocess.Popen(["probe-rs", "reset", "--chip", chip,
                                  "--connect-under-reset", "--probe", probe],
                                 stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                 universal_newlines=True)
        # The console is read meanwhile: the reset is over before the tool
        # is, and a guest that prints 50 KB at once has filled the line's
        # buffer by then, its banner lost (etrace-data).
        while reset.poll() is None:
            d = ser.read(4096)
            if d:
                chunks.append((time.time(), len(buf)))
                buf += d
        if reset.returncode != 0:
            print("RESET FAILED rc=%d" % reset.returncode)
            print(reset.stdout.read()[-400:])
            sys.exit(3)
        print("flash rc=0 (and reset)")

    at_secs, _, at_cmd = os.environ.get("BOARD_AT", "").partition(":")
    at_proc = None
    banner_at = None

    end = time.time() + secs
    while time.time() < end:
        d = ser.read(4096)
        if d:
            chunks.append((time.time(), len(buf)))
            buf += d
        if at_cmd and banner_at is None and b"backend " in buf:
            banner_at = time.time()
        if (at_cmd and at_proc is None and banner_at is not None and
                time.time() - banner_at >= float(at_secs)):
            # Not waited for here: the console keeps being read.
            at_proc = subprocess.Popen(at_cmd, shell=True,
                                       stdout=sys.stderr, stderr=sys.stderr)
        if d:
            # The run is over: a second's grace for whatever follows --
            # once *this* run's banner has come and its result after it.
            # The flash target starts the firmware before the reset above
            # starts it again, and a guest shorter than the reset takes
            # finishes that first run meanwhile: its result, with its
            # banner cleared from the line, ended a capture one second
            # after the real run's banner (RV32 CoreMark, 1.75 s).
            b = banners(buf)
            last = b[-1] if b else -1
            if (last >= 0 and buf.find(b"emu-result", last) >= 0 and
                    time.time() + 1.0 < end):
                end = time.time() + 1.0

    if rp:
        ser.close()
    if loader is not None:
        out, _ = loader.communicate()
        if loader.returncode != 0:
            print("FLASH FAILED rc=%d -- the board still runs the PREVIOUS "
                  "image" % loader.returncode)
            print(out[-400:])
            sys.exit(3)
        print("flash rc=0 (the load started it)")

    def when(off):
        t = None
        for ts, o in chunks:
            if o <= off:
                t = ts
            else:
                break
        return t

    start = buf.rfind(b"backend ")
    done = buf.find(b"-- done --", start if start >= 0 else 0)
    # What came before the last banner was a run the flash started, not
    # this one: dropped, so its figures are not read as this run's.
    b = banners(buf)
    head = b[-1] if b else -1
    if head > 0 and buf[:head].strip():
        print("EARLIER %d bytes before the banner dropped: a run the flash "
              "target started" % head)
    if len(b) != 1:
        print("BANNERS %d -- expected exactly one run in the capture" % len(b))
    if start >= 0 and done >= 0:
        print("WALL %.2f s from the banner to done" %
              (when(done) - when(start)))
    else:
        print("WALL ?  (banner %d, done %d) -- the run did not finish "
              "inside the capture" % (start, done))
    if at_cmd:
        if at_proc is None:
            print("AT %s never ran: no banner inside the capture" % at_secs)
        else:
            print("AT %s rc=%d" % (at_secs, at_proc.wait()))
    sys.stdout.write(buf[max(head, 0):].decode("latin-1", "replace"))
    return 0


if __name__ == "__main__":
    sys.exit(main())
