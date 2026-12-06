/**
 * SimpleGo - sg_mem_state.c
 * The static state of the core's archives back to what the program loaded
 * (sg_mem.h, linker.lf).
 *
 * The linker places each archive's .data and .bss in a range of its own.
 * A constructor keeps a copy of the .data ranges as loaded (initial
 * values, no secrets); sg_mem_state_reset() writes them back and zeroes
 * the .bss ranges, so the next start finds the state of a fresh boot.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "sg_mem.h"

#include <string.h>

#include "sdkconfig.h"
#include "esp_heap_caps.h"
#include "esp_log.h"

#if CONFIG_SG_MEM_TRACK

static const char *TAG = "SG_MEM";

#define RANGE(n)                                                          \
    extern uint8_t _sg_state_##n##_data_start[], _sg_state_##n##_data_end[], \
        _sg_state_##n##_bss_start[], _sg_state_##n##_bss_end[];
RANGE(core)
RANGE(pq)
RANGE(wolf)
RANGE(zstd)

typedef struct {
    const char *name;
    uint8_t *data, *data_end, *bss, *bss_end;
    uint8_t *copy;      /* .data as loaded */
} range_t;

#define ENTRY(n) { #n, _sg_state_##n##_data_start, _sg_state_##n##_data_end, \
                   _sg_state_##n##_bss_start, _sg_state_##n##_bss_end, NULL }
static range_t s_ranges[] = { ENTRY(core), ENTRY(pq), ENTRY(wolf), ENTRY(zstd) };
#define N_RANGES (sizeof(s_ranges) / sizeof(s_ranges[0]))

/* After the free RAM was cleared (p4_main.c, constructor 102), before any
 * code of the core ran */
__attribute__((constructor(110)))
static void state_snapshot(void)
{
    for (size_t i = 0; i < N_RANGES; i++) {
        range_t *r = &s_ranges[i];
        size_t n = r->data_end - r->data;
        if (!n) continue;
        r->copy = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!r->copy) r->copy = heap_caps_malloc(n, MALLOC_CAP_8BIT);
        if (r->copy) memcpy(r->copy, r->data, n);
    }
}

size_t sg_mem_state_reset(void)
{
    size_t total = 0;
    for (size_t i = 0; i < N_RANGES; i++) {
        range_t *r = &s_ranges[i];
        size_t nd = r->data_end - r->data, nb = r->bss_end - r->bss;
        if (nd) {
            if (r->copy) {
                memcpy(r->data, r->copy, nd);
            } else {
                /* no copy (no memory at boot): never start on half-reset
                 * state */
                ESP_LOGE(TAG, "%s: no copy of the initial data", r->name);  // log-ok: a fixed range name (core, pq, wolf, zstd)
                abort();
            }
        }
        memset(r->bss, 0, nb);
        total += nd + nb;
    }
    __asm__ __volatile__("" : : : "memory");
    return total;
}

#else

size_t sg_mem_state_reset(void)
{
    return 0;
}

#endif
