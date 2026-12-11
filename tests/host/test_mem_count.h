/**
 * SimpleGo - test_mem_count.h
 * Host tests: every heap call of the sources built with this header
 * (gcc -include) is counted, so a test can read the peak of a step.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef TEST_MEM_COUNT_H
#define TEST_MEM_COUNT_H

#include <stddef.h>
#include <stdlib.h>

void *tmc_malloc(size_t n);
void *tmc_calloc(size_t k, size_t n);
void *tmc_realloc(void *p, size_t n);
void tmc_free(void *p);
/* bytes in use now, the most since the last reset */
size_t tmc_now(void);
size_t tmc_peak(void);
void tmc_peak_reset(void);

#define malloc(n) tmc_malloc(n)
#define calloc(k, n) tmc_calloc(k, n)
#define realloc(p, n) tmc_realloc(p, n)
#define free(p) tmc_free(p)

#endif
