#!/usr/bin/env python3
"""Read or set the UV-5R Mini KISS TNC's frequency, bandwidth and TX power over KISS SETHARDWARE (6).

The sub-commands are MeshCore's KISS modem protocol. Talks to the radio over a serial port (the programming cable)
or over TCP (tools/ble_serial.py's localhost:5005 for Bluetooth). Run it before kissattach / LinBPQ open the port,
or between sessions: one program at a time can have a serial port.

  kissradio.py /dev/ttyUSB0 get
  kissradio.py /dev/ttyUSB0 set 144.800 --bw 12.5 --power low
  kissradio.py tcp:localhost:5005 info
  kissradio.py /dev/ttyUSB0 raw raw.txt        (receive diagnostics: the last packet's FIFO words, as the chip gave them)

Needs pyserial for a serial port (pip install pyserial).
"""
import argparse
import socket
import struct
import sys
import time

FEND, FESC, TFEND, TFESC = 0xC0, 0xDB, 0xDC, 0xDD
SETHW = 0x06
ERRORS = {1: 'invalid length', 2: 'invalid parameter', 3: 'no callback', 5: 'unknown command', 7: 'TX busy',
          8: 'unsupported'}


def kiss(cmd, data):
    out = bytearray([FEND, cmd])
    for b in data:
        out += bytes([FESC, TFEND]) if b == FEND else bytes([FESC, TFESC]) if b == FESC else bytes([b])
    out.append(FEND)
    return bytes(out)


class Link:
    def __init__(self, where, baud):
        if where.startswith('tcp:'):
            _, host, port = where.split(':')
            self.s = socket.create_connection((host, int(port)), timeout=0.2)
            self.read = lambda: self._sock_read()
            self.write = self.s.sendall
        else:
            import serial
            self.p = serial.Serial(where, baud, timeout=0.2)
            self.read = lambda: self.p.read(256)
            self.write = self.p.write
        self.buf, self.cur, self.esc = [], None, False

    def _sock_read(self):
        try:
            return self.s.recv(256)
        except socket.timeout:
            return b''

    def frames(self, data):
        for b in data:
            if b == FEND:
                if self.cur:
                    self.buf.append(bytes(self.cur))
                self.cur = []
                continue
            if self.cur is None:
                continue
            if b == FESC:
                self.esc = True
                continue
            if self.esc:
                b = FEND if b == TFEND else FESC if b == TFESC else b
                self.esc = False
            self.cur.append(b)

    def ask(self, sub, args=b'', answer=None, timeout=2.0):
        """send a sub-command, return the answer's bytes after its code (data frames meanwhile are skipped);
        a Set is answered with its Get's answer"""
        want = answer if answer is not None else sub | 0x80
        self.write(kiss(SETHW, bytes([sub]) + args))
        end = time.time() + timeout
        while time.time() < end:
            self.frames(self.read())
            while self.buf:
                f = self.buf.pop(0)
                if len(f) < 2 or f[0] != SETHW:
                    continue
                if f[1] == 0xF1:
                    code = f[2] if len(f) > 2 else 0
                    raise SystemExit(f'error: {ERRORS.get(code, code)}')
                if f[1] == want:
                    return f[2:]
        raise SystemExit('no answer: is the KISS TNC app open?')


def show_radio(d, p):
    freq, bw = struct.unpack_from('<II', d)
    print(f'frequency {freq / 1e6:.4f} MHz  bandwidth {bw / 1e3:g} kHz ({"narrow" if bw <= 18750 else "wide"})  '
          f'power {"HIGH" if p[0] >= 34 else "LOW"} ({p[0]} dBm nominal)')


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('port', help='/dev/ttyUSB0, COM5, or tcp:HOST:PORT')
    ap.add_argument('--baud', type=int, default=115200)
    sub = ap.add_subparsers(dest='what', required=True)
    sub.add_parser('get', help='frequency, bandwidth, power')
    s = sub.add_parser('set', help='tune: MHz, and optionally bandwidth and power')
    s.add_argument('mhz', type=float, nargs='?')
    s.add_argument('--bw', type=float, help='kHz: 12.5 narrow, 25 wide')
    s.add_argument('--power', choices=['high', 'low'])
    sub.add_parser('info', help='name, version, counters, battery, RSSI, channel busy')
    w = sub.add_parser('raw', help="the last packet's raw FIFO words (receive diagnostics), into a file")
    w.add_argument('file', nargs='?', default='raw.txt')
    a = ap.parse_args()

    link = Link(a.port, a.baud)
    if a.what == 'set':
        if a.mhz is None and a.bw is not None:
            freq = struct.unpack_from('<I', link.ask(0x0B))[0]
        else:
            freq = round(a.mhz * 1e6) if a.mhz is not None else None
        if freq is not None:
            link.ask(0x09, struct.pack('<II', freq, round(a.bw * 1000) if a.bw else 0), answer=0x8B)
        if a.power:
            link.ask(0x0A, bytes([37 if a.power == 'high' else 30]), answer=0x8C)
    if a.what == 'raw':
        d = link.ask(0x40)
        n, flags, data = d[0], list(d[1:9]), d[9:]
        words = [data[i] | data[i + 1] << 8 for i in range(0, 2 * n, 2)]
        text = (f'words {n}\nflags per receiver (NRZI hi-lo-msb, lsb, lo-hi-msb, lsb; direct same) {flags}\n'
                + '\n'.join(' '.join(f'{x:04x}' for x in words[i:i + 16]) for i in range(0, len(words), 16)) + '\n')
        open(a.file, 'w').write(text)
        print(text)
        print(f'saved to {a.file}')
        return
    if a.what in ('get', 'set'):
        show_radio(link.ask(0x0B), link.ask(0x0C))
    else:
        name = link.ask(0x16).decode('ascii', 'replace')
        ver = link.ask(0x11)[0]
        rx, tx, err = struct.unpack('<III', link.ask(0x12))
        mv = struct.unpack('<H', link.ask(0x13))[0]
        rssi = struct.unpack('<b', link.ask(0x0D))[0]
        busy = link.ask(0x0E)[0]
        print(f'{name}, protocol {ver}')
        show_radio(link.ask(0x0B), link.ask(0x0C))
        print(f'received {rx}  sent {tx}  FCS errors {err}  battery {mv} mV  RSSI {rssi} dBm  '
              f'channel {"busy" if busy else "free"}')


if __name__ == '__main__':
    sys.exit(main())
