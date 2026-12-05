/*
 * Host test: the core's crypto interface (main/crypto/sg_crypto.c).
 *
 * 1. Known answers: SHA-256 and SHA-512 (FIPS 180-2 "abc" and the
 *    two-block message), HKDF-SHA256 (RFC 5869 test cases 1 to 3),
 *    HKDF-SHA512 and AES-256-GCM with a 16-byte IV (computed with
 *    pyca/cryptography 45, OpenSSL, see the comments), AES-256-GCM with
 *    12- and 60-byte IVs (McGrew and Viega, "The Galois/Counter Mode of
 *    Operation", test cases 15 and 18).
 * 2. Against Mbed TLS, the implementation the core used before: random
 *    keys, IVs of 12 and 16 bytes, AAD of 0 to 112 bytes, lengths 0 to 300,
 *    encryption output and tag equal, decryption in place, one flipped bit
 *    in tag, ciphertext, AAD or IV refused with the plaintext wiped; HKDF
 *    with SHA-256 and SHA-512 equal for random inputs and the lengths the
 *    core uses.
 *
 * Prints one line per case and PASS or FAIL.
 *
 * SPDX-License-Identifier: AGPL-3.0
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sg_crypto.h"
#include "mbedtls/gcm.h"
#include "mbedtls/hkdf.h"
#include "mbedtls/md.h"
#include "mbedtls/sha256.h"
#include "mbedtls/sha512.h"

/* aes.c references the RNG for random GCM IVs (wc_AesGcmSetIV), which the
 * core does not use; the host linker keeps unused functions. */
int wc_RNG_GenerateBlock(void *rng, unsigned char *b, unsigned int sz);
int wc_RNG_GenerateBlock(void *rng, unsigned char *b, unsigned int sz)
{
    (void)rng; (void)b; (void)sz;
    return -1;
}

static int g_fail = 0;

static void check(int ok, const char *what)
{
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) g_fail = 1;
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

static int eq_hex(const uint8_t *b, size_t n, const char *hex)
{
    uint8_t want[512];
    size_t wn = unhex(hex, want);
    return wn == n && memcmp(b, want, n) == 0;
}

/* xorshift: reproducible "random" inputs */
static uint32_t g_rng = 0x5eed1234;
static void fill(uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        g_rng ^= g_rng << 13; g_rng ^= g_rng >> 17; g_rng ^= g_rng << 5;
        p[i] = (uint8_t)g_rng;
    }
}

static void test_sha(void)
{
    uint8_t out[64];
    const char *two = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";

    sg_sha256((const uint8_t *)"abc", 3, out);
    check(eq_hex(out, 32, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"),
          "SHA-256 abc");
    sg_sha256((const uint8_t *)two, strlen(two), out);
    check(eq_hex(out, 32, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"),
          "SHA-256 two blocks");
    sg_sha256(NULL, 0, out);
    check(eq_hex(out, 32, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"),
          "SHA-256 empty");
    sg_sha512((const uint8_t *)"abc", 3, out);
    check(eq_hex(out, 64, "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
                          "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f"),
          "SHA-512 abc");

    /* against Mbed TLS, every length 0..300 */
    int same = 1;
    uint8_t in[300], a[64], b[64];
    fill(in, sizeof(in));
    for (size_t n = 0; n <= sizeof(in); n++) {
        sg_sha256(in, n, a); mbedtls_sha256(in, n, b, 0);
        if (memcmp(a, b, 32)) same = 0;
        sg_sha512(in, n, a); mbedtls_sha512(in, n, b, 0);
        if (memcmp(a, b, 64)) same = 0;
    }
    check(same, "SHA-256, SHA-512 equal to Mbed TLS for lengths 0..300");
}

static void test_hkdf(void)
{
    uint8_t salt[80], ikm[80], info[80], out[96];
    size_t sl, il, nl;

    /* RFC 5869 A.1 */
    il = unhex("0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b", ikm);
    sl = unhex("000102030405060708090a0b0c", salt);
    nl = unhex("f0f1f2f3f4f5f6f7f8f9", info);
    check(sg_hkdf_sha256(salt, sl, ikm, il, info, nl, out, 42) == 0 &&
          eq_hex(out, 42, "3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf"
                          "34007208d5b887185865"), "HKDF-SHA256 RFC 5869 case 1");
    /* RFC 5869 A.2 */
    for (int i = 0; i < 80; i++) { ikm[i] = (uint8_t)i; salt[i] = (uint8_t)(0x60 + i); info[i] = (uint8_t)(0xb0 + i); }
    uint8_t out82[82];
    check(sg_hkdf_sha256(salt, 80, ikm, 80, info, 80, out82, 82) == 0 &&
          eq_hex(out82, 82, "b11e398dc80327a1c8e7f78c596a49344f012eda2d4efad8a050cc4c19afa97c"
                            "59045a99cac7827271cb41c65e590e09da3275600c2f09b8367793a9aca3db71"
                            "cc30c58179ec3e87c14c01d5c1f3434f1d87"), "HKDF-SHA256 RFC 5869 case 2");
    /* RFC 5869 A.3: no salt, no info */
    il = unhex("0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b", ikm);
    check(sg_hkdf_sha256(NULL, 0, ikm, il, NULL, 0, out, 42) == 0 &&
          eq_hex(out, 42, "8da4e775a563c18f715f802a063c5a31b8a11f5c5ee1879ec3454e5f3c738d2d"
                          "9d201395faa4b61a96c8"), "HKDF-SHA256 RFC 5869 case 3");

    /* HKDF-SHA512, pyca/cryptography:
     * HKDF(SHA512(), length, salt or None, info).derive(ikm) */
    memset(ikm, 0, 32);
    check(sg_hkdf_sha512(NULL, 0, ikm, 32, (const uint8_t *)"SimpleXRootRatchet", 18, out, 96) == 0 &&
          eq_hex(out, 96, "16d824385eceadffb667e7fc0048cec98ecd2ee6c385e28b4374a18c405400bf"
                          "5f57b8e7203c333802064902170ab3ea98cff3af1294208bd328d6df032647b2"
                          "2973414b1cf5773fa3bcb5a29650d01182a69f348b225616ca82719acf2a18f0"),
          "HKDF-SHA512 zero salt, 96 bytes");
    for (int i = 0; i < 64; i++) salt[i] = (uint8_t)i;
    for (int i = 0; i < 56; i++) ikm[i] = (uint8_t)i;
    check(sg_hkdf_sha512(salt, 64, ikm, 56, (const uint8_t *)"SimpleXChainRatchet", 19, out, 96) == 0 &&
          eq_hex(out, 96, "e248fdd54d6a6cf6cf4f16d1487032ef86203bcfbcf8d6eab2e25bdbf90527fb"
                          "b0f428cf1fab34bb3b28d8606e76c0052076cd6216d9f57023a12ddee7fbe2ca"
                          "ac5cd8c3ae7b203af014398728ac38d15e4c9913a04290c9d71d8e5736020f32"),
          "HKDF-SHA512 64-byte salt, 56-byte key, 96 bytes");
    check(sg_hkdf_sha512((const uint8_t *)"salt", 4, (const uint8_t *)"ikm", 3, NULL, 0, out, 32) == 0 &&
          eq_hex(out, 32, "f163069f88a6b305a4b3f700cd0b6545ccb1591e4bd2fc74fef3f74d0e977e1a"),
          "HKDF-SHA512 no info, 32 bytes");

    /* against Mbed TLS: the lengths the core uses, random inputs */
    static const size_t outs[] = { 32, 64, 96, 1, 255 };
    int same = 1;
    for (int r = 0; r < 200; r++) {
        uint8_t a[255], b[255];
        size_t s = (size_t)(r % 65), k = 1 + (size_t)(r % 80), n = (size_t)(r % 40);
        size_t o = outs[r % 5];
        fill(salt, s); fill(ikm, k); fill(info, n);
        sg_hkdf_sha512(s ? salt : NULL, s, ikm, k, info, n, a, o);
        mbedtls_hkdf(mbedtls_md_info_from_type(MBEDTLS_MD_SHA512), salt, s, ikm, k, info, n, b, o);
        if (memcmp(a, b, o)) same = 0;
        sg_hkdf_sha256(s ? salt : NULL, s, ikm, k, info, n, a, o);
        mbedtls_hkdf(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), salt, s, ikm, k, info, n, b, o);
        if (memcmp(a, b, o)) same = 0;
    }
    check(same, "HKDF-SHA256, HKDF-SHA512 equal to Mbed TLS (200 random inputs)");

    check(sg_hkdf_sha256(NULL, 0, ikm, 32, NULL, 0, out, 0) == -1, "HKDF length 0 refused");
    uint8_t big[255 * 64 + 1];
    check(sg_hkdf_sha512(NULL, 0, ikm, 32, NULL, 0, big, sizeof(big)) == -1,
          "HKDF-SHA512 longer than 255 blocks refused");
}

static void test_gcm_known(void)
{
    uint8_t key[32], iv[64], aad[128], pt[128], ct[128], tag[16], back[128];
    size_t kn, ivn, an, pn;

    /* McGrew and Viega test case 15: 12-byte IV, no AAD */
    kn = unhex("feffe9928665731c6d6a8f9467308308feffe9928665731c6d6a8f9467308308", key);
    ivn = unhex("cafebabefacedbaddecaf888", iv);
    pn = unhex("d9313225f88406e5a55909c5aff5269a86a7a9531534f7da2e4c303d8a318a72"
               "1c3c0c95956809532fcf0e2449a6b525b16aedf5aa0de657ba637b391aafd255", pt);
    (void)kn;
    check(sg_aes256gcm_encrypt(key, iv, ivn, NULL, 0, pt, pn, ct, tag) == 0 &&
          eq_hex(ct, pn, "522dc1f099567d07f47f37a32a84427d643a8cdcbfe5c0c97598a2bd2555d1aa"
                         "8cb08e48590dbb3da7b08b1056828838c5f61e6393ba7a0abcc9f662898015ad") &&
          eq_hex(tag, 16, "b094dac5d93471bdec1a502270e3cc6c"), "AES-256-GCM case 15 (12-byte IV)");

    /* test case 18: 60-byte IV, with AAD */
    ivn = unhex("9313225df88406e555909c5aff5269aa6a7a9538534f7da1e4c303d2a318a728"
                "c3c0c95156809539fcf0e2429a6b525416aedbf5a0de6a57a637b39b", iv);
    an = unhex("feedfacedeadbeeffeedfacedeadbeefabaddad2", aad);
    pn = unhex("d9313225f88406e5a55909c5aff5269a86a7a9531534f7da2e4c303d8a318a72"
               "1c3c0c95956809532fcf0e2449a6b525b16aedf5aa0de657ba637b39", pt);
    check(sg_aes256gcm_encrypt(key, iv, ivn, aad, an, pt, pn, ct, tag) == 0 &&
          eq_hex(ct, pn, "5a8def2f0c9e53f1f75d7853659e2a20eeb2b22aafde6419a058ab4f6f746bf4"
                         "0fc0c3b780f244452da3ebf1c5d82cdea2418997200ef82e44ae7e3f") &&
          eq_hex(tag, 16, "a44a8266ee1c8eb0c8b5d4cf5ae9f19a"), "AES-256-GCM case 18 (60-byte IV)");
    check(sg_aes256gcm_decrypt(key, iv, ivn, aad, an, ct, pn, tag, back) == 0 &&
          memcmp(back, pt, pn) == 0, "AES-256-GCM case 18 decrypts");

    /* 16-byte IV, pyca/cryptography: AESGCM(key).encrypt(iv, pt, aad) with
     * key 00..1f, iv 40..4f, aad "simplego-aad-0123456789",
     * pt[i] = (7 i + 3) mod 256 for i < 77 */
    for (int i = 0; i < 32; i++) key[i] = (uint8_t)i;
    for (int i = 0; i < 16; i++) iv[i] = (uint8_t)(0x40 + i);
    an = strlen("simplego-aad-0123456789");
    memcpy(aad, "simplego-aad-0123456789", an);
    for (int i = 0; i < 77; i++) pt[i] = (uint8_t)((i * 7 + 3) & 0xff);
    check(sg_aes256gcm_encrypt(key, iv, 16, aad, an, pt, 77, ct, tag) == 0 &&
          eq_hex(ct, 77, "368807c383797a3fa2492aa5c93283ce0930965ed0c8a5590beb606a369dd00a"
                         "1bbccf104c819c16bb8c54757cd7131e2c5479175d5fea6a81bc451f39ce0b36"
                         "0b00a83a530dcd72bed43bbc36") &&
          eq_hex(tag, 16, "031af21745f931e115bbcb7b1c233b8e"), "AES-256-GCM 16-byte IV (OpenSSL)");
    /* 16-byte IV, no plaintext, 112-byte AAD (aad[i] = 13 i mod 256) */
    for (int i = 0; i < 112; i++) aad[i] = (uint8_t)((i * 13) & 0xff);
    check(sg_aes256gcm_encrypt(key, iv, 16, aad, 112, NULL, 0, NULL, tag) == 0 &&
          eq_hex(tag, 16, "b40d6866a6f39e0456a73868f0593195"), "AES-256-GCM 16-byte IV, tag only");
    check(sg_aes256gcm_decrypt(key, iv, 16, aad, 112, NULL, 0, tag, NULL) == 0,
          "AES-256-GCM tag only verifies");
}

static int mb_encrypt(const uint8_t *key, const uint8_t *iv, size_t ivn, const uint8_t *aad,
                      size_t an, const uint8_t *pt, size_t n, uint8_t *ct, uint8_t *tag)
{
    mbedtls_gcm_context g;
    mbedtls_gcm_init(&g);
    int r = mbedtls_gcm_setkey(&g, MBEDTLS_CIPHER_ID_AES, key, 256);
    if (!r) r = mbedtls_gcm_crypt_and_tag(&g, MBEDTLS_GCM_ENCRYPT, n, iv, ivn, aad, an,
                                          pt, ct, 16, tag);
    mbedtls_gcm_free(&g);
    return r;
}

static void test_gcm_against_mbedtls(void)
{
    static uint8_t key[32], iv[16], aad[112], pt[300], a[300], b[300], ta[16], tb[16], buf[300];
    int same = 1, roundtrip = 1, refused = 1, wiped = 1, runs = 0;

    for (int ivn = 12; ivn <= 16; ivn += 4) {
        for (size_t n = 0; n <= sizeof(pt); n += (n < 40 ? 1 : 13)) {
            size_t an = (n * 7) % 113;
            fill(key, 32); fill(iv, (size_t)ivn); fill(aad, an); fill(pt, n);
            runs++;
            if (sg_aes256gcm_encrypt(key, iv, (size_t)ivn, aad, an, pt, n, a, ta) != 0 ||
                mb_encrypt(key, iv, (size_t)ivn, aad, an, pt, n, b, tb) != 0 ||
                memcmp(a, b, n) || memcmp(ta, tb, 16)) same = 0;

            memcpy(buf, a, n);   /* in place, as the history does */
            if (sg_aes256gcm_decrypt(key, iv, (size_t)ivn, aad, an, buf, n, ta, buf) != 0 ||
                memcmp(buf, pt, n)) roundtrip = 0;

            /* one flipped bit anywhere must be refused, plaintext wiped */
            for (int what = 0; what < 4; what++) {
                uint8_t t2[16], iv2[16], aad2[112], c2[300], out[300];
                memcpy(t2, ta, 16); memcpy(iv2, iv, 16); memcpy(aad2, aad, an); memcpy(c2, a, n);
                if (what == 0) t2[n % 16] ^= 1;
                else if (what == 1) { if (!n) continue; c2[n / 2] ^= 0x80; }
                else if (what == 2) { if (!an) continue; aad2[an - 1] ^= 4; }
                else iv2[0] ^= 2;
                memset(out, 0xAA, sizeof(out));
                if (sg_aes256gcm_decrypt(key, iv2, (size_t)ivn, aad2, an, c2, n, t2, out) != -1)
                    refused = 0;
                for (size_t i = 0; i < n; i++) if (out[i]) wiped = 0;
            }
        }
    }
    char line[96];
    snprintf(line, sizeof(line), "AES-256-GCM equal to Mbed TLS (%d inputs, IV 12 and 16)", runs);
    check(same, line);
    check(roundtrip, "AES-256-GCM decrypts in place");
    check(refused, "AES-256-GCM refuses a flipped bit in tag, ciphertext, AAD or IV");
    check(wiped, "AES-256-GCM wipes the output of a refused decryption");
    check(sg_aes256gcm_encrypt(key, iv, 0, NULL, 0, pt, 1, a, ta) == -1, "AES-256-GCM empty IV refused");
}

int main(void)
{
    test_sha();
    test_hkdf();
    test_gcm_known();
    test_gcm_against_mbedtls();
    printf("%s\n", g_fail ? "FAIL" : "PASS");
    return g_fail;
}
