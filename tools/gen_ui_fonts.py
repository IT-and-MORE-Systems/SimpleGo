#!/usr/bin/env python3
# SimpleGo - gen_ui_fonts.py
# SPDX-License-Identifier: AGPL-3.0
#
# Bitmap fonts of the P4 UI (LVGL, 4 bpp, uncompressed) from the official
# Inter, Space Grotesk and DejaVu sources, with lv_font_conv:
#
#   python tools/gen_ui_fonts.py FONT_DIR LV_FONT_CONV
#
# FONT_DIR holds:
#   Inter-Regular.ttf, Inter-Medium.ttf, Inter-SemiBold.ttf
#       Inter 4.1, extras/ttf of github.com/rsms/inter/releases (Inter-4.1.zip)
#   SpaceGrotesk-SemiBold.ttf
#       Space Grotesk 2.0.0 (github.com/floriankarsten/space-grotesk/releases,
#       SpaceGrotesk-2.0.0.zip) has no static 600: the instance of its
#       variable font ttf/SpaceGrotesk[wght].ttf at wght 600, made with
#       fontTools 4.60.1:
#         fonttools varLib.instancer "SpaceGrotesk[wght].ttf" wght=600 --static
#                   -o SpaceGrotesk-SemiBold.ttf
#   SpaceGrotesk-Regular.ttf
#       the instance at wght 400, made the same way (wght=400), for the
#       calculator's display
#   SpaceGrotesk-Medium.ttf
#       the instance at wght 500 (wght=500), template release 1: the
#       technical lines and the list's counts
#   SpaceGrotesk-Bold.ttf
#       Space Grotesk 2.0.0, ttf/static
#   Inter-Italic.ttf
#       Inter 4.1, extras/ttf (Phone 19j: italic in formatted messages)
#   DejaVuSansMono.ttf
#       DejaVu Sans Mono 2.37 (Phone 19j: code in formatted messages)
#   Inter-LICENSE.txt, SpaceGrotesk-OFL.txt
#       the licence texts of both archives (SIL Open Font License 1.1)
#   DejaVu-LICENSE.txt
#       the licence text of the font's name table (entry 13)
# LV_FONT_CONV is the lv_font_conv 1.5.3 executable (npm lv_font_conv).
#
# Output: devices/esp32p4_jc4880/ui/fonts/ (one .c per font, ui_fonts.h,
# the three licence texts). Only the weights and sizes the approved design
# uses (SIZES below).

import os
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, 'devices', 'esp32p4_jc4880', 'ui', 'fonts')

# Basic Latin, Latin-1 Supplement, Latin Extended-A (Phone 17c: the
# keyboard's accent rows, ā ē ė ę ī į ł ń ō œ ś š ū ź ż ž and their
# capitals, and the rest of the block for messages in other European
# languages), and the punctuation messages and the UI strings use: en dash
# (in user text only), quotes, bullet, ellipsis, euro
TEXT_RANGES = '0x20-0x7E,0xA0-0x17F,0x2013,0x2018-0x201E,0x2022,0x2026,0x20AC'
# Phone 24c: the file bubble's Vault path (Vault > Anna > Files) uses the single
# right angle quote as its separator, in the 11 px detail font only
PATH_RANGES = TEXT_RANGES + ',0x203A'
# Initials in large circles: letters and digits only
INITIAL_RANGES = '0x30-0x39,0x41-0x5A,0x61-0x7A,0xC0-0xD6,0xD8-0xF6,0xF8-0xFF'
# The calculator: digits, separators, operators, parentheses, percent, and
# the letters of its error ("Error", "Fehler")
CALC_RANGES = '0x20,0x25,0x28,0x29,0x2B-0x2E,0x30-0x39,0x3D,0x45,0x46,0x65,0x68,0x6C,0x6F,0x72,0xA0,0xD7,0xF7,0x2212'
# Phone 19, the scientific calculator's input line: also the letters of
# its functions, ^, squared, cubed, superscript minus and one, pi, root
# and the ellipsis of a line that starts cut
CALC_SCI_RANGES = CALC_RANGES + ',0x5E,0x61-0x7A,0xB2,0xB3,0xB9,0x3C0,0x2026,0x207B,0x221A'
# its function keys: text, modifier y and x, superscript minus, root, pi, minus
CALC_FN_RANGES = TEXT_RANGES + ',0x2B8,0x2E3,0x207B,0x221A,0x3C0,0x2212'
# Its keys: digits, C, separators, operators, parentheses, percent, =
CALC_KEY_RANGES = '0x20,0x25,0x28,0x29,0x2B-0x2E,0x30-0x39,0x3D,0x43,0xD7,0xF7,0x2212'
# Phone 19d, the Tor start screen: its countdown (digits and the colon)
# and its phase headings (English and German letters, the ellipsis)
TOR_CLOCK_RANGES = '0x20,0x30-0x3A'
TOR_HEAD_RANGES = '0x20-0x7E,0xB7,0xC4,0xD6,0xDC,0xDF,0xE4,0xF6,0xFC,0x2013,0x2026'

FAMILIES = {
    'inter_400': 'Inter-Regular.ttf',
    'inter_500': 'Inter-Medium.ttf',
    'inter_600': 'Inter-SemiBold.ttf',
    'inter_400i': 'Inter-Italic.ttf',
    'mono_400': 'DejaVuSansMono.ttf',
    'sg_400': 'SpaceGrotesk-Regular.ttf',
    'sg_500': 'SpaceGrotesk-Medium.ttf',
    'sg_600': 'SpaceGrotesk-SemiBold.ttf',
    'sg_700': 'SpaceGrotesk-Bold.ttf',
}

# family: [(size, ranges)]
SIZES = {
    'inter_400': [(11, TEXT_RANGES),                       # template release 1: the header's second line
                  (12, TEXT_RANGES), (13, TEXT_RANGES), (14, TEXT_RANGES), (15, TEXT_RANGES),
                  (16, TEXT_RANGES), (17, TEXT_RANGES), (18, TEXT_RANGES), (19, TEXT_RANGES),
                  (20, TEXT_RANGES),                    # 17: the message field (Phone 17)
                  (22, CALC_SCI_RANGES), (28, CALC_SCI_RANGES),     # Phone 19: the calculator's
                  (34, CALC_SCI_RANGES), (44, CALC_SCI_RANGES), (58, CALC_SCI_RANGES)],  # input and result
    'inter_500': [(13, TEXT_RANGES), (14, TEXT_RANGES), (15, TEXT_RANGES),   # 14: attachment tiles
                  (16, TEXT_RANGES), (21, TEXT_RANGES),     # 13, 16: Backgrounds (Phone 17b)
                  (17, CALC_FN_RANGES),                     # Phone 19: the calculator's function keys
                  (22, TEXT_RANGES),                        # the keyboard's accent row (Phone 17c)
                  (28, CALC_KEY_RANGES),
                  (29, TOR_HEAD_RANGES)],                   # Phone 19d: the Tor start screen's phase
    'inter_600': [(11, TEXT_RANGES),                       # Phone 24: the day separator
                  (12, TEXT_RANGES), (13, TEXT_RANGES), (14, TEXT_RANGES),   # 12: palette sections
                  (15, TEXT_RANGES), (16, TEXT_RANGES), (17, TEXT_RANGES)],
    'inter_400i': [(15, TEXT_RANGES), (16, TEXT_RANGES)],                     # Phone 19j: italic in bubbles
    'mono_400': [(14, TEXT_RANGES)],                        # Phone 19j: code in bubbles
    'sg_400': [(34, CALC_RANGES), (44, CALC_RANGES), (64, CALC_RANGES),
               (100, TOR_CLOCK_RANGES)],                    # Phone 19d: the Tor start screen's countdown
    'sg_500': [(11, PATH_RANGES)],                         # template release 1: technical lines, counts
    'sg_600': [(10, TEXT_RANGES),                          # Phone 24: the reaction shield's count
               (15, TEXT_RANGES), (18, INITIAL_RANGES), (19, TEXT_RANGES),       # 19: initials, note titles
               (20, TEXT_RANGES), (22, TEXT_RANGES), (24, TEXT_RANGES), (26, TEXT_RANGES),
               (28, TEXT_RANGES),                                  # 28: UnknownServerFull (Phone 18)
               (30, TEXT_RANGES), (38, INITIAL_RANGES), (44, INITIAL_RANGES)],
    'sg_700': [(22, '0x20,0x47,0x4F')],          # "GO"
}


def main() -> int:
    if len(sys.argv) != 3:
        print('usage: gen_ui_fonts.py FONT_DIR LV_FONT_CONV', file=sys.stderr)
        return 2
    fdir, conv = sys.argv[1], sys.argv[2]
    os.makedirs(OUT, exist_ok=True)
    names = []
    for fam, sizes in SIZES.items():
        ttf = os.path.join(fdir, FAMILIES[fam])
        for size, ranges in sizes:
            name = f'ui_font_{fam}_{size}'
            dst = os.path.join(OUT, name + '.c')
            cmd = [conv, '--bpp', '4', '--size', str(size), '--no-compress',
                   '--format', 'lvgl', '--lv-include', 'lvgl.h', '--lv-font-name', name,
                   '--font', ttf, '-r', ranges, '-o', dst]
            subprocess.run(cmd, check=True, shell=(os.name == 'nt'))
            with open(dst, encoding='utf-8') as f:
                src = f.read()
            # LVGL 9 has no lv_font_fmt_txt_glyph_cache_t: lv_font_conv
            # 1.5.3 guards it with LVGL_VERSION_MAJOR, nothing to patch
            src = src.replace('\r\n', '\n')
            # the output's path as given from the repository's root
            src = src.replace(dst, f'devices/esp32p4_jc4880/ui/fonts/{name}.c')
            lic = ('DejaVu fonts licence (Bitstream Vera), see the licence text'
                   if fam.startswith('mono') else 'SIL Open Font License 1.1, see the licence texts')
            hdr = (f'/* GENERATED by tools/gen_ui_fonts.py ({FAMILIES[fam]}, {size} px, 4 bpp).\n'
                   f' * Font Software: {lic}\n'
                   f' * in this folder. */\n')
            with open(dst, 'w', encoding='utf-8', newline='\n') as f:
                f.write(hdr + src)
            names.append(name)
            print(f'{name}: {os.path.getsize(dst)} bytes of C')
    with open(os.path.join(OUT, 'ui_fonts.h'), 'w', encoding='utf-8', newline='\n') as f:
        f.write('/**\n * SimpleGo - ui_fonts.h\n * The P4 UI\'s bitmap fonts.\n *\n'
                ' * GENERATED by tools/gen_ui_fonts.py: do not edit.\n *\n'
                ' * SPDX-License-Identifier: AGPL-3.0\n */\n'
                '#ifndef UI_FONTS_H\n#define UI_FONTS_H\n\n#include "lvgl.h"\n\n')
        for n in names:
            f.write(f'LV_FONT_DECLARE({n})\n')
        f.write('\n#endif /* UI_FONTS_H */\n')
    shutil.copyfile(os.path.join(fdir, 'Inter-LICENSE.txt'), os.path.join(OUT, 'OFL-Inter.txt'))
    shutil.copyfile(os.path.join(fdir, 'SpaceGrotesk-OFL.txt'), os.path.join(OUT, 'OFL-SpaceGrotesk.txt'))
    shutil.copyfile(os.path.join(fdir, 'DejaVu-LICENSE.txt'), os.path.join(OUT, 'LICENSE-DejaVu.txt'))
    return 0


if __name__ == '__main__':
    sys.exit(main())
