/**
 * SimpleGo - wolfSSL configuration (user_settings.h)
 *
 * wolfSSL provides three things in SimpleGo:
 *  - X448 (Curve448) for the E2E double ratchet (components/simplego_core/crypto/smp_x448.c),
 *  - AES-256-GCM for the core's crypto interface (components/simplego_core/crypto/sg_crypto.c),
 *  - the TLS 1.3 client for every SMP relay connection
 *    (components/simplego_core/net/smp_tls.c), with Ed25519 and Ed448 certificate chains.
 *
 * SMP relays (simplexmq, Transport.hs defaultSupportedParams) offer exactly
 * TLS 1.3 with TLS13-CHACHA20-POLY1305-SHA256, key exchange X448 or X25519
 * and certificate signatures Ed448 or Ed25519. Everything else is off.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#ifndef SIMPLEGO_WOLFSSL_USER_SETTINGS_H
#define SIMPLEGO_WOLFSSL_USER_SETTINGS_H

#include <stddef.h>

/* ---- Platform ---------------------------------------------------------- */
/* Each TLS connection has its own WOLFSSL_CTX and RNG; the X448 code guards
 * its global RNG with its own mutex. No session cache, no shared state. */
#define SINGLE_THREADED
#define NO_FILESYSTEM
#define NO_WRITEV
#define WOLFSSL_USER_IO          /* socket I/O callbacks in smp_tls.c */
#define WOLFSSL_NO_SOCK
#define NO_ERROR_STRINGS
#define WOLFSSL_SMALL_STACK
#define WOLFSSL_SP_MATH_ALL
#define WOLFSSL_SP_SMALL
#define SP_WORD_SIZE 32
#define TFM_TIMING_RESISTANT
#define ECC_TIMING_RESISTANT

/* Allocations go to PSRAM when possible (internal RAM is scarce), see
 * smp_wolfssl_port.c. */
extern void *smp_wolfssl_malloc(size_t n);
extern void *smp_wolfssl_realloc(void *p, size_t n);
extern void smp_wolfssl_free(void *p);
#define XMALLOC_OVERRIDE
#define XMALLOC(s, h, t)     ((void)(h), (void)(t), smp_wolfssl_malloc((s)))
#define XREALLOC(p, n, h, t) ((void)(h), (void)(t), smp_wolfssl_realloc((p), (n)))
#define XFREE(p, h, t)       do { (void)(h); (void)(t); smp_wolfssl_free((p)); } while (0)

/* Prevent symbol collisions with mbedTLS */
#define NO_OLD_WC_NAMES
#define NO_OLD_SSL_NAMES
#define NO_OLD_RNGNAME
#define NO_OLD_SHA_NAMES

/* ---- Random ------------------------------------------------------------ */
#define HAVE_HASHDRBG
/* Seed only from an active entropy source (components/simplego_core/crypto/smp_entropy.c), not
 * from esp_random() before Wi-Fi starts. */
extern int smp_wolfssl_seed(unsigned char *output, unsigned int sz);
#define CUSTOM_RAND_GENERATE_SEED smp_wolfssl_seed

/* ---- TLS: 1.3 client only ---------------------------------------------- */
#define WOLFSSL_TLS13
#define WOLFSSL_NO_TLS12
#define NO_OLD_TLS
#define NO_WOLFSSL_SERVER
#define HAVE_TLS_EXTENSIONS
#define HAVE_SUPPORTED_CURVES
#define HAVE_ALPN
#define HAVE_SNI
#define HAVE_HKDF
#define NO_SESSION_CACHE
#define WOLFSSL_HAVE_TLS_UNIQUE   /* SMP sessionId = client Finished */
#define WOLFSSL_ALWAYS_VERIFY_CB  /* the callback sees every certificate */

/* ---- Algorithms -------------------------------------------------------- */
#define HAVE_CHACHA
#define HAVE_POLY1305
#define HAVE_ONE_TIME_AUTH
/* AES-256-GCM for the protocol core (components/simplego_core/crypto/sg_crypto.c: the double
 * ratchet, the chat history). Not offered in TLS: the cipher list in
 * smp_tls.c names only ChaCha20-Poly1305. GCM needs only the encryption
 * direction of AES (no inverse tables), and the small S-box tables keep the
 * image size: the T-Deck's Wi-Fi supplicant links Mbed TLS AES anyway. */
#define HAVE_AESGCM
#define HAVE_AESGCM_DECRYPT       /* GCM decryption without AES decryption */
#define NO_AES_DECRYPT
#define WOLFSSL_AES_SMALL_TABLES
#define NO_AES_128
#define NO_AES_192
#define NO_AES_CBC
#define WOLFSSL_SHA384
#define WOLFSSL_SHA512
#define WOLFSSL_SHA3              /* SHAKE256 for Ed448 */
#define WOLFSSL_SHAKE256

#if defined(ESP_PLATFORM) && defined(__has_include)
#if __has_include("sdkconfig.h")
#include "sdkconfig.h"
#endif
#endif

#define HAVE_CURVE448             /* X448: E2E ratchet, TLS key share */
#define HAVE_ED448                /* relay certificates (simplex.im) */
/* Phone 18: the P4 (16 MB flash, the code runs from PSRAM) takes the
 * table-driven Curve448 and Ed448: a TLS connection to an Ed448 server
 * and the XFTP hello's Ed448 signature cost seconds with the small code.
 * The T-Deck keeps the small code (its app slot). */
#if !defined(CONFIG_IDF_TARGET_ESP32P4)
#define CURVE448_SMALL
#define ED448_SMALL
#endif
#define HAVE_CURVE25519           /* TLS key share */
#define CURVE25519_SMALL
#define HAVE_ED25519              /* relay certificates */
#define ED25519_SMALL

#define NO_RSA
#define NO_DSA
#define NO_DH
#define NO_PSK
#define NO_MD4
#define NO_MD5
#define NO_RC4
#define NO_DES3
#define NO_PWDBASED               /* no password-based keys (PKCS #5, #12) */

#endif /* SIMPLEGO_WOLFSSL_USER_SETTINGS_H */
