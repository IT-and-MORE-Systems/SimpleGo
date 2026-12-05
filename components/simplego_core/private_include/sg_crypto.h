/**
 * SimpleGo - sg_crypto.h
 * The symmetric primitives of the protocol core, behind one small interface.
 *
 * The core calls only these functions for hashing, key derivation and
 * AES-GCM. They are implemented with libsodium (SHA-2, HMAC, HKDF) and
 * wolfCrypt (AES-256-GCM), which come with SimpleGo and do not change with
 * the ESP-IDF version. ESP-IDF 6 moved Mbed TLS to version 4, where the
 * legacy mbedtls_sha256, mbedtls_gcm and mbedtls_hkdf calls are gone; the
 * core no longer uses them.
 *
 * Every function returns 0 on success and -1 on failure (bad arguments,
 * library error, or, for the decryption, a tag that does not match). On
 * failure the output buffers hold no partial result that callers may use:
 * a failed decryption wipes its plaintext output.
 *
 * Proven against known answers and against Mbed TLS in
 * tests/host/test_sg_crypto.c.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SG_CRYPTO_H
#define SG_CRYPTO_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SG_SHA256_LEN    32
#define SG_SHA512_LEN    64
#define SG_AES256_KEY_LEN 32
#define SG_GCM_TAG_LEN   16

/** SHA-256 of in[0..len). */
int sg_sha256(const uint8_t *in, size_t len, uint8_t out[SG_SHA256_LEN]);

/** SHA-512 of in[0..len). */
int sg_sha512(const uint8_t *in, size_t len, uint8_t out[SG_SHA512_LEN]);

/** HKDF (RFC 5869) with HMAC-SHA-256. salt may be NULL with salt_len 0
 *  (a salt of zeros), info may be NULL with info_len 0. out_len at most
 *  255 * 32. */
int sg_hkdf_sha256(const uint8_t *salt, size_t salt_len,
                   const uint8_t *ikm, size_t ikm_len,
                   const uint8_t *info, size_t info_len,
                   uint8_t *out, size_t out_len);

/** HKDF (RFC 5869) with HMAC-SHA-512, as sg_hkdf_sha256. out_len at most
 *  255 * 64. */
int sg_hkdf_sha512(const uint8_t *salt, size_t salt_len,
                   const uint8_t *ikm, size_t ikm_len,
                   const uint8_t *info, size_t info_len,
                   uint8_t *out, size_t out_len);

/** AES-256-GCM encryption with a 16-byte tag. iv_len may be any length
 *  above 0 (SimpleX uses 16-byte IVs, the history 12). ct may equal pt. */
int sg_aes256gcm_encrypt(const uint8_t key[SG_AES256_KEY_LEN],
                         const uint8_t *iv, size_t iv_len,
                         const uint8_t *aad, size_t aad_len,
                         const uint8_t *pt, size_t len,
                         uint8_t *ct, uint8_t tag[SG_GCM_TAG_LEN]);

/** AES-256-GCM decryption. Returns 0 only if the tag matches; otherwise
 *  -1 and pt[0..len) is zeroed. pt may equal ct. */
int sg_aes256gcm_decrypt(const uint8_t key[SG_AES256_KEY_LEN],
                         const uint8_t *iv, size_t iv_len,
                         const uint8_t *aad, size_t aad_len,
                         const uint8_t *ct, size_t len,
                         const uint8_t tag[SG_GCM_TAG_LEN], uint8_t *pt);

/** Wipe memory in a way the compiler does not remove. */
void sg_memzero(void *p, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* SG_CRYPTO_H */
