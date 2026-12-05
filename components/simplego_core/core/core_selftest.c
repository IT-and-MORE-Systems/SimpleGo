/**
 * SimpleGo - core_selftest.c
 * Self-tests of the core that need no network, no storage and no screen:
 * the crypto the core uses against known answers (FIPS 180-2, RFC 5869,
 * the GCM paper, RFC 7748, RFC 8032), a post-quantum KEM round trip and
 * link detection in a chat message. The same vectors run on the host in
 * tests/host (test_sg_crypto, test_short_link). Used by devices without a
 * UI (the ESP32-P4 bring-up app) and by anyone porting the core.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "simplego_core.h"

#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "sodium.h"

#include "sg_crypto.h"
#include "smp_x448.h"
#include "sntrup761.h"

static const char *TAG = "SG_TEST";

static int s_fail;

static void check(bool ok, const char *what)
{
    if (ok) {
        ESP_LOGI(TAG, "PASS  %s", what);
    } else {
        ESP_LOGE(TAG, "FAIL  %s", what);
        s_fail++;
    }
}

static size_t unhex(const char *s, uint8_t *out)
{
    size_t n = 0;
    while (s[0] && s[1]) {
        unsigned v;
        sscanf(s, "%2x", &v);
        out[n++] = (uint8_t)v;
        s += 2;
    }
    return n;
}

static bool eq_hex(const uint8_t *b, size_t n, const char *hex)
{
    uint8_t want[128];
    if (strlen(hex) != 2 * n || n > sizeof(want)) return false;
    unhex(hex, want);
    return memcmp(b, want, n) == 0;
}

static void test_hashes(void)
{
    uint8_t out[96];
    sg_sha256((const uint8_t *)"abc", 3, out);
    check(eq_hex(out, 32, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"),
          "SHA-256 abc (FIPS 180-2)");
    sg_sha512((const uint8_t *)"abc", 3, out);
    check(eq_hex(out, 64, "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
                          "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f"),
          "SHA-512 abc (FIPS 180-2)");

    uint8_t salt[16], ikm[32], info[16];
    size_t sl, il, nl;
    il = unhex("0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b", ikm);
    sl = unhex("000102030405060708090a0b0c", salt);
    nl = unhex("f0f1f2f3f4f5f6f7f8f9", info);
    check(sg_hkdf_sha256(salt, sl, ikm, il, info, nl, out, 42) == 0 &&
          eq_hex(out, 42, "3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf"
                          "34007208d5b887185865"), "HKDF-SHA256 (RFC 5869 case 1)");

    memset(ikm, 0, 32);
    check(sg_hkdf_sha512(NULL, 0, ikm, 32, (const uint8_t *)"SimpleXRootRatchet", 18, out, 96) == 0 &&
          eq_hex(out, 96, "16d824385eceadffb667e7fc0048cec98ecd2ee6c385e28b4374a18c405400bf"
                          "5f57b8e7203c333802064902170ab3ea98cff3af1294208bd328d6df032647b2"
                          "2973414b1cf5773fa3bcb5a29650d01182a69f348b225616ca82719acf2a18f0"),
          "HKDF-SHA512 (root ratchet info, OpenSSL)");
}

static void test_gcm(void)
{
    uint8_t key[32], iv[16], aad[32], pt[64], ct[64], tag[16], back[64];
    size_t ivn, pn, an;

    /* McGrew and Viega, test case 15: 12-byte IV, no AAD */
    unhex("feffe9928665731c6d6a8f9467308308feffe9928665731c6d6a8f9467308308", key);
    ivn = unhex("cafebabefacedbaddecaf888", iv);
    pn = unhex("d9313225f88406e5a55909c5aff5269a86a7a9531534f7da2e4c303d8a318a72"
               "1c3c0c95956809532fcf0e2449a6b525b16aedf5aa0de657ba637b391aafd255", pt);
    check(sg_aes256gcm_encrypt(key, iv, ivn, NULL, 0, pt, pn, ct, tag) == 0 &&
          eq_hex(ct, pn, "522dc1f099567d07f47f37a32a84427d643a8cdcbfe5c0c97598a2bd2555d1aa"
                         "8cb08e48590dbb3da7b08b1056828838c5f61e6393ba7a0abcc9f662898015ad") &&
          eq_hex(tag, 16, "b094dac5d93471bdec1a502270e3cc6c"), "AES-256-GCM (GCM paper case 15)");
    check(sg_aes256gcm_decrypt(key, iv, ivn, NULL, 0, ct, pn, tag, back) == 0 &&
          memcmp(back, pt, pn) == 0, "AES-256-GCM decrypts");
    tag[0] ^= 1;
    check(sg_aes256gcm_decrypt(key, iv, ivn, NULL, 0, ct, pn, tag, back) != 0 &&
          sodium_is_zero(back, pn), "AES-256-GCM refuses a changed tag, output wiped");

    /* 16-byte IV with AAD (the core's message header form), OpenSSL */
    for (int i = 0; i < 32; i++) key[i] = (uint8_t)i;
    for (int i = 0; i < 16; i++) iv[i] = (uint8_t)(0x40 + i);
    an = strlen("simplego-aad-0123456789");
    memcpy(aad, "simplego-aad-0123456789", an);
    uint8_t pt77[77], ct77[77];
    for (int i = 0; i < 77; i++) pt77[i] = (uint8_t)((i * 7 + 3) & 0xff);
    check(sg_aes256gcm_encrypt(key, iv, 16, aad, an, pt77, 77, ct77, tag) == 0 &&
          eq_hex(ct77, 77, "368807c383797a3fa2492aa5c93283ce0930965ed0c8a5590beb606a369dd00a"
                           "1bbccf104c819c16bb8c54757cd7131e2c5479175d5fea6a81bc451f39ce0b36"
                           "0b00a83a530dcd72bed43bbc36") &&
          eq_hex(tag, 16, "031af21745f931e115bbcb7b1c233b8e"), "AES-256-GCM 16-byte IV with AAD");
}

static void test_x448(void)
{
    /* RFC 7748, section 6.2 */
    uint8_t a_priv[56], a_pub[56], b_priv[56], b_pub[56], s1[56], s2[56];
    unhex("9a8f4925d1519f5775cf46b04b5800d4ee9ee8bae8bc5565d498c28dd9c9baf5"
          "74a9419744897391006382a6f127ab1d9ac2d8c0a598726b", a_priv);
    unhex("9b08f7cc31b7e3e67d22d5aea121074a273bd2b83de09c63faa73d2c22c5d9bb"
          "c836647241d953d40c5b12da88120d53177f80e532c41fa0", a_pub);
    unhex("1c306a7ac2a0e2e0990b294470cba339e6453772b075811d8fad0d1d6927c120"
          "bb5ee8972b0d3e21374c9c921b09d1b0366f10b65173992d", b_priv);
    unhex("3eb7a829b0cd20f5bcfc0b599b6feccf6da4627107bdb0d4f345b43027d8b972"
          "fc3e34fb4232a13ca706dcb57aec3dae07bdc1c67bf33609", b_pub);
    const char *shared = "07fff4181ac6cc95ec1c16a94a0f74d12da232ce40a77552281d282bb60c0b56"
                         "fd2464c335543936521c24403085d59a449a5037514a879d";
    check(x448_dh(b_pub, a_priv, s1) && eq_hex(s1, 56, shared), "X448 Alice (RFC 7748)");
    check(x448_dh(a_pub, b_priv, s2) && eq_hex(s2, 56, shared), "X448 Bob (RFC 7748)");

    x448_keypair_t k1, k2;
    check(x448_generate_keypair(&k1) && x448_generate_keypair(&k2) &&
          x448_dh(k2.public_key, k1.private_key, s1) &&
          x448_dh(k1.public_key, k2.private_key, s2) && memcmp(s1, s2, 56) == 0,
          "X448 fresh key pairs agree");
    sodium_memzero(&k1, sizeof(k1));
    sodium_memzero(&k2, sizeof(k2));
    sodium_memzero(s1, sizeof(s1));
    sodium_memzero(s2, sizeof(s2));
}

static void test_ed25519(void)
{
    /* RFC 8032, section 7.1, test 1 (empty message) */
    uint8_t seed[32], pk[32], sk[64], sig[64];
    unhex("9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60", seed);
    crypto_sign_seed_keypair(pk, sk, seed);
    check(eq_hex(pk, 32, "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a"),
          "Ed25519 public key (RFC 8032 test 1)");
    crypto_sign_detached(sig, NULL, (const uint8_t *)"", 0, sk);
    check(eq_hex(sig, 64, "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555"
                          "fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b"),
          "Ed25519 signature (RFC 8032 test 1)");
    check(crypto_sign_verify_detached(sig, (const uint8_t *)"", 0, pk) == 0, "Ed25519 verifies");
    sig[10] ^= 1;
    check(crypto_sign_verify_detached(sig, (const uint8_t *)"", 0, pk) != 0, "Ed25519 refuses a changed signature");
    sodium_memzero(sk, sizeof(sk));
    sodium_memzero(seed, sizeof(seed));
}

static void test_sntrup761(void)
{
    uint8_t *pk = heap_caps_malloc(SNTRUP761_PUBLICKEYBYTES, MALLOC_CAP_8BIT);
    uint8_t *sk = heap_caps_malloc(SNTRUP761_SECRETKEYBYTES, MALLOC_CAP_8BIT);
    uint8_t *ct = heap_caps_malloc(SNTRUP761_CIPHERTEXTBYTES, MALLOC_CAP_8BIT);
    uint8_t ss1[SNTRUP761_BYTES], ss2[SNTRUP761_BYTES];
    if (!pk || !sk || !ct) {
        check(false, "sntrup761: memory");
    } else {
        int64_t t0 = esp_timer_get_time();
        bool ok = sntrup761_keypair(pk, sk) == 0;
        int64_t t1 = esp_timer_get_time();
        ok = ok && sntrup761_enc(ct, ss1, pk) == 0;
        int64_t t2 = esp_timer_get_time();
        ok = ok && sntrup761_dec(ss2, ct, sk) == 0;
        int64_t t3 = esp_timer_get_time();
        check(ok && memcmp(ss1, ss2, sizeof(ss1)) == 0 && !sodium_is_zero(ss1, sizeof(ss1)),
              "sntrup761 key pair, encapsulate, decapsulate agree");
        ESP_LOGI(TAG, "      sntrup761: keypair %d ms, enc %d ms, dec %d ms",
                 (int)((t1 - t0) / 1000), (int)((t2 - t1) / 1000), (int)((t3 - t2) / 1000));
        ct[5] ^= 1;
        check(sntrup761_dec(ss2, ct, sk) == 0 && memcmp(ss1, ss2, sizeof(ss1)) != 0,
              "sntrup761 changed ciphertext gives another secret (implicit rejection)");
        sodium_memzero(sk, SNTRUP761_SECRETKEYBYTES);
    }
    sodium_memzero(ss1, sizeof(ss1));
    sodium_memzero(ss2, sizeof(ss2));
    heap_caps_free(pk);
    heap_caps_free(sk);
    heap_caps_free(ct);
}

static void test_links(void)
{
    /* the same link as tests/host/test_short_link.c */
    static const char link[] = "https://smp8.simplex.im/i#MDEyMzQ1Njc4OWFiY2RlZjAxMjM0NTY3/"
                               "MDEyMzQ1Njc4OWFiY2RlZjAxMjM0NTY3ODlhYmNkZWY";
    char msg[200];
    size_t off = 0, n = 0;
    snprintf(msg, sizeof(msg), "Hi, join me:\n%s (one-time).", link);
    check(sl_find(msg, &off, &n) && off == 13 && n == strlen(link), "link found in a chat message");
    check(!sl_find("group https://smp8.simplex.im/g#MDEyMzQ1Njc4OWFiY2RlZjAxMjM0NTY3ODlhYmNkZWY",
                   &off, &n), "group link not offered");
}

int simplego_core_selftest(void)
{
    s_fail = 0;
    ESP_LOGI(TAG, "SimpleGo core %s self-test", simplego_core_version());
    test_hashes();
    test_gcm();
    test_x448();
    test_ed25519();
    test_sntrup761();
    test_links();
    if (s_fail == 0) ESP_LOGI(TAG, "PASS  all core self-tests");
    else ESP_LOGE(TAG, "FAIL  %d core self-test(s)", s_fail);
    return s_fail;
}
