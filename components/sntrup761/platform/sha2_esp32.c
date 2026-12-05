/*
 * sha2_esp32.c - SHA-512 for PQClean through libsodium
 *
 * libsodium, not the Mbed TLS legacy API: ESP-IDF 6 (Mbed TLS 4) removed
 * mbedtls_sha512(). On ESP-IDF the libsodium component still uses the SHA
 * hardware (CONFIG_LIBSODIUM_USE_MBEDTLS_SHA, PSA on Mbed TLS 4).
 *
 * Public Domain (PQClean compatibility layer)
 */

#include "sha2.h"
#include "sodium.h"

void sha512(uint8_t *out, const uint8_t *in, size_t inlen) {
    crypto_hash_sha512(out, in, (unsigned long long)inlen);
}
