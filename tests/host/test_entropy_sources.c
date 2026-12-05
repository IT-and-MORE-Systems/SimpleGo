/*
 * Host test: every key generator the core uses draws its randomness only
 * from the source the core installs (smp_entropy_fill on the device).
 *
 *  - sntrup761 (PQClean randombytes, components/sntrup761/platform/
 *    randombytes_sodium.c) and libsodium's X25519 key pairs take their
 *    bytes from libsodium's randombytes, which the core replaces with
 *    smp_entropy_fill (smp_entropy_install_sodium). Here a deterministic,
 *    counting implementation is installed instead.
 *  - wolfCrypt's DRBG (X448 of the ratchet, the TLS key shares and TLS
 *    random, which come from the WC_RNG of each connection) is seeded only
 *    through CUSTOM_RAND_GENERATE_SEED, smp_wolfssl_seed. Here a
 *    deterministic, counting seed function stands in for it.
 *
 * Same source bytes give the same keys, other bytes give other keys, and
 * every generator called the source: no key depends on any other random
 * source. Prints one line per case and PASS or FAIL.
 *
 * SPDX-License-Identifier: AGPL-3.0
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "sodium.h"
#include "sntrup761.h"

#include <wolfssl/wolfcrypt/settings.h>
#include <wolfssl/wolfcrypt/random.h>
#include <wolfssl/wolfcrypt/curve448.h>
#include <wolfssl/wolfcrypt/curve25519.h>

static int s_fail;

static void check(const char *name, int ok)
{
    printf("%-62s %s\n", name, ok ? "ok" : "FAILED");
    if (!ok) s_fail++;
}

/* ---- deterministic source: a counter through SHA-512 ---- */

static uint64_t s_ctr;
static uint64_t s_key;
static size_t s_sodium_bytes;
static size_t s_wolf_bytes;

static void det_fill(void *buf, size_t n)
{
    uint8_t *p = buf;
    while (n) {
        uint8_t in[16], h[64];
        memcpy(in, &s_key, 8);
        memcpy(in + 8, &s_ctr, 8);
        s_ctr++;
        crypto_hash_sha512(h, in, sizeof(in));
        size_t k = n < sizeof(h) ? n : sizeof(h);
        memcpy(p, h, k);
        p += k;
        n -= k;
    }
}

static void reset_source(uint64_t key)
{
    s_key = key;
    s_ctr = 0;
    s_sodium_bytes = 0;
    s_wolf_bytes = 0;
}

static const char *det_name(void) { return "test_det"; }
static uint32_t det_random(void)
{
    uint32_t v;
    det_fill(&v, sizeof(v));
    s_sodium_bytes += sizeof(v);
    return v;
}
static void det_buf(void *buf, size_t n)
{
    det_fill(buf, n);
    s_sodium_bytes += n;
}
static randombytes_implementation s_det = {
    .implementation_name = det_name,
    .random = det_random,
    .stir = NULL,
    .uniform = NULL,
    .buf = det_buf,
    .close = NULL,
};

/* wolfSSL's seed source (user_settings.h: CUSTOM_RAND_GENERATE_SEED) */
int smp_wolfssl_seed(unsigned char *out, unsigned int sz)
{
    det_fill(out, sz);
    s_wolf_bytes += sz;
    return 0;
}
void *smp_wolfssl_malloc(size_t n) { return malloc(n); }
void *smp_wolfssl_realloc(void *p, size_t n) { return realloc(p, n); }
void smp_wolfssl_free(void *p) { free(p); }

/* ---- generators ---- */

static uint8_t pk_a[SNTRUP761_PUBLICKEYBYTES], sk_a[SNTRUP761_SECRETKEYBYTES];
static uint8_t pk_b[SNTRUP761_PUBLICKEYBYTES], sk_b[SNTRUP761_SECRETKEYBYTES];

static void sntrup_case(void)
{
    reset_source(1);
    sntrup761_keypair(pk_a, sk_a);
    size_t used = s_sodium_bytes;
    reset_source(1);
    sntrup761_keypair(pk_b, sk_b);
    check("sntrup761 key pair draws from libsodium randombytes", used > 0);
    check("sntrup761 key pair: same source bytes, same key",
          memcmp(pk_a, pk_b, sizeof(pk_a)) == 0 && memcmp(sk_a, sk_b, sizeof(sk_a)) == 0);
    reset_source(2);
    sntrup761_keypair(pk_b, sk_b);
    check("sntrup761 key pair: other source bytes, other key", memcmp(pk_a, pk_b, sizeof(pk_a)) != 0);

    uint8_t ct_a[SNTRUP761_CIPHERTEXTBYTES], ss_a[SNTRUP761_BYTES];
    uint8_t ct_b[SNTRUP761_CIPHERTEXTBYTES], ss_b[SNTRUP761_BYTES];
    reset_source(3);
    sntrup761_enc(ct_a, ss_a, pk_a);
    used = s_sodium_bytes;
    reset_source(3);
    sntrup761_enc(ct_b, ss_b, pk_a);
    check("sntrup761 encapsulation draws from libsodium randombytes", used > 0);
    check("sntrup761 encapsulation: same source bytes, same ciphertext",
          memcmp(ct_a, ct_b, sizeof(ct_a)) == 0 && memcmp(ss_a, ss_b, sizeof(ss_a)) == 0);
    uint8_t ss_d[SNTRUP761_BYTES];
    sntrup761_dec(ss_d, ct_a, sk_a);
    check("sntrup761 round trip", memcmp(ss_a, ss_d, sizeof(ss_d)) == 0);
}

static void x25519_sodium_case(void)
{
    uint8_t pa[32], sa[32], pb[32], sb[32];
    reset_source(4);
    crypto_box_keypair(pa, sa);
    size_t used = s_sodium_bytes;
    reset_source(4);
    crypto_box_keypair(pb, sb);
    check("libsodium X25519 key pair draws from randombytes", used > 0);
    check("libsodium X25519 key pair: same source bytes, same key",
          memcmp(pa, pb, 32) == 0 && memcmp(sa, sb, 32) == 0);
}

static int wolf_keys(uint64_t seed, uint8_t x448[56], uint8_t x25519[32], uint8_t block[32])
{
    WC_RNG rng;
    curve448_key k448;
    curve25519_key k25519;
    word32 l448 = 56, l25519 = 32;
    int ret = 0;
    reset_source(seed);
    if (wc_InitRng(&rng) != 0) return -1;
    ret |= wc_curve448_init(&k448);
    ret |= wc_curve448_make_key(&rng, CURVE448_KEY_SIZE, &k448);
    ret |= wc_curve448_export_public(&k448, x448, &l448);
    ret |= wc_curve25519_init(&k25519);
    ret |= wc_curve25519_make_key(&rng, CURVE25519_KEYSIZE, &k25519);
    ret |= wc_curve25519_export_public(&k25519, x25519, &l25519);
    ret |= wc_RNG_GenerateBlock(&rng, block, 32);      /* as the TLS random */
    wc_curve448_free(&k448);
    wc_curve25519_free(&k25519);
    wc_FreeRng(&rng);
    return ret;
}

static void wolf_case(void)
{
    uint8_t a448[56], a255[32], ablk[32], b448[56], b255[32], bblk[32];
    int ra = wolf_keys(5, a448, a255, ablk);
    size_t used = s_wolf_bytes;
    int rb = wolf_keys(5, b448, b255, bblk);
    check("wolfCrypt DRBG seeded only through smp_wolfssl_seed", ra == 0 && rb == 0 && used > 0);
    check("wolfCrypt X448, X25519, random block: same seed, same output",
          memcmp(a448, b448, 56) == 0 && memcmp(a255, b255, 32) == 0 && memcmp(ablk, bblk, 32) == 0);
    wolf_keys(6, b448, b255, bblk);
    check("wolfCrypt: other seed, other output",
          memcmp(a448, b448, 56) != 0 && memcmp(a255, b255, 32) != 0 && memcmp(ablk, bblk, 32) != 0);
}

int main(void)
{
    if (randombytes_set_implementation(&s_det) != 0 || sodium_init() < 0) {
        printf("libsodium init failed\nFAIL\n");
        return 1;
    }
    sntrup_case();
    x25519_sodium_case();
    wolf_case();
    printf("%s\n", s_fail ? "FAIL" : "PASS");
    return s_fail ? 1 : 0;
}
