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
# Phone 17c: Fluent has no country flags and no families. The flags come
# from flag-icons (MIT licence, github.com/lipis/flag-icons, its 4:3 SVGs
# at a fixed commit, also fetched), rendered by a headless Chrome or
# Chromium (CHROME: its path) and given the Fluent 3D look: a slightly
# rounded rectangle, a soft light from the top, a faint rim and a faint
# shadow. Every regional-indicator pair of emoji-test.txt and the
# subdivision flags of England, Scotland and Wales are covered (Ceuta and
# Melilla, which flag-icons has not, show Spain's flag as most platforms
# do). Every family sequence shows one family image, made of Fluent's 3D
# man, woman and child (one image in the partition for all of them; the
# palette lists the family once).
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
# The partition (version 2, Phone 17c: the flags have their own section;
# all integers little endian; ui/widgets/ui_emoji.c reads it):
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
FLAGS_REPO = 'https://github.com/lipis/flag-icons.git'
FLAGS_COMMIT = '967f886c976fa549c7dd6aeda6842da0055a6926'      # v7.7.0
EMOJI_TEST_URL = 'https://www.unicode.org/Public/emoji/15.1/emoji-test.txt'

PX_DEFAULT = 34             # the palette (ConvMainEmoji)
PX_TONE = 20                # in text (messages, the field, the chat list)
PART_SIZE = 0x2DE000        # the emoji partition (partitions.csv)

MAGIC = b'SGEM'
VERSION = 2
HEADER = 64
VS = (0xFE0E, 0xFE0F)

# the palette's sections in the order of its tabs (ConvMainEmoji: recent,
# then 1F600, 1F44D, 2764, 1F389, 1F436, 1F355, 26BD; Phone 17c: the
# flags, 1F3C1)
SECTIONS = (
    ('Smileys & Emotion',),
    ('People & Body',),
    ('Symbols',),
    ('Objects', 'Travel & Places'),
    ('Animals & Nature',),
    ('Food & Drink',),
    ('Activities',),
    ('Flags',),
)
SECTION_NAMES = ('smileys', 'people', 'symbols', 'objects', 'animals', 'food', 'activities', 'flags')

# flags flag-icons has not: the flag shown instead
FLAG_ALIAS = {'ea': 'es'}           # Ceuta and Melilla: Spain's flag

# the family image (256 px canvas): Fluent's 3D man and woman at 168 px
# side by side, the child at 128 px in front of them, low in the middle
FAMILY_PARTS = (('Man', 168, -6, 10), ('Woman', 168, 94, 10), ('Child', 128, 64, 128))
FAMILY = 0x1F46A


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
    flags = os.path.join(work, 'flag-icons')
    if not os.path.isdir(flags):
        subprocess.check_call(['git', 'clone', '--filter=blob:none', '--no-checkout', FLAGS_REPO, flags])
    subprocess.check_call(['git', '-C', flags, 'sparse-checkout', 'init', '--no-cone'])
    with open(os.path.join(flags, '.git', 'info', 'sparse-checkout'), 'w', encoding='ascii') as f:
        f.write('/flags/4x3/*.svg\n/LICENSE\n/country.json\n')
    subprocess.check_call(['git', '-C', flags, 'fetch', '--depth', '1', 'origin', FLAGS_COMMIT])
    subprocess.check_call(['git', '-C', flags, 'checkout', '--detach', FLAGS_COMMIT])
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


# ---------------------------------------------------------------- flags

def flag_name(seq, files):
    """the flag-icons file of a flag's sequence (normalised), or None;
    files: the names flag-icons has (Ascension and Tristan da Cunha are
    sh-ac and sh-ta there)"""
    if len(seq) == 2 and all(0x1F1E6 <= c <= 0x1F1FF for c in seq):
        cc = ''.join(chr(c - 0x1F1E6 + 0x61) for c in seq)
        cc = FLAG_ALIAS.get(cc, cc)
        return cc if cc in files or 'sh-' + cc not in files else 'sh-' + cc
    if len(seq) > 2 and seq[0] == 0x1F3F4 and seq[-1] == 0xE007F:
        tag = ''.join(chr(c - 0xE0000) for c in seq[1:-1])     # gbeng
        return tag[:2] + '-' + tag[2:]
    return None


def chrome_path():
    if os.environ.get('CHROME'):
        return os.environ['CHROME']
    for c in (r'C:\Program Files\Google\Chrome\Application\chrome.exe',
              r'C:\Program Files (x86)\Google\Chrome\Application\chrome.exe',
              '/usr/bin/chromium', '/usr/bin/chromium-browser', '/usr/bin/google-chrome',
              '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome'):
        if os.path.exists(c):
            return c
    die('no Chrome or Chromium for the flags: set CHROME')


FLAG_W, FLAG_H = 128, 96            # the SVGs rendered at 4:3


def render_flags(work, names):
    """{name: RGBA 128 x 96} of the flag-icons SVGs, rendered by Chrome"""
    from PIL import Image
    cols = 16
    rows = (len(names) + cols - 1) // cols
    svg_dir = os.path.join(work, 'flag-icons', 'flags', '4x3')
    html = ['<!doctype html><html><head><style>html,body{margin:0;background:transparent}'
            'img{position:absolute;width:%dpx;height:%dpx}</style></head><body>' % (FLAG_W, FLAG_H)]
    for i, n in enumerate(names):
        p = os.path.join(svg_dir, n + '.svg')
        if not os.path.exists(p):
            die('flag-icons has no ' + n)
        html.append('<img src="%s" style="left:%dpx;top:%dpx">' % (
            'flag-icons/flags/4x3/' + n + '.svg', (i % cols) * FLAG_W, (i // cols) * FLAG_H))
    html.append('</body></html>')
    page = os.path.join(work, 'flags-grid.html')
    shot = os.path.join(work, 'flags-grid.png')
    with open(page, 'w', encoding='utf-8') as f:
        f.write(''.join(html))
    if os.path.exists(shot):
        os.remove(shot)
    subprocess.check_call([chrome_path(), '--headless=new', '--disable-gpu', '--hide-scrollbars',
                           '--allow-file-access-from-files', '--force-device-scale-factor=1',
                           '--default-background-color=00000000',
                           '--window-size=%d,%d' % (cols * FLAG_W, rows * FLAG_H),
                           '--screenshot=' + os.path.abspath(shot),
                           'file:///' + os.path.abspath(page).replace('\\', '/')],
                          stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    grid = Image.open(shot).convert('RGBA')
    out = {}
    for i, n in enumerate(names):
        x, y = (i % cols) * FLAG_W, (i // cols) * FLAG_H
        out[n] = grid.crop((x, y, x + FLAG_W, y + FLAG_H))
        if out[n].getchannel('A').getextrema()[1] == 0:
            die('the flag %s did not render' % n)
    return out


class FlagLook:
    """The Fluent 3D look for a flag at px (drawn at 4 x): the flag 32 x 24
    of 34 (two px of the 34 above the centre), corners rounded 3.5 px, a
    light from the top (white .32 fading out by 45 %), a shade at the
    bottom (black .20 from 55 %), a faint dark rim and a shadow 1.5 px
    below, blurred 1.6 px, at .38."""
    S = 4

    def __init__(self, px):
        from PIL import Image, ImageDraw, ImageFilter
        S = self.S
        self.px = px
        big = px * S
        self.big = big
        self.fw, self.fh = round(px * 32 / 34) * S, round(px * 24 / 34) * S
        self.fx, self.fy = (big - self.fw) // 2, (big - self.fh) // 2 - S
        r = int(3.5 * px / 34 * S)
        box = (self.fx, self.fy, self.fx + self.fw - 1, self.fy + self.fh - 1)
        self.mask = Image.new('L', (big, big), 0)
        ImageDraw.Draw(self.mask).rounded_rectangle(box, r, fill=255)
        self.light = Image.new('RGBA', (big, big), (0, 0, 0, 0))
        ld = ImageDraw.Draw(self.light)
        for y in range(self.fy, self.fy + self.fh):
            t = (y - self.fy) / (self.fh - 1)
            if t < 0.45:
                ld.line((self.fx, y, self.fx + self.fw, y), fill=(255, 255, 255, int(255 * 0.32 * (1 - t / 0.45) ** 1.6)))
            elif t > 0.55:
                ld.line((self.fx, y, self.fx + self.fw, y), fill=(0, 0, 0, int(255 * 0.20 * ((t - 0.55) / 0.45) ** 1.3)))
        sm = Image.new('L', (big, big), 0)
        dy = int(1.5 * S)
        ImageDraw.Draw(sm).rounded_rectangle((box[0], box[1] + dy, box[2], box[3] + dy), r, fill=int(255 * .38))
        self.shadow = Image.new('RGBA', (big, big), (0, 0, 0, 0))
        self.shadow.putalpha(sm.filter(ImageFilter.GaussianBlur(1.6 * S)))
        rim = Image.new('L', (big, big), 0)
        ImageDraw.Draw(rim).rounded_rectangle(box, r, outline=255, width=S)
        self.rim = Image.new('RGBA', (big, big), (0, 0, 0, 0))
        self.rim.putalpha(rim.point(lambda v: v * 40 // 255))

    def __call__(self, flag):
        from PIL import Image, ImageChops
        f = flag.resize((self.fw, self.fh), Image.Resampling.LANCZOS)
        base = Image.new('RGBA', (self.big, self.big), (0, 0, 0, 0))
        base.paste(f, (self.fx, self.fy))
        base = Image.alpha_composite(base, self.light)
        base = Image.alpha_composite(base, self.rim)
        base.putalpha(ImageChops.multiply(base.getchannel('A'), self.mask))
        out = Image.alpha_composite(self.shadow, base)
        return out.convert('RGBa').resize((self.px, self.px), Image.Resampling.BOX).convert('RGBA')


def family_image(work, px):
    """the family: Fluent's 3D man, woman and child, as FAMILY_PARTS"""
    from PIL import Image
    assets = os.path.join(work, 'fluentui-emoji', 'assets')
    canvas = Image.new('RGBA', (256, 256), (0, 0, 0, 0))
    for name, size, x, y in FAMILY_PARTS:
        d = os.path.join(assets, name, 'Default', '3D')
        pngs = sorted(p for p in os.listdir(d) if p.endswith('.png'))
        im = Image.open(os.path.join(d, pngs[0])).convert('RGBA').convert('RGBa')
        im = im.resize((size, size), Image.Resampling.LANCZOS).convert('RGBA')
        layer = Image.new('RGBA', (256, 256), (0, 0, 0, 0))
        layer.paste(im, (x, y))
        canvas = Image.alpha_composite(canvas, layer)
    return canvas.convert('RGBa').resize((px, px), Image.Resampling.BOX).convert('RGBA')


def load_subgroups(work):
    """emoji-test.txt: normalised sequence -> subgroup"""
    sub = ''
    out = {}
    with open(os.path.join(work, 'emoji-test.txt'), encoding='utf-8') as f:
        for line in f:
            if line.startswith('# subgroup:'):
                sub = line.split(':', 1)[1].strip()
                continue
            if not line.strip() or line.startswith('#'):
                continue
            out.setdefault(norm(seq_of(line.split(';', 1)[0])), sub)
    return out


def is_family(k, name_sub):
    """a family sequence (family, family: man, woman, boy, ...)"""
    if k == (FAMILY,):
        return True
    if name_sub.get(k) not in ('family', 'person-symbol') or 0x200D not in k:
        return False
    people = {0x1F468, 0x1F469, 0x1F466, 0x1F467, 0x1F9D1, 0x1F9D2}
    parts = [c for c in k if c != 0x200D]
    return all(c in people for c in parts) and len(parts) >= 2 and any(c in (0x1F466, 0x1F467, 0x1F9D2) for c in parts)


def extras(work, have, order):
    """the flags and families Fluent has not: [(normalised seq, fully
    qualified seq, group, kind, name)], kind 'flag' or 'family'"""
    subs = load_subgroups(work)
    files = {f[:-4] for f in os.listdir(os.path.join(work, 'flag-icons', 'flags', '4x3')) if f.endswith('.svg')}
    out = []
    for k, (r, g, q) in order.items():
        if k in have or g == 'Component' or q is None:
            continue
        if g == 'Flags':
            n = flag_name(k, files)
            if n:
                out.append((k, q, g, 'flag', n))
        elif is_family(k, subs):
            out.append((k, q, g, 'family', None))
    return out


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
    # Phone 17c: the flags and families Fluent has not; png is None, the
    # kind says what is drawn. Of the families only the family itself is
    # in the palette (the default tone's flag).
    ext = extras(work, set(seen), order)
    flag_names = sorted({e[4] for e in ext if e[3] == 'flag'})
    flags = render_flags(work, flag_names) if flag_names else {}
    look = FlagLook(PX_DEFAULT)
    for k, q, g, kind, name in ext:
        seen[k] = (q, (kind, name), g, kind == 'flag' or k == (FAMILY,))
    keys = sorted(seen)
    index = {k: i for i, k in enumerate(keys)}
    n = len(keys)

    data = bytearray()
    ktab = bytearray()
    cps = []
    sizes = {PX_DEFAULT: 0, PX_TONE: 0}
    extra_bytes = {'flag': 0, 'family': 0}
    extra_count = {'flag': 0, 'family': 0}
    family_at = None                    # (offset, length): one image for all
    for i, k in enumerate(keys):
        seq, png, group, default = seen[k]
        q = order.get(k, (0, '', None))[2]
        out_seq = q if q is not None else seq
        if isinstance(png, tuple):
            kind, name = png
            px = PX_DEFAULT
            extra_count[kind] += 1
            if kind == 'family' and family_at:
                off, zl = family_at
            else:
                im = look(flags[name]) if kind == 'flag' else family_image(work, px)
                z = deflate(rgb565a8(im))
                off, zl = len(data), len(z)
                data += z
                sizes[px] += zl
                extra_bytes[kind] += zl
                if kind == 'family':
                    family_at = (off, zl)
            ktab += struct.pack('<IBBBBIHH', len(cps), len(out_seq), 1 if default else 0, px, 0, off, zl, 0)
            cps.extend(out_seq)
            continue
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
            if isinstance(it[1], tuple) and it[1][0] == 'family' and k != (FAMILY,):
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
    print('emoji partition: %d emoji, %d bytes (%.2f MB of %.2f MB, %d bytes free); %d px %d KB, %d px %d KB' % (
        n, total, total / 1048576, PART_SIZE / 1048576, PART_SIZE - total, PX_DEFAULT, sizes[PX_DEFAULT] // 1024,
        PX_TONE, sizes[PX_TONE] // 1024))
    print('  flags (flag-icons): %d, %d bytes; families: %d sequences, one image of %d bytes' % (
        extra_count['flag'], extra_bytes['flag'], extra_count['family'], extra_bytes['family']))
    for name, s in zip(SECTION_NAMES, sections):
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
