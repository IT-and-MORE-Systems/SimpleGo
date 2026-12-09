/**
 * SimpleGo - xftp_mem.h
 * Heap blocks of the XFTP client
 *
 * Every block the XFTP code takes is in PSRAM (Phone 14 rule: internal RAM
 * stays for stacks and DMA) and, on the P4, on the tracked list of sg_mem
 * (the core is built with sg_mem_redirect.h, which turns heap_caps_* into
 * sg_mem calls), so a lock zeroes and frees it. Blocks are zeroed before
 * they are freed: they may hold keys, ciphertext or plaintext.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#ifndef XFTP_MEM_H
#define XFTP_MEM_H

#include <stddef.h>
#include <stdint.h>

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#define XFTP_CAPS (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
static inline void *xftp_alloc(size_t n) { return n ? heap_caps_calloc(1, n, XFTP_CAPS) : NULL; }
static inline void xftp_free_raw(void *p) { heap_caps_free(p); }
#else
#include <stdlib.h>
/* host tests may count blocks and bytes (xftp_mem_hook.c) */
#ifdef XFTP_HOST_MEM_HOOK
void *xftp_host_alloc(size_t n);
void xftp_host_free(void *p);
static inline void *xftp_alloc(size_t n) { return n ? xftp_host_alloc(n) : NULL; }
static inline void xftp_free_raw(void *p) { xftp_host_free(p); }
#else
static inline void *xftp_alloc(size_t n) { return n ? calloc(1, n) : NULL; }
static inline void xftp_free_raw(void *p) { free(p); }
#endif
#endif

static inline void xftp_wipe(void *p, size_t n)
{
    volatile uint8_t *v = (volatile uint8_t *)p;
    while (n--) *v++ = 0;
}

/* Zero n bytes of p, then free it. NULL is fine. */
static inline void xftp_free(void *p, size_t n)
{
    if (!p) return;
    xftp_wipe(p, n);
    xftp_free_raw(p);
}

#endif /* XFTP_MEM_H */
