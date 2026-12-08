/**
 * SimpleGo - sg_argon2_mman.h
 * Force-included (-include) into libsodium's argon2-core.c alone, which is
 * also built with HAVE_MMAP (the P4, the project's CMakeLists.txt): its
 * mmap/munmap path then takes Argon2id's memory from the shared block of
 * sg_mem (sg_mem_arena.c) and hands it back zeroed. ESP-IDF has no mmap;
 * nothing else of libsodium sees these names.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#ifndef SG_ARGON2_MMAN_H
#define SG_ARGON2_MMAN_H

#include <stddef.h>

#define PROT_READ   0x1
#define PROT_WRITE  0x2
#define MAP_PRIVATE 0x02
#define MAP_ANON    0x20
#define MAP_FAILED  ((void *)-1)

void *sg_argon2_mmap(void *addr, size_t len, int prot, int flags, int fd, long off);
int sg_argon2_munmap(void *p, size_t len);

#define mmap(a, l, p, f, d, o) sg_argon2_mmap(a, l, p, f, d, o)
#define munmap(p, l)           sg_argon2_munmap(p, l)

#endif /* SG_ARGON2_MMAN_H */
