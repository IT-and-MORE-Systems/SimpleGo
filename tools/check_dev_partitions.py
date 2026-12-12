#!/usr/bin/env python3
# SimpleGo - check_dev_partitions.py
# SPDX-License-Identifier: AGPL-3.0
#
# Phone 19d: checks the P4 development partition table for Phone plus Tor
# (devices/esp32p4_jc4880/partitions_dev_tor.csv) against the normal one
# (partitions.csv) on the host, before any flash:
#   - every data partition of the normal table (nvs, otadata, phy_init,
#     nvs_keys, c6_fw, sg_keys, emoji) has the same offset and size, so
#     flashing the new table keeps the profile;
#   - one app slot that holds Phone plus Tor (APP_NEED bytes) with margin;
#   - a partition for Tor's guard state;
#   - nothing overlaps, everything is 4 KB aligned, apps 64 KB aligned,
#     the table ends inside the 16 MB flash;
#   - optionally the built app images (--image FILE ...) fit the slot.
#
#   python tools/check_dev_partitions.py [--image build/simplex_client.bin ...]

import argparse
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEV = os.path.join(ROOT, 'devices', 'esp32p4_jc4880')
FLASH = 16 * 1024 * 1024
TABLE_END = 0x11000             # the table at 0x10000 (sdkconfig.defaults)
APP_NEED = int(4.2 * 1024 * 1024) + int(4.3 * 1024 * 1024)   # Phone + Tor (phone-tor-comm-015)


def parse(path):
    parts = []
    for line in open(path, encoding='utf-8'):
        line = line.split('#', 1)[0].strip()
        if not line:
            continue
        f = [x.strip() for x in line.split(',')]
        parts.append({'name': f[0], 'type': f[1], 'sub': f[2], 'off': int(f[3], 0), 'size': int(f[4], 0)})
    return parts


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--image', action='append', default=[])
    a = ap.parse_args()
    old = parse(os.path.join(DEV, 'partitions.csv'))
    new = parse(os.path.join(DEV, 'partitions_dev_tor.csv'))
    by = {p['name']: p for p in new}
    fails = 0

    def check(ok, msg):
        nonlocal fails
        print(('PASS ' if ok else 'FAIL ') + msg)
        if not ok:
            fails += 1

    for p in old:
        if p['type'] != 'data':
            continue
        q = by.get(p['name'])
        check(q is not None and q['off'] == p['off'] and q['size'] == p['size'],
              f"{p['name']} keeps 0x{p['off']:06x}, {p['size'] // 1024} KB")
    apps = [p for p in new if p['type'] == 'app']
    check(len(apps) == 1, f'one app slot ({len(apps)})')
    if apps:
        s = apps[0]['size']
        check(s >= APP_NEED + 1024 * 1024,
              f"app slot {s / 1048576:.2f} MB holds Phone plus Tor ({APP_NEED / 1048576:.2f} MB) with "
              f"{(s - APP_NEED) / 1048576:.2f} MB margin")
        check(apps[0]['off'] % 0x10000 == 0, 'app slot 64 KB aligned')
        for img in a.image:
            n = os.path.getsize(img)
            check(n <= s, f'{os.path.basename(img)}: {n} bytes, {s - n} free in the slot')
    tor = by.get('tor_state')
    check(tor is not None and tor['type'] == 'data' and tor['size'] >= 64 * 1024,
          "tor_state for Tor's guard state")
    end = TABLE_END
    for p in sorted(new, key=lambda p: p['off']):
        check(p['off'] >= end and p['off'] % 0x1000 == 0 and p['size'] % 0x1000 == 0,
              f"{p['name']} at 0x{p['off']:06x} after 0x{end:06x}, aligned")
        end = p['off'] + p['size']
    check(end <= FLASH, f'the table ends at 0x{end:06x} (flash 0x{FLASH:06x})')
    print('PASS' if not fails else f'FAIL ({fails})')
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
