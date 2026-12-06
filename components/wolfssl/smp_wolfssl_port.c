/**
 * SimpleGo - wolfSSL allocator
 *
 * wolfSSL allocates TLS record buffers (up to about 17 KB each) and
 * handshake temporaries. Internal RAM is the scarce resource on the
 * ESP32-S3, so allocations go to PSRAM first and fall back to internal RAM.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include <stddef.h>
#include "sdkconfig.h"
#include "esp_heap_caps.h"
#if CONFIG_SG_MEM_TRACK
#include "sg_mem.h"
#endif

#define SMP_WOLF_CAPS_PSRAM    (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#define SMP_WOLF_CAPS_INTERNAL (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)

#if CONFIG_SG_MEM_TRACK
/* The P4 locks a profile without a restart: wolfSSL's blocks (keys, TLS
 * records) go through the tracked allocator, zeroed when freed */
void *smp_wolfssl_malloc(size_t n)
{
    if (n == 0) return NULL;
    void *p = sg_mem_caps_malloc(n, SMP_WOLF_CAPS_PSRAM);
    return p ? p : sg_mem_caps_malloc(n, SMP_WOLF_CAPS_INTERNAL);
}

void *smp_wolfssl_realloc(void *p, size_t n)
{
    void *q = sg_mem_caps_realloc(p, n, SMP_WOLF_CAPS_PSRAM);
    return q || n == 0 ? q : sg_mem_caps_realloc(p, n, SMP_WOLF_CAPS_INTERNAL);
}

void smp_wolfssl_free(void *p)
{
    sg_mem_free(p);
}
#else
void *smp_wolfssl_malloc(size_t n)
{
    if (n == 0) return NULL;
    return heap_caps_malloc_prefer(n, 2, SMP_WOLF_CAPS_PSRAM, SMP_WOLF_CAPS_INTERNAL);
}

void *smp_wolfssl_realloc(void *p, size_t n)
{
    return heap_caps_realloc_prefer(p, n, 2, SMP_WOLF_CAPS_PSRAM, SMP_WOLF_CAPS_INTERNAL);
}

void smp_wolfssl_free(void *p)
{
    if (p) heap_caps_free(p);
}
#endif
