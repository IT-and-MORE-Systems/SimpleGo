/**
 * SimpleGo - smp_utils.h
 * URL and Base64 encoding/decoding utilities interface
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#ifndef SMP_UTILS_H
#define SMP_UTILS_H

#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include "esp_heap_caps.h"

/* Buffers of a few KB and more (message blocks, decrypted envelopes): PSRAM
 * first, internal RAM only when there is no PSRAM left. Plain malloc puts
 * everything below the board's SPIRAM_MALLOC_ALWAYSINTERNAL (16 KB on the
 * P4) into internal RAM, which is short. free() releases either. Not for
 * buffers used while the flash cache is off. */
static inline void *smp_big_alloc(size_t n)
{
    void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : malloc(n);
}

extern const char base64url_chars[];

// Base64URL encoding (no padding)
int base64url_encode(const uint8_t *input, int input_len, char *output, int output_max);

// Base64URL decoding (handles padding)
int base64url_decode(const char *input, uint8_t *output, int output_max);

// Base64 decoding with padding support (for DH keys from invitations)
int base64_decode_with_padding(const char *input, uint8_t *output, int output_max);

// URL encoding
int url_encode(const char *input, char *output, int output_max);

// URL decoding (in-place, single pass)
void url_decode_inplace(char *str);

#endif // SMP_UTILS_H
