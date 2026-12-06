/**
 * SimpleGo - sg_mem_redirect.h
 * Force-included (-include) into every source of the core, sntrup761 and
 * zstd when CONFIG_SG_MEM_TRACK is set: their malloc, calloc, realloc,
 * free, strdup, strndup and heap_caps_* calls become sg_mem calls.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#ifndef SG_MEM_REDIRECT_H
#define SG_MEM_REDIRECT_H

#include <stdlib.h>
#include <string.h>
#include "sg_mem.h"

/* Function-like: __attribute__((malloc)) keeps its meaning. A function
 * pointer taken of malloc or free is not redirected: the code calls them
 * in a function of its own instead (tools/check_core_alloc.py finds any
 * that is left). esp_heap_caps.h, read later, declares the sg_mem names
 * with the same types. */
#define malloc(n)                 sg_mem_malloc(n)
#define calloc(n, s)              sg_mem_calloc(n, s)
#define realloc(p, n)             sg_mem_realloc(p, n)
#define free(p)                   sg_mem_free(p)
#define strdup(s)                 sg_mem_strdup(s)
#define strndup(s, n)             sg_mem_strndup(s, n)
#define heap_caps_malloc(n, c)    sg_mem_caps_malloc(n, c)
#define heap_caps_calloc(n, s, c) sg_mem_caps_calloc(n, s, c)
#define heap_caps_realloc(p, n, c) sg_mem_caps_realloc(p, n, c)
#define heap_caps_free(p)         sg_mem_free(p)

#endif /* SG_MEM_REDIRECT_H */
