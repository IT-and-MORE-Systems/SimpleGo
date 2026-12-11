/* Host stub (test_mem_lend) */
#pragma once
#include <stdlib.h>
#include <malloc.h>
#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_8BIT 2
#define MALLOC_CAP_INTERNAL 4
static inline void *heap_caps_aligned_alloc(size_t a, size_t n, unsigned c) { (void)c; return _aligned_malloc(n, a); }
static inline void heap_caps_free(void *p) { _aligned_free(p); }
