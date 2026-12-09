#!/usr/bin/env python3
"""Prove that no heap allocation of the core escapes the tracked allocator,
and that all of its static state lies in the ranges a lock resets.

The P4 locks a profile without a restart (Phone 15b). Every heap block that
can hold secret data must go through components/sg_mem, so that the lock
can zero and free all of it. This script reads the symbols each object of
the core's archives needs from outside (nm --undefined-only) and fails when
one of them is a heap function, unless it is a listed exception with its
reason.

Second, the static state: every .data and .bss input section of the
archives must lie in the range components/sg_mem/linker.lf gives it, so
sg_mem_state_reset() puts it back (read from the link map). RTC memory is
listed: it survives on purpose.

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

# the archives whose objects may hold keys or plain text (sg_image: the
# pixels of received pictures; its static state is two counters and a
# per-thread pointer, no plain text, so it has no reset range)
CHECKED = ['simplego_core', 'sntrup761', 'zstd', 'wolfssl', 'sg_image']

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
    ('libsodium', "Argon2id's memory is sg_mem's shared block (zeroed when handed back "
                  'and at the lock; a heap fallback is zeroed when freed); sodium_malloc '
                  'blocks are freed in the same call; the lock zeroes all free heap'),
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


STATE = {'libsimplego_core.a': 'core', 'libsntrup761.a': 'pq',
         'libwolfssl.a': 'wolf', 'libzstd.a': 'zstd'}
CODE = ('.text', '.literal', '.rodata', '.srodata', '.debug', '.comment', '.riscv',
        '.iram', '.flash', '.note', '.eh_frame', '.gcc_except', '.xt.')


def map_sections(path):
    """(section, address, size, archive key, object) of the checked archives"""
    lines = open(path, encoding='utf-8', errors='replace').read().splitlines()
    start = next(i for i, l in enumerate(lines) if l.startswith('Linker script and memory map'))
    syms, out, i = {}, [], start
    while i < len(lines):
        l = lines[i]
        sm = re.match(r'^\s+(0x[0-9a-f]+)\s+(_sg_state_\w+)\b', l)
        if sm:
            syms[sm.group(2)] = int(sm.group(1), 16)
        m = re.match(r'^ (\.\S+|COMMON)(?:\s+(0x[0-9a-f]+)\s+(0x[0-9a-f]+)\s+(\S+))?\s*$', l)
        if m:
            sec, addr, size, obj = m.groups()
            if addr is None and i + 1 < len(lines):
                n = re.match(r'^\s+(0x[0-9a-f]+)\s+(0x[0-9a-f]+)\s+(\S+)\s*$', lines[i + 1])
                if n:
                    addr, size, obj = n.groups()
                    i += 1
            if obj and size and int(size, 16) > 0:
                for a, k in STATE.items():
                    if a in obj:
                        out.append((sec, int(addr, 16), int(size, 16), k, obj.split('(')[-1].rstrip(')')))
        i += 1
    return out, syms


def check_state(build):
    maps = [f for f in os.listdir(build) if f.endswith('.map')]
    if not maps:
        return ['no link map in the build directory']
    secs, syms = map_sections(os.path.join(build, maps[0]))
    bad, kept, n = [], [], 0
    for sec, addr, size, k, obj in secs:
        if sec.startswith(CODE):
            continue
        if sec.startswith('.rtc'):
            kept.append(f'{k}: {obj} {sec} ({size} bytes)')
            continue
        n += 1
        kind = 'bss' if sec.startswith(('.bss', '.sbss', 'COMMON')) else 'data'
        lo = syms.get(f'_sg_state_{k}_{kind}_start')
        hi = syms.get(f'_sg_state_{k}_{kind}_end')
        if lo is None or hi is None or not (lo <= addr and addr + size <= hi):
            bad.append(f'{k}: {obj} {sec} at {addr:#x} is outside the reset range')
    total = sum(syms.get(f'_sg_state_{k}_{t}_end', 0) - syms.get(f'_sg_state_{k}_{t}_start', 0)
                for k in set(STATE.values()) for t in ('data', 'bss'))
    print(f'static state: {n} sections in the reset ranges ({total} bytes)')
    print('kept on purpose (RTC memory, survives a reset):')
    for k in kept:
        print('  ' + k)
    return bad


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
    print()
    sbad = check_state(build)
    if bad or sbad:
        print('\nFAIL:')
        for b in bad + sbad:
            print('  ' + b)
        return 1
    print('\nPASS: no heap call of the core escapes sg_mem, all its static state is reset')
    return 0


if __name__ == '__main__':
    sys.exit(main())
