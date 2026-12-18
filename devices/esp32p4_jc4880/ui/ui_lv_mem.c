/**
 * SimpleGo - ui_lv_mem.c
 * LVGL's heap in PSRAM (CONFIG_LV_USE_CUSTOM_MALLOC): objects, styles,
 * snapshots and the QR code image stay out of the internal RAM, which the
 * network stack, TLS and the core's tasks need. LVGL's own allocations
 * are counted for lv_mem_monitor (the test hook's "mem").
 *
 * The functions are only referenced from inside LVGL's library: ui_start
 * calls ui_lv_mem_used(), so the linker takes this file from the app's
 * library.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "lvgl.h"

#if LV_USE_STDLIB_MALLOC == LV_STDLIB_CUSTOM

#include "esp_heap_caps.h"

#define LV_CAPS     (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)

static size_t s_used, s_peak;

static void count(void *p, bool add)
{
    if (!p) return;
    size_t n = heap_caps_get_allocated_size(p);
    /* atomic: lv_malloc / lv_free also run on other tasks than the LVGL one */
    if (add) {
        size_t u = __atomic_add_fetch(&s_used, n, __ATOMIC_RELAXED);
        if (u > s_peak) s_peak = u;
    } else {
        __atomic_sub_fetch(&s_used, n, __ATOMIC_RELAXED);
    }
}

void lv_mem_init(void)
{
}

void lv_mem_deinit(void)
{
}

lv_mem_pool_t lv_mem_add_pool(void *mem, size_t bytes)
{
    LV_UNUSED(mem);
    LV_UNUSED(bytes);
    return NULL;
}

void lv_mem_remove_pool(lv_mem_pool_t pool)
{
    LV_UNUSED(pool);
}

void *lv_malloc_core(size_t size)
{
    void *p = heap_caps_malloc(size, LV_CAPS);
    count(p, true);
    return p;
}

void *lv_realloc_core(void *p, size_t new_size)
{
    /* a realloc to 0 bytes frees the block and returns NULL: its size leaves
     * the count; only a failed realloc leaves the old block standing */
    size_t old = p ? heap_caps_get_allocated_size(p) : 0;
    void *q = heap_caps_realloc(p, new_size, LV_CAPS);
    if (q) {
        size_t nw = heap_caps_get_allocated_size(q);
        size_t u = nw >= old ? __atomic_add_fetch(&s_used, nw - old, __ATOMIC_RELAXED)
                             : __atomic_sub_fetch(&s_used, old - nw, __ATOMIC_RELAXED);
        if (u > s_peak) s_peak = u;
    } else if (new_size == 0) {
        __atomic_sub_fetch(&s_used, old, __ATOMIC_RELAXED);
    }
    return q;
}

void lv_free_core(void *p)
{
    count(p, false);
    heap_caps_free(p);
}

void lv_mem_monitor_core(lv_mem_monitor_t *mon)
{
    multi_heap_info_t info;
    heap_caps_get_info(&info, LV_CAPS);
    mon->total_size = s_used + info.total_free_bytes;
    mon->free_size = info.total_free_bytes;
    mon->free_biggest_size = info.largest_free_block;
    mon->max_used = s_peak;
    mon->free_cnt = info.free_blocks;
    mon->used_cnt = info.allocated_blocks;
    mon->used_pct = mon->total_size ? (uint8_t)(s_used * 100 / mon->total_size) : 0;
    mon->frag_pct = info.total_free_bytes
                    ? (uint8_t)(100 - info.largest_free_block * 100 / info.total_free_bytes) : 0;
}

lv_result_t lv_mem_test_core(void)
{
    return heap_caps_check_integrity(LV_CAPS, false) ? LV_RESULT_OK : LV_RESULT_INVALID;
}

size_t ui_lv_mem_used(void)
{
    return s_used;
}

#else

size_t ui_lv_mem_used(void)
{
    return 0;
}

#endif
