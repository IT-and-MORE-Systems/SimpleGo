/**
 * sg_tor_arena.c - the one PSRAM region all of Tor lives in (#130)
 *
 * simplego_tor_set_arena() gives Tor one contiguous PSRAM region, reserved by
 * the device at boot. Since #130 the region is Tor's whole memory: it is
 * registered as an ESP-IDF heap of its own (heap_caps_add_region_with_caps,
 * a TLSF heap with its own lock) whose capabilities carry a bit no other code
 * of the device asks for (MALLOC_CAP_PID7, "PIDs are not currently used").
 #131: the region carries that bit and nothing else (caps {PID7, 0, 0}). ESP-IDF
 * serves a request from a heap only if the heap has at least one of the
 * request's bits at a priority and all of them over its priorities
 * (heap_caps_base.c, heap_caps_malloc_base), so a request without PID7 (plain
 * SPIRAM, 8BIT, 32BIT, DEFAULT, ...) can never land in the region, however
 * full the device's heaps are. Every allocation of Tor asks for that bit, so it
 * is served from the region only:
 *   - the Rust heap of every size (the archive's global allocator:
 *     lab_alloc, lab_realloc, sgtor_heap_free),
 *   - Tor's C heap (zstd, SQLite, ring: tor_c_malloc and friends),
 *   - the stacks of Tor's threads (esp_pthread stack_alloc_caps,
 *     sg_tor_threads.c), freed by FreeRTOS into the region when a thread ends.
 *     esp_pthread and FreeRTOS insist on 8BIT and SPIRAM in a stack's caps
 *     (pthread.c esp_pthread_set_cfg, freertos_tasks_c_additions.h
 *     prvTaskCreateDynamicPinnedToCoreWithCaps), so Tor's threads ask for
 *     PID7 | SPIRAM | 8BIT (SGTOR_CAPS_STACK) and the component links with
 *     --wrap=heap_caps_malloc: __wrap_heap_caps_malloc below turns exactly
 *     that request into PID7 alone; every other request passes unchanged.
 * ESP-IDF registers the
 * region in front of the device's PSRAM heap, so heap_caps_free() and
 * heap_caps_realloc() find it by address.
 *
 * Fragmentation: TLSF (good fit, immediate coalescing). The large texts of
 * the directory no longer live in memory (streamed through the card since
 * #120 to #125); a request of 1 MiB or more is tried only if the region's
 * largest free block holds it (the archive asks fallibly: a refusal is an
 * error, the start ends with BLOCKED, reason MEMORY). A reserve at the end of
 * the region (SGTOR_REGION_RESERVE) is never planned for: when the free part
 * of the region falls below it, the start stops (BLOCKED, reason MEMORY)
 * while the small requests still in flight are served from the reserve.
 * Only if even that is gone is a small request (< SGTOR_ESCAPE_MAX) served
 * from the device's PSRAM heap instead of aborting: counted ("escaped"),
 * expected 0, and the start stops. A large request is never served outside.
 *
 * Lifetime: the region is registered once per boot and stays Tor's until the
 * device restarts. A stop frees Tor's blocks back into it (what Tor keeps for
 * the boot, its statics, stays; simplego_tor_region_stats tells how much).
 * A start, a stop, a cancel and the next start in the same boot use the same
 * heap; nothing is laid out again.
 *
 * Without simplego_tor_set_arena() Tor allocates from the device's PSRAM heap
 * as before (0.112.0).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "sdkconfig.h"
#include "esp_attr.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_heap_caps_init.h"
#include "esp_memory_utils.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_timer.h"
#include "esp_private/esp_cache_private.h"   /* esp_cache_get_alignment, as the SDMMC driver asks it */
#include "simplego_tor_start.h"
#include "sg_tor_need.h"

/* Tor's private capability: only Tor's requests carry it. */
#define SGTOR_CAP_OWN MALLOC_CAP_PID7
/* What Tor's heap asks for with a region: its bit alone (#131). */
#define SGTOR_CAPS_REGION SGTOR_CAP_OWN
/* What Tor's thread stacks ask for with a region: esp_pthread and FreeRTOS
 * require 8BIT and SPIRAM (or INTERNAL) in a stack's caps; the wrap below
 * serves exactly this request from the region (PID7 alone). */
#define SGTOR_CAPS_STACK (SGTOR_CAP_OWN | MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
/* Without a region, and for an escape: the device's PSRAM heap. */
#define SGTOR_CAPS_PSRAM (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
/* The region's capabilities by priority (#131): Tor's bit and nothing else.
 * No request without PID7 matches it at any priority (#130 had
 * SPIRAM | 8BIT | 32BIT at the last priority: a plain PSRAM request fell into
 * the region when the device's PSRAM heap was full). */
static const uint32_t s_region_caps[3] = { SGTOR_CAP_OWN, 0, 0 };
/* #133: the large place at the region's start, a heap of its own with Tor's
 * second private bit (PID6, also unused by ESP-IDF and the device). Requests of
 * SGTOR_LARGE_MIN or more go there first; everything else goes to the rest of
 * the region (PID7). Each side falls back to the other before anything is
 * refused, so the region holds as much as before. Lab only, off by default:
 * on the host it did not keep large requests from being refused once the
 * small side was full (the small blocks then spill into the place as they
 * split a freed hole without it); #133 removed the large requests at their
 * source instead (docs/engineering/133-region-clean-results.md, 1.3). Size:
 * Kconfig SIMPLEGO_TOR_REGION_LARGE_BYTES (0: no place, the region as in #131). */
#define SGTOR_CAP_LARGE MALLOC_CAP_PID6
static const uint32_t s_large_caps[3] = { SGTOR_CAP_LARGE, 0, 0 };
#ifndef CONFIG_SIMPLEGO_TOR_REGION_LARGE_BYTES
#define CONFIG_SIMPLEGO_TOR_REGION_LARGE_BYTES 0
#endif
/* #141: two zones (lab, Kconfig SIMPLEGO_TOR_ZONES_141). The same two heaps as
 * #133's place, inside the one region (its length unchanged), each under one
 * of Tor's private bits (large zone PID6, small zone PID7: no request of
 * anything else matches either). Requests of SIMPLEGO_TOR_ZONE_MIN_BYTES or
 * more go to the large zone, the rest (with Tor's stacks, its mutexes and
 * condvars and the card's DMA buffers) to the small zone. A zone that cannot
 * serve a request hands it to the other (counted: large_in_small,
 * small_in_large, stack_in_large); only when neither can is it refused, and
 * the refusal is judged on the whole region (refuse(): a class miss with room
 * is no shortage; BLOCKED 6 only on a real shortage). Sizes and threshold:
 * docs/engineering/141-zones-tags-leak-results.md, section 2. */
#ifndef CONFIG_SIMPLEGO_TOR_ZONES_141
#define CONFIG_SIMPLEGO_TOR_ZONES_141 0
#endif
#ifndef CONFIG_SIMPLEGO_TOR_ZONE_LARGE_BYTES
#define CONFIG_SIMPLEGO_TOR_ZONE_LARGE_BYTES 5500000
#endif
#ifndef CONFIG_SIMPLEGO_TOR_ZONE_MIN_BYTES
#define CONFIG_SIMPLEGO_TOR_ZONE_MIN_BYTES 65536
#endif
#if CONFIG_SIMPLEGO_TOR_ZONES_141
#define SGTOR_PLACE_BYTES ((size_t)CONFIG_SIMPLEGO_TOR_ZONE_LARGE_BYTES)
#define SGTOR_LARGE_MIN ((size_t)CONFIG_SIMPLEGO_TOR_ZONE_MIN_BYTES)
#else
#define SGTOR_PLACE_BYTES ((size_t)CONFIG_SIMPLEGO_TOR_REGION_LARGE_BYTES)
#define SGTOR_LARGE_MIN ((size_t)256u * 1024u)
#endif
/* #141: caller tags (lab, Kconfig SIMPLEGO_TOR_TAGS_141): every request of
 * SGTOR_TAG_MIN or more in the region gets a short caller identity (code
 * addresses found on the caller's stack, resolved against the image's ELF by
 * experiments/arti-p4-desk/tags141.py), its size and lifetime; and every block
 * made during a start that is still there after the stop (leftover tags). */
#ifndef CONFIG_SIMPLEGO_TOR_TAGS_141
#define CONFIG_SIMPLEGO_TOR_TAGS_141 0
#endif
#define SGTOR_TAG_MIN ((size_t)64u * 1024u)
static void tag_made(void *p, size_t bytes);
static void tag_gone(void *p);
/* #145: activity labels (lab, Kconfig SIMPLEGO_TOR_LABELS_145): Tor's code
 * names its current activity per thread (sgtor_label_set, at its phase
 * boundaries); every region block carries the activity that made it, and the
 * region counts per activity: requests, bytes, live blocks and bytes, peak,
 * refusals with their sizes, and what each activity held at the region's peak.
 * Replaces #141's return-address tags, which do not resolve on the chip. */
#ifndef CONFIG_SIMPLEGO_TOR_LABELS_145
#define CONFIG_SIMPLEGO_TOR_LABELS_145 0
#endif
static void label_made(void *p);
static void label_gone(void *p);
static void label_refused(size_t bytes);
static void label_peak(void);
static void labels_init(void);
static void labels_begin(void);

/* Every heap_caps_malloc() of the image passes here (-Wl,--wrap, CMakeLists).
 * Only Tor's stack request (SGTOR_CAPS_STACK, made by FreeRTOS for a thread
 * esp_pthread creates with Tor's configuration) is changed: it is served from
 * the region (PID7 alone). Every other request goes to ESP-IDF unchanged. In
 * IRAM, as heap_caps_malloc. */
void *__real_heap_caps_malloc(size_t size, uint32_t caps);
void *__wrap_heap_caps_malloc(size_t size, uint32_t caps);
void __real_heap_caps_free(void *p);
void __wrap_heap_caps_free(void *p);
static void stack_made(void *p);
static bool stack_gone(void *p);
static void op_begin(void);
static void op_end(void);
static void *dma_from_region(size_t size);
static inline bool large_on(void);
static void count_stack_in_large(void);
IRAM_ATTR void *__wrap_heap_caps_malloc(size_t size, uint32_t caps)
{
    if (__builtin_expect(caps == SGTOR_CAPS_STACK, 0)) {
        /* #133: a stack of Tor, followed (bytes) so that the foreign figure
         * can be read exactly (sgtor_region_foreign). */
        op_begin();
        void *p = __real_heap_caps_malloc(size, SGTOR_CAP_OWN);
        if (!p && large_on()) {   /* #141: the small zone is full: the large zone, counted */
            p = __real_heap_caps_malloc(size, SGTOR_CAP_LARGE);
            if (p) count_stack_in_large();
        }
        if (p) { stack_made(p); tag_made(p, size); }
        op_end();
        return p;
    }
    /* #137: the SD card driver's DMA buffer (sdmmc_cmd.c: heap_caps_malloc(n,
     * MALLOC_CAP_DMA) when a transfer's buffer is not usable as it is; 8 KiB of
     * internal RAM per directory read or write of Tor's), on one of Tor's
     * threads: from the region, aligned to PSRAM's cache line. */
    if (__builtin_expect(caps == MALLOC_CAP_DMA, 0)) {
        void *p = dma_from_region(size);
        if (p) return p;
    }
    return __real_heap_caps_malloc(size, caps);
}

/* The smallest region accepted (a start needs more: SIMPLEGO_TOR_ARENA_MIN_BYTES). */
#define SGTOR_REGION_FLOOR ((size_t)2u * 1024u * 1024u)
/* Free bytes below which the start stops (BLOCKED, reason MEMORY). */
#define SGTOR_REGION_RESERVE ((size_t)256u * 1024u)
#define SGTOR_REGION_REARM ((size_t)128u * 1024u)
/* Requests below this size are never refused (a refusal would abort Rust:
 * the archive asks fallibly only from 1 MiB on, alloc::CONTIG): served from
 * the reserve, or, past it, from the device's PSRAM heap. */
#define SGTOR_ESCAPE_MAX ((size_t)1024u * 1024u)
/* Escaped blocks followed one by one (more are counted, not followed). */
#define SGTOR_ESCAPE_SLOTS 64
/* Names of Tor's threads (sgtor_thread_next), for the stack rows. */
#define SGTOR_THREAD_NAMES 16

static struct {
    uintptr_t lo, hi;          /* the region, [lo, hi) */
    size_t len;
    atomic_bool on;            /* registered as a heap */
    atomic_bool begun;         /* a start has begun (the region can no longer be set) */
    atomic_size_t peak;        /* most in use at once since the current start */
    atomic_size_t peak_boot;   /* since the region was set (ESP-IDF sets a late heap's minimum free to 0) */
    atomic_size_t refused, refused_size, biggest;
    atomic_size_t refused_largest, refused_fit;  /* #137: largest free block at the last refusal; refusals a free block could hold */
    atomic_size_t short_fit;   /* #137: refusals and escapes of TLSF's class miss with room: not a shortage */
    atomic_size_t transient;   /* #153: large refusals while the region still held the bytes (the request fails and is retried) */
    atomic_size_t low;         /* times the free part fell below the reserve */
    atomic_bool below;         /* below the reserve now (re-armed above reserve + REARM) */
    atomic_size_t escaped, escaped_bytes, escaped_live, escaped_live_peak, escaped_lost;
    atomic_size_t starts, not_empty_at_start, used_at_start;
    atomic_size_t wipes;       /* simplego_tor_region_wipe calls that wiped (#131) */
    atomic_size_t tor_bytes;   /* Tor's blocks in the region made here (heap block sizes; stacks not) */
    uintptr_t large_hi;        /* #133: the large place is [lo, large_hi); 0: none */
    size_t large_len;
    atomic_size_t large_live, large_live_peak, large_n;          /* requests >= SGTOR_LARGE_MIN, live now */
    atomic_size_t large_in_small, small_in_large, large_refused;  /* fallbacks between the two sides */
    atomic_size_t stack_in_large;                                /* #141: stacks (and DMA buffers) the small zone could not hold */
    atomic_size_t large_log[8];                                  /* the last 8 large request sizes */
    atomic_uint large_log_n;
    atomic_uint ops_inflight;  /* #133: Tor's region operations under way (foreign snapshot) */
    atomic_uint ops_gen;
    atomic_size_t stack_bytes; /* #133: Tor's stack blocks in the region (made through the wrap) */
    atomic_size_t dma_bytes;   /* #137: the card driver's DMA buffers made in the region for Tor's threads */
    atomic_uintptr_t dma_ptr[8];
    atomic_size_t dma_size[8];
    atomic_size_t dma_made_n, dma_outside;  /* made in the region; asked on Tor's thread but left to ESP-IDF */
    size_t dma_align;          /* PSRAM's cache line (esp_cache_get_alignment), set with the region */
    atomic_uintptr_t stk_ptr[32];
    atomic_size_t stk_size[32];
    atomic_uintptr_t esc_ptr[SGTOR_ESCAPE_SLOTS];
    atomic_size_t esc_size[SGTOR_ESCAPE_SLOTS];
    const char *names[SGTOR_THREAD_NAMES];
    atomic_uint n_names;
} R;

static inline __attribute__((always_inline)) bool in_region(const void *p)
{
    uintptr_t a = (uintptr_t)p;
    return a >= R.lo && a < R.hi;
}

static void tags_init(void);
static void tags_begin(void);
esp_err_t simplego_tor_set_arena(void *base, size_t len)
{
    if (atomic_load(&R.on) || atomic_load(&R.begun)) return ESP_ERR_INVALID_STATE;   /* once per boot, before a start */
    if (!base || ((uintptr_t)base & 15u) != 0) return ESP_ERR_INVALID_ARG;
    len &= ~(size_t)15u;
    if (len < SGTOR_REGION_FLOOR) return ESP_ERR_INVALID_SIZE;
    if (!esp_ptr_external_ram(base) || !esp_ptr_external_ram((uint8_t *)base + len - 1)) return ESP_ERR_INVALID_ARG;
    intptr_t start = (intptr_t)base, end = start + (intptr_t)len;
    /* #133: the large place first, at the region's start (when configured
     * and the rest keeps at least the floor). */
    size_t large = SGTOR_PLACE_BYTES & ~(size_t)15u;
    /* the small zone (the rest) keeps at least 1 MiB (#141; #133's place: the floor) */
    if (large && (large < SGTOR_LARGE_MIN || len < large + (CONFIG_SIMPLEGO_TOR_ZONES_141 ? (size_t)1u << 20 : SGTOR_REGION_FLOOR))) large = 0;
    intptr_t small_start = start + (intptr_t)large;
    esp_err_t rc = heap_caps_add_region_with_caps(s_region_caps, small_start, end);
    if (rc != ESP_OK) return rc == ESP_ERR_INVALID_SIZE ? ESP_ERR_INVALID_SIZE : ESP_FAIL;
    if (large) {
        /* ESP-IDF cannot take a registered heap back: if the place is refused,
         * its bytes stay unused (counted in large_len 0, the row shows it). */
        if (heap_caps_add_region_with_caps(s_large_caps, start, small_start) == ESP_OK) {
            R.large_hi = (uintptr_t)small_start;
            R.large_len = large;
        }
    }
    R.lo = (uintptr_t)start;
    R.hi = (uintptr_t)end;
    R.len = len;
    /* #137: PSRAM's cache line, for the card driver's DMA buffers (0: none taken). */
    size_t a = 0;
    if (esp_cache_get_alignment(MALLOC_CAP_SPIRAM, &a) == ESP_OK && a >= 4 && (a & (a - 1)) == 0) R.dma_align = a;
    tags_init();
    labels_init();
    atomic_store(&R.on, true);
    return ESP_OK;
}

/* ---- the figures ---------------------------------------------------------- */

static inline bool large_on(void) { return R.large_hi != 0; }
static void count_stack_in_large(void) { atomic_fetch_add(&R.stack_in_large, 1); }
static inline bool in_large(const void *p) { uintptr_t a = (uintptr_t)p; return a >= R.lo && a < R.large_hi; }
static size_t free_now(void)
{
    return heap_caps_get_free_size(SGTOR_CAP_OWN) + (large_on() ? heap_caps_get_free_size(SGTOR_CAP_LARGE) : 0);
}
/* The region's heap info: both sides added (largest free: the larger one). */
static void region_info(multi_heap_info_t *i)
{
    heap_caps_get_info(i, SGTOR_CAP_OWN);
    if (!large_on()) return;
    multi_heap_info_t l;
    heap_caps_get_info(&l, SGTOR_CAP_LARGE);
    i->total_free_bytes += l.total_free_bytes;
    i->total_allocated_bytes += l.total_allocated_bytes;
    if (l.largest_free_block > i->largest_free_block) i->largest_free_block = l.largest_free_block;
    i->minimum_free_bytes += l.minimum_free_bytes;
    i->allocated_blocks += l.allocated_blocks;
    i->free_blocks += l.free_blocks;
    i->total_blocks += l.total_blocks;
}
static size_t region_largest(void)
{
    size_t a = heap_caps_get_largest_free_block(SGTOR_CAP_OWN);
    if (large_on()) { size_t b = heap_caps_get_largest_free_block(SGTOR_CAP_LARGE); if (b > a) a = b; }
    return a;
}

/* #133: Tor's operations on the region, bracketed so that a reader can take
 * the three terms of `foreign` at one moment (no operation under way and none
 * begun while it read). */
static IRAM_ATTR void op_begin(void) { atomic_fetch_add(&R.ops_inflight, 1); atomic_fetch_add(&R.ops_gen, 1); }
static IRAM_ATTR void op_end(void) { atomic_fetch_add(&R.ops_gen, 1); atomic_fetch_sub(&R.ops_inflight, 1); }

/* #133: Tor's stacks in the region, by block (the wrap above and below). */
static IRAM_ATTR void stack_made(void *p)
{
    if (!in_region(p)) return;
    size_t sz = heap_caps_get_allocated_size(p);
    for (int i = 0; i < 32; i++) {
        uintptr_t z = 0;
        if (atomic_compare_exchange_strong(&R.stk_ptr[i], &z, (uintptr_t)p)) {
            atomic_store(&R.stk_size[i], sz);
            atomic_fetch_add(&R.stack_bytes, sz);
            return;
        }
    }
}
static IRAM_ATTR bool stack_gone(void *p)
{
    for (int i = 0; i < 32; i++) {
        uintptr_t want = (uintptr_t)p;
        if (atomic_load_explicit(&R.stk_ptr[i], memory_order_relaxed) == want &&
            atomic_compare_exchange_strong(&R.stk_ptr[i], &want, 0)) {
            atomic_fetch_sub(&R.stack_bytes, atomic_exchange(&R.stk_size[i], 0));
            return true;
        }
    }
    return false;
}
/* #137: the card driver's DMA buffers of Tor's threads. ESP32-P4: the SDMMC
 * host reaches PSRAM by DMA (soc_caps.h SOC_SDMMC_PSRAM_DMA_CAPABLE) and takes
 * a PSRAM buffer as it is when its address and length are multiples of the
 * PSRAM cache line (esp_driver_sdmmc sd_host_sdmmc.c
 * sd_host_check_buffer_alignment); the transfer then syncs the cache itself
 * (sd_trans_sdmmc.c esp_cache_msync). The region is PSRAM, so an aligned block
 * of it qualifies. A Tor thread is a task whose stack is in the region (every
 * Tor thread's is since #131; no other task's can be). IRAM: only kernel and
 * heap calls. */
static IRAM_ATTR bool on_tor_stack(void)
{
    return in_region(xTaskGetStackStart(NULL));
}
static IRAM_ATTR void *dma_from_region(size_t size)
{
    if (!atomic_load_explicit(&R.on, memory_order_relaxed) || !R.dma_align || size == 0 || size % R.dma_align != 0 ||
        size > (size_t)64u * 1024u || !on_tor_stack()) return NULL;
    op_begin();
    void *p = heap_caps_aligned_alloc(R.dma_align, size, SGTOR_CAP_OWN);
    if (!p && large_on()) {   /* #141 */
        p = heap_caps_aligned_alloc(R.dma_align, size, SGTOR_CAP_LARGE);
        if (p) atomic_fetch_add(&R.stack_in_large, 1);
    }
    if (p) {
        size_t sz = heap_caps_get_allocated_size(p);
        bool kept = false;
        for (int i = 0; i < 8 && !kept; i++) {
            uintptr_t z = 0;
            if (atomic_compare_exchange_strong(&R.dma_ptr[i], &z, (uintptr_t)p)) {
                atomic_store(&R.dma_size[i], sz);
                atomic_fetch_add(&R.dma_bytes, sz);
                kept = true;
            }
        }
        if (!kept) { __real_heap_caps_free(p); p = NULL; }
    }
    op_end();
    atomic_fetch_add(p ? &R.dma_made_n : &R.dma_outside, 1);
    return p;
}
static IRAM_ATTR bool dma_gone(void *p)
{
    for (int i = 0; i < 8; i++) {
        uintptr_t want = (uintptr_t)p;
        if (atomic_load_explicit(&R.dma_ptr[i], memory_order_relaxed) == want &&
            atomic_compare_exchange_strong(&R.dma_ptr[i], &want, 0)) {
            atomic_fetch_sub(&R.dma_bytes, atomic_exchange(&R.dma_size[i], 0));
            return true;
        }
    }
    return false;
}
/* #137: [DMA buffers made in the region, asked on Tor's threads but left to
 * ESP-IDF (not aligned, too large, the region full), bytes live in the region]. */
size_t sgtor_region_dma(int64_t out[3])
{
    out[0] = (int64_t)atomic_load(&R.dma_made_n);
    out[1] = (int64_t)atomic_load(&R.dma_outside);
    out[2] = (int64_t)atomic_load(&R.dma_bytes);
    return 3;
}

/* Every heap_caps_free() of the image passes here (#133, -Wl,--wrap): a
 * block in the region that is one of Tor's stacks (FreeRTOS frees a deleted
 * task's stack with vPortFree -> heap_caps_free) is no longer counted. Every
 * other block goes to ESP-IDF unchanged after two compares. */
IRAM_ATTR void __wrap_heap_caps_free(void *p)
{
    if (__builtin_expect(p != NULL && in_region(p) && (atomic_load_explicit(&R.stack_bytes, memory_order_relaxed) != 0 ||
                                                       atomic_load_explicit(&R.dma_bytes, memory_order_relaxed) != 0), 0)) {
        op_begin();
        if (stack_gone(p)) tag_gone(p); else (void)dma_gone(p);
        __real_heap_caps_free(p);
        op_end();
        return;
    }
    __real_heap_caps_free(p);
}
static size_t used_now(void) { size_t f = free_now(); return R.len > f ? R.len - f : 0; }

static void atomic_max(atomic_size_t *a, size_t v)
{
    size_t p = atomic_load_explicit(a, memory_order_relaxed);
    while (v > p && !atomic_compare_exchange_weak_explicit(a, &p, v, memory_order_relaxed, memory_order_relaxed)) {}
}

/* After a block was made in the region: the peak, and the reserve. */
static void after_region_alloc(void)
{
    size_t f = free_now();
    size_t used = R.len > f ? R.len - f : 0;
    if (CONFIG_SIMPLEGO_TOR_LABELS_145 && used > atomic_load_explicit(&R.peak, memory_order_relaxed)) label_peak();
    atomic_max(&R.peak, used);
    atomic_max(&R.peak_boot, used);
    if (f < SGTOR_REGION_RESERVE) {
        if (!atomic_exchange(&R.below, true)) atomic_fetch_add(&R.low, 1);
    } else if (f >= SGTOR_REGION_RESERVE + SGTOR_REGION_REARM) {
        atomic_store_explicit(&R.below, false, memory_order_relaxed);
    }
}

/* #137: a refusal is the heap's alone (no reserve is applied to a request:
 * the reserve only marks the start BLOCKED once the free part falls below
 * it, after_region_alloc). The largest free block at that moment tells a real
 * shortage (smaller than the request) from TLSF's good fit (a block of the
 * request's own size class that would hold it is not searched: tlsf.c
 * mapping_search rounds the request up to the next class, 1/32 of its power
 * of two: 4 KiB at 128 to 256 KiB). */
/* The largest free block's own size (heap_caps_get_largest_free_block
 * reports TLSF's fit size, tlsf_fit_size: what any request up to it gets). */
static bool raw_walker(walker_heap_into_t heap, walker_block_info_t b, void *user)
{
    (void)heap;
    size_t *m = user;
    if (!b.used && b.size > *m) *m = b.size;
    return true;
}
static size_t region_largest_raw(void)
{
    size_t m = 0;
    heap_caps_walk(SGTOR_CAP_OWN, raw_walker, &m);
    if (large_on()) heap_caps_walk(SGTOR_CAP_LARGE, raw_walker, &m);
    return m;
}
static bool refuse(size_t bytes)
{
    label_refused(bytes);
    atomic_fetch_add(&R.refused, 1);
    atomic_store(&R.refused_size, bytes);
    size_t largest = atomic_load(&R.on) ? region_largest_raw() : 0;
    atomic_store(&R.refused_largest, largest);
    bool fit = largest >= bytes + 16;   /* block header and alignment */
    if (fit) atomic_fetch_add(&R.refused_fit, 1);
    /* A class miss while the region keeps its reserve is no shortage: the
     * block is served outside (counted, zeroed when freed) and the start goes
     * on; a real shortage (no block holds it, or the reserve is gone) stops it
     * (BLOCKED 6) as before. */
    return fit && bytes < SGTOR_ESCAPE_MAX && free_now() >= SGTOR_REGION_RESERVE;
}

/* #153: a large request (no escape) refused while the region still holds
 * its bytes and the reserve in total: the region is fragmented now, not short.
 * The request fails (its caller returns an error, a directory request is
 * retried as stock Arti retries it) and the start goes on; counted apart and
 * cancelled out of the short events (the start's watcher stops a start only
 * after several of these, alloc.rs). */
static void large_refused_transient(size_t bytes)
{
    if (free_now() >= bytes + SGTOR_REGION_RESERVE) {
        atomic_fetch_add(&R.transient, 1);
        atomic_fetch_add(&R.short_fit, 1);
    }
}

/* #153: large refusals with room in the region since boot (see above). */
size_t sgtor_region_transient(void) { return atomic_load(&R.transient); }
/* #153: the region's free bytes in total (0 without a region). */
size_t sgtor_region_free(void) { return atomic_load(&R.on) ? free_now() : 0; }

/* #137: [last refused request, the region's largest free block at that
 * moment (its own size, not TLSF's fit size), refusals while a free block was at least as large as the request,
 * class-miss events (refusal + escape) not counted as a shortage]. */
size_t sgtor_region_refusal(int64_t out[4])
{
    out[0] = (int64_t)atomic_load(&R.refused_size);
    out[1] = (int64_t)atomic_load(&R.refused_largest);
    out[2] = (int64_t)atomic_load(&R.refused_fit);
    out[3] = (int64_t)atomic_load(&R.short_fit);
    return 4;
}

static void escape_add(void *p)
{
    size_t sz = heap_caps_get_allocated_size(p);
    atomic_fetch_add(&R.escaped, 1);
    atomic_fetch_add(&R.escaped_bytes, sz);
    size_t live = atomic_fetch_add(&R.escaped_live, sz) + sz;
    atomic_max(&R.escaped_live_peak, live);
    for (int i = 0; i < SGTOR_ESCAPE_SLOTS; i++) {
        uintptr_t z = 0;
        if (atomic_compare_exchange_strong(&R.esc_ptr[i], &z, (uintptr_t)p)) {
            atomic_store(&R.esc_size[i], sz);
            return;
        }
    }
    atomic_fetch_add(&R.escaped_lost, 1);
}

/* An escaped block is freed (or moved): it is no longer live outside. */
static void escape_gone(const void *p)
{
    if (atomic_load_explicit(&R.escaped_live, memory_order_relaxed) == 0) return;
    for (int i = 0; i < SGTOR_ESCAPE_SLOTS; i++) {
        uintptr_t want = (uintptr_t)p;
        if (atomic_load_explicit(&R.esc_ptr[i], memory_order_relaxed) == want &&
            atomic_compare_exchange_strong(&R.esc_ptr[i], &want, 0)) {
            atomic_fetch_sub(&R.escaped_live, atomic_exchange(&R.esc_size[i], 0));
            return;
        }
    }
}

/* ---- the archive's side (not in a public header) ------------------------- */

/* The capabilities Tor's thread stacks are allocated with (sg_tor_threads.c). */
uint32_t sgtor_heap_caps(void) { return atomic_load(&R.on) ? SGTOR_CAPS_STACK : SGTOR_CAPS_PSRAM; }

/* 1 if Tor lives in the region. */
int sgtor_region_on(void) { return atomic_load(&R.on) ? 1 : 0; }

/* #133: a large request is noted (live bytes, the last sizes). */
static void large_made(void *p, size_t bytes)
{
    size_t sz = heap_caps_get_allocated_size(p);
    if (sz < SGTOR_LARGE_MIN) return;   /* counted by block size, as large_freed */
    size_t live = atomic_fetch_add(&R.large_live, sz) + sz;
    atomic_max(&R.large_live_peak, live);
    atomic_fetch_add(&R.large_n, 1);
    unsigned k = atomic_fetch_add(&R.large_log_n, 1);
    atomic_store(&R.large_log[k % 8], bytes);
}
static void large_freed(void *p)
{
    size_t sz = heap_caps_get_allocated_size(p);
    if (sz < SGTOR_LARGE_MIN) return;
    size_t v = atomic_load(&R.large_live);
    while (!atomic_compare_exchange_weak(&R.large_live, &v, v > sz ? v - sz : 0)) {}
    v = atomic_load(&R.large_n);
    while (v && !atomic_compare_exchange_weak(&R.large_n, &v, v - 1)) {}
}

static void *alloc_caps(size_t bytes, size_t align, uint32_t caps)
{
    return align ? heap_caps_aligned_alloc(align, bytes, caps) : heap_caps_malloc(bytes, caps);
}

/* #133: a block in the region: a large request in the large place first, a
 * small one in the rest first; each falls back to the other side. */
static void *region_alloc(size_t bytes, size_t align)
{
    if (!large_on()) {
        void *p = alloc_caps(bytes, align, SGTOR_CAPS_REGION);
        if (p) large_made(p, bytes);
        return p;
    }
    bool large = bytes >= SGTOR_LARGE_MIN;
    uint32_t first = large ? SGTOR_CAP_LARGE : SGTOR_CAPS_REGION, second = large ? SGTOR_CAPS_REGION : SGTOR_CAP_LARGE;
    void *p = alloc_caps(bytes, align, first);
    if (!p) {
        p = alloc_caps(bytes, align, second);
        if (p) atomic_fetch_add(large ? &R.large_in_small : &R.small_in_large, 1);
    }
    if (p) large_made(p, bytes);
    return p;
}

/* Every allocation of Tor (Rust and C). Alignment 0: the heap's own. */
void *sgtor_heap_alloc(size_t bytes, size_t align)
{
    if (!atomic_load(&R.on)) {
        return align ? heap_caps_aligned_alloc(align, bytes, SGTOR_CAPS_PSRAM) : heap_caps_malloc(bytes, SGTOR_CAPS_PSRAM);
    }
    atomic_max(&R.biggest, bytes);
    op_begin();
    void *p = region_alloc(bytes, align);
    if (p) {
        atomic_fetch_add(&R.tor_bytes, heap_caps_get_allocated_size(p));
        tag_made(p, bytes);
        label_made(p);
        op_end();
        after_region_alloc();
        return p;
    }
    op_end();
    bool miss = refuse(bytes);
    if (bytes >= SGTOR_LARGE_MIN) atomic_fetch_add(&R.large_refused, 1);
    if (bytes >= SGTOR_ESCAPE_MAX) { large_refused_transient(bytes); return NULL; }
    /* The reserve is gone too: never an abort. Outside, counted; the start stops.
     * #137: a class miss with room is counted apart and does not stop it. */
    if (miss) atomic_fetch_add(&R.short_fit, 1);
    else if (!atomic_exchange(&R.below, true)) atomic_fetch_add(&R.low, 1);
    p = align ? heap_caps_aligned_alloc(align, bytes, SGTOR_CAPS_PSRAM) : heap_caps_malloc(bytes, SGTOR_CAPS_PSRAM);
    if (p) { escape_add(p); if (miss) atomic_fetch_add(&R.short_fit, 1); }
    return p;
}

void sgtor_heap_free(void *p)
{
    if (!p) return;
    if (in_region(p)) {
        op_begin();
        tag_gone(p);
        label_gone(p);
        large_freed(p);
        atomic_fetch_sub(&R.tor_bytes, heap_caps_get_allocated_size(p));
        heap_caps_free(p);
        op_end();
        return;
    } else if (atomic_load(&R.on)) {
        /* #131: an escaped block (outside the region, in the device's heap)
         * is zeroed before it goes back: simplego_tor_region_wipe() cannot
         * reach it there. */
        escape_gone(p);
        memset(p, 0, heap_caps_get_allocated_size(p));
    }
    heap_caps_free(p);
}

/* #133: resize a block of the region: in place when its side can; else on
 * the side its new size prefers, then the other (null keeps the old block). */
static void *region_realloc(void *p, size_t bytes, size_t before)
{
    op_begin();
    bool was_large = p && heap_caps_get_allocated_size(p) >= SGTOR_LARGE_MIN;
    if (was_large) large_freed(p);
    tag_gone(p);   /* #141: made again below (moved or resized) */
    if (p) label_gone(p);
    void *q;
    if (!large_on()) {
        q = heap_caps_realloc(p, bytes, SGTOR_CAPS_REGION);
    } else {
        bool large = bytes >= SGTOR_LARGE_MIN;
        uint32_t first = large ? SGTOR_CAP_LARGE : SGTOR_CAPS_REGION, second = large ? SGTOR_CAPS_REGION : SGTOR_CAP_LARGE;
        q = heap_caps_realloc(p, bytes, first);
        if (!q) {
            q = heap_caps_realloc(p, bytes, second);
            if (q) atomic_fetch_add(large ? &R.large_in_small : &R.small_in_large, 1);
        }
    }
    if (q) {
        atomic_fetch_add(&R.tor_bytes, heap_caps_get_allocated_size(q));
        atomic_fetch_sub(&R.tor_bytes, before);
        large_made(q, bytes);
        tag_made(q, bytes);
        label_made(q);
    } else if (p) {
        tag_made(p, heap_caps_get_allocated_size(p));   /* the old block stays */
        label_made(p);
    }
    if (!q && was_large) {
        /* the old block stays: still live */
        size_t sz = heap_caps_get_allocated_size(p);
        atomic_fetch_add(&R.large_live, sz);
        atomic_fetch_add(&R.large_n, 1);
    }
    op_end();
    return q;
}

/* The heap's own realloc (in place when it can be; null keeps the old block).
 * A block outside the region (an escape, or made before the region was set)
 * moves into it when it is resized. */
void *sgtor_heap_realloc(void *p, size_t bytes)
{
    if (!atomic_load(&R.on)) return heap_caps_realloc(p, bytes, SGTOR_CAPS_PSRAM);
    if (bytes == 0) { sgtor_heap_free(p); return NULL; }
    atomic_max(&R.biggest, bytes);
    bool outside = p && !in_region(p);
    size_t before = p && !outside ? heap_caps_get_allocated_size(p) : 0;
    void *q;
    if (outside) {
        /* #131: moved into the region by hand, so that the old block is
         * zeroed before it goes back to the device's heap. */
        op_begin();
        q = region_alloc(bytes, 0);
        if (q) { atomic_fetch_add(&R.tor_bytes, heap_caps_get_allocated_size(q)); tag_made(q, bytes); label_made(q); }
        op_end();
        if (q) {
            size_t old = heap_caps_get_allocated_size(p);
            memcpy(q, p, old < bytes ? old : bytes);
            sgtor_heap_free(p);
        }
    } else {
        q = region_realloc(p, bytes, before);
    }
    if (q) {
        after_region_alloc();
        return q;
    }
    bool miss = refuse(bytes);
    if (bytes >= SGTOR_ESCAPE_MAX) { large_refused_transient(bytes); return NULL; }
    if (miss) atomic_fetch_add(&R.short_fit, 1);
    else if (!atomic_exchange(&R.below, true)) atomic_fetch_add(&R.low, 1);
    q = heap_caps_aligned_alloc(4, bytes, SGTOR_CAPS_PSRAM);
    if (!q) return NULL;
    if (miss) atomic_fetch_add(&R.short_fit, 1);
    if (p) {
        size_t old = heap_caps_get_allocated_size(p);
        memcpy(q, p, old < bytes ? old : bytes);
        sgtor_heap_free(p);   /* zeroed if outside the region (#131) */
    }
    escape_add(q);
    return q;
}

/* The largest block a request may get now. */
size_t sgtor_heap_largest_free(void)
{
    return atomic_load(&R.on) ? region_largest() : heap_caps_get_largest_free_block(SGTOR_CAPS_PSRAM);
}

/* Heap info of the heap Tor allocates from (resource rows, the save's gate). */
void sgtor_heap_info(multi_heap_info_t *out)
{
    if (atomic_load(&R.on)) region_info(out); else heap_caps_get_info(out, SGTOR_CAPS_PSRAM);
}

/* Events that stop a start (BLOCKED, reason MEMORY): the free part fell below
 * the reserve, a request was refused, a block escaped. Since boot. */
size_t sgtor_region_short(void)
{
    /* #137: less TLSF's class misses with room (each one refusal and one escape). */
    size_t n = atomic_load(&R.low) + atomic_load(&R.refused) + atomic_load(&R.escaped), fit = atomic_load(&R.short_fit);
    return n > fit ? n - fit : 0;
}

/* Names of Tor's threads (sgtor_thread_next), for the stack rows. */
void sgtor_region_thread_name(const char *name)
{
    if (!name) return;
    unsigned n = atomic_load(&R.n_names);
    for (unsigned i = 0; i < n && i < SGTOR_THREAD_NAMES; i++) if (R.names[i] == name || strcmp(R.names[i], name) == 0) return;
    n = atomic_fetch_add(&R.n_names, 1);
    if (n < SGTOR_THREAD_NAMES) R.names[n] = name;
}

static bool tor_thread(const char *task)
{
    unsigned n = atomic_load(&R.n_names);
    for (unsigned i = 0; i < n && i < SGTOR_THREAD_NAMES; i++) {
        if (R.names[i] && strncmp(R.names[i], task, configMAX_TASK_NAME_LEN - 1) == 0) return true;
    }
    return false;
}

/* #137 (sg_tor_sync.c): is p one of the region's blocks; is the calling task
 * one of Tor's threads (named by sgtor_thread_next) while a region is on. */
bool sgtor_region_holds(const void *p) { return atomic_load(&R.on) && in_region(p); }
bool sgtor_region_tor_task(void)
{
    if (!atomic_load(&R.on)) return false;
    const char *task = pcTaskGetName(NULL);
    return task && tor_thread(task);
}

/* Stacks: [threads of Tor with the stack in the region, their stack bytes,
 * threads of Tor with the stack outside it, their stack bytes (heap blocks
 * only), every other task's stack found in the region (expected 0)]; -1
 * each without FreeRTOS trace facility. */
void sgtor_region_stacks(int64_t out[5])
{
    for (int i = 0; i < 5; i++) out[i] = -1;
#if CONFIG_FREERTOS_USE_TRACE_FACILITY
    static TaskStatus_t tasks[64];
    UBaseType_t n = uxTaskGetSystemState(tasks, 64, NULL);
    for (int i = 0; i < 5; i++) out[i] = 0;
    for (UBaseType_t i = 0; i < n; i++) {
        uint8_t *stack = (uint8_t *)xTaskGetStackStart(tasks[i].xHandle);
        bool mine = tor_thread(tasks[i].pcTaskName);
        size_t sz = stack && esp_ptr_external_ram(stack) ? heap_caps_get_allocated_size(stack) : 0;
        if (stack && in_region(stack)) {
            if (mine) { out[0]++; out[1] += (int64_t)sz; } else { out[4]++; }
        } else if (mine) {
            out[2]++; out[3] += (int64_t)sz;
        }
    }
#endif
}

esp_err_t simplego_tor_region_stats(simplego_tor_region_stats_t *out)
{
    if (!out) return ESP_ERR_INVALID_ARG;
    memset(out, 0, sizeof *out);
    if (!atomic_load(&R.on)) return ESP_ERR_INVALID_STATE;
    multi_heap_info_t i;
    region_info(&i);
    out->len = R.len;
    out->used = R.len > i.total_free_bytes ? R.len - i.total_free_bytes : 0;
    out->peak = atomic_load(&R.peak);
    if (out->used > out->peak) out->peak = out->used;
    out->peak_since_boot = atomic_load(&R.peak_boot);
    if (out->used > out->peak_since_boot) out->peak_since_boot = out->used;
    out->largest_free = i.largest_free_block;
    out->blocks = i.allocated_blocks;
    out->free_blocks = i.free_blocks;
    out->refused = atomic_load(&R.refused);
    out->refused_size = atomic_load(&R.refused_size);
    out->biggest = atomic_load(&R.biggest);
    out->below_reserve = atomic_load(&R.low);
    out->reserve = SGTOR_REGION_RESERVE;
    out->escaped = atomic_load(&R.escaped);
    out->escaped_bytes = atomic_load(&R.escaped_bytes);
    out->escaped_live = atomic_load(&R.escaped_live);
    out->starts = atomic_load(&R.starts);
    out->used_at_start = atomic_load(&R.used_at_start);
    out->tor_block_bytes = atomic_load(&R.tor_bytes);
    out->all_block_bytes = i.total_allocated_bytes;
    return ESP_OK;
}

/* Rows (archive side): [len, used, peak (start), peak (boot), largest free,
 * blocks, free blocks, refused, last refused size, biggest request, times
 * below the reserve, escaped, escaped bytes, escaped live, escaped live peak,
 * escaped not followed, starts, used at the last start, Tor's block bytes in
 * the region (its Rust and C heap, heap block sizes), all block bytes in the
 * region]. All block bytes minus Tor's block bytes minus Tor's stack bytes
 * (sgtor_region_stacks) is what of the region is not Tor's (expected 0). */
size_t sgtor_region_row(int64_t *out, size_t n)
{
    simplego_tor_region_stats_t s;
    if (n < 20 || simplego_tor_region_stats(&s) != ESP_OK) return 0;
    multi_heap_info_t i;
    region_info(&i);
    int64_t v[20] = {
        (int64_t)s.len, (int64_t)s.used, (int64_t)s.peak, (int64_t)s.peak_since_boot, (int64_t)s.largest_free,
        (int64_t)s.blocks, (int64_t)s.free_blocks, (int64_t)s.refused, (int64_t)s.refused_size, (int64_t)s.biggest,
        (int64_t)s.below_reserve, (int64_t)s.escaped, (int64_t)s.escaped_bytes, (int64_t)s.escaped_live,
        (int64_t)atomic_load(&R.escaped_live_peak), (int64_t)atomic_load(&R.escaped_lost), (int64_t)s.starts,
        (int64_t)s.used_at_start, (int64_t)atomic_load(&R.tor_bytes), (int64_t)i.total_allocated_bytes,
    };
    memcpy(out, v, sizeof v);
    return 20;
}

/* ---- #131: the secure wipe and the region's overhead -------------------- */

/* The heap is ESP-IDF's TLSF (tlsf_block_functions.h, block_header_t). The
 * walker (heap_caps_walk -> multi_heap_walk -> tlsf_walk_pool, under the heap's
 * lock) gives each block's payload pointer and size. A free block's payload
 * [ptr, ptr + size) holds the heap's own words at both ends: the free list's
 * next_free and prev_free at the start, and the next block's prev_phys_block
 * at the end (block_next: the next header starts at ptr + size -
 * block_header_overhead). Everything between is free data: the wipe writes it. */
#define SGTOR_FREE_HEAD (2u * sizeof(void *))
#define SGTOR_FREE_TAIL (sizeof(void *))
/* ESP-IDF's comprehensive poisoning keeps free bytes at 0xFE and checks them
 * when it hands a block out: then the wipe writes that pattern (no data). */
#if CONFIG_HEAP_POISONING_COMPREHENSIVE
#define SGTOR_WIPE_BYTE 0xFE
#else
#define SGTOR_WIPE_BYTE 0x00
#endif

typedef struct {
    bool wipe;                /* write the free bytes (else count only) */
    uintptr_t lo, hi;
    size_t blocks, used_blocks, used_bytes, free_blocks, free_bytes;
    size_t wiped, meta_free, left_nonzero, largest_free;
} sgtor_walk_t;

static bool region_walker(walker_heap_into_t heap, walker_block_info_t b, void *user)
{
    sgtor_walk_t *w = user;
    if ((uintptr_t)heap.start < w->lo || (uintptr_t)heap.start >= w->hi) return true;   /* another heap */
    w->blocks++;
    if (b.used) {
        w->used_blocks++;
        w->used_bytes += b.size;
        return true;
    }
    w->free_blocks++;
    w->free_bytes += b.size;
    if (b.size > w->largest_free) w->largest_free = b.size;
    if (b.size <= SGTOR_FREE_HEAD + SGTOR_FREE_TAIL) { w->meta_free += b.size; return true; }
    uint8_t *d = (uint8_t *)b.ptr + SGTOR_FREE_HEAD;
    size_t n = b.size - SGTOR_FREE_HEAD - SGTOR_FREE_TAIL;
    w->meta_free += SGTOR_FREE_HEAD + SGTOR_FREE_TAIL;
    if (w->wipe) {
        memset(d, SGTOR_WIPE_BYTE, n);
        w->wiped += n;
    } else {
        for (size_t k = 0; k < n; k++) if (d[k] != SGTOR_WIPE_BYTE) { w->left_nonzero += n - k; break; }
    }
    return true;
}

static void region_walk(sgtor_walk_t *w)
{
    w->lo = R.lo;
    w->hi = R.hi;
    heap_caps_walk(SGTOR_CAP_OWN, region_walker, w);
    if (large_on()) heap_caps_walk(SGTOR_CAP_LARGE, region_walker, w);
}

/* Tor's threads that still exist (running, or ended and waiting for the idle
 * task to free their stack); -1 without FreeRTOS trace facility. */
static int tor_threads_alive(void)
{
#if CONFIG_FREERTOS_USE_TRACE_FACILITY
    static TaskStatus_t tasks[64];
    UBaseType_t n = uxTaskGetSystemState(tasks, 64, NULL);
    int alive = 0;
    for (UBaseType_t i = 0; i < n; i++) {
        if (tor_thread(tasks[i].pcTaskName)) alive++;
        else if (in_region(xTaskGetStackStart(tasks[i].xHandle))) alive++;   /* a stack in the region: Tor's */
    }
    return alive;
#else
    return -1;
#endif
}

/* #156: the Rust side's view (board_smp.rs sgtor_service_stopped, set by
 * sgtor_service_init; none in the C host tests). */
typedef uint32_t (*sgtor_stopped_probe_t)(uint32_t *out, size_t n);
static _Atomic(sgtor_stopped_probe_t) s_stopped_probe;
void sgtor_set_stopped_probe(sgtor_stopped_probe_t f) { atomic_store(&s_stopped_probe, f); }
static uint32_t rust_running(uint32_t *out, size_t n)
{
    sgtor_stopped_probe_t f = atomic_load(&s_stopped_probe);
    return f ? f(out, n) : 0;
}

esp_err_t simplego_tor_stopped(simplego_tor_stopped_t *out)
{
    if (!out) return ESP_ERR_INVALID_ARG;
    memset(out, 0, sizeof *out);
    uint32_t v[3] = { 0, 0, 0 };
    uint32_t bits = rust_running(v, 3);
    out->threads = v[0];
    out->dir_work = v[1];
    int alive = tor_threads_alive();
    out->tasks = alive < 0 ? 0 : (size_t)alive;
    if (alive > 0) bits |= SG_TOR_RUN_TASKS;
    out->running = bits;
    out->stopped = bits == 0;
    return bits == 0 ? ESP_OK : ESP_ERR_INVALID_STATE;
}

esp_err_t simplego_tor_region_wipe(simplego_tor_region_wipe_t *out)
{
    if (!out) return ESP_ERR_INVALID_ARG;
    memset(out, 0, sizeof *out);
    if (!atomic_load(&R.on)) return ESP_ERR_INVALID_STATE;
    int alive = tor_threads_alive();
    out->threads_alive = alive < 0 ? 0 : (size_t)alive;
    if (alive > 0) return ESP_ERR_INVALID_STATE;   /* Tor's stop has not returned yet: nothing wiped */
    /* #156: and nothing of Tor runs (simplego_tor_stopped()). */
    if (rust_running(NULL, 0) != 0) return ESP_ERR_INVALID_STATE;
    sgtor_walk_t w = { .wipe = true };
    region_walk(&w);
    sgtor_walk_t c = { .wipe = false };
    region_walk(&c);   /* the check: every free data byte is now the wipe byte */
    out->len = R.len;
    out->wiped = w.wiped;
    out->metadata_free = w.meta_free;
    out->free_blocks = w.free_blocks;
    out->left_blocks = w.used_blocks;
    out->left_bytes = w.used_bytes;
    out->not_wiped = c.left_nonzero;
    out->escaped_live = atomic_load(&R.escaped_live);
    out->intact = heap_caps_check_integrity(SGTOR_CAP_OWN, false) &&
                  (!large_on() || heap_caps_check_integrity(SGTOR_CAP_LARGE, false)) ? 1 : 0;
    atomic_fetch_add(&R.wipes, 1);
    return out->intact && out->not_wiped == 0 ? ESP_OK : ESP_FAIL;
}

/* Rows (archive side, #131): the region's overhead next to Tor's bytes:
 * [len, heap control and block headers (len - used blocks - free blocks),
 *  used block bytes, Tor's heap block bytes, free bytes, largest free block,
 *  free blocks, fragmentation in per mille (1000 - 1000 * largest / free),
 *  used blocks, wipes since boot]. */
size_t sgtor_region_overhead(int64_t *out, size_t n)
{
    if (n < 10 || !atomic_load(&R.on)) return 0;
    sgtor_walk_t w = { .wipe = false };
    region_walk(&w);
    size_t blocks_total = w.used_bytes + w.free_bytes;
    int64_t v[10] = {
        (int64_t)R.len, (int64_t)(R.len > blocks_total ? R.len - blocks_total : 0), (int64_t)w.used_bytes,
        (int64_t)atomic_load(&R.tor_bytes), (int64_t)w.free_bytes, (int64_t)w.largest_free, (int64_t)w.free_blocks,
        w.free_bytes ? (int64_t)(1000 - (uint64_t)w.largest_free * 1000u / w.free_bytes) : 0,
        (int64_t)w.used_blocks, (int64_t)atomic_load(&R.wipes),
    };
    memcpy(out, v, sizeof v);
    return 10;
}

/* The blocks still allocated in the region (#131): their heap block sizes,
 * at most `max`, in address order; returns how many there are in all. After a
 * stop these are Tor's boot-time statics (sizes only, no contents, no
 * addresses). */
typedef struct { uint32_t *out; size_t max, n; uintptr_t lo, hi; } sgtor_left_t;
static bool left_walker(walker_heap_into_t heap, walker_block_info_t b, void *user)
{
    sgtor_left_t *l = user;
    if ((uintptr_t)heap.start < l->lo || (uintptr_t)heap.start >= l->hi || !b.used) return true;
    if (l->n < l->max) l->out[l->n] = (uint32_t)b.size;
    l->n++;
    return true;
}
size_t sgtor_region_left_sizes(uint32_t *out, size_t max)
{
    if (!atomic_load(&R.on)) return 0;
    sgtor_left_t l = { out, max, 0, R.lo, R.hi };
    heap_caps_walk(SGTOR_CAP_OWN, left_walker, &l);
    if (large_on()) heap_caps_walk(SGTOR_CAP_LARGE, left_walker, &l);
    return l.n;
}

/* Stack high-water marks of Tor's threads (#131, report only): one entry per
 * task of Tor (registered name, or a stack in the region): its name (cut to
 * FreeRTOS's length), its stack block's bytes, the fewest bytes it ever had
 * free (FreeRTOS high-water mark: untouched bytes, so a large untouched frame
 * hides depth: never size a stack from it), 1 if the stack is in the region.
 * Returns the entries written; 0 without FreeRTOS trace facility. */
typedef struct {
    char name[16];
    uint32_t stack_bytes;
    uint32_t min_free;
    uint32_t in_region;
} sgtor_stack_mark_t;

size_t sgtor_region_stack_marks(sgtor_stack_mark_t *out, size_t max)
{
    size_t k = 0;
#if CONFIG_FREERTOS_USE_TRACE_FACILITY
    static TaskStatus_t tasks[64];
    UBaseType_t n = uxTaskGetSystemState(tasks, 64, NULL);
    for (UBaseType_t i = 0; i < n && k < max; i++) {
        uint8_t *stack = (uint8_t *)xTaskGetStackStart(tasks[i].xHandle);
        bool region = stack && in_region(stack);
        if (!region && !tor_thread(tasks[i].pcTaskName)) continue;
        sgtor_stack_mark_t *m = &out[k++];
        memset(m, 0, sizeof *m);
        strncpy(m->name, tasks[i].pcTaskName, sizeof m->name - 1);
        m->stack_bytes = stack && esp_ptr_external_ram(stack) ? (uint32_t)heap_caps_get_allocated_size(stack) : 0;
        m->min_free = (uint32_t)tasks[i].usStackHighWaterMark * (uint32_t)sizeof(StackType_t);
        m->in_region = region ? 1 : 0;
    }
#else
    (void)out; (void)max;
#endif
    return k;
}

/* #113's call, kept: the region's figures in the old fields (no places since #130). */
esp_err_t simplego_tor_arena_stats(simplego_tor_arena_stats_t *out)
{
    if (!out) return ESP_ERR_INVALID_ARG;
    memset(out, 0, sizeof *out);
    simplego_tor_region_stats_t s;
    esp_err_t rc = simplego_tor_region_stats(&s);
    if (rc != ESP_OK) return rc;
    out->len = s.len;
    out->used = s.used;
    out->peak = s.peak;
    out->largest_free = s.largest_free;
    out->refused = s.refused;
    out->blocks = s.blocks;
    out->refused_size = s.refused_size;
    out->biggest = s.biggest;
    return ESP_OK;
}

/* #154: a phase's need, judged inside the region alone (sg_tor_need.c). */
esp_err_t simplego_tor_need(sg_tor_need_kind_t kind, bool tor_running, simplego_tor_need_t *out)
{
    if (!out || (unsigned)kind > SG_TOR_NEED_IDENTITY) return ESP_ERR_INVALID_ARG;
    memset(out, 0, sizeof *out);
    out->version = SG_TOR_NEED_VERSION;
    if (!atomic_load(&R.on)) return ESP_ERR_INVALID_STATE;
    multi_heap_info_t i;
    region_info(&i);
    sgtor_need_region_t r = {
        .len = R.len, .free = i.total_free_bytes, .largest = i.largest_free_block,
        .used = R.len > i.total_free_bytes ? R.len - i.total_free_bytes : 0,
    };
    sgtor_need_result_t v;
    sgtor_need_judge((unsigned)kind, tor_running, &r, &v);
    out->region = 1;
    out->met = v.met;
    out->need = v.need;
    out->have = v.have;
    out->short_by = v.short_by;
    out->block_need = v.block_need;
    out->largest = v.largest;
    out->len = (uint32_t)R.len;
    return ESP_OK;
}

/* A start begins: the start's peak restarts at what is in use now (what Tor
 * kept from an earlier start of this boot: counted). */
void sgtor_arena_begin(void)
{
    atomic_store(&R.begun, true);
    if (!atomic_load(&R.on)) return;
    size_t used = used_now();
    atomic_fetch_add(&R.starts, 1);
    atomic_store(&R.used_at_start, used);
    atomic_store(&R.peak, used);
    if (atomic_load(&R.starts) > 1 && used > 0) atomic_fetch_add(&R.not_empty_at_start, 1);
    if (free_now() >= SGTOR_REGION_RESERVE + SGTOR_REGION_REARM) atomic_store(&R.below, false);
    tags_begin();   /* #141 (lab): the leftover table restarts */
    labels_begin(); /* #145 (lab): the label table and the per-activity figures restart */
}

/* ---- #113/#114's place interface: unused since #130 ---------------------- */
/* The archive's older code asks for the places only with a threshold; 0
 * means none (everything is in the one heap). Kept so that an older archive
 * still links: it then allocates as without a region. */
typedef struct {
    uint32_t size, used_after, made_ms, freed_ms;
    uint8_t step, place;
    char task[16];
} sgtor_arena_block_t;

size_t sgtor_arena_threshold(void) { return 0; }
size_t sgtor_arena_text_min(void) { return (size_t)2u * 1024u * 1024u; }
void sgtor_arena_bounds(uintptr_t *lo, uintptr_t *hi) { *lo = R.lo; *hi = R.hi; }
void *sgtor_arena_alloc(size_t bytes, size_t align, uint8_t step) { (void)bytes; (void)align; (void)step; return NULL; }
void sgtor_arena_free(void *p) { (void)p; }
void *sgtor_arena_realloc(void *p, size_t bytes, uint8_t step) { (void)p; (void)bytes; (void)step; return NULL; }
size_t sgtor_arena_largest_free(void) { return 0; }
unsigned sgtor_arena_history(sgtor_arena_block_t *out, unsigned max, uint32_t *starts, uint32_t *not_empty)
{
    (void)out; (void)max;
    if (starts) *starts = (uint32_t)atomic_load(&R.starts);
    if (not_empty) *not_empty = (uint32_t)atomic_load(&R.not_empty_at_start);
    return 0;
}

/* ---- #133: the large place, the exact foreign figure, the stack plan ---- */

/* Rows (archive side, #133): [large place bytes (0: none), its free bytes,
 * its largest free block, large requests live now (count), their block bytes,
 * their peak, large requests served on the small side, small requests served
 * in the large place, large requests refused, the threshold, the last 8 large
 * request sizes (newest last; 0: none yet)]. */
size_t sgtor_region_large_row(int64_t *out, size_t n)
{
    if (n < 18 || !atomic_load(&R.on)) return 0;
    int64_t v[18] = {
        (int64_t)R.large_len,
        large_on() ? (int64_t)heap_caps_get_free_size(SGTOR_CAP_LARGE) : 0,
        large_on() ? (int64_t)heap_caps_get_largest_free_block(SGTOR_CAP_LARGE) : 0,
        (int64_t)atomic_load(&R.large_n), (int64_t)atomic_load(&R.large_live), (int64_t)atomic_load(&R.large_live_peak),
        (int64_t)atomic_load(&R.large_in_small), (int64_t)atomic_load(&R.small_in_large), (int64_t)atomic_load(&R.large_refused),
        (int64_t)SGTOR_LARGE_MIN,
    };
    unsigned k = atomic_load(&R.large_log_n);
    for (unsigned j = 0; j < 8; j++) {
        unsigned idx = k + j;   /* oldest of the last 8 first */
        v[10 + j] = k + j >= 8 ? (int64_t)atomic_load(&R.large_log[idx % 8]) : 0;
    }
    memcpy(out, v, sizeof v);
    return 18;
}

/* #133: `foreign` read at one moment: [all block bytes in the region minus
 * Tor's heap block bytes minus Tor's stack block bytes, 1 if the three terms
 * were read with no operation of Tor's under way and none begun meanwhile
 * (exact), the tries it took (at most 64), Tor's stack block bytes]. A
 * foreign block (impossible by construction since #131) shows as a positive
 * exact figure; Tor's own allocations no longer move it. */
size_t sgtor_region_foreign(int64_t out[4])
{
    if (!atomic_load(&R.on)) return 0;
    int64_t f = 0, st = 0;
    int exact = 0, tries = 0;
    while (tries < 64 && !exact) {
        tries++;
        unsigned g1 = atomic_load(&R.ops_gen);
        if (atomic_load(&R.ops_inflight) != 0) continue;
        multi_heap_info_t i;
        region_info(&i);
        size_t tor = atomic_load(&R.tor_bytes);
        size_t stk = atomic_load(&R.stack_bytes);
        size_t dma = atomic_load(&R.dma_bytes);   /* #137 */
        unsigned g2 = atomic_load(&R.ops_gen);
        f = (int64_t)i.total_allocated_bytes - (int64_t)tor - (int64_t)stk - (int64_t)dma;
        st = (int64_t)stk;
        exact = g1 == g2 && atomic_load(&R.ops_inflight) == 0;
    }
    out[0] = f; out[1] = exact; out[2] = tries; out[3] = st;
    return 4;
}

/* #133: 1 if the stack sizes of #133 are on (Kconfig SIMPLEGO_TOR_STACKS_133,
 * lab only until the board has proven them), else 0 (the sizes as before). */
int sgtor_stacks_133(void)
{
#if CONFIG_SIMPLEGO_TOR_STACKS_133
    return 1;
#else
    return 0;
#endif
}

/* ---- #141: zones row, caller tags, leftover tags (lab) -------------------- */

/* Rows (archive side, #141): [zones on (1) or #133's place / none (0), large
 * zone bytes, small zone bytes, threshold, large zone free, its largest free
 * block (raw), small zone free, its largest free block (raw), large requests
 * served in the small zone, small requests served in the large zone, stacks
 * and DMA buffers served in the large zone, large requests refused]. */
static size_t zone_largest_raw(uint32_t caps)
{
    size_t m = 0;
    heap_caps_walk(caps, raw_walker, &m);
    return m;
}
size_t sgtor_region_zones(int64_t *out, size_t n)
{
    if (n < 12 || !atomic_load(&R.on)) return 0;
    int64_t v[12] = {
        CONFIG_SIMPLEGO_TOR_ZONES_141 ? 1 : 0, (int64_t)R.large_len, (int64_t)(R.len - R.large_len), (int64_t)SGTOR_LARGE_MIN,
        large_on() ? (int64_t)heap_caps_get_free_size(SGTOR_CAP_LARGE) : 0,
        large_on() ? (int64_t)zone_largest_raw(SGTOR_CAP_LARGE) : 0,
        (int64_t)heap_caps_get_free_size(SGTOR_CAP_OWN), (int64_t)zone_largest_raw(SGTOR_CAP_OWN),
        (int64_t)atomic_load(&R.large_in_small), (int64_t)atomic_load(&R.small_in_large),
        (int64_t)atomic_load(&R.stack_in_large), (int64_t)atomic_load(&R.large_refused),
    };
    memcpy(out, v, sizeof v);
    return 12;
}

/* Code addresses on the caller's stack. Without frame pointers (Rust and
 * ESP-IDF's RISC-V build) there is no exact walk; the words from the current
 * stack pointer up that point into the image's code (flash text or IRAM text)
 * are the saved return addresses of the live frames, plus now and then a stale
 * one: the resolver (tags141.py) keeps only addresses right after a call
 * instruction and skips the allocator's own frames. Only Tor's threads (stack
 * in the region, so its end is known) are scanned. */
#define SGTOR_TAG_ADDRS 6
#define SGTOR_LEAK_ADDRS 4
extern char _text_start[] __attribute__((weak)), _text_end[] __attribute__((weak));
extern char _iram_text_start[] __attribute__((weak)), _iram_text_end[] __attribute__((weak));
__attribute__((weak)) uintptr_t sgtor_host_code_lo, sgtor_host_code_hi;   /* host tests: the fake code range */
static IRAM_ATTR inline bool code_ptr(uintptr_t a)
{
    if (a & 1u) return false;
    if (_text_start && a >= (uintptr_t)_text_start && a < (uintptr_t)_text_end) return true;
    if (_iram_text_start && a >= (uintptr_t)_iram_text_start && a < (uintptr_t)_iram_text_end) return true;
    return sgtor_host_code_hi && a >= sgtor_host_code_lo && a < sgtor_host_code_hi;
}
/* The scan itself (also the host tests' entry): up to `want` code addresses
 * from `n` words, a repeat of the previous one skipped. */
size_t sgtor_tag_scan_words(const uintptr_t *w, size_t n, uint32_t *out, size_t want)
{
    size_t k = 0;
    for (size_t i = 0; i < n && k < want; i++) {
        uintptr_t v = w[i];
        if (!code_ptr(v) || (k && out[k - 1] == (uint32_t)v)) continue;
        out[k++] = (uint32_t)v;
    }
    for (size_t i = k; i < want; i++) out[i] = 0;
    return k;
}
__attribute__((weak)) const uintptr_t *sgtor_host_stack_lo, *sgtor_host_stack_hi;   /* host tests: a fake stack */
static __attribute__((noinline)) size_t tag_scan(uint32_t *out, size_t want, size_t max_words)
{
    volatile uintptr_t here = 0;
    uintptr_t sp = (uintptr_t)&here, top = 0;
    if (sgtor_host_stack_hi) {
        sp = (uintptr_t)sgtor_host_stack_lo;
        top = (uintptr_t)sgtor_host_stack_hi;
    } else {
        void *start = xTaskGetStackStart(NULL);
        if (!start || !in_region(start)) { for (size_t i = 0; i < want; i++) out[i] = 0; return 0; }
        top = (uintptr_t)start + heap_caps_get_allocated_size(start);
        if (sp < (uintptr_t)start || sp >= top) { for (size_t i = 0; i < want; i++) out[i] = 0; return 0; }
    }
    sp = (sp + 3u) & ~(uintptr_t)3u;
    size_t n = (top - sp) / sizeof(uintptr_t);
    return sgtor_tag_scan_words((const uintptr_t *)sp, n < max_words ? n : max_words, out, want);
}
static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

#if CONFIG_SIMPLEGO_TOR_TAGS_141
/* Large tags: sites (caller identity + task), live blocks, finished blocks. */
#define SGTOR_TAG_SITES 64
#define SGTOR_TAG_LIVE 64
typedef struct {
    uint32_t a[SGTOR_TAG_ADDRS];
    char task[12];
    atomic_bool ready;
    atomic_uint n, live, max_size, max_life_ms, last_life_ms, last_size, printed;
    atomic_uint bytes_kib;   /* all requests' bytes, KiB */
} sgtor_site_t;
/* In the device's PSRAM heap (tags_init), not internal RAM (5.5 KB) and not the region. */
static struct sgtor_tags {
    sgtor_site_t site[SGTOR_TAG_SITES];
    atomic_uint n_sites, sites_lost;
    atomic_uintptr_t ptr[SGTOR_TAG_LIVE];
    uint32_t size[SGTOR_TAG_LIVE], made_ms[SGTOR_TAG_LIVE];
    uint16_t site_of[SGTOR_TAG_LIVE];
    atomic_uint live_lost, made, freed;
    /* leftover tags: every region block made since the start (open addressing,
     * tombstone 1), in the device's PSRAM outside the region (lab). */
    struct leak_slot { atomic_uintptr_t p; uint32_t size, ms; uint32_t a[SGTOR_LEAK_ADDRS]; } *leak;
    size_t leak_slots;
    atomic_bool leak_on;
    atomic_uint leak_made, leak_lost;
} *TGP;
#define TG (*TGP)
#define SGTOR_LEAK_SLOTS 16384u
#define SGTOR_LEAK_PROBE 48u

static void tags_init(void)
{
    /* Lab: the tables from the device's PSRAM heap (never the region). */
    TGP = __real_heap_caps_malloc(sizeof *TGP, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!TGP) return;
    memset(TGP, 0, sizeof *TGP);
    TG.leak = __real_heap_caps_malloc(SGTOR_LEAK_SLOTS * sizeof *TG.leak, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (TG.leak) { memset(TG.leak, 0, SGTOR_LEAK_SLOTS * sizeof *TG.leak); TG.leak_slots = SGTOR_LEAK_SLOTS; }
}
static unsigned site_find(const uint32_t *a, const char *task)
{
    unsigned n = atomic_load(&TG.n_sites);
    if (n > SGTOR_TAG_SITES) n = SGTOR_TAG_SITES;
    for (unsigned i = 0; i < n; i++) {
        sgtor_site_t *s = &TG.site[i];
        if (atomic_load(&s->ready) && memcmp(s->a, a, sizeof s->a) == 0 && strncmp(s->task, task, sizeof s->task) == 0) return i;
    }
    unsigned i = atomic_fetch_add(&TG.n_sites, 1);
    if (i >= SGTOR_TAG_SITES) { atomic_fetch_add(&TG.sites_lost, 1); return UINT16_MAX; }
    sgtor_site_t *s = &TG.site[i];
    memcpy(s->a, a, sizeof s->a);
    strncpy(s->task, task, sizeof s->task - 1);
    atomic_store(&s->ready, true);
    return i;
}
static uint32_t leak_hash(uintptr_t p) { return (uint32_t)((p >> 3) * 2654435761u); }
static void leak_made(void *p, size_t bytes)
{
    if (!TGP || !TG.leak || !atomic_load_explicit(&TG.leak_on, memory_order_relaxed)) return;
    uint32_t a[SGTOR_LEAK_ADDRS];
    tag_scan(a, SGTOR_LEAK_ADDRS, 48);
    uint32_t h = leak_hash((uintptr_t)p);
    for (uint32_t k = 0; k < SGTOR_LEAK_PROBE; k++) {
        struct leak_slot *e = &TG.leak[(h + k) & (SGTOR_LEAK_SLOTS - 1u)];
        uintptr_t v = atomic_load_explicit(&e->p, memory_order_relaxed);
        if ((v == 0 || v == 1) && atomic_compare_exchange_strong(&e->p, &v, (uintptr_t)p)) {
            e->size = (uint32_t)bytes;
            e->ms = now_ms();
            memcpy(e->a, a, sizeof a);
            atomic_fetch_add(&TG.leak_made, 1);
            return;
        }
    }
    atomic_fetch_add(&TG.leak_lost, 1);
}
static void leak_gone(void *p)
{
    if (!TGP || !TG.leak) return;
    uint32_t h = leak_hash((uintptr_t)p);
    for (uint32_t k = 0; k < SGTOR_LEAK_PROBE; k++) {
        struct leak_slot *e = &TG.leak[(h + k) & (SGTOR_LEAK_SLOTS - 1u)];
        uintptr_t v = atomic_load_explicit(&e->p, memory_order_relaxed);
        if (v == (uintptr_t)p) { atomic_store(&e->p, (uintptr_t)1); return; }
    }
}
static void tag_made(void *p, size_t bytes)
{
    if (!TGP || !p || !in_region(p)) return;
    leak_made(p, bytes);
    if (bytes < SGTOR_TAG_MIN) return;
    uint32_t a[SGTOR_TAG_ADDRS];
    tag_scan(a, SGTOR_TAG_ADDRS, 256);
    const char *task = pcTaskGetName(NULL);
    unsigned si = site_find(a, task ? task : "?");
    if (si != UINT16_MAX) {
        sgtor_site_t *s = &TG.site[si];
        atomic_fetch_add(&s->n, 1);
        atomic_fetch_add(&s->live, 1);
        atomic_fetch_add(&s->bytes_kib, (unsigned)(bytes / 1024u));
        atomic_store(&s->last_size, (unsigned)bytes);
        unsigned m = atomic_load(&s->max_size);
        while (bytes > m && !atomic_compare_exchange_weak(&s->max_size, &m, (unsigned)bytes)) {}
    }
    atomic_fetch_add(&TG.made, 1);
    for (int i = 0; i < SGTOR_TAG_LIVE; i++) {
        uintptr_t z = 0;
        if (atomic_compare_exchange_strong(&TG.ptr[i], &z, (uintptr_t)p)) {
            TG.size[i] = (uint32_t)bytes;
            TG.made_ms[i] = now_ms();
            TG.site_of[i] = (uint16_t)si;
            return;
        }
    }
    atomic_fetch_add(&TG.live_lost, 1);
}
static void tag_gone(void *p)
{
    if (!TGP || !p) return;
    leak_gone(p);
    for (int i = 0; i < SGTOR_TAG_LIVE; i++) {
        uintptr_t want = (uintptr_t)p;
        if (atomic_load_explicit(&TG.ptr[i], memory_order_relaxed) == want) {
            unsigned si = TG.site_of[i];
            uint32_t life = now_ms() - TG.made_ms[i];
            if (!atomic_compare_exchange_strong(&TG.ptr[i], &want, 0)) return;
            atomic_fetch_add(&TG.freed, 1);
            if (si < SGTOR_TAG_SITES) {
                sgtor_site_t *s = &TG.site[si];
                atomic_fetch_sub(&s->live, 1);
                atomic_store(&s->last_life_ms, life);
                unsigned m = atomic_load(&s->max_life_ms);
                while (life > m && !atomic_compare_exchange_weak(&s->max_life_ms, &m, life)) {}
            }
            return;
        }
    }
}
/* A start begins: the leftover table restarts (it then holds the blocks made
 * by this start that are still there, read after the stop). */
static void tags_begin(void)
{
    if (!TGP || !TG.leak) return;
    atomic_store(&TG.leak_on, false);
    for (size_t i = 0; i < TG.leak_slots; i++) atomic_store_explicit(&TG.leak[i].p, 0, memory_order_relaxed);
    atomic_store(&TG.leak_made, 0);
    atomic_store(&TG.leak_lost, 0);
    atomic_store(&TG.leak_on, true);
}
#else
static void tags_init(void) {}
static void tag_made(void *p, size_t bytes) { (void)p; (void)bytes; }
static void tag_gone(void *p) { (void)p; }
static void tags_begin(void) {}
#endif

/* The lab's view of one site (mirrored in the desk's lab113.c). */
typedef struct {
    uint32_t a[SGTOR_TAG_ADDRS];
    char task[12];
    uint32_t n, live, max_size, max_life_ms, last_life_ms, last_size, bytes_kib, changed;
} sgtor_tag_site_t;
/* Site i (0 .. sites-1); returns the number of sites (0 without tags). With
 * `mark`, the site counts as printed (changed is 1 only for a site with new
 * requests since it was last marked). */
size_t sgtor_tag_site(unsigned i, sgtor_tag_site_t *out, bool mark)
{
#if CONFIG_SIMPLEGO_TOR_TAGS_141
    if (!TGP) return 0;
    unsigned n = atomic_load(&TG.n_sites);
    if (n > SGTOR_TAG_SITES) n = SGTOR_TAG_SITES;
    if (!out || i >= n || !atomic_load(&TG.site[i].ready)) return n;
    sgtor_site_t *s = &TG.site[i];
    memcpy(out->a, s->a, sizeof out->a);
    memcpy(out->task, s->task, sizeof out->task);
    out->n = atomic_load(&s->n);
    out->live = atomic_load(&s->live);
    out->max_size = atomic_load(&s->max_size);
    out->max_life_ms = atomic_load(&s->max_life_ms);
    out->last_life_ms = atomic_load(&s->last_life_ms);
    out->last_size = atomic_load(&s->last_size);
    out->bytes_kib = atomic_load(&s->bytes_kib);
    out->changed = out->n != atomic_load(&s->printed);
    if (mark) atomic_store(&s->printed, out->n);
    return n;
#else
    (void)i; (void)out; (void)mark;
    return 0;
#endif
}
/* [tagged requests made, freed, live now, not followed (live table full),
 * sites lost, the largest live tagged block: size, its site (-1: none), its age
 * in ms, the region's largest used block (walk), leftover tags made since the
 * start, leftover tags lost]. */
static bool used_walker(walker_heap_into_t heap, walker_block_info_t b, void *user)
{
    (void)heap;
    size_t *m = user;
    if (b.used && b.size > *m) *m = b.size;
    return true;
}
size_t sgtor_tag_owner(int64_t *out, size_t n)
{
    if (n < 11 || !atomic_load(&R.on)) return 0;
    for (size_t i = 0; i < 11; i++) out[i] = 0;
    out[6] = -1;
    size_t used_max = 0;
    heap_caps_walk(SGTOR_CAP_OWN, used_walker, &used_max);
    if (large_on()) heap_caps_walk(SGTOR_CAP_LARGE, used_walker, &used_max);
    out[8] = (int64_t)used_max;
#if CONFIG_SIMPLEGO_TOR_TAGS_141
    if (!TGP) return 11;
    out[0] = atomic_load(&TG.made);
    out[1] = atomic_load(&TG.freed);
    out[3] = atomic_load(&TG.live_lost);
    out[4] = atomic_load(&TG.sites_lost);
    uint32_t t = now_ms();
    for (int i = 0; i < SGTOR_TAG_LIVE; i++) {
        if (atomic_load(&TG.ptr[i]) == 0) continue;
        out[2]++;
        if ((int64_t)TG.size[i] > out[5]) {
            out[5] = TG.size[i];
            out[6] = TG.site_of[i] < SGTOR_TAG_SITES ? TG.site_of[i] : -1;
            out[7] = (int64_t)(t - TG.made_ms[i]);
        }
    }
    out[9] = atomic_load(&TG.leak_made);
    out[10] = atomic_load(&TG.leak_lost);
#endif
    return 11;
}
/* The blocks made since the start that are still there (call after a stop):
 * grouped by caller identity; up to `max` groups, each [blocks, bytes,
 * smallest, largest, a0..a3]. Returns the groups written; *total and *bytes
 * all such blocks (also those past `max` groups). */
typedef struct { uint32_t a[SGTOR_LEAK_ADDRS]; uint32_t n, bytes, min, max; } sgtor_leak_group_t;
size_t sgtor_leak_groups(sgtor_leak_group_t *out, size_t max, uint32_t *total, uint32_t *bytes)
{
    *total = 0; *bytes = 0;
    size_t k = 0;
#if CONFIG_SIMPLEGO_TOR_TAGS_141
    if (!TGP || !TG.leak) return 0;
    for (size_t i = 0; i < TG.leak_slots; i++) {
        uintptr_t p = atomic_load(&TG.leak[i].p);
        if (p <= 1) continue;
        struct leak_slot *e = &TG.leak[i];
        (*total)++;
        *bytes += e->size;
        size_t g = 0;
        while (g < k && memcmp(out[g].a, e->a, sizeof e->a) != 0) g++;
        if (g == k) {
            if (k == max) continue;
            memcpy(out[k].a, e->a, sizeof e->a);
            out[k].n = 0; out[k].bytes = 0; out[k].min = UINT32_MAX; out[k].max = 0;
            k++;
        }
        out[g].n++;
        out[g].bytes += e->size;
        if (e->size < out[g].min) out[g].min = e->size;
        if (e->size > out[g].max) out[g].max = e->size;
    }
#else
    (void)out; (void)max;
#endif
    return k;
}

/* ---- #145: activity labels ------------------------------------------------ */
#define SGTOR_LABELS 16
#define SGTOR_LABEL_SLOTS 131072u   /* 512 KiB of the device's PSRAM, outside the region (lab) */
#define SGTOR_LABEL_PROBE 64u
#define SGTOR_LABEL_RLOG 16
/* The lab's view of one activity (mirrored in the desk's lab113.c). */
typedef struct {
    uint32_t req, kib, live_n, live_b, peak_b, at_peak_b, refused, refused_max;
} sgtor_label_row_t;
/* #150: generation tags (lab, Kconfig SIMPLEGO_TOR_GENS_150, with labels):
 * every region block also carries the start that made it (1 for the first
 * start of the boot, 0 before it). The label table is no longer cleared at a
 * start, only its per-activity figures: a block of an earlier start keeps its
 * activity and its start, and the board lists after a stop which starts'
 * blocks survive, under which activity they were made. Another 256 KiB of the
 * device's PSRAM outside the region. */
#ifndef CONFIG_SIMPLEGO_TOR_GENS_150
#define CONFIG_SIMPLEGO_TOR_GENS_150 0
#endif
#define SGTOR_GENS (CONFIG_SIMPLEGO_TOR_LABELS_145 && CONFIG_SIMPLEGO_TOR_GENS_150)
/* One group of live blocks: the start that made them, their activity, count and bytes. */
typedef struct { uint32_t gen, act, n, bytes; } sgtor_gen_row_t;
#if CONFIG_SIMPLEGO_TOR_LABELS_145
static __thread uint8_t label_cur;   /* the calling thread's activity (0: none set) */
static atomic_uint label_gen;        /* #150: the current start (0 before the first) */
static struct sgtor_labels {
    atomic_uint req[SGTOR_LABELS], kib[SGTOR_LABELS], live_n[SGTOR_LABELS], live_b[SGTOR_LABELS], peak_b[SGTOR_LABELS];
    atomic_uint at_peak_b[SGTOR_LABELS], refused[SGTOR_LABELS], refused_max[SGTOR_LABELS];
    atomic_uint lost, unknown_free, rlog_n;
    atomic_uint old_free;                 /* #150: frees of blocks of an earlier start (found by their tag) */
    atomic_uint rlog[SGTOR_LABEL_RLOG];   /* refused request: size << 4 | activity */
    atomic_uint tab[SGTOR_LABEL_SLOTS];   /* 0 empty, 1 gone, else key << 8 | activity */
#if SGTOR_GENS
    atomic_ushort gen[SGTOR_LABEL_SLOTS]; /* #150: the start that made the slot's block */
#endif
} *LB;

uint8_t sgtor_label_set(uint8_t a)
{
    uint8_t was = label_cur;
    label_cur = a < SGTOR_LABELS ? a : 0;
    return was;
}
uint8_t sgtor_label_now(void) { return label_cur; }
static void labels_init(void)
{
    LB = __real_heap_caps_malloc(sizeof *LB, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (LB) memset(LB, 0, sizeof *LB);
}
static inline uint32_t label_key(const void *p) { return (uint32_t)(((uintptr_t)p - R.lo) >> 2) + 2u; }
static inline uint32_t label_hash(uint32_t k) { return k * 2654435761u; }
static void label_made(void *p)
{
    if (!LB || !p || !in_region(p)) return;
    unsigned a = label_cur;
    uint32_t sz = (uint32_t)heap_caps_get_allocated_size(p);
    atomic_fetch_add_explicit(&LB->req[a], 1, memory_order_relaxed);
    atomic_fetch_add_explicit(&LB->kib[a], (sz + 512u) >> 10, memory_order_relaxed);
    uint32_t k = label_key(p), h = label_hash(k);
    for (uint32_t i = 0; i < SGTOR_LABEL_PROBE; i++) {
        atomic_uint *e = &LB->tab[(h + i) & (SGTOR_LABEL_SLOTS - 1u)];
        unsigned v = atomic_load_explicit(e, memory_order_relaxed);
        if ((v == 0 || v == 1) && atomic_compare_exchange_strong(e, &v, (k << 8) | a)) {
#if SGTOR_GENS
            atomic_store_explicit(&LB->gen[(h + i) & (SGTOR_LABEL_SLOTS - 1u)],
                                  (unsigned short)atomic_load_explicit(&label_gen, memory_order_relaxed), memory_order_relaxed);
#endif
            atomic_fetch_add_explicit(&LB->live_n[a], 1, memory_order_relaxed);
            unsigned live = atomic_fetch_add_explicit(&LB->live_b[a], sz, memory_order_relaxed) + sz;
            unsigned m = atomic_load_explicit(&LB->peak_b[a], memory_order_relaxed);
            while (live > m && !atomic_compare_exchange_weak(&LB->peak_b[a], &m, live)) {}
            return;
        }
    }
    atomic_fetch_add(&LB->lost, 1);
}
static void label_gone(void *p)
{
    if (!LB || !p || !in_region(p)) return;
    uint32_t k = label_key(p), h = label_hash(k);
    for (uint32_t i = 0; i < SGTOR_LABEL_PROBE; i++) {
        atomic_uint *e = &LB->tab[(h + i) & (SGTOR_LABEL_SLOTS - 1u)];
        unsigned v = atomic_load_explicit(e, memory_order_relaxed);
        if (v == 0) break;
        if (v != 1 && (v >> 8) == k && atomic_compare_exchange_strong(e, &v, 1u)) {
            unsigned a = v & 0xffu;
#if SGTOR_GENS
            unsigned short g = atomic_load_explicit(&LB->gen[(h + i) & (SGTOR_LABEL_SLOTS - 1u)], memory_order_relaxed);
            if (g != (unsigned short)atomic_load_explicit(&label_gen, memory_order_relaxed)) {
                /* made by an earlier start: this start's figures never counted it */
                atomic_fetch_add(&LB->old_free, 1);
                atomic_fetch_add(&LB->unknown_free, 1);   /* as #145 counted it */
                return;
            }
#endif
            uint32_t sz = (uint32_t)heap_caps_get_allocated_size(p);
            atomic_fetch_sub_explicit(&LB->live_n[a], 1, memory_order_relaxed);
            unsigned b = atomic_load_explicit(&LB->live_b[a], memory_order_relaxed);
            while (!atomic_compare_exchange_weak(&LB->live_b[a], &b, b > sz ? b - sz : 0)) {}
            return;
        }
    }
    atomic_fetch_add(&LB->unknown_free, 1);   /* made before this start (or not followed) */
}
static void label_refused(size_t bytes)
{
    if (!LB) return;
    unsigned a = label_cur;
    atomic_fetch_add(&LB->refused[a], 1);
    unsigned m = atomic_load(&LB->refused_max[a]);
    while (bytes > m && !atomic_compare_exchange_weak(&LB->refused_max[a], &m, (unsigned)bytes)) {}
    unsigned i = atomic_fetch_add(&LB->rlog_n, 1);
    atomic_store(&LB->rlog[i % SGTOR_LABEL_RLOG], (unsigned)(bytes << 4) | a);
}
/* A new peak of this start: what each activity holds now. */
static void label_peak(void)
{
    if (!LB) return;
    for (int a = 0; a < SGTOR_LABELS; a++) atomic_store_explicit(&LB->at_peak_b[a], atomic_load_explicit(&LB->live_b[a], memory_order_relaxed), memory_order_relaxed);
}
static void labels_begin(void)
{
    atomic_fetch_add(&label_gen, 1);
    if (!LB) return;
#if SGTOR_GENS
    /* #150: the figures restart; the table (and every block's start) stays. */
    memset(LB, 0, offsetof(struct sgtor_labels, tab));
#else
    memset(LB, 0, sizeof *LB);
#endif
}
#else
uint8_t sgtor_label_set(uint8_t a) { (void)a; return 0; }
uint8_t sgtor_label_now(void) { return 0; }
static void labels_init(void) {}
static void label_made(void *p) { (void)p; }
static void label_gone(void *p) { (void)p; }
static void label_refused(size_t bytes) { (void)bytes; }
static void label_peak(void) {}
static void labels_begin(void) {}
#endif
/* Activity a (0 .. 15): its figures since the start. Returns 1 with labels on
 * (0: off). After a stop, live_n / live_b are what the start left. */
int sgtor_label_row(unsigned a, sgtor_label_row_t *out)
{
#if CONFIG_SIMPLEGO_TOR_LABELS_145
    if (!LB || a >= SGTOR_LABELS || !out) return 0;
    out->req = atomic_load(&LB->req[a]);
    out->kib = atomic_load(&LB->kib[a]);
    out->live_n = atomic_load(&LB->live_n[a]);
    out->live_b = atomic_load(&LB->live_b[a]);
    out->peak_b = atomic_load(&LB->peak_b[a]);
    out->at_peak_b = atomic_load(&LB->at_peak_b[a]);
    out->refused = atomic_load(&LB->refused[a]);
    out->refused_max = atomic_load(&LB->refused_max[a]);
    return 1;
#else
    (void)a; (void)out;
    return 0;
#endif
}
/* #150: the region's live blocks grouped by the start that made them and
 * their activity (at most `max` groups, oldest start first in table order is
 * not promised); misc = [current start, live blocks followed, frees of blocks
 * of earlier starts since this start, groups that did not fit]. Returns the
 * groups written; 0 with generation tags off. Read it while Tor is stopped
 * (or accept a moving picture): it walks the 128 Ki slots. */
size_t sgtor_label_gens(sgtor_gen_row_t *out, size_t max, uint32_t misc[4])
{
    misc[0] = misc[1] = misc[2] = misc[3] = 0;
#if SGTOR_GENS
    if (!LB || !out) return 0;
    misc[0] = atomic_load(&label_gen);
    misc[2] = atomic_load(&LB->old_free);
    size_t k = 0;
    for (uint32_t i = 0; i < SGTOR_LABEL_SLOTS; i++) {
        unsigned v = atomic_load_explicit(&LB->tab[i], memory_order_relaxed);
        if (v <= 1) continue;
        uint32_t g = atomic_load_explicit(&LB->gen[i], memory_order_relaxed), a = v & 0xffu;
        uint32_t key = v >> 8;
        void *p = (void *)(R.lo + ((uintptr_t)(key - 2u) << 2));
        uint32_t sz = (uint32_t)heap_caps_get_allocated_size(p);
        misc[1]++;
        size_t j = 0;
        while (j < k && !(out[j].gen == g && out[j].act == a)) j++;
        if (j == k) {
            if (k == max) { misc[3]++; continue; }
            out[k].gen = g; out[k].act = a; out[k].n = 0; out[k].bytes = 0;
            k++;
        }
        out[j].n++;
        out[j].bytes += sz;
    }
    return k;
#else
    (void)out; (void)max;
    return 0;
#endif
}
/* [blocks not followed (table full), frees of blocks made before this start,
 * refusals in all]; up to `max` of the last refused requests as size << 4 |
 * activity, newest last. Returns how many were written. */
size_t sgtor_label_refusals(uint32_t *out, size_t max, uint32_t misc[3])
{
#if CONFIG_SIMPLEGO_TOR_LABELS_145
    misc[0] = misc[1] = misc[2] = 0;
    if (!LB) return 0;
    misc[0] = atomic_load(&LB->lost);
    misc[1] = atomic_load(&LB->unknown_free);
    unsigned n = atomic_load(&LB->rlog_n);
    misc[2] = n;
    unsigned first = n > SGTOR_LABEL_RLOG ? n - SGTOR_LABEL_RLOG : 0;
    size_t k = 0;
    for (unsigned i = first; i < n && k < max; i++) out[k++] = atomic_load(&LB->rlog[i % SGTOR_LABEL_RLOG]);
    return k;
#else
    (void)out; (void)max;
    misc[0] = misc[1] = misc[2] = 0;
    return 0;
#endif
}
