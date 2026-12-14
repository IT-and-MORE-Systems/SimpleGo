/**
 * sg_tor_hw.c - the ESP32-P4's crypto engines for the Tor side (#097, LAB ONLY)
 *
 * SHA-1 and SHA-256 on the SHA engine and RSA signature checks on the big
 * number accelerator, through ESP-IDF's PSA crypto API (its ESP drivers use
 * the engines; ESP-IDF initialises PSA at start-up). Called by the Rust side
 * (tor-llcrypto lab_hw, installed by rust/board_smp.rs). An error is reported
 * as such; the Rust side then uses its software implementation.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include <stddef.h>
#include <stdint.h>
#include "psa/crypto.h"

/* alg 1: SHA-1 (out 20 bytes), 256: SHA-256 (out 32 bytes). 0 or < 0. */
int sgtor_hw_sha(uint32_t alg, const uint8_t *const *parts, const size_t *lens, size_t n, uint8_t *out,
                 size_t out_len)
{
    psa_algorithm_t a = alg == 1 ? PSA_ALG_SHA_1 : alg == 256 ? PSA_ALG_SHA_256 : PSA_ALG_NONE;
    if (a == PSA_ALG_NONE || out_len != PSA_HASH_LENGTH(a)) return -1;
    psa_hash_operation_t op = PSA_HASH_OPERATION_INIT;
    if (psa_hash_setup(&op, a) != PSA_SUCCESS) return -2;
    for (size_t i = 0; i < n; i++) {
        if (lens[i] && psa_hash_update(&op, parts[i], lens[i]) != PSA_SUCCESS) {
            psa_hash_abort(&op);
            return -3;
        }
    }
    size_t olen = 0;
    if (psa_hash_finish(&op, out, out_len, &olen) != PSA_SUCCESS || olen != out_len) {
        psa_hash_abort(&op);
        return -4;
    }
    return 0;
}

/* RSA PKCS#1 v1.5 without a DigestInfo prefix (Tor's form), key as PKCS#1
 * RSAPublicKey DER. 1 valid, 0 invalid, < 0 not checked. */
int sgtor_hw_rsa_verify_raw(const uint8_t *key, size_t key_len, const uint8_t *hashed, size_t hashed_len,
                            const uint8_t *sig, size_t sig_len)
{
    psa_key_attributes_t at = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&at, PSA_KEY_TYPE_RSA_PUBLIC_KEY);
    psa_set_key_usage_flags(&at, PSA_KEY_USAGE_VERIFY_HASH);
    psa_set_key_algorithm(&at, PSA_ALG_RSA_PKCS1V15_SIGN_RAW);
    psa_key_id_t id = 0;
    if (psa_import_key(&at, key, key_len, &id) != PSA_SUCCESS) return -1;
    psa_status_t st = psa_verify_hash(id, PSA_ALG_RSA_PKCS1V15_SIGN_RAW, hashed, hashed_len, sig, sig_len);
    psa_destroy_key(id);
    if (st == PSA_SUCCESS) return 1;
    if (st == PSA_ERROR_INVALID_SIGNATURE) return 0;
    return -2;
}
