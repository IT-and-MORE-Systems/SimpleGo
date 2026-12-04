#pragma once
#include <string.h>
#include <stddef.h>
static inline void sodium_memzero(void *p, size_t n) { volatile unsigned char *v = p; while (n--) *v++ = 0; }
static inline int sodium_memcmp(const void *a, const void *b, size_t n) { return memcmp(a, b, n) ? -1 : 0; }
static inline int sodium_is_zero(const unsigned char *p, size_t n) { unsigned char d = 0; for (size_t i = 0; i < n; i++) d |= p[i]; return d == 0; }
#define crypto_sign_SECRETKEYBYTES 64
#define crypto_sign_PUBLICKEYBYTES 32
#define crypto_box_PUBLICKEYBYTES 32
#define crypto_box_SECRETKEYBYTES 32
#define crypto_box_MACBYTES 16
