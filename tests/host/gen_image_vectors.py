#!/usr/bin/env python3
"""Make the pictures test_sg_image decodes (tests/host/vectors/image).

The pictures are made here, from nothing: a 4-colour pattern (red top left,
green top right, blue bottom left, light grey bottom right) that the test
recognises after scaling and turning. JPEGs come from Pillow; PNGs are
written by hand, so that every colour type, bit depth and Adam7 interlacing
is covered, as are headers that lie about their size.

usage: python gen_image_vectors.py [OUTDIR]     (needs Pillow)

SPDX-License-Identifier: AGPL-3.0
"""

import io
import os
import struct
import sys
import zlib

from PIL import Image, ImageOps

OUT = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(__file__), 'vectors', 'image')

RED, GREEN, BLUE, GREY = (220, 30, 30), (30, 200, 40), (30, 40, 210), (230, 230, 230)


def pattern(w, h):
    im = Image.new('RGB', (w, h))
    px = im.load()
    for y in range(h):
        for x in range(w):
            top, left = y < h // 2, x < w // 2
            px[x, y] = RED if top and left else GREEN if top else BLUE if left else GREY
    return im


def gradient(w, h):
    im = Image.new('RGB', (w, h))
    px = im.load()
    for y in range(h):
        for x in range(w):
            px[x, y] = (x * 255 // (w - 1), y * 255 // (h - 1), (x + y) * 255 // (w + h - 2))
    return im


def noise(w, h):
    """detail everywhere, the same each time"""
    im = Image.new('RGB', (w, h))
    px = im.load()
    v = 12345
    for y in range(h):
        for x in range(w):
            v = (v * 1103515245 + 12345) & 0x7FFFFFFF
            px[x, y] = ((v >> 8) & 0xFF, (v >> 16) & 0xFF, ((x ^ y) * 7) & 0xFF)
    return im


def exif(orientation, big_endian=False):
    e = '>' if big_endian else '<'
    tiff = (b'MM' if big_endian else b'II') + struct.pack(e + 'HI', 42, 8)
    ifd = struct.pack(e + 'H', 1) + struct.pack(e + 'HHIHH', 0x0112, 3, 1, orientation, 0) + struct.pack(e + 'I', 0)
    return b'Exif\x00\x00' + tiff + ifd


def save(name, data):
    with open(os.path.join(OUT, name), 'wb') as f:
        f.write(data)
    print(f'{name:24s} {len(data):7d} bytes')


def jpeg(im, **kw):
    b = io.BytesIO()
    im.save(b, 'JPEG', **kw)
    return b.getvalue()


# Pillow's exif_transpose turns orientation k by T[k]; the stored picture
# is the inverse, so the shown one is the pattern.
INVERSE = {
    1: None,
    2: Image.Transpose.FLIP_LEFT_RIGHT,
    3: Image.Transpose.ROTATE_180,
    4: Image.Transpose.FLIP_TOP_BOTTOM,
    5: Image.Transpose.TRANSPOSE,
    6: Image.Transpose.ROTATE_90,
    7: Image.Transpose.TRANSVERSE,
    8: Image.Transpose.ROTATE_270,
}


def png_chunk(t, d):
    return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xFFFFFFFF)


def png(w, h, ctype, depth, rows, interlace=False, plte=None, trns=None, ihdr=None, idat=None):
    """rows: a function (x, y) -> list of samples of one pixel"""
    ch = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}[ctype]

    def scan(xs, y):
        bits = []
        for x in xs:
            for s in rows(x, y):
                bits.append(s)
        if depth >= 8:
            nb = depth // 8
            return b''.join(s.to_bytes(nb, 'big') for s in bits)
        out, acc, n = bytearray(), 0, 0
        for s in bits:
            acc = (acc << depth) | s
            n += depth
            if n == 8:
                out.append(acc)
                acc, n = 0, 0
        if n:
            out.append(acc << (8 - n))
        return bytes(out)

    raw = bytearray()
    if not interlace:
        for y in range(h):
            raw += b'\x00' + scan(range(w), y)
    else:
        passes = [(0, 0, 8, 8), (4, 0, 8, 8), (0, 4, 4, 8), (2, 0, 4, 4), (0, 2, 2, 4), (1, 0, 2, 2), (0, 1, 1, 2)]
        for x0, y0, dx, dy in passes:
            xs = list(range(x0, w, dx))
            if not xs:
                continue
            for y in range(y0, h, dy):
                raw += b'\x00' + scan(xs, y)
    del ch
    data = b'\x89PNG\r\n\x1a\n'
    data += png_chunk(b'IHDR', ihdr or struct.pack('>IIBBBBB', w, h, depth, ctype, 0, 0, 1 if interlace else 0))
    if plte:
        data += png_chunk(b'PLTE', plte)
    if trns:
        data += png_chunk(b'tRNS', trns)
    data += png_chunk(b'IDAT', idat if idat is not None else zlib.compress(bytes(raw), 9))
    data += png_chunk(b'IEND', b'')
    return data


def quad(x, y, w, h):
    top, left = y < h // 2, x < w // 2
    return RED if top and left else GREEN if top else BLUE if left else GREY


def main():
    os.makedirs(OUT, exist_ok=True)
    W, H = 64, 48
    p = pattern(W, H)

    # ---- JPEG ----
    p640 = pattern(640, 480)
    save('base_640.jpg', jpeg(p640, quality=90))
    save('prog_640.jpg', jpeg(p640, quality=90, progressive=True))
    save('s444.jpg', jpeg(p, quality=95, subsampling=0))
    save('s422.jpg', jpeg(p, quality=95, subsampling=1))
    save('gray.jpg', jpeg(p.convert('L'), quality=95))
    save('cmyk.jpg', jpeg(p.convert('CMYK'), quality=95))
    save('prog_2048.jpg', jpeg(gradient(2048, 1536), quality=60, progressive=True))
    # the compact coefficient buffer (sg_jdcoefct.c): 4:4:4, grey, detail in
    # every coefficient (refinement scans), and the size of a camera picture
    save('prog_444.jpg', jpeg(p640, quality=90, progressive=True, subsampling=0))
    save('prog_gray.jpg', jpeg(p640.convert('L'), quality=90, progressive=True))
    save('prog_noise.jpg', jpeg(noise(320, 240), quality=92, progressive=True))
    save('prog_4000.jpg', jpeg(gradient(4000, 3000), quality=50, progressive=True))
    for k, t in INVERSE.items():
        s = p if t is None else p.transpose(t)
        img = jpeg(s, quality=95, subsampling=0, exif=exif(k))
        shown = ImageOps.exif_transpose(Image.open(io.BytesIO(img)))
        assert shown.size == (W, H), (k, shown.size)
        save(f'orient{k}.jpg', img)
    save('orient6_mm.jpg', jpeg(p.transpose(INVERSE[6]), quality=95, subsampling=0, exif=exif(6, True)))

    # ---- PNG ----
    save('rgb.png', png(W, H, 2, 8, lambda x, y: quad(x, y, W, H)))
    save('rgb_adam7.png', png(W, H, 2, 8, lambda x, y: quad(x, y, W, H), interlace=True))
    # alpha: left half opaque, right half fully transparent (the background shows)
    save('rgba.png', png(W, H, 6, 8, lambda x, y: list(quad(x, y, W, H)) + [255 if x < W // 2 else 0]))
    save('rgba16.png', png(W, H, 6, 16, lambda x, y: [c * 257 for c in quad(x, y, W, H)] + [65535]))
    pal = bytes(RED + GREEN + BLUE + GREY)
    idx = {RED: 0, GREEN: 1, BLUE: 2, GREY: 3}
    save('pal2_trns.png', png(W, H, 3, 2, lambda x, y: [idx[quad(x, y, W, H)]], plte=pal, trns=b'\xff\xff\xff\x00'))
    save('gray1.png', png(W, H, 0, 1, lambda x, y: [1 if x >= W // 2 else 0]))
    save('gray16_adam7.png', png(W, H, 0, 16, lambda x, y: [x * 1000], interlace=True))
    save('graya8.png', png(W, H, 4, 8, lambda x, y: [128, 255]))
    # sizes the decoder must refuse before it decodes
    save('tall_1x65535.png', png(1, 65535, 0, 8, lambda x, y: [y & 0xFF]))
    save('huge_hdr.png', png(1, 1, 2, 8, lambda x, y: [0, 0, 0],
                             ihdr=struct.pack('>IIBBBBB', 30000, 30000, 8, 2, 0, 0, 0)))
    save('budget_hdr.png', png(1, 1, 6, 8, lambda x, y: [0, 0, 0, 0],
                               ihdr=struct.pack('>IIBBBBB', 4096, 4096, 8, 6, 0, 0, 0)))
    # 8x8 in the header, 10 MB of zeros in the data
    save('bomb_8x8.png', png(8, 8, 2, 8, lambda x, y: [0, 0, 0], idat=zlib.compress(bytes(10 * 1024 * 1024), 9)))


if __name__ == '__main__':
    main()
