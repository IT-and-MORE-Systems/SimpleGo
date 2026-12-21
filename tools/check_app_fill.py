#!/usr/bin/env python3
# SimpleGo - check_app_fill.py
# SPDX-License-Identifier: AGPL-3.0
#
# Phone 29: warns when the app image fills more than --limit percent of the
# smallest app partition. The ESP-IDF size check only stops a build once the
# image no longer fits; this gives notice before that. The root
# CMakeLists.txt runs it after every build. It never fails a build.
#
#   python tools/check_app_fill.py --table build/partition_table/partition-table.bin \
#          --app build/simplex_client.bin [--limit 85]

import argparse
import os
import struct

ENTRY = 32
MAGIC = 0x50AA          # a partition entry; the table ends at the first other
TYPE_APP = 0x00


def smallest_app(path):
    with open(path, 'rb') as f:
        data = f.read()
    best = None
    for at in range(0, len(data) - ENTRY + 1, ENTRY):
        magic, ptype, _sub, _off, size, name = struct.unpack_from('<HBBII16s', data, at)
        if magic != MAGIC:
            break
        if ptype == TYPE_APP and (best is None or size < best[1]):
            best = (name.rstrip(b'\0').decode('ascii', 'replace'), size)
    return best


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--table', required=True)
    ap.add_argument('--app', required=True)
    ap.add_argument('--limit', type=int, default=85)
    a = ap.parse_args()
    part = smallest_app(a.table)
    if not part:
        return
    name, size = part
    used = os.path.getsize(a.app)
    if used * 100 > size * a.limit:
        print('WARNING: %s fills %.1f %% of the app partition "%s" (0x%x of 0x%x bytes, '
              '0x%x free); the limit for this warning is %d %%.'
              % (os.path.basename(a.app), used * 100.0 / size, name, used, size,
                 size - used, a.limit))


if __name__ == '__main__':
    main()
