/**
 * SimpleGo - p4_scrub.c
 * The free RAM zeroed after the Deactivated lock (see p4_scrub.h).
 *
 * The other tasks keep running (the calculator, the LVGL task, the core
 * starting again), so no block can be taken from them: each free block is
 * cleared in place, the heap's own fields kept. TLSF keeps two list links
 * at the start of a free block's data and the next block's back link in
 * its last word. heap_caps_walk holds a heap's lock, with the interrupts
 * of this core off, so a pass clears for a while and stops; the next pass
 * goes on where the last one stopped.
 *
 * Phone 15c: one pass that cleared a whole 20 MB block held the lock for
 * 85 ms; the panel's DMA, started again for every frame from an interrupt
 * on CPU 0, stopped meanwhile and the DSI bridge sent its fill colour.
 * Phone 17: a pass stopped 200 us after it took the heap's lock.
 *
 * Phone 19h: that made the zeroing take 10.5 s (XIP from PSRAM off: 29 s).
 * Every pass walks the heap from its first block to where the last pass
 * stopped, and with thousands of blocks in the PSRAM heap that walk alone
 * used up the 200 us: a pass cleared one 256 byte slice, 41,779 passes for
 * 15.5 MB. Now the clearing has its own time, counted from where it
 * starts in the pass (SCRUB_CLEAR_US), so a pass clears about 50 KB of
 * PSRAM whatever the walk cost, and it runs on a task on CPU 1: the frame
 * interrupt on CPU 0 is never held off, the LVGL task (above it on CPU 1)
 * only waits for one pass. What a pass zeroed in PSRAM is written back
 * from the cache, so the zeros are in the PSRAM chip, not only in the
 * cache.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "p4_scrub.h"

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_attr.h"
#include "esp_cache.h"
#include "esp_cpu.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "esp_random.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "sdkconfig.h"

static const char *TAG = "P4_SCRUB";

#define SCRUB_CLEAR_US      250         /* clearing per pass, from where it starts */
#define SCRUB_SLICE_PSRAM   4096        /* bytes between two looks at the clock */
#define SCRUB_SLICE_INT     256         /* the LP RAM heap clears at about 120 us per KB */
#define SCRUB_YIELD_US      10000       /* a tick for lower tasks after this much work */
#define SCRUB_STACK         3072
#define SCRUB_PRIO          2           /* below the LVGL task (4) on CPU 1 */
#define TLSF_FREE_HEAD      (2 * sizeof(void *))
#define TLSF_FREE_TAIL      sizeof(void *)

typedef struct {
    int heap;                   /* the heap (1, 2, ... in walk order) this pass works in */
    uintptr_t after;            /* and its free bytes from here on */
    int cur;                    /* the heap the walk is in */
    intptr_t cur_start;
    size_t bytes;
    uint32_t clear;             /* cycles a pass may clear */
    uint32_t cs;                /* cycle count when this pass began to clear (0: not yet) */
    uint32_t c0, c1;            /* cycle count at the heap's first and last block */
    uintptr_t ext_lo, ext_hi;   /* the PSRAM this pass zeroed */
    bool full;                  /* the pass's clearing time is used up */
} scrub_t;

static unsigned s_passes;
static uint32_t s_hold_max;     /* the longest hold of a heap's lock, cycles */
static intptr_t s_hold_heap;    /* in this heap */
static size_t s_bytes;
static int64_t s_us;            /* the whole zeroing */
static int64_t s_t_start;
static volatile bool s_running;
static SemaphoreHandle_t s_done;
static StaticSemaphore_t s_done_buf;

/* the walk left a heap: how long its lock was held */
static void IRAM_ATTR scrub_heap_done(scrub_t *s)
{
    if (!s->cur_start) return;
    uint32_t c = s->c1 - s->c0;
    if (c > s_hold_max) {
        s_hold_max = c;
        s_hold_heap = s->cur_start;
    }
}

/* heap_caps_walk: false ends the walk of the current heap only. In IRAM:
 * with XIP from PSRAM off the code would otherwise come back from flash
 * after the clearing pushed it out of the cache. */
static bool IRAM_ATTR scrub_block(walker_heap_into_t h, walker_block_info_t b, void *user)
{
    scrub_t *s = user;
    uint32_t now = esp_cpu_get_cycle_count();
    if (h.start != s->cur_start) {
        scrub_heap_done(s);
        s->cur_start = h.start;
        s->cur++;
        s->c0 = now;
    }
    s->c1 = now;
    if (s->full || s->cur < s->heap) return false;
    if (s->cur > s->heap) {
        /* the heap before is done: this pass goes on here */
        s->heap = s->cur;
        s->after = 0;
    }
    if (b.used || b.size <= TLSF_FREE_HEAD + TLSF_FREE_TAIL) return true;
    uintptr_t lo = (uintptr_t)b.ptr + TLSF_FREE_HEAD;
    uintptr_t hi = (uintptr_t)b.ptr + b.size - TLSF_FREE_TAIL;
    if (hi <= s->after) return true;
    if (lo < s->after) lo = s->after;
    if (!s->cs) s->cs = now | 1;
    bool ext = esp_ptr_external_ram((void *)lo);
    size_t slice = ext ? SCRUB_SLICE_PSRAM : SCRUB_SLICE_INT;
    uintptr_t from = lo;
    /* at least one slice per pass, then while the clearing time lasts */
    while (lo < hi) {
        size_t n = hi - lo;
        if (n > slice) n = slice;
        memset((void *)lo, 0, n);
        lo += n;
        if (esp_cpu_get_cycle_count() - s->cs >= s->clear) {
            s->full = true;
            break;
        }
    }
    s->bytes += lo - from;
    if (ext) {
        if (!s->ext_lo || from < s->ext_lo) s->ext_lo = from;
        if (lo > s->ext_hi) s->ext_hi = lo;
    }
    s->c1 = esp_cpu_get_cycle_count();
    s->after = lo;
    return !s->full;
}

static size_t scrub_run(void)
{
    scrub_t s = { .heap = 1, .clear = SCRUB_CLEAR_US * esp_rom_get_cpu_ticks_per_us() };
    s_hold_max = 0;
    s_hold_heap = 0;
    int64_t worked = esp_timer_get_time();
    for (unsigned pass = 1;; pass++) {
        s.cur = 0;
        s.cur_start = 0;
        s.full = false;
        s.cs = 0;
        s.ext_lo = s.ext_hi = 0;
        heap_caps_walk(MALLOC_CAP_8BIT, scrub_block, &s);
        scrub_heap_done(&s);
        /* the zeros into the PSRAM chip (dirty lines only; a used block
         * between the free ones is written back as it is) */
        if (s.ext_hi > s.ext_lo) {
            uintptr_t a = s.ext_lo & ~(uintptr_t)127;
            uintptr_t e = (s.ext_hi + 127) & ~(uintptr_t)127;
            esp_cache_msync((void *)a, e - a, ESP_CACHE_MSYNC_FLAG_DIR_C2M);
        }
        s_passes = pass;
        if (!s.full) break;     /* the walk reached the end of the last heap */
        if (esp_timer_get_time() - worked >= SCRUB_YIELD_US) {
            vTaskDelay(1);
            worked = esp_timer_get_time();
        }
    }
    return s.bytes;
}

static void scrub_finish(void)
{
    s_us = esp_timer_get_time() - s_t_start;
    ESP_LOGI(TAG, "free RAM zeroed: %u KB in %lld ms (%u passes, a heap's lock held at most %lu us, "
             "in the heap at %p)", (unsigned)(s_bytes / 1024), (long long)(s_us / 1000), s_passes,
             (unsigned long)(s_hold_max / esp_rom_get_cpu_ticks_per_us()), (void *)s_hold_heap);
    s_running = false;
    xSemaphoreGive(s_done);
}

static void scrub_task(void *arg)
{
    (void)arg;
    s_bytes = scrub_run();
    scrub_finish();
    vTaskDelete(NULL);
}

void p4_scrub_start(void)
{
    if (!s_done) s_done = xSemaphoreCreateBinaryStatic(&s_done_buf);
    xSemaphoreTake(s_done, 0);
    s_running = true;
    s_t_start = esp_timer_get_time();
    if (xTaskCreatePinnedToCore(scrub_task, "p4_scrub", SCRUB_STACK, NULL, SCRUB_PRIO, NULL, 1) != pdPASS) {
        /* no task: here and now */
        ESP_LOGW(TAG, "no task for the zeroing: on this task");
        s_bytes = scrub_run();
        scrub_finish();
    }
}

int64_t p4_scrub_wait(void)
{
    if (!s_running) return 0;
    int64_t t = esp_timer_get_time();
    xSemaphoreTake(s_done, portMAX_DELAY);
    return esp_timer_get_time() - t;
}

#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
/* The test pattern: 32 bytes from one 32-bit seed, computed where used,
 * so no copy of it lies in the RAM that is scanned */
static uint32_t s_seed;

static inline uint8_t pat(uint32_t i)
{
    uint32_t x = s_seed ^ (0x9E3779B9u * ((i & 31) + 1));
    x ^= x >> 15;
    x *= 0x2C1B3C6Du;
    x ^= x >> 13;
    return (uint8_t)(x | 1);    /* never 0: zeroed RAM never matches */
}

static void fill(uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; i++) p[i] = pat(i);
}

static const struct {
    size_t size;
    int count;
    uint32_t caps;
} PLANT[] = {
    { 1024 * 1024, 3, MALLOC_CAP_SPIRAM },
    { 96 * 1024, 4, MALLOC_CAP_SPIRAM },
    { 3000, 32, MALLOC_CAP_SPIRAM },
    { 200, 32, MALLOC_CAP_SPIRAM },
    { 2048, 4, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT },
    { 200, 16, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT },
};

static void test_plant(void)
{
    s_seed = esp_random() | 1;
    void *held[96];
    int n = 0, want = 0;
    size_t bytes = 0;
    for (size_t k = 0; k < sizeof(PLANT) / sizeof(PLANT[0]); k++) {
        for (int i = 0; i < PLANT[k].count && n < (int)(sizeof(held) / sizeof(held[0])); i++) {
            want++;
            uint8_t *p = heap_caps_malloc(PLANT[k].size, PLANT[k].caps);
            if (!p) continue;
            fill(p, PLANT[k].size);
            held[n++] = p;
            bytes += PLANT[k].size;
        }
    }
    /* written back, so the pattern is in RAM, not only in the cache */
    for (int i = 0; i < n; i++) {
        if (esp_ptr_external_ram(held[i]))
            esp_cache_msync(held[i], 1, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
    }
    for (int i = 0; i < n; i++) heap_caps_free(held[i]);
    ESP_LOGW(TAG, "wipe plant: %d of %d blocks (%u KB) filled with the test pattern and freed", n, want,
             (unsigned)(bytes / 1024));
}

typedef struct {
    intptr_t start[24], end[24];
    int n;
} heaps_t;

static bool heap_cb(walker_heap_into_t hi, walker_block_info_t bi, void *user)
{
    (void)bi;
    heaps_t *h = user;
    if (h->n > 0 && h->start[h->n - 1] == hi.start) return true;
    if (h->n < 24) {
        h->start[h->n] = hi.start;
        h->end[h->n] = hi.end;
        h->n++;
    }
    return true;
}

/* 32-byte runs of the pattern (at any offset). Compared byte by byte with
 * pat(): a copy of the pattern on this task's stack would be found too. */
static size_t count_runs(const uint8_t *a, const uint8_t *b)
{
    size_t hits = 0;
    const uint8_t first = pat(0);
    for (const uint8_t *p = a; p + 32 <= b; p++) {
        if (*p != first) continue;
        uint32_t i = 1;
        while (i < 32 && p[i] == pat(i)) i++;
        if (i == 32) {
            hits++;
            p += 31;
        }
    }
    return hits;
}

static void test_scan(void)
{
    if (!s_seed) {
        ESP_LOGW(TAG, "wipe scan: nothing planted (wipe plant first)");
        return;
    }
    extern int _data_start, _data_end, _bss_start, _bss_end;
    static heaps_t h;
    memset(&h, 0, sizeof(h));
    heap_caps_walk_all(heap_cb, &h);
    size_t ext = 0, in = 0, bytes = 0;
    int64_t t = esp_timer_get_time();
    for (int i = 0; i < h.n; i++) {
        size_t c = count_runs((const uint8_t *)h.start[i], (const uint8_t *)h.end[i]);
        if (esp_ptr_external_ram((void *)h.start[i])) ext += c;
        else in += c;
        bytes += h.end[i] - h.start[i];
    }
    size_t st = count_runs((const uint8_t *)&_data_start, (const uint8_t *)&_data_end) +
                count_runs((const uint8_t *)&_bss_start, (const uint8_t *)&_bss_end);
    ESP_LOGW(TAG, "wipe scan: test pattern found %u times (PSRAM %u, internal heaps %u, static %u) in %d heaps, "
             "%u KB, %lld ms", (unsigned)(ext + in + st), (unsigned)ext, (unsigned)in, (unsigned)st, h.n,
             (unsigned)(bytes / 1024), (long long)((esp_timer_get_time() - t) / 1000));
}

bool p4_scrub_test_line(const char *line)
{
    if (strcmp(line, "wipe plant") == 0) {
        test_plant();
        return true;
    }
    if (strcmp(line, "wipe scan") == 0) {
        test_scan();
        return true;
    }
    return false;
}
#else
bool p4_scrub_test_line(const char *line)
{
    (void)line;
    return false;
}
#endif
