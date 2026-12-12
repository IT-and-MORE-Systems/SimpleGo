/**
 * SimpleGo - sg_mem_arena.c
 * The shared block (see sg_mem.h): one PSRAM block reserved at start,
 * taken in turn behind a latch, all zero whenever nobody holds it.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "sg_mem.h"

#include <string.h>

#include "esp_cache.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define POLL_MS 20      /* a waiting take looks again this often */

/* Phone 19d: lending (Tor's start) only where the block exists: the
 * T-Deck (ESP32-S3) never reserves one, and its image must not grow */
#if defined(CONFIG_IDF_TARGET_ESP32S3)
#define SG_MEM_LEND 0
#else
#define SG_MEM_LEND 1
#endif

static uint8_t *s_base;
static size_t s_size;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static sg_arena_user_t s_holder;
static sg_arena_user_t s_waiter;        /* SG_ARENA_NONE: nobody waits */
static SemaphoreHandle_t s_freed;       /* given at every give */
static sg_arena_reclaim_cb_t s_reclaim[SG_ARENA_USERS];
static sg_mem_arena_stats_t s_st;
/* the lent block (sg_mem_lend) */
static sg_mem_lend_reclaim_cb_t s_lend_cb;
static void *s_lend_ctx;
static int64_t s_lend_t0;
static sg_mem_lend_stats_t s_lst;
static bool lend_reclaim(sg_arena_user_t who, uint32_t wait_ms, bool keep);

/* zero n bytes from p in PSRAM: the cache's lines written back */
static uint32_t zero(uint8_t *p, size_t n)
{
    if (!n) return 0;
    int64_t t = esp_timer_get_time();
    memset(p, 0, n);
    __asm__ __volatile__("" : : "r"(p) : "memory");
    esp_cache_msync(p, n, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
    return (uint32_t)(esp_timer_get_time() - t);
}

bool sg_mem_arena_reserve(size_t bytes, bool zero_free)
{
    if (s_base) return true;
    bytes = (bytes + 127) & ~(size_t)127;
    s_freed = xSemaphoreCreateBinary();
    if (!s_freed) return false;
    uint8_t *b = heap_caps_aligned_alloc(128, bytes, MALLOC_CAP_SPIRAM);
    if (!b) {
        vSemaphoreDelete(s_freed);
        s_freed = NULL;
        return false;
    }
    if (!zero_free) zero(b, bytes);
    s_size = bytes;
    s_base = b;
    s_st.size = bytes;
    return true;
}

size_t sg_mem_arena_size(void)
{
    return s_size;
}

void *sg_mem_arena_take(sg_arena_user_t who, uint32_t wait_ms)
{
    if (!s_base || who == SG_ARENA_NONE || who >= SG_ARENA_USERS) return NULL;
    int64_t t0 = esp_timer_get_time();
    bool counted_busy = false;
    for (;;) {
        portENTER_CRITICAL(&s_mux);
        sg_arena_user_t h = s_holder;
        bool got = h == SG_ARENA_NONE && (s_waiter == SG_ARENA_NONE || s_waiter == who);
        if (got) {
            s_holder = who;
            if (s_waiter == who) s_waiter = SG_ARENA_NONE;
            s_st.takes[who]++;
        } else {
            if (!counted_busy) s_st.busy[who]++;
            if (wait_ms && s_waiter == SG_ARENA_NONE) s_waiter = who;
        }
        portEXIT_CRITICAL(&s_mux);
        /* the holder is asked once to hand it back when done */
        if (!got && wait_ms && !counted_busy && h != SG_ARENA_NONE && s_reclaim[h]) s_reclaim[h](false);
        counted_busy = true;
        uint32_t waited = (uint32_t)((esp_timer_get_time() - t0) / 1000);
        if (got) {
            if (waited > s_st.waited_ms_max) s_st.waited_ms_max = waited;
            return s_base;
        }
        if (waited >= wait_ms) {
            portENTER_CRITICAL(&s_mux);
            if (s_waiter == who) s_waiter = SG_ARENA_NONE;
            portEXIT_CRITICAL(&s_mux);
            if (waited > s_st.waited_ms_max) s_st.waited_ms_max = waited;
            return NULL;
        }
        uint32_t left = wait_ms - waited;
        xSemaphoreTake(s_freed, pdMS_TO_TICKS(left < POLL_MS ? left : POLL_MS) + 1);
    }
}

void sg_mem_arena_give(sg_arena_user_t who, size_t dirty)
{
    if (!s_base || s_holder != who || who == SG_ARENA_NONE) return;
    if (dirty > s_size) dirty = s_size;
    uint32_t us = zero(s_base, dirty);
    portENTER_CRITICAL(&s_mux);
    s_st.zero_bytes_last = dirty;
    s_st.zero_us_last = us;
    if (us > s_st.zero_us_max) s_st.zero_us_max = us;
    if (dirty > s_st.dirty_max) s_st.dirty_max = dirty;
    s_holder = SG_ARENA_NONE;
    portEXIT_CRITICAL(&s_mux);
    xSemaphoreGive(s_freed);
}

bool sg_mem_arena_owns(const void *p)
{
    return s_base && (const uint8_t *)p >= s_base && (const uint8_t *)p < s_base + s_size;
}

bool sg_mem_arena_wanted(void)
{
    return s_waiter != SG_ARENA_NONE;
}

sg_arena_user_t sg_mem_arena_holder(void)
{
    return s_holder;
}

const char *sg_mem_arena_user_name(sg_arena_user_t u)
{
    static const char *const names[] = {
        "none", "Argon2id", "page change", "image decoding", "the lock's wipe",
#if SG_MEM_LEND
        "lent (Tor's start)",
#endif
    };
    return u < sizeof(names) / sizeof(names[0]) ? names[u] : "?";
}

void sg_mem_arena_on_reclaim(sg_arena_user_t holder, sg_arena_reclaim_cb_t cb)
{
    if (holder > SG_ARENA_NONE && holder < SG_ARENA_USERS) s_reclaim[holder] = cb;
}

bool sg_mem_arena_reclaim(sg_arena_user_t who, uint32_t wait_ms)
{
    if (!s_base) return false;
    portENTER_CRITICAL(&s_mux);
    s_st.reclaims++;
    sg_arena_user_t h = s_holder;
    if (h != SG_ARENA_NONE && s_waiter == SG_ARENA_NONE) s_waiter = who;
    portEXIT_CRITICAL(&s_mux);
    if (h == SG_ARENA_NONE) return true;
    if (s_reclaim[h]) s_reclaim[h](true);
    int64_t t0 = esp_timer_get_time();
    for (;;) {
        if (s_holder == SG_ARENA_NONE) return true;
        uint32_t waited = (uint32_t)((esp_timer_get_time() - t0) / 1000);
        if (waited >= wait_ms) {
            portENTER_CRITICAL(&s_mux);
            if (s_waiter == who) s_waiter = SG_ARENA_NONE;
            portEXIT_CRITICAL(&s_mux);
            return false;
        }
        uint32_t left = wait_ms - waited;
        xSemaphoreTake(s_freed, pdMS_TO_TICKS(left < POLL_MS ? left : POLL_MS) + 1);
    }
}

int64_t sg_mem_arena_wipe(uint32_t wait_ms)
{
    if (!s_base) return 0;
    /* Phone 19d: a lent block comes back at once (the borrower is asked) */
#if SG_MEM_LEND
    if (s_holder == SG_ARENA_LENT && !lend_reclaim(SG_ARENA_WIPE, wait_ms, true)) return -1;
#endif
    if (!sg_mem_arena_take(SG_ARENA_WIPE, wait_ms)) return -1;
    int64_t t = esp_timer_get_time();
    zero(s_base, s_size);
    t = esp_timer_get_time() - t;
    portENTER_CRITICAL(&s_mux);
    s_holder = SG_ARENA_NONE;
    portEXIT_CRITICAL(&s_mux);
    xSemaphoreGive(s_freed);
    return t;
}

void sg_mem_arena_stats(sg_mem_arena_stats_t *out)
{
    portENTER_CRITICAL(&s_mux);
    *out = s_st;
    out->holder = s_holder;
    portEXIT_CRITICAL(&s_mux);
}

/* ---- Lending (Phone 19d) ---- */

/* the arena's ask: only an ask to hand it back now reaches the borrower;
 * a take that waits (the decoder) waits for the return */
static void lend_asked(bool now)
{
    if (!now) return;
    sg_mem_lend_reclaim_cb_t cb = s_lend_cb;
    if (cb) cb(s_lend_ctx);
}

void *sg_mem_lend(size_t *size, sg_mem_lend_reclaim_cb_t reclaim, void *ctx)
{
    if (size) *size = 0;
    if (!s_base) return NULL;
    s_reclaim[SG_ARENA_LENT] = lend_asked;
    portENTER_CRITICAL(&s_mux);
    /* a lend that cleared the block first (sg_mem_arena_reclaim(SG_ARENA_LENT))
     * waits as SG_ARENA_LENT */
    bool got = s_holder == SG_ARENA_NONE && (s_waiter == SG_ARENA_NONE || s_waiter == SG_ARENA_LENT);
    if (got) {
        if (s_waiter == SG_ARENA_LENT) s_waiter = SG_ARENA_NONE;
        s_holder = SG_ARENA_LENT;
        s_st.takes[SG_ARENA_LENT]++;
        s_lend_cb = reclaim;
        s_lend_ctx = ctx;
        s_lst.lends++;
    } else {
        s_st.busy[SG_ARENA_LENT]++;
    }
    portEXIT_CRITICAL(&s_mux);
    if (!got) return NULL;
    s_lend_t0 = esp_timer_get_time();
    if (size) *size = s_size;
    return s_base;
}

int64_t sg_mem_lend_return(void)
{
    if (!s_base || s_holder != SG_ARENA_LENT) return 0;
    /* the borrower's bytes are unknown: all of the block */
    uint32_t us = zero(s_base, s_size);
    portENTER_CRITICAL(&s_mux);
    s_st.zero_bytes_last = s_size;
    s_st.zero_us_last = us;
    if (us > s_st.zero_us_max) s_st.zero_us_max = us;
    if (s_size > s_st.dirty_max) s_st.dirty_max = s_size;
    s_lst.returns++;
    s_lst.zero_us_last = us;
    s_lst.lent_us_last = esp_timer_get_time() - s_lend_t0;
    s_lend_cb = NULL;
    s_lend_ctx = NULL;
    s_holder = SG_ARENA_NONE;
    portEXIT_CRITICAL(&s_mux);
    xSemaphoreGive(s_freed);
    return us ? us : 1;
}

bool sg_mem_lent(void)
{
    return s_base && s_holder == SG_ARENA_LENT;
}

/* the lent block back for who: the arena's reclaim marks who waiting (no
 * new take or lend meanwhile) and calls lend_asked(true). keep: who takes
 * the block next (its take ends the wait); else the mark goes. */
static bool lend_reclaim(sg_arena_user_t who, uint32_t wait_ms, bool keep)
{
    if (!sg_mem_lent()) return true;
    portENTER_CRITICAL(&s_mux);
    s_lst.reclaims++;
    portEXIT_CRITICAL(&s_mux);
    bool ok = sg_mem_arena_reclaim(who, wait_ms) || !sg_mem_lent();
    portENTER_CRITICAL(&s_mux);
    if (!ok) s_lst.reclaim_fails++;
    if ((!ok || !keep) && s_waiter == who) s_waiter = SG_ARENA_NONE;
    portEXIT_CRITICAL(&s_mux);
    if (!keep) xSemaphoreGive(s_freed);     /* a take that waited looks again */
    return ok;
}

bool sg_mem_reclaim(uint32_t wait_ms)
{
    return lend_reclaim(SG_ARENA_WIPE, wait_ms, false);
}

void sg_mem_lend_stats(sg_mem_lend_stats_t *out)
{
    portENTER_CRITICAL(&s_mux);
    *out = s_lst;
    portEXIT_CRITICAL(&s_mux);
}

/* ---- Argon2id's memory (sg_argon2_mman.h, libsodium's argon2-core.c) ----
 * Its 9 MB come from the block; if the block stays held, from the heap.
 * Both are zeroed when Argon2id is done (libsodium itself does not). */

#define ARGON2_WAIT_MS 3000

void *sg_argon2_mmap(void *addr, size_t len, int prot, int flags, int fd, long off)
{
    (void)addr;
    (void)prot;
    (void)flags;
    (void)fd;
    (void)off;
    /* Phone 19d: a calculation check needs the block now, a lent one too
     * (Tor's start gives it back; a 9 MB heap block is rare by then) */
#if SG_MEM_LEND
    if (len <= s_size && s_holder == SG_ARENA_LENT) lend_reclaim(SG_ARENA_ARGON2, ARGON2_WAIT_MS, true);
#endif
    if (len <= s_size && sg_mem_arena_take(SG_ARENA_ARGON2, ARGON2_WAIT_MS)) return s_base;
    void *p = heap_caps_aligned_alloc(64, len, MALLOC_CAP_SPIRAM);
    return p ? p : (void *)-1;
}

int sg_argon2_munmap(void *p, size_t len)
{
    if (p == s_base && s_base) {
        sg_mem_arena_give(SG_ARENA_ARGON2, len);
        return 0;
    }
    zero(p, len);
    heap_caps_free(p);
    return 0;
}
