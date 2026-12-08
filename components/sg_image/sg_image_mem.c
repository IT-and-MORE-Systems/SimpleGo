/**
 * SimpleGo - sg_image_mem.c
 * The counted memory of a decode: PSRAM, a 16-byte header with the size,
 * zeroed when freed.
 *
 * On the P4 (CONFIG_SG_MEM_TRACK) heap_caps_* here are sg_mem calls (the
 * component is compiled with sg_mem_redirect.h): the blocks are on the
 * tracked list, a profile lock frees and zeroes them.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include <stdlib.h>
#include <string.h>
#include "sg_image_int.h"

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "sdkconfig.h"
#endif

typedef struct {
    size_t n;
    size_t pad;
} hdr_t;
_Static_assert(sizeof(hdr_t) <= 16 && (16 % sizeof(hdr_t)) == 0, "header");

#if defined(SG_IMAGE_HOST_MEM_HOOK)
void *sg_image_host_alloc(size_t n);
void sg_image_host_free(void *p);
static void *raw_alloc(size_t n) { return sg_image_host_alloc(n); }
static void raw_free(void *p) { sg_image_host_free(p); }
#elif defined(ESP_PLATFORM)
static void *raw_alloc(size_t n)
{
    void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    /* small blocks may fall back to internal RAM; pictures never do */
    if (!p && n <= 1024) p = heap_caps_malloc(n, MALLOC_CAP_8BIT);
    return p;
}
static void raw_free(void *p) { heap_caps_free(p); }
#else
static void *raw_alloc(size_t n) { return malloc(n); }
static void raw_free(void *p) { free(p); }
#endif

void *img_alloc(img_mem_t *m, size_t n)
{
    if (n == 0) n = 1;
    if (n > SIZE_MAX / 2) return NULL;
    if (m && (m->used + n > m->budget || m->used + n < m->used)) return NULL;
    hdr_t *h = raw_alloc(sizeof(hdr_t) + n);
    if (!h) return NULL;
    h->n = n;
    h->pad = 0;
    if (m) {
        m->used += n;
        if (m->used > m->peak) m->peak = m->used;
    }
    return h + 1;
}

size_t img_size(const void *p)
{
    return p ? ((const hdr_t *)p - 1)->n : 0;
}

void img_free(img_mem_t *m, void *p)
{
    if (!p) return;
    hdr_t *h = (hdr_t *)p - 1;
    size_t n = h->n;
    if (m) m->used = m->used >= n ? m->used - n : 0;
#if !defined(CONFIG_SG_MEM_TRACK)
    /* sg_mem zeroes every block it frees; elsewhere it is done here */
    volatile uint8_t *v = (volatile uint8_t *)h;
    for (size_t i = 0; i < sizeof(hdr_t) + n; i++) v[i] = 0;
#endif
    raw_free(h);
}

void *img_realloc(img_mem_t *m, void *p, size_t n)
{
    if (!p) return img_alloc(m, n);
    size_t old = img_size(p);
    if (n <= old) return p;
    void *q = img_alloc(m, n);
    if (!q) return NULL;
    memcpy(q, p, old);
    img_free(m, p);
    return q;
}
