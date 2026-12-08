#!/usr/bin/env python3
# SimpleGo - gen_emoji_partition.py
# SPDX-License-Identifier: AGPL-3.0
#
# Builds the P4's emoji partition from Microsoft's Fluent Emoji (3D style,
# MIT licence, github.com/microsoft/fluentui-emoji). The images are not in
# the repository: "fetch" downloads them (a sparse checkout of the 3D PNGs
# and their metadata at a fixed commit) together with Unicode's
# emoji-test.txt (the standard order of the palette).
#
#   python -P tools/gen_emoji_partition.py fetch WORK_DIR
#   python -P tools/gen_emoji_partition.py measure WORK_DIR
#   python -P tools/gen_emoji_partition.py build WORK_DIR OUT.bin
#
# WORK_DIR is a directory of its own for the downloaded files (they are
# data, never run). Needs git and Pillow.
#
# What is stored (Phone 17, approved by Sascha): every emoji in the
# default skin tone at 34 px (the palette; the device derives the 20 px
# and 26 px images it draws in text and on the palette's tabs), every
# skin-tone variant at 20 px (in text only). The whole set at both sizes
# does not fit the 2.9 MB partition.
#
# The partition (all integers little endian; ui/widgets/ui_emoji.c reads
# it):
#   header (64 bytes): "SGEM", u16 version, u8 sections, u8 0, u32 emoji,
#     u32 code points, u32 offsets of keys, code points, palette and data,
#     u32 total size, u8 default size (34), u8 tone size (20), u16 0, the
#     first 16 bytes of the SHA-256 of everything after the header
#   keys: per emoji, sorted by its sequence without U+FE0E/U+FE0F,
#     16 bytes: u32 first code point, u8 code points, u8 flags (1: the
#     default tone), u8 size (px), u8 0, u32 data offset, u16 data length,
#     u16 0. The code points are the fully qualified sequence (what is
#     sent), the sort ignores the variation selectors.
#   code points: u32 each
#   palette: per section u16 count, then the sections' u16 emoji indices
#     (the default tone, emoji-test.txt order, components left out)
#   data: per emoji its image as raw deflate of RGB565A8 (LVGL's format:
#     the RGB565 plane, then the alpha plane), square, prescaled from the
#     256 px 3D render (premultiplied area averaging)

import hashlib
import json
import os
import struct
import subprocess
import sys
import urllib.request
import zlib

FLUENT_REPO = 'https://github.com/microsoft/fluentui-emoji.git'
FLUENT_COMMIT = '1ffb34c752ecf5d402f04cfb4b392c77f57c54bc'     # main, 2026-08-24
EMOJI_TEST_URL = 'https://www.unicode.org/Public/emoji/15.1/emoji-test.txt'

PX_DEFAULT = 34             # the palette (ConvMainEmoji)
PX_TONE = 20                # in text (messages, the field, the chat list)
PART_SIZE = 0x2DE000        # the emoji partition (partitions.csv)

MAGIC = b'SGEM'
VERSION = 1
HEADER = 64
VS = (0xFE0E, 0xFE0F)

# the palette's sections in the order of its tabs (ConvMainEmoji: recent,
# then 1F600, 1F44D, 2764, 1F389, 1F436, 1F355, 26BD)
SECTIONS = (
    ('Smileys & Emotion',),
    ('People & Body',),
    ('Symbols', 'Flags'),
    ('Objects', 'Travel & Places'),
    ('Animals & Nature',),
    ('Food & Drink',),
    ('Activities',),
)


def die(msg):
    sys.stderr.write(msg + '\n')
    sys.exit(1)


# ---------------------------------------------------------------- fetch

def fetch(work):
    os.makedirs(work, exist_ok=True)
    repo = os.path.join(work, 'fluentui-emoji')
    if not os.path.isdir(repo):
        subprocess.check_call(['git', 'clone', '--filter=blob:none', '--no-checkout', FLUENT_REPO, repo])
    subprocess.check_call(['git', '-C', repo, 'sparse-checkout', 'init', '--no-cone'])
    with open(os.path.join(repo, '.git', 'info', 'sparse-checkout'), 'w', encoding='ascii') as f:
        f.write('/assets/*/metadata.json\n/assets/*/3D/*.png\n/assets/*/*/3D/*.png\n/LICENSE\n')
    subprocess.check_call(['git', '-C', repo, 'fetch', '--depth', '1', 'origin', FLUENT_COMMIT])
    subprocess.check_call(['git', '-C', repo, 'checkout', '--detach', FLUENT_COMMIT])
    test = os.path.join(work, 'emoji-test.txt')
    if not os.path.exists(test):
        with urllib.request.urlopen(EMOJI_TEST_URL) as r, open(test, 'wb') as f:
            f.write(r.read())
    print('fetched into', work)


# ---------------------------------------------------------------- the set

def seq_of(hexes):
    return tuple(int(h, 16) for h in hexes.split())


def norm(seq):
    return tuple(c for c in seq if c not in VS)


def load_set(work):
    """[(seq, png_path, group, is_default_tone)], in no order"""
    assets = os.path.join(work, 'fluentui-emoji', 'assets')
    out = []
    for name in sorted(os.listdir(assets)):
        d = os.path.join(assets, name)
        meta_p = os.path.join(d, 'metadata.json')
        if not os.path.exists(meta_p):
            continue
        with open(meta_p, encoding='utf-8') as f:
            meta = json.load(f)
        group = meta.get('group', '')
        tones = meta.get('unicodeSkintones')
        if tones:
            names = ('Default', 'Light', 'Medium-Light', 'Medium', 'Medium-Dark', 'Dark')
            for i, (hexes, tone) in enumerate(zip(tones, names)):
                p3 = os.path.join(d, tone, '3D')
                pngs = [p for p in os.listdir(p3) if p.endswith('.png')] if os.path.isdir(p3) else []
                if not pngs:
                    continue
                out.append((seq_of(hexes), os.path.join(p3, pngs[0]), group, i == 0))
        else:
            p3 = os.path.join(d, '3D')
            pngs = [p for p in os.listdir(p3) if p.endswith('.png')] if os.path.isdir(p3) else []
            if not pngs:
                continue
            out.append((seq_of(meta['unicode']), os.path.join(p3, pngs[0]), group, True))
    return out


def load_order(work):
    """emoji-test.txt: normalised sequence -> (rank, group, fully qualified)"""
    order = {}
    group = ''
    rank = 0
    with open(os.path.join(work, 'emoji-test.txt'), encoding='utf-8') as f:
        for line in f:
            if line.startswith('# group:'):
                group = line.split(':', 1)[1].strip()
                continue
            if not line.strip() or line.startswith('#'):
                continue
            cps, rest = line.split(';', 1)
            seq = seq_of(cps)
            k = norm(seq)
            full = 'fully-qualified' in rest.split('#', 1)[0]
            if k not in order:
                order[k] = (rank, group, seq if full else None)
                rank += 1
            elif full and order[k][2] is None:
                order[k] = (order[k][0], order[k][1], seq)
    return order


# ---------------------------------------------------------------- pixels

def render(png, px):
    """RGBA image of px x px, premultiplied area averaging"""
    from PIL import Image
    im = Image.open(png).convert('RGBA')
    w, h = im.size
    s = max(w, h)
    if w != h:
        sq = Image.new('RGBA', (s, s), (0, 0, 0, 0))
        sq.paste(im, ((s - w) // 2, (s - h) // 2))
        im = sq
    return im.convert('RGBa').resize((px, px), Image.Resampling.BOX).convert('RGBA')


def rgb565a8(im):
    px = im.load()
    w, h = im.size
    col = bytearray()
    alpha = bytearray()
    for y in range(h):
        for x in range(w):
            r, g, b, a = px[x, y]
            if a == 0:
                r = g = b = 0
            v = ((r * 31 + 127) // 255) << 11 | ((g * 63 + 127) // 255) << 5 | (b * 31 + 127) // 255
            col += struct.pack('<H', v)
            alpha.append(a)
    return bytes(col + alpha)


def deflate(b):
    z = zlib.compressobj(9, zlib.DEFLATED, -15, 9)
    return z.compress(b) + z.flush()


# ---------------------------------------------------------------- measure

def measure(work):
    items = load_set(work)
    order = load_order(work)
    have = {norm(s) for s, _, _, _ in items}
    print('emoji images:', len(items), '(default tone', sum(1 for i in items if i[3]), ')')
    by_group = {}
    for s, (r, g, q) in order.items():
        if g == 'Component':
            continue
        t = by_group.setdefault(g, [0, 0])
        t[0] += 1
        t[1] += s in have
    for g, (a, b) in by_group.items():
        print('  %-20s %4d of %4d' % (g, b, a))


# ---------------------------------------------------------------- build

def build(work, out_path):
    items = load_set(work)
    order = load_order(work)
    seen = {}
    for it in items:
        k = norm(it[0])
        if k not in seen:
            seen[k] = it
    keys = sorted(seen)
    index = {k: i for i, k in enumerate(keys)}
    n = len(keys)

    data = bytearray()
    ktab = bytearray()
    cps = []
    sizes = {PX_DEFAULT: 0, PX_TONE: 0}
    for i, k in enumerate(keys):
        seq, png, group, default = seen[k]
        q = order.get(k, (0, '', None))[2]
        out_seq = q if q is not None else seq
        px = PX_DEFAULT if default else PX_TONE
        z = deflate(rgb565a8(render(png, px)))
        assert len(z) < 65536
        ktab += struct.pack('<IBBBBIHH', len(cps), len(out_seq), 1 if default else 0, px, 0, len(data), len(z), 0)
        cps.extend(out_seq)
        data += z
        sizes[px] += len(z)
        if i % 500 == 0:
            print('%d of %d' % (i, n), file=sys.stderr)

    sections = []
    for groups in SECTIONS:
        lst = []
        for k in keys:
            it = seen[k]
            if not it[3]:
                continue
            r, g, _ = order.get(k, (1 << 30, it[2], None))
            if g == 'Component':
                continue
            if g not in groups:
                continue
            lst.append((groups.index(g), r, index[k]))
        lst.sort()
        sections.append([i for _, _, i in lst])

    cptab = struct.pack('<%dI' % len(cps), *cps)
    ptab = bytearray()
    for s in sections:
        ptab += struct.pack('<H', len(s))
    for s in sections:
        ptab += struct.pack('<%dH' % len(s), *s)

    def align(b, a=16):
        return bytes(b) + b'\0' * (-len(b) % a)

    parts = [align(ktab), align(cptab), align(ptab), bytes(data)]
    offs = []
    pos = HEADER
    for p in parts:
        offs.append(pos)
        pos += len(p)
    total = pos
    body = b''.join(parts)
    digest = hashlib.sha256(body).digest()[:16]
    hdr = MAGIC + struct.pack('<HBB', VERSION, len(SECTIONS), 0)
    hdr += struct.pack('<IIIIIII', n, len(cps), offs[0], offs[1], offs[2], offs[3], total)
    hdr += struct.pack('<BBH', PX_DEFAULT, PX_TONE, 0)
    hdr += digest
    hdr = hdr.ljust(HEADER, b'\0')
    assert len(hdr) == HEADER
    if total > PART_SIZE:
        die('the set needs %d bytes, the partition has %d' % (total, PART_SIZE))
    with open(out_path, 'wb') as f:
        f.write(hdr + body)
    print('emoji partition: %d emoji, %d bytes (%.2f MB of %.2f MB); %d px %d KB, %d px %d KB' % (
        n, total, total / 1048576, PART_SIZE / 1048576, PX_DEFAULT, sizes[PX_DEFAULT] // 1024, PX_TONE,
        sizes[PX_TONE] // 1024))
    for name, s in zip(('smileys', 'people', 'symbols', 'objects', 'animals', 'food', 'activities'), sections):
        print('  section %-10s %4d' % (name, len(s)))


def main():
    if len(sys.argv) < 3:
        die('usage: fetch|measure|build WORK_DIR [OUT]')
    cmd, work = sys.argv[1], sys.argv[2]
    if cmd == 'fetch':
        fetch(work)
    elif cmd == 'measure':
        measure(work)
    elif cmd == 'build':
        if len(sys.argv) < 4:
            die('build WORK_DIR OUT.bin')
        build(work, sys.argv[3])
    else:
        die('unknown command ' + cmd)


if __name__ == '__main__':
    main()
