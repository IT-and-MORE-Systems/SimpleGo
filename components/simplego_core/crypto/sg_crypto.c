/**
 * SimpleGo - sg_crypto.c
 * The core's symmetric primitives: libsodium for SHA-2, HMAC and HKDF,
 * wolfCrypt for AES-256-GCM (see sg_crypto.h).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "sg_crypto.h"

#include "sodium.h"
#include <wolfssl/wolfcrypt/settings.h>
#include <wolfssl/wolfcrypt/aes.h>

int sg_sha256(const uint8_t *in, size_t len, uint8_t out[SG_SHA256_LEN])
{
    if (!out || (!in && len)) return -1;
    return crypto_hash_sha256(out, in, len) == 0 ? 0 : -1;
}

int sg_sha512(const uint8_t *in, size_t len, uint8_t out[SG_SHA512_LEN])
{
    if (!out || (!in && len)) return -1;
    return crypto_hash_sha512(out, in, len) == 0 ? 0 : -1;
}

int sg_hkdf_sha256(const uint8_t *salt, size_t salt_len,
                   const uint8_t *ikm, size_t ikm_len,
                   const uint8_t *info, size_t info_len,
                   uint8_t *out, size_t out_len)
{
    uint8_t prk[crypto_kdf_hkdf_sha256_KEYBYTES];
    int rc = -1;

    if (!out || (!ikm && ikm_len) || (!salt && salt_len) || (!info && info_len) ||
        out_len == 0 || out_len > crypto_kdf_hkdf_sha256_BYTES_MAX) return -1;
    if (crypto_kdf_hkdf_sha256_extract(prk, salt, salt_len, ikm, ikm_len) == 0 &&
        crypto_kdf_hkdf_sha256_expand(out, out_len, (const char *)info, info_len, prk) == 0)
        rc = 0;
    sodium_memzero(prk, sizeof(prk));
    if (rc != 0) sodium_memzero(out, out_len);
    return rc;
}

int sg_hkdf_sha512(const uint8_t *salt, size_t salt_len,
                   const uint8_t *ikm, size_t ikm_len,
                   const uint8_t *info, size_t info_len,
                   uint8_t *out, size_t out_len)
{
    uint8_t prk[crypto_kdf_hkdf_sha512_KEYBYTES];
    int rc = -1;

    if (!out || (!ikm && ikm_len) || (!salt && salt_len) || (!info && info_len) ||
        out_len == 0 || out_len > crypto_kdf_hkdf_sha512_BYTES_MAX) return -1;
    if (crypto_kdf_hkdf_sha512_extract(prk, salt, salt_len, ikm, ikm_len) == 0 &&
        crypto_kdf_hkdf_sha512_expand(out, out_len, (const char *)info, info_len, prk) == 0)
        rc = 0;
    sodium_memzero(prk, sizeof(prk));
    if (rc != 0) sodium_memzero(out, out_len);
    return rc;
}

/* wolfCrypt takes word32 lengths */
static int gcm_args_ok(const uint8_t *key, const uint8_t *iv, size_t iv_len,
                       const uint8_t *aad, size_t aad_len,
                       const uint8_t *in, const uint8_t *out, size_t len,
                       const uint8_t *tag)
{
    return key && iv && iv_len > 0 && tag && (aad || !aad_len) &&
           ((in && out) || !len) &&
           iv_len <= 0xFFFFFFFFu && aad_len <= 0xFFFFFFFFu && len <= 0xFFFFFFFFu;
}

int sg_aes256gcm_encrypt(const uint8_t key[SG_AES256_KEY_LEN],
                         const uint8_t *iv, size_t iv_len,
                         const uint8_t *aad, size_t aad_len,
                         const uint8_t *pt, size_t len,
                         uint8_t *ct, uint8_t tag[SG_GCM_TAG_LEN])
{
    Aes aes;
    int rc = -1;

    if (!gcm_args_ok(key, iv, iv_len, aad, aad_len, pt, ct, len, tag)) return -1;
    if (wc_AesInit(&aes, NULL, INVALID_DEVID) != 0) return -1;
    if (wc_AesGcmSetKey(&aes, key, SG_AES256_KEY_LEN) == 0 &&
        wc_AesGcmEncrypt(&aes, ct, pt, (word32)len, iv, (word32)iv_len,
                         tag, SG_GCM_TAG_LEN, aad, (word32)aad_len) == 0)
        rc = 0;
    wc_AesFree(&aes);
    sodium_memzero(&aes, sizeof(aes));
    if (rc != 0) {
        if (len) sodium_memzero(ct, len);
        sodium_memzero(tag, SG_GCM_TAG_LEN);
    }
    return rc;
}

int sg_aes256gcm_decrypt(const uint8_t key[SG_AES256_KEY_LEN],
                         const uint8_t *iv, size_t iv_len,
                         const uint8_t *aad, size_t aad_len,
                         const uint8_t *ct, size_t len,
                         const uint8_t tag[SG_GCM_TAG_LEN], uint8_t *pt)
{
    Aes aes;
    int rc = -1;

    if (!gcm_args_ok(key, iv, iv_len, aad, aad_len, ct, pt, len, tag)) return -1;
    if (wc_AesInit(&aes, NULL, INVALID_DEVID) != 0) {
        if (len) sodium_memzero(pt, len);
        return -1;
    }
    if (wc_AesGcmSetKey(&aes, key, SG_AES256_KEY_LEN) == 0 &&
        wc_AesGcmDecrypt(&aes, pt, ct, (word32)len, iv, (word32)iv_len,
                         tag, SG_GCM_TAG_LEN, aad, (word32)aad_len) == 0)
        rc = 0;
    wc_AesFree(&aes);
    sodium_memzero(&aes, sizeof(aes));
    if (rc != 0 && len) sodium_memzero(pt, len);
    return rc;
}

void sg_memzero(void *p, size_t len)
{
    if (p && len) sodium_memzero(p, len);
}
