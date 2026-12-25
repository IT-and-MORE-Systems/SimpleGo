#!/usr/bin/env python3
# SimpleGo - gen_app_previews.py
# SPDX-License-Identifier: AGPL-3.0
#
# The pictures on an App's page in the Store (ui/ui_app_preview.c), from
# screenshots of the device:
#
#   python tools/gen_app_previews.py SHOT_DIR
#
# SHOT_DIR holds pv_<app>_<n>_<en|de>.png, 480 x 800, taken with lab content
# only: no names of relays or networks, no address, nothing of a user.
# Output: devices/esp32p4_common/ui/previews/pv_*.jpg, 360 x 600, and
# pv_*_s.jpg, 168 x 280, JPEG 4:4:4 without metadata, with the round corners
# and the thin edge of the page drawn in (the device shows them as they
# are). Needs Pillow.

import os
import sys

from PIL import Image, ImageDraw

# suffix, width, height, corner, edge
SIZES = (('', 360, 600, 34, 2), ('_s', 168, 280, 16, 1))
GROUND = (0x0A, 0x0A, 0x0B)     # UI_C_BACKGROUND
EDGE = (0x2A, 0x2A, 0x2D)
SS = 4
OUT = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
                   'devices', 'esp32p4_common', 'ui', 'previews')


def rounded(w, h, radius, inset):
    m = Image.new('L', (w * SS, h * SS), 0)
    k = inset * SS
    ImageDraw.Draw(m).rounded_rectangle((k, k, w * SS - 1 - k, h * SS - 1 - k), (radius - inset) * SS, fill=255)
    return m.resize((w, h), Image.BOX)


def main() -> int:
    if len(sys.argv) != 2:
        print('usage: gen_app_previews.py SHOT_DIR', file=sys.stderr)
        return 2
    src = sys.argv[1]
    os.makedirs(OUT, exist_ok=True)
    total = 0
    for f in sorted(os.listdir(src)):
        if not (f.startswith('pv_') and f.endswith('.png')):
            continue
        im = Image.open(os.path.join(src, f)).convert('RGB')
        if im.size != (480, 800):
            print(f'{f}: {im.size}, not 480 x 800', file=sys.stderr)
            return 1
        for suffix, w, h, radius, edge in SIZES:
            page = Image.new('RGB', (w, h), GROUND)
            page.paste(Image.new('RGB', (w, h), EDGE), (0, 0), rounded(w, h, radius, 0))
            page.paste(im.resize((w, h), Image.LANCZOS), (0, 0), rounded(w, h, radius, edge))
            p = os.path.join(OUT, f[:-4] + suffix + '.jpg')
            page.save(p, 'JPEG', quality=84, subsampling=0, optimize=True)
            total += os.path.getsize(p)
            print(f'{os.path.basename(p)}: {os.path.getsize(p)} bytes')
    print(f'total {total} bytes')
    return 0


if __name__ == '__main__':
    sys.exit(main())
