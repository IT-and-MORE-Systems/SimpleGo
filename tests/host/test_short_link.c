/*
 * Host test for components/simplego_core/protocol/smp_short_link.c and the link user data of
 * components/simplego_core/protocol/smp_chat.c.
 *
 * Link string vectors: simplexmq tests/AgentTests/ConnectionRequestTests.hs
 * ("should serialize / parse short links" and "should shorten / restore
 * short links", simplexmq as pinned by simplex-chat v7.1.5). Upstream has
 * no fixed vectors for the link data crypto (ShortLinkTests.hs uses random
 * keys), so the link data is tested by round trips through an independent
 * encoder in this file and by tampering with each part.
 *
 * SPDX-License-Identifier: AGPL-3.0
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sodium.h"
#include "smp_short_link.h"
#include "smp_chat.h"
#include "zstd.h"

#define ONION_HOST "abcdefghijklmnopabcdefghijklmnopabcdefghijklmnopabcdefgh.onion"

static int g_fail = 0;

#define CHECK(cond, name) do { \
    if (cond) { printf("ok   %s\n", name); } \
    else { printf("FAIL %s\n", name); g_fail++; } \
} while (0)

static const char KEY_B64[] = "MDEyMzQ1Njc4OWFiY2RlZjAxMjM0NTY3ODlhYmNkZWY";   /* "0123456789abcdef0123456789abcdef" */
static const char ID_B64[]  = "MDEyMzQ1Njc4OWFiY2RlZjAxMjM0NTY3";              /* "0123456789abcdef01234567" */
static const char ONION[]   = "jjbyvoemxysm7qxap7m5d5m35jzv5qq6gnlv7s4rsn7tdwwmuqciwpid.onion";
/* a 32-byte key hash in place of the upstream dummy "1234-w" */
static const char KH32[]    = "LcJUMfVhwD8yxjAiSaDzzGF3-kLG4Uh0Fl_ZIjrRwjI";

static sl_err_t parse(const char *s, sl_link_t *l) { return sl_parse(s, strlen(s), l); }

static void b64(const uint8_t *b, size_t n, char *out, size_t cap)
{
    sodium_bin2base64(out, cap, b, n, sodium_base64_VARIANT_URLSAFE_NO_PADDING);
}

/* ---------------- an independent encoder for test link data ---------------- */

typedef struct { uint8_t b[16000]; size_t n; } buf_t;

static void put(buf_t *w, const void *p, size_t n) { memcpy(w->b + w->n, p, n); w->n += n; }
static void put8(buf_t *w, uint8_t v) { put(w, &v, 1); }
static void put16(buf_t *w, uint16_t v) { put8(w, (uint8_t)(v >> 8)); put8(w, (uint8_t)v); }
static void puts_(buf_t *w, const void *p, size_t n) { put8(w, (uint8_t)n); put(w, p, n); }
static void putspki(buf_t *w, int alg, const uint8_t *k)
{
    static const uint8_t ed[12] = {0x30,0x2a,0x30,0x05,0x06,0x03,0x2b,0x65,0x70,0x03,0x21,0x00};
    static const uint8_t x25[12] = {0x30,0x2a,0x30,0x05,0x06,0x03,0x2b,0x65,0x6e,0x03,0x21,0x00};
    static const uint8_t x448[12] = {0x30,0x42,0x30,0x05,0x06,0x03,0x2b,0x65,0x6f,0x03,0x39,0x00};
    const uint8_t *h = alg == 0 ? ed : (alg == 1 ? x25 : x448);
    size_t kl = alg == 2 ? 56 : 32;
    put8(w, (uint8_t)(12 + kl)); put(w, h, 12); put(w, k, kl);
}

/* The link data box of simplexmq (sbEncrypt): NaCl crypto_box with the key
 * in place of the DH secret, i.e. secretbox under HSalsa20(key, 0). The
 * first case in main() checks this against crypto_box_easy. */
static void sx_key(const uint8_t *key, uint8_t *out)
{
    static const uint8_t zero[16] = {0};
    crypto_core_hsalsa20(out, zero, key, NULL);
}

/* sign, pad and seal one part */
static void seal(const uint8_t *key, const uint8_t *sk, const buf_t *d, size_t pad_len, uint8_t *out)
{
    uint8_t *p = calloc(1, pad_len);
    size_t m = 65 + d->n;
    p[0] = (uint8_t)(m >> 8); p[1] = (uint8_t)m; p[2] = 64;
    crypto_sign_detached(p + 3, NULL, d->b, d->n, sk);
    memcpy(p + 67, d->b, d->n);
    memset(p + 2 + m, '#', pad_len - 2 - m);
    randombytes_buf(out, 24);
    uint8_t k[32];
    sx_key(key, k);
    crypto_secretbox_easy(out + 24, p, pad_len, out, k);
    free(p);
}

/* open, change one byte of the plaintext, seal again */
static void tamper(const uint8_t *key, uint8_t *enc, size_t enc_len, size_t at)
{
    size_t pl = enc_len - 40;
    uint8_t *p = malloc(pl);
    uint8_t k[32];
    sx_key(key, k);
    if (crypto_secretbox_open_easy(p, enc + 24, enc_len - 24, enc, k) != 0) { printf("tamper: open failed\n"); exit(2); }
    p[at] ^= 0x01;
    crypto_secretbox_easy(enc + 24, p, pl, enc, k);
    free(p);
}

typedef struct {
    uint8_t root_pk[32], root_sk[64];
    uint8_t snd_id[24], dh[32];
    uint8_t kh[32];
    uint8_t link_key[32];
    uint8_t enc_fixed[SL_ENC_FIXED_LEN], enc_user[SL_ENC_USER_LEN];
    char link[256];
} contact_t_;

typedef struct { uint8_t pk[32], sk[64]; const char *id; int signer; /* -1 root */ int bad; } owner_spec_t;

/* a contact address on host: fixed and user data, owners as given;
 * the user data signed by user_signer (-1 root, else an owner) */
static void make_contact(contact_t_ *c, const char *host, owner_spec_t *ow, int n_ow,
                         int user_signer, const char *json, bool own_key_is_root)
{
    crypto_sign_keypair(c->root_pk, c->root_sk);
    randombytes_buf(c->snd_id, 24);
    randombytes_buf(c->dh, 32);
    randombytes_buf(c->kh, 32);
    static buf_t f, u;
    f.n = 0; u.n = 0;
    put16(&f, 6); put16(&f, 8);
    putspki(&f, 0, c->root_pk);
    put8(&f, 'C');
    put16(&f, 6); put16(&f, 8);
    put8(&f, 1);
    put16(&f, 1); put16(&f, 4);
    put8(&f, 2); puts_(&f, host, strlen(host)); puts_(&f, ONION, strlen(ONION));
    puts_(&f, "", 0);
    puts_(&f, c->kh, 32);
    puts_(&f, c->snd_id, 24);
    putspki(&f, 1, c->dh);
    put8(&f, '0');                                  /* no client data; no queue mode */

    put8(&u, 'C'); put16(&u, 6); put16(&u, 8);
    put8(&u, 'T');
    put8(&u, (uint8_t)n_ow);
    for (int i = 0; i < n_ow; i++) {
        if (own_key_is_root && i == 0) { memcpy(ow[i].pk, c->root_pk, 32); memcpy(ow[i].sk, c->root_sk, 64); }
        else crypto_sign_keypair(ow[i].pk, ow[i].sk);
        uint8_t msg[300], spki[44];
        buf_t t; t.n = 0; putspki(&t, 0, ow[i].pk); memcpy(spki, t.b + 1, 44);
        size_t idl = strlen(ow[i].id);
        memcpy(msg, ow[i].id, idl); memcpy(msg + idl, spki, 44);
        uint8_t sig[64];
        const uint8_t *sk = ow[i].signer < 0 ? c->root_sk : ow[ow[i].signer].sk;
        crypto_sign_detached(sig, NULL, msg, idl + 44, sk);
        if (ow[i].bad) sig[5] ^= 1;
        buf_t inner; inner.n = 0;
        puts_(&inner, ow[i].id, idl); puts_(&inner, spki, 44); puts_(&inner, sig, 64);
        puts_(&u, inner.b, inner.n);
    }
    put8(&u, 0);                                    /* no relays */
    puts_(&u, json, strlen(json));
    put8(&u, '0');                                  /* no ratchet keys */

    /* link key and secretbox key as the spec says, computed here with
     * libsodium's HKDF independently of the module */
    sl_sha3_256(f.b, f.n, c->link_key);
    uint8_t prk[64], k[56];
    crypto_kdf_hkdf_sha512_extract(prk, NULL, 0, c->link_key, 32);
    crypto_kdf_hkdf_sha512_expand(k, 56, "SimpleXContactLink", 18, prk);
    seal(k + 24, c->root_sk, &f, SL_FIXED_PAD_LEN, c->enc_fixed);
    seal(k + 24, user_signer < 0 ? c->root_sk : ow[user_signer].sk, &u, SL_USER_PAD_LEN, c->enc_user);
    char kb[64], hb[64];
    b64(c->link_key, 32, kb, sizeof(kb));
    b64(c->kh, 32, hb, sizeof(hb));
    snprintf(c->link, sizeof(c->link), "https://%s/a#%s?c=%s", host, kb, hb);
}

static uint8_t g_work[SL_WORK_LEN];

int main(void)
{
    if (sodium_init() < 0) { printf("sodium_init failed\n"); return 2; }
    sl_link_t l;
    char s[512];

    /* 0. The box of the test encoder is NaCl crypto_box with the key as DH
     * secret (simplexmq's cryptoBox). Found against CLI 7.1.5 link data:
     * plain crypto_secretbox with the key does not open it. */
    {
        uint8_t a_pk[32], a_sk[32], b_pk[32], b_sk[32], dh[32], k[32], n[24];
        crypto_box_keypair(a_pk, a_sk);
        crypto_box_keypair(b_pk, b_sk);
        CHECK(crypto_scalarmult(dh, a_sk, b_pk) == 0, "box: DH");
        randombytes_buf(n, sizeof(n));
        static const uint8_t m[] = "link data box";
        uint8_t c1[sizeof(m) + 16], c2[sizeof(m) + 16];
        CHECK(crypto_box_easy(c1, m, sizeof(m), n, b_pk, a_sk) == 0, "box: crypto_box_easy");
        sx_key(dh, k);
        crypto_secretbox_easy(c2, m, sizeof(m), n, k);
        CHECK(memcmp(c1, c2, sizeof(c1)) == 0, "box: secretbox under HSalsa20(key, 0) is crypto_box");
        crypto_secretbox_easy(c2, m, sizeof(m), n, dh);
        CHECK(memcmp(c1, c2, sizeof(c1)) != 0, "box: plain secretbox with the key differs");
    }

    /* 1. upstream vectors with a real key hash (localhost relay links) */
    CHECK(parse("https://localhost/a#4AkRDmhf64tdRlN406g8lJRg5OCmhD6ynIhi6glOcCM?p=7001&c=LcJUMfVhwD8yxjAiSaDzzGF3-kLG4Uh0Fl_ZIjrRwjI", &l) == SL_OK &&
          l.type == 'a' && l.n_hosts == 1 && strcmp(l.hosts[0], "localhost") == 0 && l.port == 7001 &&
          !l.preset && l.key_hash[0] == 0x2d, "upstream contact link with port and key hash");
    CHECK(parse("https://localhost/i#tnUaHYp8saREmyEHR93SBpl8ySHBchOt/LJ1ZQUzxH9Udb0jw5wmJACv5o6oe8e7BsX_hUCUMTSY?p=7001&c=LcJUMfVhwD8yxjAiSaDzzGF3-kLG4Uh0Fl_ZIjrRwjI", &l) == SL_OK &&
          l.type == 'i' && l.port == 7001 && l.link_id[0] == 0xb6, "upstream invitation link with port and key hash");
    CHECK(parse("https://localhost/a#4AkRDmhf64tdRlN406g8lJRg5OCmhD6ynIhi6glOcCM", &l) == SL_ERR_SERVER,
          "upstream shortened link of a non-preset server refused");

    /* 2. upstream vectors of ConnectionRequestTests.hs 320-329: the dummy
     * 4-byte key hash "1234-w" is refused (a relay key hash is 32 bytes) */
    snprintf(s, sizeof(s), "https://smp.simplex.im/a#%s?h=%s&p=5223&c=1234-w", KEY_B64, ONION);
    CHECK(parse(s, &l) == SL_ERR_FORMAT, "upstream vector with a 4-byte key hash refused");
    snprintf(s, sizeof(s), "https://smp.simplex.im/a#%s", KEY_B64);
    CHECK(parse(s, &l) == SL_ERR_SERVER, "upstream shortened vector: smp.simplex.im is no preset");
    snprintf(s, sizeof(s), "simplex:/i#%s/%s?h=smp.simplex.im", ID_B64, KEY_B64);
    CHECK(parse(s, &l) == SL_ERR_SERVER, "upstream simplex: shortened vector: no preset");

    /* the same vectors with a 32-byte key hash */
    snprintf(s, sizeof(s), "https://smp.simplex.im/a#%s?h=%s&p=5223&c=%s", KEY_B64, ONION, KH32);
    CHECK(parse(s, &l) == SL_OK && l.type == 'a' && l.n_hosts == 2 &&
          strcmp(l.hosts[0], "smp.simplex.im") == 0 && strcmp(l.hosts[1], ONION) == 0 &&
          l.port == 5223 && memcmp(l.link_key, "0123456789abcdef0123456789abcdef", 32) == 0 &&
          strcmp(sl_use_host(&l), "smp.simplex.im") == 0, "https contact link: hosts, port, key");
    snprintf(s, sizeof(s), "https://smp.simplex.im/i#%s/%s?h=%s&p=5223&c=%s", ID_B64, KEY_B64, ONION, KH32);
    CHECK(parse(s, &l) == SL_OK && l.type == 'i' &&
          memcmp(l.link_id, "0123456789abcdef01234567", 24) == 0 &&
          memcmp(l.link_key, "0123456789abcdef0123456789abcdef", 32) == 0, "https invitation link: id, key");
    snprintf(s, sizeof(s), "simplex:/a#%s?h=smp.simplex.im%%2C%s&p=5223&c=%s", KEY_B64, ONION, KH32);
    CHECK(parse(s, &l) == SL_OK && l.n_hosts == 2 && strcmp(l.hosts[0], "smp.simplex.im") == 0 &&
          strcmp(l.hosts[1], ONION) == 0, "simplex: contact link: hosts from h with %2C");
    snprintf(s, sizeof(s), "simplex:/i#%s/%s?h=smp.simplex.im%%2C%s&p=5223&c=%s", ID_B64, KEY_B64, ONION, KH32);
    CHECK(parse(s, &l) == SL_OK && l.type == 'i' && l.n_hosts == 2, "simplex: invitation link");
    snprintf(s, sizeof(s), "https://smp.simplex.im/g#%s?h=%s&p=5223&c=%s", KEY_B64, ONION, KH32);
    CHECK(parse(s, &l) == SL_ERR_TYPE, "group link refused as unsupported");
    snprintf(s, sizeof(s), "simplex:/g#%s?h=smp.simplex.im", KEY_B64);
    CHECK(parse(s, &l) == SL_ERR_TYPE, "shortened group link refused as unsupported");

    /* 3. preset servers: port and key hash restored */
    snprintf(s, sizeof(s), "  https://smp8.simplex.im/a#%s\r\n", KEY_B64);
    {
        uint8_t kh[32];
        CHECK(parse(s, &l) == SL_OK && l.preset && l.port == 5223 &&
              sl_preset_key_hash("smp8.simplex.im", kh) && memcmp(kh, l.key_hash, 32) == 0 &&
              kh[0] == 0xd1, "preset smp8: key hash restored, white space ignored");
        CHECK(sl_preset_key_hash("smp6.simplexonflux.com", kh) && sl_preset_key_hash("smp7.simplex.im", kh) &&
              !sl_preset_key_hash("smp.simplex.im", kh) && !sl_preset_key_hash("smp13.simplex.im", kh),
              "preset list: Flux and the test server in, others out");
    }
    snprintf(s, sizeof(s), "https://smp8.simplex.im/i/#%s/%s", ID_B64, KEY_B64);
    CHECK(parse(s, &l) == SL_OK && l.type == 'i', "optional '/' before '#'");

    /* 4. malformed links */
    snprintf(s, sizeof(s), "https://smp8.simplex.im/a#%.*s", 40, KEY_B64);
    CHECK(parse(s, &l) == SL_ERR_FORMAT, "truncated key refused");
    snprintf(s, sizeof(s), "https://smp8.simplex.im/a#%sAA", KEY_B64);
    CHECK(parse(s, &l) == SL_ERR_FORMAT, "key too long refused");
    snprintf(s, sizeof(s), "https://smp8.simplex.im/i#%s", KEY_B64);
    CHECK(parse(s, &l) == SL_ERR_FORMAT, "invitation without link id refused");
    snprintf(s, sizeof(s), "https://smp8.simplex.im/a#%s/%s", ID_B64, KEY_B64);
    CHECK(parse(s, &l) == SL_ERR_FORMAT, "contact link with a link id refused");
    snprintf(s, sizeof(s), "https://smp8.simplex.im/a#%.*s!%s", 10, KEY_B64, KEY_B64 + 11);
    CHECK(parse(s, &l) == SL_ERR_FORMAT, "bad character refused");
    snprintf(s, sizeof(s), "https://smp8.simplex.im/x#%s", KEY_B64);
    CHECK(parse(s, &l) == SL_ERR_FORMAT, "unknown type refused");
    snprintf(s, sizeof(s), "http://smp8.simplex.im/a#%s", KEY_B64);
    CHECK(parse(s, &l) == SL_ERR_FORMAT, "http refused");
    CHECK(parse("simplex:/contact#/?v=2-7&smp=x", &l) == SL_ERR_FORMAT, "full link is not a short link");
    snprintf(s, sizeof(s), "https://smp8.simplex.im/a#%s?p=99999", KEY_B64);
    CHECK(parse(s, &l) == SL_ERR_FORMAT, "port out of range refused");
    snprintf(s, sizeof(s), "https://smp8.simplex.im/a#%s?c=%s%%", KEY_B64, KH32);
    CHECK(parse(s, &l) == SL_ERR_FORMAT, "broken percent escape refused");
    snprintf(s, sizeof(s), "simplex:/a#%s?h=%s", KEY_B64, ONION);
    CHECK(parse(s, &l) == SL_ERR_SERVER, "onion-only link refused");
    CHECK(sl_parse(NULL, 0, &l) == SL_ERR_FORMAT && parse("", &l) == SL_ERR_FORMAT, "empty refused");

    /* 4b. a link in a chat message (sl_find) */
    {
        char link[256], msg[512];
        size_t off = 0, n = 0;
        snprintf(link, sizeof(link), "https://smp8.simplex.im/i#%s/%s", ID_B64, KEY_B64);
        CHECK(sl_find(link, &off, &n) && off == 0 && n == strlen(link), "message that is only a link");
        snprintf(msg, sizeof(msg), "Hi, join me:\n%s (one-time).", link);
        CHECK(sl_find(msg, &off, &n) && off == 13 && n == strlen(link), "link inside text, bracket after it");
        snprintf(msg, sizeof(msg), "see %s.", link);
        CHECK(sl_find(msg, &off, &n) && off == 4 && n == strlen(link), "full stop after the link");
        snprintf(msg, sizeof(msg), "(%s)", link);
        CHECK(sl_find(msg, &off, &n) && off == 1 && n == strlen(link), "link in brackets");
        snprintf(link, sizeof(link), "simplex:/a#%s?h=smp.simplex.im%%2C%s&p=5223&c=%s", KEY_B64, ONION, KH32);
        snprintf(msg, sizeof(msg), "https://simplex.chat is the app, my address: %s", link);
        CHECK(sl_find(msg, &off, &n) && off == strlen(msg) - strlen(link) && n == strlen(link),
              "first joinable link: a web link before it is skipped");
        snprintf(msg, sizeof(msg), "group https://smp8.simplex.im/g#%s", KEY_B64);
        CHECK(!sl_find(msg, &off, &n), "group link is not offered");
        snprintf(msg, sizeof(msg), "xhttps://smp8.simplex.im/a#%s", KEY_B64);
        CHECK(!sl_find(msg, &off, &n), "link glued to a word is not offered");
        snprintf(msg, sizeof(msg), "https://smp8.simplex.im/a#%.*s", 40, KEY_B64);
        CHECK(!sl_find(msg, &off, &n), "truncated link is not offered");
        CHECK(!sl_find("hello", &off, &n) && !sl_find("", &off, &n) && !sl_find(NULL, &off, &n),
              "no link");
    }

    /* 5. own invitation: encode, format, parse, decrypt */
    uint8_t root_pk[32], root_sk[64], snd_id[24], dh[32], k1[56], k2[56], kh[32], link_id[24];
    crypto_sign_keypair(root_pk, root_sk);
    randombytes_buf(dh, 32); randombytes_buf(k1, 56); randombytes_buf(k2, 56);
    randombytes_buf(kh, 32); randombytes_buf(link_id, 24);
    {
        uint8_t corr[24];
        randombytes_buf(corr, 24);
        sl_sender_id(corr, 24, snd_id);
        uint8_t again[24];
        sl_sender_id(corr, 24, again);
        CHECK(memcmp(snd_id, again, 24) == 0, "sender id from the correlation id is stable");
        /* SHA3-384("abc") starts ec01498288516fc9 */
        sl_sender_id((const uint8_t *)"abc", 3, again);
        CHECK(again[0] == 0xec && again[1] == 0x01 && again[2] == 0x49 && again[7] == 0xc9,
              "SHA3-384 known answer");
        uint8_t h[32];
        sl_sha3_256((const uint8_t *)"abc", 3, h);
        CHECK(h[0] == 0x3a && h[1] == 0x98 && h[31] == 0x32, "SHA3-256 known answer");
    }
    char json[256];
    CHECK(smp_chat_link_user_data_json(json, sizeof(json), "T-Deck \"1\"") > 0 &&
          strcmp(json, "{\"profile\":{\"displayName\":\"T-Deck \\\"1\\\"\",\"fullName\":\"\"},\"business\":false}") == 0,
          "own link user data JSON");
    sl_own_inv_t in = {
        .host = "smp.simplego.dev", .port = 5223, .key_hash = kh,
        .snd_id = snd_id, .snd_id_len = 24, .dh_public = dh,
        .e2e_key1 = k1, .e2e_key2 = k2, .root_public = root_pk, .root_secret = root_sk,
        .user_data = (const uint8_t *)json, .user_data_len = strlen(json),
    };
    static uint8_t ef[SL_ENC_FIXED_LEN], eu[SL_ENC_USER_LEN], ef0[SL_ENC_FIXED_LEN], eu0[SL_ENC_USER_LEN];
    uint8_t lk[32];
    CHECK(sl_encode_invitation(&in, lk, ef, eu, g_work, sizeof(g_work)) == SL_OK, "own invitation encoded");
    memcpy(ef0, ef, sizeof(ef)); memcpy(eu0, eu, sizeof(eu));
    char link[300];
    int n = sl_format_invitation("smp.simplego.dev", NULL, 5223, kh, link_id, lk, link, sizeof(link));
    CHECK(n > 0 && strncmp(link, "https://smp.simplego.dev/i#", 27) == 0 && !strstr(link, "p=") && strstr(link, "?c="),
          "own invitation link formatted (no port for 5223)");
    {
        char l2[300];
        CHECK(sl_format_invitation("smp.simplego.dev", NULL, 443, kh, link_id, lk, l2, sizeof(l2)) > 0 && strstr(l2, "?p=443&c="),
              "own invitation link with another port");
        CHECK(sl_format_invitation("smp.simplego.dev", NULL, 5223, kh, link_id, lk, l2, 40) == -1 && l2[0] == '\0',
              "link format refuses a small buffer");
        /* Phone 34: the relay's onion host */
        CHECK(sl_format_invitation("smp.simplego.dev", ONION_HOST, 5223, kh, link_id, lk, l2, sizeof(l2)) > 0 &&
              strstr(l2, "?h=" ONION_HOST "&c=") && strncmp(l2, "https://smp.simplego.dev/i#", 27) == 0,
              "own invitation link with two hosts");
        sl_link_t t;
        CHECK(parse(l2, &t) == SL_OK && t.n_hosts == 2 && strcmp(t.hosts[0], "smp.simplego.dev") == 0 &&
              strcmp(t.hosts[1], ONION_HOST) == 0 && t.port == 5223 && memcmp(t.key_hash, kh, 32) == 0,
              "own invitation link with two hosts: read back");
        CHECK(sl_format_invitation("smp.simplego.dev", ONION_HOST, 443, kh, link_id, lk, l2, sizeof(l2)) > 0 &&
              strstr(l2, "?h=" ONION_HOST "&p=443&c=") && parse(l2, &t) == SL_OK && t.port == 443,
              "own invitation link with two hosts and another port");
        /* the longest one the QR event takes (255 characters) */
        CHECK(sl_format_invitation("smp1.simplexonflux.com", ONION_HOST, 65535, kh, link_id, lk, l2, 256) > 0,
              "own invitation link of every preset relay fits the event");
        /* the link data of two hosts */
        sl_own_inv_t in2 = in;
        uint8_t lk2[32];
        sl_data_t d2;
        in2.onion = ONION_HOST;
        CHECK(sl_encode_invitation(&in2, lk2, ef, eu, g_work, sizeof(g_work)) == SL_OK &&
              sl_format_invitation("smp.simplego.dev", ONION_HOST, 5223, kh, link_id, lk2, l2, sizeof(l2)) > 0 &&
              parse(l2, &t) == SL_OK &&
              sl_decrypt(&t, snd_id, 24, ef, sizeof(ef), eu, sizeof(eu), g_work, sizeof(g_work), &d2) == SL_OK &&
              memcmp(d2.q_dh_public, dh, 32) == 0 && d2.q_mode == 'M',
              "own invitation with two hosts: link data verified");
        /* the same link by its public host only: the queue lists that host */
        CHECK(sl_format_invitation("smp.simplego.dev", NULL, 5223, kh, link_id, lk2, l2, sizeof(l2)) > 0 &&
              parse(l2, &t) == SL_OK &&
              sl_decrypt(&t, snd_id, 24, ef, sizeof(ef), eu, sizeof(eu), g_work, sizeof(g_work), &d2) == SL_OK,
              "link data with two hosts behind a link with one");
        sl_encode_invitation(&in, lk, ef, eu, g_work, sizeof(g_work));
        memcpy(ef0, ef, sizeof(ef)); memcpy(eu0, eu, sizeof(eu));
    }
    sl_data_t d;
    CHECK(parse(link, &l) == SL_OK && l.type == 'i' && memcmp(l.link_id, link_id, 24) == 0 &&
          memcmp(l.link_key, lk, 32) == 0 && memcmp(l.key_hash, kh, 32) == 0, "own link parses");
    sl_err_t e = sl_decrypt(&l, snd_id, 24, ef, sizeof(ef), eu, sizeof(eu), g_work, sizeof(g_work), &d);
    CHECK(e == SL_OK && d.mode == 'I' && d.agent_min == 6 && d.agent_max == 8 &&
          memcmp(d.root_key, root_pk, 32) == 0 && d.q_snd_id_len == 24 &&
          memcmp(d.q_snd_id, snd_id, 24) == 0 && memcmp(d.q_dh_public, dh, 32) == 0 &&
          d.q_mode == 'M' && d.q_min == 1 && d.q_max == 4 &&
          d.e2e_min == 3 && d.e2e_max == 3 && memcmp(d.e2e_key1, k1, 56) == 0 &&
          memcmp(d.e2e_key2, k2, 56) == 0 && !d.e2e_kem &&
          d.user_data_len == strlen(json) && memcmp(d.user_data, json, d.user_data_len) == 0,
          "own invitation decrypts and verifies");
    {
        char name[64];
        CHECK(smp_chat_link_profile_name(d.user_data, d.user_data_len, name, sizeof(name)) == 10 &&
              strcmp(name, "T-Deck \"1\"") == 0, "profile name from link user data");
    }

    /* 6. tampering */
    {
        uint8_t other[24];
        memcpy(other, snd_id, 24); other[0] ^= 1;
        CHECK(sl_decrypt(&l, other, 24, ef, sizeof(ef), eu, sizeof(eu), g_work, sizeof(g_work), &d) == SL_ERR_ADDRESS,
              "different sender id refused");
        CHECK(sl_decrypt(&l, snd_id, 23, ef, sizeof(ef), eu, sizeof(eu), g_work, sizeof(g_work), &d) == SL_ERR_ADDRESS,
              "truncated sender id refused");
    }
    ef[100] ^= 1;
    CHECK(sl_decrypt(&l, snd_id, 24, ef, sizeof(ef), eu, sizeof(eu), g_work, sizeof(g_work), &d) == SL_ERR_DECRYPT,
          "flipped ciphertext refused");
    memcpy(ef, ef0, sizeof(ef));
    CHECK(sl_decrypt(&l, snd_id, 24, ef, sizeof(ef) - 1, eu, sizeof(eu), g_work, sizeof(g_work), &d) == SL_ERR_DECRYPT,
          "truncated fixed data refused");
    CHECK(sl_decrypt(&l, snd_id, 24, ef, sizeof(ef), eu, 100, g_work, sizeof(g_work), &d) == SL_ERR_DECRYPT,
          "truncated user data refused");
    CHECK(sl_decrypt(&l, snd_id, 24, ef, sizeof(ef), eu, sizeof(eu), g_work, sizeof(g_work) - 1, &d) == SL_ERR_SIZE,
          "small work buffer refused");
    {
        sl_link_t l2 = l;
        l2.link_key[3] ^= 1;
        CHECK(sl_decrypt(&l2, snd_id, 24, ef, sizeof(ef), eu, sizeof(eu), g_work, sizeof(g_work), &d) == SL_ERR_HASH,
              "wrong hash refused (link key changed, box key kept)");
        /* a link with a changed key does not even decrypt */
        char t[300];
        strcpy(t, link);
        char *k = strchr(t, '/') ; k = strchr(k + 2, '/'); k = strchr(k + 1, '/') + 1;
        *k = (*k == 'A') ? 'B' : 'A';
        CHECK(parse(t, &l2) == SL_OK &&
              sl_decrypt(&l2, snd_id, 24, ef, sizeof(ef), eu, sizeof(eu), g_work, sizeof(g_work), &d) == SL_ERR_DECRYPT,
              "tampered link key: data does not decrypt");
    }
    tamper(l.sb_key, ef, sizeof(ef), 10);           /* inside the signature */
    CHECK(sl_decrypt(&l, snd_id, 24, ef, sizeof(ef), eu, sizeof(eu), g_work, sizeof(g_work), &d) == SL_ERR_SIGNATURE,
          "wrong fixed data signature refused");
    memcpy(ef, ef0, sizeof(ef));
    tamper(l.sb_key, ef, sizeof(ef), 200);          /* inside the fixed data: hash */
    CHECK(sl_decrypt(&l, snd_id, 24, ef, sizeof(ef), eu, sizeof(eu), g_work, sizeof(g_work), &d) == SL_ERR_HASH,
          "changed fixed data refused by the hash");
    memcpy(ef, ef0, sizeof(ef));
    tamper(l.sb_key, eu, sizeof(eu), 10);
    CHECK(sl_decrypt(&l, snd_id, 24, ef, sizeof(ef), eu, sizeof(eu), g_work, sizeof(g_work), &d) == SL_ERR_USER_SIG,
          "wrong user data signature refused");
    memcpy(eu, eu0, sizeof(eu));
    tamper(l.sb_key, eu, sizeof(eu), 80);           /* inside the profile JSON */
    CHECK(sl_decrypt(&l, snd_id, 24, ef, sizeof(ef), eu, sizeof(eu), g_work, sizeof(g_work), &d) == SL_ERR_USER_SIG,
          "changed profile refused by the signature");
    memcpy(eu, eu0, sizeof(eu));
    tamper(l.sb_key, eu, sizeof(eu), 0);            /* the padding length */
    CHECK(sl_decrypt(&l, snd_id, 24, ef, sizeof(ef), eu, sizeof(eu), g_work, sizeof(g_work), &d) != SL_OK,
          "changed padding length refused");
    memcpy(eu, eu0, sizeof(eu));
    CHECK(sl_decrypt(&l, snd_id, 24, ef, sizeof(ef), eu, sizeof(eu), g_work, sizeof(g_work), &d) == SL_OK,
          "restored data verifies again");

    /* 7. contact addresses and owners */
    static contact_t_ c;
    owner_spec_t ow[3];
    const char *pj = "{\"profile\":{\"displayName\":\"Bob\",\"fullName\":\"\"},\"business\":false}";
    make_contact(&c, "smp8.simplex.im", ow, 0, -1, pj, false);
    CHECK(parse(c.link, &l) == SL_OK && l.type == 'a', "contact link parses");
    e = sl_decrypt(&l, c.snd_id, 24, c.enc_fixed, SL_ENC_FIXED_LEN, c.enc_user, SL_ENC_USER_LEN, g_work, sizeof(g_work), &d);
    CHECK(e == SL_OK && d.mode == 'C' && d.q_mode == 'C' && d.direct && !d.ratchet_keys &&
          memcmp(d.q_dh_public, c.dh, 32) == 0 && memcmp(d.q_snd_id, c.snd_id, 24) == 0,
          "contact address decrypts and verifies");
    {
        char name[16];
        CHECK(smp_chat_link_profile_name(d.user_data, d.user_data_len, name, sizeof(name)) == 3 && strcmp(name, "Bob") == 0,
              "contact profile name");
    }
    /* the contact link id from the KDF (independent computation) */
    {
        uint8_t prk[64], k[56];
        crypto_kdf_hkdf_sha512_extract(prk, NULL, 0, c.link_key, 32);
        crypto_kdf_hkdf_sha512_expand(k, 56, "SimpleXContactLink", 18, prk);
        CHECK(memcmp(l.link_id, k, 24) == 0 && memcmp(l.sb_key, k + 24, 32) == 0, "contact KDF: link id and key");
    }
    /* the link's server must be one of the queue's hosts */
    {
        sl_link_t l2 = l;
        strcpy(l2.hosts[0], "smp9.simplex.im");
        CHECK(sl_decrypt(&l2, c.snd_id, 24, c.enc_fixed, SL_ENC_FIXED_LEN, c.enc_user, SL_ENC_USER_LEN, g_work, sizeof(g_work), &d) == SL_ERR_ADDRESS,
              "link host not among the queue hosts refused");
        /* an invitation link pointing at contact data */
        l2 = l;
        l2.type = 'i';
        CHECK(sl_decrypt(&l2, c.snd_id, 24, c.enc_fixed, SL_ENC_FIXED_LEN, c.enc_user, SL_ENC_USER_LEN, g_work, sizeof(g_work), &d) == SL_ERR_MODE,
              "contact data behind an invitation link refused");
    }
    ow[0] = (owner_spec_t){ .id = "o1", .signer = -1 };
    ow[1] = (owner_spec_t){ .id = "o2", .signer = 0 };
    make_contact(&c, "smp8.simplex.im", ow, 2, 1, pj, false);
    parse(c.link, &l);
    CHECK(sl_decrypt(&l, c.snd_id, 24, c.enc_fixed, SL_ENC_FIXED_LEN, c.enc_user, SL_ENC_USER_LEN, g_work, sizeof(g_work), &d) == SL_OK,
          "owner chain: user data signed by the second owner");
    ow[0] = (owner_spec_t){ .id = "o1", .signer = -1 };
    ow[1] = (owner_spec_t){ .id = "o2", .signer = 0, .bad = 1 };
    make_contact(&c, "smp8.simplex.im", ow, 2, 0, pj, false);
    parse(c.link, &l);
    CHECK(sl_decrypt(&l, c.snd_id, 24, c.enc_fixed, SL_ENC_FIXED_LEN, c.enc_user, SL_ENC_USER_LEN, g_work, sizeof(g_work), &d) == SL_ERR_OWNERS,
          "owner with a bad authorization refused");
    ow[0] = (owner_spec_t){ .id = "o1", .signer = -1 };
    ow[1] = (owner_spec_t){ .id = "o1", .signer = -1 };
    make_contact(&c, "smp8.simplex.im", ow, 2, -1, pj, false);
    parse(c.link, &l);
    CHECK(sl_decrypt(&l, c.snd_id, 24, c.enc_fixed, SL_ENC_FIXED_LEN, c.enc_user, SL_ENC_USER_LEN, g_work, sizeof(g_work), &d) == SL_ERR_OWNERS,
          "duplicate owner id refused");
    ow[0] = (owner_spec_t){ .id = "o1", .signer = -1 };
    make_contact(&c, "smp8.simplex.im", ow, 1, -1, pj, true);
    parse(c.link, &l);
    CHECK(sl_decrypt(&l, c.snd_id, 24, c.enc_fixed, SL_ENC_FIXED_LEN, c.enc_user, SL_ENC_USER_LEN, g_work, sizeof(g_work), &d) == SL_ERR_OWNERS,
          "owner key equal to the root key refused");
    {
        owner_spec_t o2[1] = { { .id = "o1", .signer = -1 } };
        make_contact(&c, "smp8.simplex.im", o2, 1, -1, pj, false);
        /* user data signed by a key that is neither root nor owner */
        uint8_t pk[32], sk[64];
        crypto_sign_keypair(pk, sk);
        parse(c.link, &l);
        tamper(l.sb_key, c.enc_user, SL_ENC_USER_LEN, 3);
        CHECK(sl_decrypt(&l, c.snd_id, 24, c.enc_fixed, SL_ENC_FIXED_LEN, c.enc_user, SL_ENC_USER_LEN, g_work, sizeof(g_work), &d) == SL_ERR_USER_SIG,
              "contact user data with a bad signature refused");
    }

    /* 8. compressed profile ('X' + zstd), as the apps send profiles over 10 KB */
    {
        static char big[12000];
        int m = snprintf(big, sizeof(big), "{\"profile\":{\"displayName\":\"Carol\",\"fullName\":\"\",\"image\":\"");
        memset(big + m, 'A', 11000);
        strcpy(big + m + 11000, "\"},\"business\":false}");
        size_t bl = strlen(big);
        static uint8_t z[13000];
        z[0] = 'X';
        size_t zl = ZSTD_compress(z + 1, sizeof(z) - 1, big, bl, 3);
        char name[16];
        CHECK(!ZSTD_isError(zl) && smp_chat_link_profile_name(z, zl + 1, name, sizeof(name)) == 5 &&
              strcmp(name, "Carol") == 0, "compressed profile name");
        z[5] ^= 0xff;
        CHECK(smp_chat_link_profile_name(z, zl + 1, name, sizeof(name)) == -1, "broken compressed profile refused");
        CHECK(smp_chat_link_profile_name((const uint8_t *)"{\"profile\":{}}", 14, name, sizeof(name)) == -1,
              "profile without a name");
        const char *ctl = "{\"profile\":{\"displayName\":\"a\\nb\\u0007c\"}}";
        CHECK(smp_chat_link_profile_name((const uint8_t *)ctl, strlen(ctl), name, sizeof(name)) == 5 &&
              strcmp(name, "a b c") == 0, "control characters in the name replaced");
        const char *utf = "{\"profile\":{\"displayName\":\"\xc3\xa4\xc3\xa4\xc3\xa4\"}}";
        char small[6];
        CHECK(smp_chat_link_profile_name((const uint8_t *)utf, strlen(utf), small, sizeof(small)) == 4,
              "long name cut at a character boundary");
    }

    /* 9. full invitation URI: upstream connectionRequest1 (ConnectionRequestTests.hs:272,
     * queue1Str and testE2ERatchetParamsStrUri) */
    {
        uint8_t kh[8], sid[8], dhs[64], x448[80];
        size_t khl = 0, sidl = 0, dhl = 0, xl = 0;
        sodium_base642bin(kh, sizeof(kh), "1234-w==", 8, NULL, &khl, NULL, sodium_base64_VARIANT_URLSAFE);
        sodium_base642bin(sid, sizeof(sid), "3456-w==", 8, NULL, &sidl, NULL, sodium_base64_VARIANT_URLSAFE);
        const char *dh_b64 = "MCowBQYDK2VuAyEAjiswwI3O/NlS8Fk3HJUW870EY2bAwmttMBsvRB9eV3o=";
        const char *x_b64 = "MEIwBQYDK2VvAzkAmKuSYeQ/m0SixPDS8Wq8VBaTS1cW+Lp0n0h4Diu+kUpR+qXx4SDJ32YGEFoGFGSbGPry5Ychr6U=";
        sodium_base642bin(dhs, sizeof(dhs), dh_b64, strlen(dh_b64), NULL, &dhl, NULL, sodium_base64_VARIANT_ORIGINAL);
        sodium_base642bin(x448, sizeof(x448), x_b64, strlen(x_b64), NULL, &xl, NULL, sodium_base64_VARIANT_ORIGINAL);
        const char *want =
            "simplex:/invitation#/?v=6-8&smp="
            "smp%3A%2F%2F1234-w%3D%3D%40smp.simplex.im%3A5223%2F3456-w%3D%3D%23%2F%3Fv%3D1-4"
            "%26dh%3DMCowBQYDK2VuAyEAjiswwI3O_NlS8Fk3HJUW870EY2bAwmttMBsvRB9eV3o%253D%26q%3Dm%26k%3Ds"
            "&e2e=v%3D3%26x3dh%3DMEIwBQYDK2VvAzkAmKuSYeQ_m0SixPDS8Wq8VBaTS1cW-Lp0n0h4Diu-kUpR-qXx4SDJ32YGEFoGFGSbGPry5Ychr6U%3D"
            "%2CMEIwBQYDK2VvAzkAmKuSYeQ_m0SixPDS8Wq8VBaTS1cW-Lp0n0h4Diu-kUpR-qXx4SDJ32YGEFoGFGSbGPry5Ychr6U%3D";
        char uri[1024];
        int n = sl_format_invitation_uri("smp.simplex.im", NULL, 5223, kh, khl, sid, sidl, dhs + 12,
                                         x448 + 12, x448 + 12, uri, sizeof(uri));
        CHECK(khl == 4 && sidl == 4 && dhl == 44 && xl == 68 && n == (int)strlen(want) &&
              strcmp(uri, want) == 0, "full invitation URI matches upstream connectionRequest1");
        /* Phone 34: two hosts, upstream queue1Uri with "&srv=" (an SMPServer
         * of several hosts for client versions from 1) */
        char two[1024], wtwo[1024];
        const char *cut = strstr(want, "&e2e=");
        snprintf(wtwo, sizeof(wtwo), "%.*s%%26srv%%3D%s%s", (int)(cut - want), want, ONION_HOST, cut);
        CHECK(sl_format_invitation_uri("smp.simplex.im", ONION_HOST, 5223, kh, khl, sid, sidl, dhs + 12,
                                       x448 + 12, x448 + 12, two, sizeof(two)) == (int)strlen(wtwo) &&
              strcmp(two, wtwo) == 0, "full invitation URI with an onion host: \"srv=\" behind the queue's query");
        CHECK(sl_format_invitation_uri("smp.simplex.im", NULL, 5223, kh, khl, sid, sidl, dhs + 12,
                                       x448 + 12, x448 + 12, uri, 100) == -1 && uri[0] == '\0',
              "full invitation URI: too small a buffer refused");
    }

    printf("%s (%d failed)\n", g_fail ? "FAIL" : "PASS", g_fail);
    return g_fail ? 1 : 0;
}
