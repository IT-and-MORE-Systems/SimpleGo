#!/usr/bin/env python3
"""Prove that no heap allocation of the core escapes the tracked allocator.

The P4 locks a profile without a restart (Phone 15b). Every heap block that
can hold secret data must go through components/sg_mem, so that the lock
can zero and free all of it. This script reads the symbols each object of
the core's archives needs from outside (nm --undefined-only) and fails when
one of them is a heap function, unless it is a listed exception with its
reason.

usage: check_core_alloc.py BUILD_DIR

BUILD_DIR is an ESP-IDF build directory of the P4 (CONFIG_SG_MEM_TRACK=y).
The nm of the build's toolchain is taken from CMakeCache.txt.

SPDX-License-Identifier: AGPL-3.0
"""

import os
import re
import subprocess
import sys

# the heap functions of libc and ESP-IDF
HEAP = {
    'malloc', 'calloc', 'realloc', 'free', 'strdup', 'strndup',
    'reallocarray', 'aligned_alloc', 'memalign', 'posix_memalign', 'valloc',
    '_malloc_r', '_calloc_r', '_realloc_r', '_free_r', '_strdup_r', '_strndup_r',
    'asprintf', 'vasprintf', '_asprintf_r', '_vasprintf_r', 'open_memstream',
    'heap_caps_malloc', 'heap_caps_calloc', 'heap_caps_realloc', 'heap_caps_free',
    'heap_caps_malloc_prefer', 'heap_caps_calloc_prefer', 'heap_caps_realloc_prefer',
    'heap_caps_aligned_alloc', 'heap_caps_aligned_calloc', 'heap_caps_aligned_free',
    'heap_caps_malloc_default', 'heap_caps_realloc_default',
    'heap_caps_malloc_extmem_enable',
}

# the archives whose objects may hold keys or plain text
CHECKED = ['simplego_core', 'sntrup761', 'zstd', 'wolfssl']

# blocks deliberately not on the list: (archive, object) -> (symbols, why)
EXCEPTIONS = {
    ('simplego_core', 'sg_transport_direct.c.obj'): (
        {'sg_mem_untracked_calloc', 'sg_mem_untracked_free'},
        'DNS lookup contexts: the tcpip thread frees them when a lookup ends,\n'
        '    maybe after the lock; they hold a host name and are zeroed when freed'),
}

# libraries outside the checked archives that the core hands data to
OUTSIDE = [
    ('cJSON', 'allocates through the hooks the core sets (smp_chat_set_allocator): tracked'),
    ('libsodium', 'Argon2 and sodium_malloc blocks are freed in the same call; '
                  'the lock zeroes all free heap'),
    ('lwIP, Wi-Fi', 'TLS ciphertext only; the lock zeroes all free heap'),
    ('libc FILE, FATFS', 'sector and stream buffers of the SD card files, which are '
                         'encrypted; the lock zeroes all free heap'),
]


def nm_tool(build):
    with open(os.path.join(build, 'CMakeCache.txt'), encoding='utf-8') as f:
        for line in f:
            if line.startswith('CMAKE_NM:'):
                return line.split('=', 1)[1].strip()
    sys.exit('CMAKE_NM not found in CMakeCache.txt')


def config(build, key):
    try:
        with open(os.path.join(build, 'config', 'sdkconfig.h'), encoding='utf-8') as f:
            return re.search(r'#define %s (\S+)' % key, f.read()) is not None
    except OSError:
        return False


def undefined(nm, archive):
    out = subprocess.run([nm, '--undefined-only', archive], capture_output=True,
                         text=True, check=True).stdout
    obj, res = None, {}
    for line in out.splitlines():
        line = line.strip()
        if line.endswith(':') and not line.startswith('U '):
            obj = line[:-1]
            res.setdefault(obj, set())
        elif line.startswith('U ') and obj:
            res[obj].add(line[2:])
    return res


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    build = sys.argv[1]
    if not config(build, 'CONFIG_SG_MEM_TRACK'):
        sys.exit(f'{build}: CONFIG_SG_MEM_TRACK is not set')
    nm = nm_tool(build)
    bad, seen = [], 0
    for name in CHECKED:
        archive = os.path.join(build, 'esp-idf', name, f'lib{name}.a')
        if not os.path.exists(archive):
            sys.exit(f'missing {archive}')
        objs = undefined(nm, archive)
        tracked = 0
        for obj, syms in sorted(objs.items()):
            seen += 1
            if syms & {'sg_mem_malloc', 'sg_mem_calloc', 'sg_mem_realloc', 'sg_mem_free',
                        'sg_mem_caps_malloc', 'sg_mem_caps_calloc', 'sg_mem_caps_realloc',
                        'sg_mem_strdup', 'sg_mem_strndup'}:
                tracked += 1
            for s in sorted(syms & HEAP):
                bad.append(f'{name}: {obj} calls {s}')
            for s in sorted(syms):
                ok = EXCEPTIONS.get((name, obj), (set(), ''))[0]
                if s.startswith('sg_mem_untracked') and s not in ok:
                    bad.append(f'{name}: {obj} calls {s} (not a listed exception)')
        print(f'{name:14s} {len(objs):4d} objects, {tracked:3d} allocate through sg_mem')
    print(f'\n{seen} objects checked')
    print('exceptions inside the core:')
    for (lib, obj), (_, why) in EXCEPTIONS.items():
        print(f'  {lib}: {obj}: {why}')
    print('outside the checked archives:')
    for lib, why in OUTSIDE:
        print(f'  {lib}: {why}')
    if bad:
        print('\nFAIL: heap calls outside sg_mem:')
        for b in bad:
            print('  ' + b)
        return 1
    print('\nPASS: no heap call of the core escapes sg_mem')
    return 0


if __name__ == '__main__':
    sys.exit(main())
