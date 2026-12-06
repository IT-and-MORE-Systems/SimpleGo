/**
 * SimpleGo - sg_mem.h
 * The tracked allocator of the core (see CMakeLists.txt).
 *
 * Blocks carry a 16-byte header and sit on one list. sg_mem_free() and
 * sg_mem_realloc() accept pointers that did not come from sg_mem (a
 * library's own malloc): those go to the heap as they are.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#ifndef SG_MEM_H
#define SG_MEM_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* malloc and friends: placed like malloc() (internal RAM below the board's
 * SPIRAM_MALLOC_ALWAYSINTERNAL, PSRAM above) */
void *sg_mem_malloc(size_t n);
void *sg_mem_calloc(size_t count, size_t size);
void *sg_mem_realloc(void *p, size_t n);
void sg_mem_free(void *p);
char *sg_mem_strdup(const char *s);
char *sg_mem_strndup(const char *s, size_t n);

/* heap_caps_* with the same caps */
void *sg_mem_caps_malloc(size_t n, uint32_t caps);
void *sg_mem_caps_calloc(size_t count, size_t size, uint32_t caps);
void *sg_mem_caps_realloc(void *p, size_t n, uint32_t caps);

/* Blocks that must stay valid after sg_mem_release_all() (freed later by
 * a callback of another task): not on the list, zeroed when freed */
void *sg_mem_untracked_calloc(size_t count, size_t size, uint32_t caps);
void sg_mem_untracked_free(void *p, size_t size);

typedef struct {
    size_t blocks;      /* live blocks */
    size_t bytes;       /* live bytes (without the headers) */
    size_t peak_bytes;  /* the most live bytes since the start */
    size_t released;    /* blocks the last sg_mem_release_all() freed */
} sg_mem_stats_t;

void sg_mem_stats(sg_mem_stats_t *out);

/* Zero and free every block still on the list. Only when no task uses
 * them any more (the core is stopped). Returns the number of blocks. */
size_t sg_mem_release_all(void);

/* The static state (.data and .bss) of the core, sntrup761, wolfSSL and
 * zstd back to what the program loaded: only while no task runs their
 * code and after their kernel objects are deleted. Returns the bytes. */
size_t sg_mem_state_reset(void);

#ifdef __cplusplus
}
#endif

#endif /* SG_MEM_H */
