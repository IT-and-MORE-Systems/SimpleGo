/**
 * SimpleGo - test_mem_count.c
 * The counting heap of test_mem_count.h (built without that header).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#define HDR 16

static size_t s_now, s_peak;

static void add(size_t n)
{
    s_now += n;
    if (s_now > s_peak) s_peak = s_now;
}

void *tmc_malloc(size_t n)
{
    unsigned char *p = malloc(n + HDR);
    if (!p) return NULL;
    memcpy(p, &n, sizeof(n));
    add(n);
    return p + HDR;
}

void *tmc_calloc(size_t k, size_t n)
{
    if (n && k > (size_t)-1 / n) return NULL;
    void *p = tmc_malloc(k * n);
    if (p) memset(p, 0, k * n);
    return p;
}

void tmc_free(void *q)
{
    if (!q) return;
    unsigned char *p = (unsigned char *)q - HDR;
    size_t n;
    memcpy(&n, p, sizeof(n));
    s_now -= n;
    free(p);
}

void *tmc_realloc(void *q, size_t n)
{
    if (!q) return tmc_malloc(n);
    unsigned char *p = (unsigned char *)q - HDR;
    size_t old;
    memcpy(&old, p, sizeof(old));
    unsigned char *r = realloc(p, n + HDR);
    if (!r) return NULL;
    memcpy(r, &n, sizeof(n));
    s_now -= old;
    add(n);
    return r + HDR;
}

size_t tmc_now(void) { return s_now; }
size_t tmc_peak(void) { return s_peak; }
void tmc_peak_reset(void) { s_peak = s_now; }
