/**
 * SimpleGo - sg_mem.c
 * The tracked allocator of the core (see sg_mem.h).
 *
 * Each block: a 16-byte header (list links, size, tag), then the caller's
 * bytes. The tag is the header's address mixed with a constant, so a
 * pointer from another allocator is recognised and handed to the heap as
 * it is. Every free zeroes the whole block, header included.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "sg_mem.h"

#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"

typedef struct sg_hdr {
    struct sg_hdr *prev;
    struct sg_hdr *next;
    size_t size;
    uintptr_t tag;
} sg_hdr_t;

_Static_assert(sizeof(sg_hdr_t) == 16, "the header keeps the heap's 16-byte alignment");

#define SG_TAG 0x53474D45u  /* "SGME" */
#define TAG_OF(h) ((uintptr_t)(h) ^ SG_TAG)

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static sg_hdr_t *s_head;
static size_t s_blocks, s_bytes, s_peak, s_released;

/* zero n bytes the compiler cannot drop as a dead store before a free */
static void wipe(void *p, size_t n)
{
    memset(p, 0, n);
    __asm__ __volatile__("" : : "r"(p) : "memory");
}

static void link_in(sg_hdr_t *h, size_t n)
{
    h->size = n;
    h->tag = TAG_OF(h);
    h->prev = NULL;
    taskENTER_CRITICAL(&s_mux);
    h->next = s_head;
    if (s_head) s_head->prev = h;
    s_head = h;
    s_blocks++;
    s_bytes += n;
    if (s_bytes > s_peak) s_peak = s_bytes;
    taskEXIT_CRITICAL(&s_mux);
}

static void unlink_out(sg_hdr_t *h)
{
    taskENTER_CRITICAL(&s_mux);
    if (h->prev) h->prev->next = h->next;
    else s_head = h->next;
    if (h->next) h->next->prev = h->prev;
    s_blocks--;
    s_bytes -= h->size;
    taskEXIT_CRITICAL(&s_mux);
}

/* the header of p, or NULL when p is not an sg_mem block */
static sg_hdr_t *hdr_of(void *p)
{
    sg_hdr_t *h = (sg_hdr_t *)p - 1;
    return h->tag == TAG_OF(h) ? h : NULL;
}

static void *track(void *base, size_t n)
{
    if (!base) return NULL;
    sg_hdr_t *h = base;
    link_in(h, n);
    return h + 1;
}

static void release(sg_hdr_t *h)
{
    size_t n = h->size;
    wipe(h, sizeof(*h) + n);
    heap_caps_free(h);
}

void *sg_mem_malloc(size_t n)
{
    if (n > SIZE_MAX - sizeof(sg_hdr_t)) return NULL;
    return track(malloc(sizeof(sg_hdr_t) + n), n);
}

void *sg_mem_caps_malloc(size_t n, uint32_t caps)
{
    if (n > SIZE_MAX - sizeof(sg_hdr_t)) return NULL;
    return track(heap_caps_malloc(sizeof(sg_hdr_t) + n, caps), n);
}

void *sg_mem_calloc(size_t count, size_t size)
{
    if (size && count > (SIZE_MAX - sizeof(sg_hdr_t)) / size) return NULL;
    size_t n = count * size;
    return track(calloc(1, sizeof(sg_hdr_t) + n), n);
}

void *sg_mem_caps_calloc(size_t count, size_t size, uint32_t caps)
{
    if (size && count > (SIZE_MAX - sizeof(sg_hdr_t)) / size) return NULL;
    size_t n = count * size;
    return track(heap_caps_calloc(1, sizeof(sg_hdr_t) + n, caps), n);
}

void sg_mem_free(void *p)
{
    if (!p) return;
    sg_hdr_t *h = hdr_of(p);
    if (!h) {
        heap_caps_free(p);
        return;
    }
    unlink_out(h);
    release(h);
}

/* a new block, the bytes copied, the old block zeroed: no copy of the
 * contents stays behind in freed memory */
static void *move(void *p, size_t n, void *(*alloc)(size_t, uint32_t), uint32_t caps)
{
    if (!p) return alloc(n, caps);
    if (n == 0) {
        sg_mem_free(p);
        return NULL;
    }
    sg_hdr_t *h = hdr_of(p);
    if (!h) return caps ? heap_caps_realloc(p, n, caps) : realloc(p, n);
    void *q = alloc(n, caps);
    if (!q) return NULL;
    memcpy(q, p, h->size < n ? h->size : n);
    sg_mem_free(p);
    return q;
}

static void *alloc_default(size_t n, uint32_t caps)
{
    (void)caps;
    return sg_mem_malloc(n);
}

void *sg_mem_realloc(void *p, size_t n)
{
    return move(p, n, alloc_default, 0);
}

void *sg_mem_caps_realloc(void *p, size_t n, uint32_t caps)
{
    return move(p, n, sg_mem_caps_malloc, caps);
}

char *sg_mem_strdup(const char *s)
{
    size_t n = strlen(s) + 1;
    char *d = sg_mem_malloc(n);
    if (d) memcpy(d, s, n);
    return d;
}

char *sg_mem_strndup(const char *s, size_t n)
{
    size_t len = strnlen(s, n);
    char *d = sg_mem_malloc(len + 1);
    if (d) {
        memcpy(d, s, len);
        d[len] = 0;
    }
    return d;
}

void *sg_mem_untracked_calloc(size_t count, size_t size, uint32_t caps)
{
    return heap_caps_calloc(count, size, caps);
}

void sg_mem_untracked_free(void *p, size_t size)
{
    if (!p) return;
    wipe(p, size);
    heap_caps_free(p);
}

void sg_mem_stats(sg_mem_stats_t *out)
{
    taskENTER_CRITICAL(&s_mux);
    out->blocks = s_blocks;
    out->bytes = s_bytes;
    out->peak_bytes = s_peak;
    out->released = s_released;
    taskEXIT_CRITICAL(&s_mux);
}

size_t sg_mem_release_all(void)
{
    size_t n = 0;
    for (;;) {
        taskENTER_CRITICAL(&s_mux);
        sg_hdr_t *h = s_head;
        if (h) {
            s_head = h->next;
            if (s_head) s_head->prev = NULL;
            s_blocks--;
            s_bytes -= h->size;
        }
        taskEXIT_CRITICAL(&s_mux);
        if (!h) break;
        release(h);
        n++;
    }
    taskENTER_CRITICAL(&s_mux);
    s_released = n;
    taskEXIT_CRITICAL(&s_mux);
    return n;
}
