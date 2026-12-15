/**
 * sg_tor_arena.c - the PSRAM region a device hands to Tor (#113)
 *
 * simplego_tor_set_arena() gives Tor one contiguous PSRAM region, reserved by
 * the device at boot before its heap fragments. The archive's global allocator
 * sends every request of at least CONFIG_SIMPLEGO_TOR_ARENA_THRESHOLD_KB here
 * and never to the normal heap; a request that does not fit is refused (the
 * start ends with BLOCKED, reason MEMORY). A block made here stays here when it
 * is resized.
 *
 * #114: a fixed layout instead of one shared heap (#113's TLSF heap needed
 * 12 MiB: the router list stayed in the middle and split the region). Three
 * places, each holding one block at a time:
 *   - the text place (the region minus the two list places): a request of
 *     SGTOR_ARENA_TEXT_MIN (2 MiB) or more: the one large text of the
 *     directory (a download's decoded body, the stored consensus text read at
 *     the start, a diff's result); only one of them lives at a time;
 *   - two list places of SIMPLEGO_TOR_ARENA_LIST_BYTES each: smaller requests
 *     (the router lists: the old and the new one during a refresh).
 * A block grows and shrinks in place up to its place's size (no copy). A block
 * whose new size belongs to the other kind of place moves there if that place
 * is free (a 1 to 2 MiB diff decoded into the text place moves to a list
 * place); else it stays where it is if it fits, or is refused.
 *
 * Lifetime: the places are emptied at every start (sgtor_arena_begin, called
 * by the archive), so each start finds the region empty.
 * Between a stop and the next start nothing of Tor points into it and nothing
 * here reads it: the device may zero it. Without simplego_tor_set_arena()
 * nothing of this is used (the archive behaves as 0.112.0).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "sdkconfig.h"
#include "esp_err.h"
#include "esp_memory_utils.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "simplego_tor_start.h"

#ifndef CONFIG_SIMPLEGO_TOR_ARENA_THRESHOLD_KB
#define CONFIG_SIMPLEGO_TOR_ARENA_THRESHOLD_KB 1024
#endif
/* Requests of this size or more go to the text place, smaller ones to a list
 * place. The archive opens a growing text at this size (tor-llcrypto
 * lab_prof::text_place::OPEN, checked at every start). */
#define SGTOR_ARENA_TEXT_MIN ((size_t)2u * 1024u * 1024u)
#define LIST_LEN ((size_t)SIMPLEGO_TOR_ARENA_LIST_BYTES)
/* The smallest region: the two list places and a text place of TEXT_MIN. */
#define ARENA_FLOOR (2u * LIST_LEN + SGTOR_ARENA_TEXT_MIN)
enum { TEXT = 0, LIST_A = 1, LIST_B = 2, PLACES = 3 };

/* The most recent blocks made in the region, for the lab's rows (no addresses).
 * The desk app's lab code mirrors this layout (sgtor_arena_history). */
#define HIST 32
typedef struct {
    uint32_t size;        /* requested bytes (after the last resize) */
    uint32_t used_after;  /* region bytes in use right after it was made */
    uint32_t made_ms;     /* ms since boot */
    uint32_t freed_ms;    /* 0 while it lives */
    uint8_t step;         /* the session step (archive) */
    uint8_t place;        /* #114: 0 text, 1 or 2 list */
    char task[16];        /* the FreeRTOS task that asked */
} sgtor_arena_block_t;

typedef struct {
    uint8_t *base;
    size_t cap;
    size_t size;          /* bytes of the block living here, 0 if none */
    bool busy;
} place_t;

static struct {
    uint8_t *base;
    size_t len;
    SemaphoreHandle_t mx;
    StaticSemaphore_t mx_buf;
    bool begun;            /* a start has begun since the region was set */
    place_t pl[PLACES];
    size_t used, peak, blocks, refused, biggest;
    size_t refused_size, busy_refused, text_peak, list_peak;
    uint32_t starts, not_empty_at_begin;
    sgtor_arena_block_t hist[HIST];
    void *hist_ptr[HIST];
    unsigned hist_next;
} A;

static inline void lock(void) { xSemaphoreTake(A.mx, portMAX_DELAY); }
static inline void unlock(void) { xSemaphoreGive(A.mx); }

static size_t largest_now(void)
{
    size_t l = 0;
    for (int i = 0; i < PLACES; i++) if (!A.pl[i].busy && A.pl[i].cap > l) l = A.pl[i].cap;
    return l;
}

/* The places over the region: the text place first, then the two lists (all
 * 16-byte aligned: the base is, and the list length is a multiple of 64). */
static void lay_out(void)
{
    size_t text = A.len - 2u * LIST_LEN;
    A.pl[TEXT] = (place_t){ .base = A.base, .cap = text };
    A.pl[LIST_A] = (place_t){ .base = A.base + text, .cap = LIST_LEN };
    A.pl[LIST_B] = (place_t){ .base = A.base + text + LIST_LEN, .cap = LIST_LEN };
}

esp_err_t simplego_tor_set_arena(void *base, size_t len)
{
    if (A.base) return ESP_ERR_INVALID_STATE;            /* once per boot */
    if (A.begun) return ESP_ERR_INVALID_STATE;
    if (!base || ((uintptr_t)base & 15u) != 0) return ESP_ERR_INVALID_ARG;
    if (len < ARENA_FLOOR) return ESP_ERR_INVALID_SIZE;
    if (!esp_ptr_external_ram(base) || !esp_ptr_external_ram((uint8_t *)base + len - 1)) return ESP_ERR_INVALID_ARG;
    A.mx = xSemaphoreCreateMutexStatic(&A.mx_buf);
    if (!A.mx) return ESP_FAIL;
    A.base = base;
    A.len = len & ~(size_t)15u;
    lay_out();
    return ESP_OK;
}

esp_err_t simplego_tor_arena_stats(simplego_tor_arena_stats_t *out)
{
    if (!out) return ESP_ERR_INVALID_ARG;
    memset(out, 0, sizeof *out);
    if (!A.base) return ESP_ERR_INVALID_STATE;
    lock();
    out->len = A.len;
    out->used = A.used;
    out->peak = A.peak;
    out->blocks = A.blocks;
    out->refused = A.refused;
    out->refused_size = A.refused_size;
    out->biggest = A.biggest;
    out->largest_free = largest_now();
    out->text_len = A.pl[TEXT].cap;
    out->list_len = LIST_LEN;
    out->text_peak = A.text_peak;
    out->list_peak = A.list_peak;
    out->busy_refused = A.busy_refused;
    unlock();
    return ESP_OK;
}

/* ---- the archive's side (not in a public header) ------------------------- */

/* The threshold in bytes, 0 if no region was set. */
size_t sgtor_arena_threshold(void) { return A.base ? (size_t)CONFIG_SIMPLEGO_TOR_ARENA_THRESHOLD_KB * 1024u : 0; }

/* #114: the size from which a request goes to the text place. */
size_t sgtor_arena_text_min(void) { return SGTOR_ARENA_TEXT_MIN; }

/* The region's bounds (0, 0 if none). */
void sgtor_arena_bounds(uintptr_t *lo, uintptr_t *hi)
{
    *lo = (uintptr_t)A.base;
    *hi = (uintptr_t)A.base + A.len;
}

/* A start begins: the places are emptied if no block lives in them (else one
 * did survive a stop: counted, and the places are kept). */
void sgtor_arena_begin(void)
{
    if (!A.base) { A.begun = true; return; }
    lock();
    A.begun = true;
    A.starts++;
    if (A.blocks == 0) {
        lay_out();
        A.peak = 0;
        A.text_peak = 0;
        A.list_peak = 0;
    } else {
        A.not_empty_at_begin++;
    }
    unlock();
}

static void hist_add(void *p, size_t bytes, uint8_t step, int place)
{
    unsigned i = A.hist_next++ % HIST;
    sgtor_arena_block_t *h = &A.hist[i];
    memset(h, 0, sizeof *h);
    h->size = bytes;
    h->step = step;
    h->place = (uint8_t)place;
    h->made_ms = (uint32_t)(esp_timer_get_time() / 1000);
    const char *name = pcTaskGetName(NULL);
    if (name) strlcpy(h->task, name, sizeof h->task);
    h->used_after = A.used;
    A.hist_ptr[i] = p;
}
static void hist_free(void *p)
{
    for (unsigned i = 0; i < HIST; i++) {
        if (A.hist_ptr[i] == p) {
            A.hist[i].freed_ms = (uint32_t)(esp_timer_get_time() / 1000);
            A.hist_ptr[i] = NULL;
        }
    }
}
static void hist_resize(void *p, size_t bytes)
{
    for (unsigned i = 0; i < HIST; i++) if (A.hist_ptr[i] == p) A.hist[i].size = bytes;
}
static void refuse(size_t bytes, bool busy)
{
    A.refused++;
    A.refused_size = bytes;
    if (busy) A.busy_refused++;
}
static void count(void)
{
    size_t used = 0, lists = 0;
    for (int i = 0; i < PLACES; i++) {
        if (!A.pl[i].busy) continue;
        used += A.pl[i].size;
        if (i != TEXT) lists += A.pl[i].size;
    }
    A.used = used;
    if (used > A.peak) A.peak = used;
    if (A.pl[TEXT].busy && A.pl[TEXT].size > A.text_peak) A.text_peak = A.pl[TEXT].size;
    if (lists > A.list_peak) A.list_peak = lists;
}

static int place_of(const void *p)
{
    for (int i = 0; i < PLACES; i++) if (A.pl[i].busy && A.pl[i].base == (const uint8_t *)p) return i;
    return -1;
}

/* A free place of the kind `bytes` belongs to that holds it: its index, or -1
 * (*busy: a place of that kind would hold it but is taken). */
static int find_place(size_t bytes, size_t align, bool *busy)
{
    *busy = false;
    int first = bytes >= SGTOR_ARENA_TEXT_MIN ? TEXT : LIST_A;
    int last = bytes >= SGTOR_ARENA_TEXT_MIN ? TEXT : LIST_B;
    for (int i = first; i <= last; i++) {
        place_t *pl = &A.pl[i];
        if (bytes > pl->cap || ((uintptr_t)pl->base & (align - 1u)) != 0) continue;
        if (pl->busy) { *busy = true; continue; }
        return i;
    }
    return -1;
}

static void *take(int i, size_t bytes)
{
    A.pl[i].busy = true;
    A.pl[i].size = bytes;
    A.blocks++;
    count();
    return A.pl[i].base;
}

void *sgtor_arena_alloc(size_t bytes, size_t align, uint8_t step)
{
    if (!A.base || bytes == 0) return NULL;
    if (align < 4) align = 4;
    lock();
    if (bytes > A.biggest) A.biggest = bytes;
    bool busy = false;
    int i = find_place(bytes, align, &busy);
    void *p = i >= 0 ? take(i, bytes) : NULL;
    if (p) hist_add(p, bytes, step, i);
    else refuse(bytes, busy);
    unlock();
    return p;
}

void sgtor_arena_free(void *p)
{
    if (!p) return;
    lock();
    int i = place_of(p);
    if (i >= 0) {
        A.pl[i].busy = false;
        A.pl[i].size = 0;
        if (A.blocks) A.blocks--;
        count();
        hist_free(p);
    }
    unlock();
}

/* Resize a block of the region inside the region: in place when its place is
 * of the new size's kind and holds it (no copy); else moved to a free place of
 * that kind (copy, the old place is freed); else in place if it still fits;
 * else null (the old block is kept). Alignment up to 16 is kept. */
void *sgtor_arena_realloc(void *p, size_t bytes, uint8_t step)
{
    lock();
    if (bytes > A.biggest) A.biggest = bytes;
    int i = place_of(p);
    void *q = NULL;
    if (i >= 0 && bytes != 0) {
        bool want_text = bytes >= SGTOR_ARENA_TEXT_MIN, busy = false;
        if (want_text == (i == TEXT) && bytes <= A.pl[i].cap) {
            q = p;
        } else {
            int j = find_place(bytes, 16, &busy);
            if (j >= 0) {
                size_t keep = A.pl[i].size < bytes ? A.pl[i].size : bytes;
                q = take(j, bytes);
                memcpy(q, p, keep);
                A.pl[i].busy = false;
                A.pl[i].size = 0;
                A.blocks--;
                hist_free(p);
                hist_add(q, bytes, step, j);
            } else if (bytes <= A.pl[i].cap) {
                q = p;    /* no free place of that kind: it stays where it is */
            }
        }
        if (q == p) { A.pl[i].size = bytes; count(); hist_resize(p, bytes); }
        if (!q) refuse(bytes, busy);
    }
    unlock();
    return q;
}

/* The largest free place now (0 if none). */
size_t sgtor_arena_largest_free(void)
{
    if (!A.base) return 0;
    lock();
    size_t l = largest_now();
    unlock();
    return l;
}

/* Lab rows: the most recent region blocks (no addresses), and the counts of
 * starts and of starts that found a block left in the region. */
unsigned sgtor_arena_history(sgtor_arena_block_t *out, unsigned max, uint32_t *starts, uint32_t *not_empty)
{
    if (!A.base) return 0;
    lock();
    unsigned n = 0, total = A.hist_next < HIST ? A.hist_next : HIST;
    for (unsigned k = 0; k < total && n < max; k++) {
        unsigned i = (A.hist_next - total + k) % HIST;
        out[n++] = A.hist[i];
    }
    if (starts) *starts = A.starts;
    if (not_empty) *not_empty = A.not_empty_at_begin;
    unlock();
    return n;
}
