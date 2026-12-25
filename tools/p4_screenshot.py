#!/usr/bin/env python3
# SimpleGo - p4_screenshot.py
# SPDX-License-Identifier: AGPL-3.0
#
# Screenshots and UI test commands for the ESP32-P4 boards over their
# console port, for test builds with CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE (see
# devices/esp32p4_common/ui/ui_test.c for the commands). A board whose console
# is a UART behind a USB bridge needs its baud rate: --baud 2000000.
#
#   python tools/p4_screenshot.py shot COM14 out.png [--redact X,Y,W,H ...]
#       one screenshot
#
#   python tools/p4_screenshot.py serve COM14 LOG CMDS SHOTDIR
#       keeps the port open: writes the serial log to LOG, sends every new
#       line appended to the file CMDS, and saves screenshots to SHOTDIR.
#       In CMDS:
#         shot NAME [X,Y,W,H ...]   screenshot NAME.png, the rectangles
#                                   painted over (a network name, say)
#         dump NAME N [X,Y,W,H ...] the board's series of N screenshots
#                                   (ui_test.c: series), NAME_00.png on
#         wait MS                   pause before the next line
#         anything else             sent to the board as it is
#
# Opening the port does not reset the board (DTR and RTS stay low).

import argparse
import base64
import os
import sys
import time

import serial
from PIL import Image, ImageDraw


def open_port(port: str, baud: int = 115200) -> serial.Serial:
    s = serial.Serial()
    s.port = port
    s.baudrate = baud
    s.timeout = 0.05
    s.dtr = False
    s.rts = False
    s.open()
    return s


def decode(w: int, h: int, data: bytes, bpp: int = 16) -> Image.Image:
    """The board's run-length code: runs of a u16 count (LE) and a pixel,
    RGB565 (u16 LE) or, at 24 bit, its blue, green and red bytes."""
    px = bytearray()
    if bpp == 24:
        for i in range(0, len(data) - 4, 5):
            run = data[i] | data[i + 1] << 8
            px += bytes((data[i + 4], data[i + 3], data[i + 2])) * run
    else:
        for i in range(0, len(data) - 3, 4):
            run = data[i] | data[i + 1] << 8
            v = data[i + 2] | data[i + 3] << 8
            r = (v >> 11) & 0x1F
            g = (v >> 5) & 0x3F
            b = v & 0x1F
            px += bytes(((r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2))) * run
    if len(px) != w * h * 3:
        raise ValueError(f'screenshot has {len(px) // 3} pixels, expected {w * h}')
    return Image.frombytes('RGB', (w, h), bytes(px))


def redact(img: Image.Image, rects) -> Image.Image:
    d = ImageDraw.Draw(img)
    for x, y, w, h in rects:
        d.rectangle((x, y, x + w - 1, y + h - 1), fill=(60, 60, 66))
    return img


def parse_rects(items):
    out = []
    for it in items:
        x, y, w, h = (int(v) for v in it.split(','))
        out.append((x, y, w, h))
    return out


class Shot:
    """Collects SHOT lines from the serial stream."""

    def __init__(self):
        self.active = False
        self.parts = []
        self.w = self.h = self.n = 0
        self.bpp = 16

    def feed(self, line: str):
        """Returns an image when a screenshot is complete."""
        if line.startswith('SHOT-BEGIN '):
            f = line.split()
            self.w, self.h, self.n = int(f[1]), int(f[2]), int(f[3])
            self.bpp = int(f[4]) if len(f) > 4 else 16     # older boards: RGB565
            self.parts = []
            self.active = True
            return None
        if self.active and line.startswith('SHOT '):
            try:
                self.parts.append(base64.b64decode(line[5:]))
            except ValueError:
                self.active = False
                raise ValueError(f'screenshot damaged in transfer: a line of {len(line)} characters '
                                 f'does not decode ({line[:40]!r} ... {line[-40:]!r})')
            return None
        if self.active and line.startswith('SHOT-END '):
            self.active = False
            data = b''.join(self.parts)
            if len(data) != self.n or sum(data) & 0xFFFFFFFF != int(line.split()[1]):
                raise ValueError('screenshot damaged in transfer')
            return decode(self.w, self.h, data, self.bpp)
        return None


def cmd_shot(args) -> int:
    s = open_port(args.port, args.baud)
    s.reset_input_buffer()
    s.write(b'shot\n')
    shot = Shot()
    buf = b''
    end = time.time() + 30
    while time.time() < end:
        buf += s.read(65536)
        while b'\n' in buf:
            line, buf = buf.split(b'\n', 1)
            img = shot.feed(line.decode('utf-8', 'replace').strip())
            if img is not None:
                redact(img, parse_rects(args.redact)).save(args.out)
                print(f'{args.out}: {img.width} x {img.height}')
                return 0
    print('no screenshot within 30 s', file=sys.stderr)
    return 1


def cmd_serve(args) -> int:
    s = open_port(args.port, args.baud)
    os.makedirs(args.shotdir, exist_ok=True)
    log = open(args.log, 'a', encoding='utf-8', buffering=1)
    # a fresh command file: lines left from an earlier run are not sent,
    # and typed text does not stay on disk
    open(args.cmds, 'w').close()
    sent = 0
    shot = Shot()
    pending = []                # (name, rects, tries) waiting for their SHOT-END; tries None: a dump
    buf = b''
    wait_until = 0.0
    shot_deadline = 0.0
    queue = []
    while True:
        buf += s.read(65536)
        while b'\n' in buf:
            raw, buf = buf.split(b'\n', 1)
            line = raw.decode('utf-8', 'replace').rstrip('\r')
            try:
                img = shot.feed(line.strip())
            except ValueError as e:
                log.write(f'[p4_screenshot] {e}\n')
                img = None
                if pending:
                    name, rects, tries = pending.pop(0)
                    # a plain screenshot is taken again (the serial line
                    # drops a byte now and then on long pictures)
                    if tries is not None and tries < 2:
                        queue.insert(0, (name, rects, tries + 1))
            if img is not None and pending:
                name, rects, _ = pending.pop(0)
                path = os.path.join(args.shotdir, name + '.png')
                redact(img, rects).save(path)
                log.write(f'[p4_screenshot] saved {path}\n')
                shot_deadline = time.time() + 30
            elif not line.startswith('SHOT'):
                log.write(line + '\n')
        size = os.path.getsize(args.cmds)
        if size > sent:
            with open(args.cmds, 'r', encoding='utf-8', newline='') as f:
                f.seek(sent)
                chunk = f.read()
            done = chunk.rfind('\n') + 1
            sent += len(chunk[:done].encode('utf-8'))
            queue += [c for c in chunk[:done].split('\n') if c.strip()]
        if pending and time.time() > shot_deadline:
            log.write(f'[p4_screenshot] {pending.pop(0)[0]}: no screenshot within 30 s\n')
        # the next line only once the screenshot is in: the board would
        # otherwise answer it in the middle of the picture
        if queue and time.time() >= wait_until and not shot.active and not pending:
            c = queue.pop(0)
            if isinstance(c, tuple):
                pending.append(c)
                shot_deadline = time.time() + 30
                s.write(b'shot\n')
                log.write(f'[p4_screenshot] > shot {c[0]} (again)\n')
                continue
            c = c.strip()
            if c.startswith('wait '):
                wait_until = time.time() + int(c.split()[1]) / 1000
            elif c.startswith('dump '):
                parts = c.split()
                rects = parse_rects(parts[3:])
                pending += [(f'{parts[1]}_{i:02d}', rects, None) for i in range(int(parts[2]))]
                shot_deadline = time.time() + 30
                s.write(b'dump\n')
                log.write(f'[p4_screenshot] > dump {parts[1]} ({parts[2]})\n')
            elif c.startswith('shot '):
                parts = c.split()
                pending.append((parts[1], parse_rects(parts[2:]), 0))
                shot_deadline = time.time() + 30
                s.write(b'shot\n')
                log.write(f'[p4_screenshot] > shot {parts[1]}\n')
            else:
                s.write((c + '\n').encode('utf-8'))
                # typed text and calculator keys can be a code: never logged
                shown = c
                for p in ('type ', 'calc ', 'pin ', 'owns ', 'ks time ', 'kbtext '):
                    if c.startswith(p):
                        shown = f'{p.strip()} ({len(c) - len(p)} bytes)'
                log.write(f'[p4_screenshot] > {shown}\n')


def main() -> int:
    ap = argparse.ArgumentParser(description='SimpleGo P4 screenshots and UI test commands')
    sub = ap.add_subparsers(dest='cmd', required=True)
    a = sub.add_parser('shot')
    a.add_argument('port')
    a.add_argument('out')
    a.add_argument('--redact', nargs='*', default=[], help='X,Y,W,H rectangles to paint over')
    b = sub.add_parser('serve')
    b.add_argument('port')
    b.add_argument('log')
    b.add_argument('cmds')
    b.add_argument('shotdir')
    for sp in (a, b):
        sp.add_argument('--baud', type=int, default=115200, help='of a UART console (the USB port ignores it)')
    args = ap.parse_args()
    return cmd_shot(args) if args.cmd == 'shot' else cmd_serve(args)


if __name__ == '__main__':
    sys.exit(main())
