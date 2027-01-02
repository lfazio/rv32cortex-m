#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""
vusb-check.py - everything a PC asks of a USB device, asked of tests/guest/vusb.c.

    vusb-check.py run EMU VUSB.bin [--full] [EMU-ARGS...]   the host's runner
    vusb-check.py usbip [PORT] [--full]     one that is running, with --usb PORT
    vusb-check.py tty /dev/ttyACM0          a board, through this PC's driver

Over USB/IP it is the PC's side itself, with no root and no kernel module: the
descriptors, the standard requests and what refuses them, a request given up
halfway, an endpoint's halt, a read that is taken back, a cable pulled out, and
bytes there and back at every length round a packet's. Through a board's port the
kernel has asked the first half, and what it found is in /sys.

Both end the guest's run, by setting its port to 1200 baud.
"""
import os
import select
import socket
import struct
import subprocess
import sys
import tempfile
import termios
import time

failures = 0
asked = 0


def check(what, ok, more=''):
    global failures, asked
    asked += 1
    failures += not ok
    print('  %s  %s%s' % ('ok  ' if ok else 'FAIL', what,
                          ' (%s)' % more if more else ''))


def sizes(packet):
    return (1, 2, 63, 64, 65, packet - 1, packet, packet + 1, 3 * packet,
            4 * packet + 7, 10000, 65536)


EPIPE, ECONNRESET = -32, -104


class Usbip:
    """A client, and as much of a PC's controller as the questions need."""

    def __init__(self, port):
        self.port = port
        self.s = None
        self.seq = 0
        self.back = {}
        self.ins = set()

    def connect(self):
        self.s = socket.create_connection(('localhost', self.port), 5)
        self.s.settimeout(5)
        self.back, self.ins = {}, set()

    def get(self, n):
        b = b''
        while len(b) < n:
            more = self.s.recv(n - len(b))
            if not more:
                raise EOFError('the server hangs up')
            b += more
        return b

    def list(self):
        """Of the devices exported, until there is one or 5 s have gone."""
        for _ in range(100):
            self.connect()
            self.s.sendall(struct.pack('>HHI', 0x111, 0x8005, 0))
            version, code, status, n = struct.unpack('>HHII', self.get(12))
            assert (version, code, status) == (0x111, 5, 0)
            if n:
                d = self.get(312)
                i = [self.get(4) for _ in range(d[311])]
                self.s.close()
                return d, i
            self.s.close()
            time.sleep(0.05)
        raise EOFError('no device')

    def attach(self, busid=b'1-1'):
        self.connect()
        self.s.sendall(struct.pack('>HHI32s', 0x111, 0x8003, 0, busid))
        status = struct.unpack('>HHI', self.get(8))[2]
        return self.get(312) if status == 0 else None

    def submit(self, ep, data=None, n=0, setup=b'\0' * 8, flags=0):
        """An URB: `data` goes out, or up to `n` bytes come in."""
        self.seq += 1
        into = data is None
        if into:
            self.ins.add(self.seq)
        else:
            n = len(data)
        self.s.sendall(struct.pack('>IIIII', 1, self.seq, 0x10002, into, ep) +
                       struct.pack('>Iiiii', flags, n, 0, -1, 0) + setup +
                       (data or b''))
        return self.seq

    def unlink(self, which):
        self.seq += 1
        self.s.sendall(struct.pack('>IIIII', 2, self.seq, 0x10002, 0, 0) +
                       struct.pack('>I24x', which))
        return self.seq

    def reply(self, seq):
        while seq not in self.back:
            h = self.get(48)
            kind, which = struct.unpack('>II', h[:8])
            status, n = struct.unpack('>ii', h[20:28])
            self.back[which] = (status, self.get(n) if kind == 3 and
                                which in self.ins else n)
        return self.back.pop(seq)

    def control(self, kind, what, value, index=0, n=0, data=None):
        if data is None and not kind & 0x80:
            data = b''
        setup = struct.pack('<BBHHH', kind, what, value, index,
                            n if data is None else len(data))
        return self.reply(self.submit(0, data, n, setup))

    def echo(self, data):
        r = [self.submit(2, n=16384) for _ in range(2)]
        w = self.submit(2, data)
        got = b''
        while len(got) < len(data):
            status, more = self.reply(r.pop(0))
            if status:
                return None
            got += more
            r.append(self.submit(2, n=16384))
        for k in r:
            self.reply(self.unlink(k))
            self.back.pop(k, None)
        return got if self.reply(w)[0] == 0 else None


def over_usbip(port, full):
    u = Usbip(port)
    packet = 64 if full else 512

    d, interfaces = u.list()
    check('the server has a device', d[256:259] == b'1-1')
    check('of its speed', d[296:300] == struct.pack('>I', 2 if full else 3))
    check('its numbers', d[300:306] == bytes.fromhex('120900020100'))
    check('a modem of two interfaces',
          [bytes(i[:3]) for i in interfaces] == [b'\2\2\0', b'\x0a\0\0'])
    check('no other one', u.attach(b'2-1') is None)
    u.s.close()
    check('it is ours', u.attach() == d)

    status, device = u.control(0x80, 6, 0x100, n=18)
    check('a device descriptor', status == 0 and len(device) == 18 and
          device[:2] == b'\x12\1')
    check('the first eight of it', u.control(0x80, 6, 0x100, n=8) ==
          (0, device[:8]))
    check('and with room for more', u.control(0x80, 6, 0x100, n=64) ==
          (0, device))
    status, config = u.control(0x80, 6, 0x200, n=255)
    check('a configuration of the length it says', status == 0 and
          len(config) == struct.unpack('<H', config[2:4])[0])
    ends = []
    at = 0
    while at < len(config):
        if config[at + 1] == 5:
            ends.append(struct.unpack('<xxBBHB', config[at:at + 7]))
        at += config[at]
    check('three endpoints, at this speed', [e[:3] for e in ends] ==
          [(0x81, 3, 16), (2, 2, packet), (0x82, 2, packet)])
    status, other = u.control(0x80, 6, 0x700, n=255)
    check("and the other speed's", status == 0 and other[1] == 7 and
          struct.unpack('<H', other[-3:-1])[0] == 576 - packet)
    check('a qualifier', u.control(0x80, 6, 0x600, n=10)[1][:2] == b'\x0a\6')
    status, text = u.control(0x80, 6, 0x302, 0x409, 255)
    check('a name', text[2:].decode('utf-16le') == "Guest's serial port")
    check('no fifth string', u.control(0x80, 6, 0x305, 0x409, 255)[0] == EPIPE)
    check('and it goes on after that', u.control(0x80, 6, 0x100, n=18) ==
          (0, device))
    check('no such request', u.control(0x40, 0x77, 1)[0] == EPIPE)

    check('not configured', u.control(0x80, 8, 0, n=1) == (0, b'\0'))
    check('and its port shut', u.reply(u.submit(2, b'x'))[0] == EPIPE)
    check('configured', u.control(0, 9, 1)[0] == 0 and
          u.control(0x80, 8, 0, n=1) == (0, b'\1'))
    check('no second configuration', u.control(0, 9, 2)[0] == EPIPE)

    line = struct.pack('<IBBB', 57600, 2, 1, 7)
    check('a line coding, said', u.control(0x21, 0x20, 0, data=line)[0] == 0)
    check('and asked', u.control(0xA1, 0x21, 0, n=7) == (0, line))
    check('DTR', u.control(0x21, 0x22, 3)[0] == 0)

    for n in sizes(packet):
        data = os.urandom(n)
        check('%u bytes and back' % n, u.echo(data) == data)

    # A read that is taken back, and what came next is the next one's.
    r = u.submit(2, n=512)
    k = u.unlink(r)
    check('a read taken back', u.reply(k)[0] == ECONNRESET and
          u.echo(b'after that') == b'after that')
    check('one that is over', u.reply(u.unlink(r))[0] == 0)

    # Given up while the guest was answering: its answer is to nobody.
    right = 0
    for k in range(300):
        setup = struct.pack('<BBHHH', 0x80, 6, 0x200, 0, 255)
        s = u.submit(0, None, 255, setup)
        u.unlink(s)
        right += u.control(0x80, 6, 0x100, n=18) == (0, device)
    u.back.clear()
    check('300 requests given up, the next answered', right == 300,
          '%u were' % right)

    check('an endpoint halted', u.control(2, 3, 0, 2)[0] == 0 and
          u.control(0x82, 0, 0, 2, 2) == (0, b'\1\0'))
    check('refuses', u.reply(u.submit(2, b'x' * 20))[0] == EPIPE)
    check('and no longer', u.control(2, 1, 0, 2)[0] == 0 and
          u.control(0x82, 0, 0, 2, 2) == (0, b'\0\0') and
          u.echo(b'y' * 20) == b'y' * 20)
    check('the other way too', u.control(2, 3, 0, 0x82)[0] == 0 and
          u.reply(u.submit(2, n=64))[0] == EPIPE and
          u.control(2, 1, 0, 0x82)[0] == 0)
    data = os.urandom(3000)
    check('and back', u.echo(data) == data)

    check('unconfigured', u.control(0, 9, 0)[0] == 0 and
          u.reply(u.submit(2, b'x'))[0] == EPIPE)
    check('and configured twice', u.control(0, 9, 1)[0] == 0 and
          u.control(0, 9, 1)[0] == 0 and u.echo(data) == data)

    # The cable, in the middle of everything.
    u.submit(2, n=512)
    u.submit(2, os.urandom(5000))
    u.submit(0, None, 255, struct.pack('<BBHHH', 0x80, 6, 0x200, 0, 255))
    u.s.close()
    check('unplugged, and there again', u.list()[0] == d and u.attach() == d)
    check('as after any reset', u.control(0x80, 8, 0, n=1) == (0, b'\0') and
          u.control(0, 9, 1)[0] == 0 and u.echo(data) == data)
    u.s.close()

    for bad in (b'GET / HTTP/1.1\r\n\r\n', struct.pack('>HHI', 0x111, 0x8004, 0)):
        u.connect()
        u.s.sendall(bad)
        try:
            u.get(1)
            said = False
        except (EOFError, ConnectionResetError):
            said = True
        check('what is no message', said)
    for bad in (struct.pack('>IIIII28x', 9, 1, 0, 0, 0),
                struct.pack('>IIIIIII20x', 1, 1, 0, 0, 2, 0, 0xFFFFFFFF),
                struct.pack('>IIIIIII20x', 1, 1, 0, 1, 15, 0, 64),
                struct.pack('>IIIIIII20x', 1, 1, 0, 7, 2, 0, 64),
                struct.pack('>IIIIIII20x', 1, 1, 0, 1, 0, 0, 64)):
        u.list()
        u.attach()
        u.s.sendall(bad)
        try:
            u.get(1)
            said = False
        except (EOFError, ConnectionResetError):
            said = True
        check('nor is this one', said)

    u.list()
    u.attach()
    u.control(0, 9, 1)
    data = os.urandom(1 << 20)
    since = time.monotonic()
    same = u.echo(data) == data
    since = time.monotonic() - since
    check('a megabyte', same, '%.0f KB/s each way' % (len(data) / since / 1e3))
    u.control(0x21, 0x20, 0, data=struct.pack('<IBBB', 1200, 0, 0, 8))


def over_a_run(emu, image, full, more):
    """A runner of our own, on a port that nobody has."""
    with socket.socket() as s:
        s.bind(('localhost', 0))
        port = s.getsockname()[1]
    with tempfile.TemporaryFile() as out:
        p = subprocess.Popen(
            [emu, '--usb', '%u%s' % (port, ':full' if full else '')] + more +
            [image], stdin=subprocess.DEVNULL, stdout=out,
            stderr=subprocess.STDOUT)
        content = False
        try:
            # a busy machine may take a while to start it; one that has ended
            # (the port taken in between, for one) says why below
            until = time.monotonic() + 30
            while p.poll() is None and time.monotonic() < until:
                try:
                    socket.create_connection(('localhost', port), 1).close()
                    break
                except OSError:
                    time.sleep(0.05)
            over_usbip(port, full)
            status = p.wait(20)
            content = True
        finally:
            ended = p.poll()
            p.kill()
            p.wait()
            out.seek(0)
            said = out.read().decode('latin-1')
            if not content:
                print('  the runner %s, and had said:\n%s' % (
                    'was running' if ended is None else
                    'had ended with %d' % ended, said))
    check('the guest is content', status == 0 and 'VUSB-END' in said and
          'FAIL' not in said and 'cause' not in said)
    speed = 'reset, %s Mb/s' % ('12' if full else '480')
    check('and saw the speed', said.count(speed) == said.count('reset, ') > 0)
    if failures:
        print(said)


def port_echo(fd, data, seconds):
    got = b''
    sent = 0
    until = time.monotonic() + seconds
    while len(got) < len(data) and time.monotonic() < until:
        r, w, _ = select.select([fd], [fd] if sent < len(data) else [], [], 0.5)
        if w:
            try:
                sent += os.write(fd, data[sent:sent + 4096])
            except BlockingIOError:
                pass
        if r:
            got += os.read(fd, 65536)
    return got


def set_line(fd, baud):
    a = termios.tcgetattr(fd)
    a[0] = a[1] = a[3] = 0
    a[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
    a[4] = a[5] = baud
    a[6][termios.VMIN] = 0
    a[6][termios.VTIME] = 0
    termios.tcsetattr(fd, termios.TCSANOW, a)


def through_a_port(port):
    name = os.path.basename(os.path.realpath(port))
    at = os.path.realpath('/sys/class/tty/%s/device/..' % name)

    def sys(what):
        with open(os.path.join(at, what)) as f:
            return f.read().strip()

    check('the PC has it', sys('idVendor') + sys('idProduct') == '12090002',
          '%s Mb/s' % sys('speed'))
    check('its names', (sys('manufacturer'), sys('product'), sys('serial')) ==
          ('rv32cortex-m', "Guest's serial port", 'VUSB0001'))
    packet = 512 if sys('speed') == '480' else 64

    for turn in range(2):
        fd = os.open(port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        set_line(fd, termios.B115200 if turn else termios.B57600)
        termios.tcflush(fd, termios.TCIOFLUSH)
        for n in sizes(packet):
            data = os.urandom(n)
            check('%u bytes and back' % n, port_echo(fd, data, 10) == data)
        if turn == 0:
            os.close(fd)
            print('  shut, and opened again')
    data = os.urandom(1 << 20)
    since = time.monotonic()
    same = port_echo(fd, data, 60) == data
    since = time.monotonic() - since
    check('a megabyte', same, '%.0f KB/s each way' % (len(data) / since / 1e3))
    set_line(fd, termios.B1200)
    os.close(fd)
    for _ in range(50):
        if not os.path.exists('/sys/class/tty/%s' % name):
            break
        time.sleep(0.1)
    check('and it is gone', not os.path.exists('/sys/class/tty/%s' % name))


def main():
    args = [a for a in sys.argv[1:] if a != '--full']
    full = '--full' in sys.argv
    if len(args) < {'run': 3, 'usbip': 1, 'tty': 2}.get(args[0] if args else '',
                                                        99):
        sys.exit(__doc__)
    try:
        if args[0] == 'run':
            over_a_run(args[1], args[2], full, args[3:])
        elif args[0] == 'usbip':
            over_usbip(int(args[1]) if len(args) > 1 else 3240, full)
        else:
            through_a_port(args[1])
    except (OSError, EOFError, AssertionError,
            subprocess.TimeoutExpired) as e:
        check('went through', False, '%s: %s' % (type(e).__name__, e))
    print('vusb-check: %u of %u' % (asked - failures, asked))
    sys.exit(failures != 0)


if __name__ == '__main__':
    main()
