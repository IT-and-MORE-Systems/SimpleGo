/*
 * randombytes.h - PQClean-compatible random bytes interface
 *
 * Implemented in randombytes_sodium.c: libsodium's randombytes_buf(),
 * which the SimpleGo core routes to its entropy pool (smp_entropy.h).
 *
 * Public Domain (PQClean compatibility layer)
 */

#ifndef PQCLEAN_RANDOMBYTES_H
#define PQCLEAN_RANDOMBYTES_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define randombytes PQCLEAN_randombytes

int randombytes(uint8_t *output, size_t n);

#ifdef __cplusplus
}
#endif

#endif /* PQCLEAN_RANDOMBYTES_H */
