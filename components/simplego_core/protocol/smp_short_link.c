/**
 * SimpleGo - smp_short_link.c
 * SimpleX short links: parse, derive keys, verify and decrypt link data,
 * build the device's own one-time invitation link data.
 * See smp_short_link.h for the formats.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "smp_short_link.h"
#include "smp_cmd.h"         /* smp_onion_allowed */

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "sodium.h"
#include <wolfssl/wolfcrypt/settings.h>
#include <wolfssl/wolfcrypt/sha3.h>

/* Versions the device writes into its own invitation: agent 6 to 8 (as
 * SMP_AGENT_VERSION_MIN/MAX), SMP client 1 to 4 with the "sender can
 * secure" flag (as the apps write it), e2e 3 (PQ ratchet header) */
#define OWN_AGENT_MIN   6
#define OWN_AGENT_MAX   8
#define OWN_CLIENT_MIN  1
#define OWN_CLIENT_MAX  4
#define OWN_E2E_MIN     3
#define OWN_E2E_MAX     3

static const uint8_t SPKI_ED25519[12] = {0x30,0x2a,0x30,0x05,0x06,0x03,0x2b,0x65,0x70,0x03,0x21,0x00};
static const uint8_t SPKI_X25519[12]  = {0x30,0x2a,0x30,0x05,0x06,0x03,0x2b,0x65,0x6e,0x03,0x21,0x00};
static const uint8_t SPKI_X448[12]    = {0x30,0x42,0x30,0x05,0x06,0x03,0x2b,0x65,0x6f,0x03,0x39,0x00};

const char *sl_err_str(sl_err_t e)
{
    switch (e) {
    case SL_OK:            return "OK";
    case SL_ERR_FORMAT:    return "Not a SimpleX short link";
    case SL_ERR_TYPE:      return "Group and channel links are not supported";
    case SL_ERR_SERVER:    return "Link server unknown (no key hash)";
    case SL_ERR_DECRYPT:   return "Link data does not match the link";
    case SL_ERR_PARSE:     return "Link data malformed";
    case SL_ERR_HASH:      return "Link data does not match the link";
    case SL_ERR_SIGNATURE: return "Link data signature invalid";
    case SL_ERR_USER_SIG:  return "Link profile signature invalid";
    case SL_ERR_OWNERS:    return "Link owners invalid";
    case SL_ERR_ADDRESS:   return "Link points to a different address";
    case SL_ERR_MODE:      return "Link data of the wrong kind";
    case SL_ERR_SIZE:      return "Link data too large";
    }
    return "Link error";
}

/* ---------------- hashes and KDF ---------------- */

void sl_sha3_256(const uint8_t *in, size_t len, uint8_t out[32])
{
    wc_Sha3 s;
    wc_InitSha3_256(&s, NULL, INVALID_DEVID);
    wc_Sha3_256_Update(&s, in, (word32)len);
    wc_Sha3_256_Final(&s, out);
    wc_Sha3_256_Free(&s);
}

void sl_sender_id(const uint8_t *corr_id, size_t len, uint8_t out[24])
{
    uint8_t h[48];
    wc_Sha3 s;
    wc_InitSha3_384(&s, NULL, INVALID_DEVID);
    wc_Sha3_384_Update(&s, corr_id, (word32)len);
    wc_Sha3_384_Final(&s, h);
    wc_Sha3_384_Free(&s);
    memcpy(out, h, 24);
    sodium_memzero(h, sizeof(h));
}

/* HKDF-SHA512 with an empty salt */
static void hkdf512(const uint8_t *ikm, size_t ikm_len, const char *info,
                    uint8_t *out, size_t out_len)
{
    uint8_t prk[crypto_kdf_hkdf_sha512_KEYBYTES];
    crypto_kdf_hkdf_sha512_extract(prk, NULL, 0, ikm, ikm_len);
    crypto_kdf_hkdf_sha512_expand(out, out_len, info, strlen(info), prk);
    sodium_memzero(prk, sizeof(prk));
}

static void derive_keys(sl_link_t *l)
{
    if (l->type == 'i') {
        hkdf512(l->link_key, SL_KEY_LEN, "SimpleXInvLink", l->sb_key, SL_KEY_LEN);
    } else {
        uint8_t k[56];
        hkdf512(l->link_key, SL_KEY_LEN, "SimpleXContactLink", k, sizeof(k));
        memcpy(l->link_id, k, SL_LINK_ID_LEN);
        memcpy(l->sb_key, k + SL_LINK_ID_LEN, SL_KEY_LEN);
        sodium_memzero(k, sizeof(k));
    }
}

/* ---------------- preset servers ---------------- */

/* The preset servers of the SimpleX apps (simplex-chat 7.1.5,
 * Simplex.Chat.Operators.Presets: allPresetServers). Links to these servers
 * leave out the port and the key hash. */
static const struct { const char *host; const char *key_hash; } PRESETS[] = {
    /* SimpleX Chat, enabled */
    {"smp8.simplex.im",  "0YuTwO05YJWS8rkjn9eLJDjQhFKvIYd8d4xG8X1blIU"},
    {"smp9.simplex.im",  "SkIkI6EPd2D63F4xFKfHk7I1UGZVNn6k1QWZ5rcyr6w"},
    {"smp10.simplex.im", "6iIcWT_dF2zN_w5xzZEY7HI2Prbh3ldP07YTyDexPjE"},
    {"smp11.simplex.im", "1OwYGt-yqOfe2IyVHhxz3ohqo3aCCMjtB-8wn4X_aoY"},
    {"smp12.simplex.im", "UkMFNAXLXeAAe0beCa4w6X_zp18PwxSaSjY17BKUGXQ"},
    {"smp14.simplex.im", "enEkec4hlR3UtKx2NMpOUK_K4ZuDxjWBO1d9Y4YXVaA"},
    {"smp15.simplex.im", "h--vW7ZSkXPeOUpfxlFGgauQmXNFOzGoizak7Ult7cw"},
    {"smp16.simplex.im", "hejn2gVIqNU6xjtGM3OwQeuk8ZEbDXVJXAlnSBJBWUA"},
    {"smp17.simplex.im", "ZKe4uxF4Z_aLJJOEsC-Y6hSkXgQS5-oc442JQGkyP8M"},
    {"smp18.simplex.im", "PtsqghzQKU83kYTlQ1VKg996dW4Cw4x_bvpKmiv8uns"},
    {"smp19.simplex.im", "N_McQS3F9TGoh4ER0QstUf55kGnNSd-wXfNPZ7HukcM"},
    /* SimpleX Chat, disabled by default */
    {"smp4.simplex.im",  "u2dS9sG8nMNURyZwqASV4yROM28Er0luVTx5X1CsMrU"},
    {"smp5.simplex.im",  "hpq7_4gGJiilmz5Rf-CswuU5kZGkm_zOIooSw6yALRg"},
    {"smp6.simplex.im",  "PQUV2eL0t7OStZOoAsPEV2QYWt4-xilbakvGUGOItUo"},
    /* Flux */
    {"smp1.simplexonflux.com", "xQW_ufMkGE20UrTlBl8QqceG1tbuylXhr9VOLPyRJmw"},
    {"smp2.simplexonflux.com", "LDnWZVlAUInmjmdpQQoIo6FUinRXGe0q3zi5okXDE4s"},
    {"smp3.simplexonflux.com", "1jne379u7IDJSxAvXbWb_JgoE7iabcslX0LBF22Rej0"},
    {"smp4.simplexonflux.com", "xmAmqj75I9mWrUihLUlI0ZuNLXlIwFIlHRq5Pb6cHAU"},
    {"smp5.simplexonflux.com", "rWvBYyTamuRCBYb_KAn-nsejg879ndhiTg5Sq3k0xWA"},
    {"smp6.simplexonflux.com", "PN7-uqLBToqlf1NxHEaiL35lV2vBpXq8Nj8BW11bU48"},
    /* test server of the apps */
    {"smp7.simplex.im",  "8Af90NX2TTkKEJAF1RCg69P_Odg2Z-6_J6DOKUqK3rQ"},
};

/* strict base64url (or base64), padding allowed only at the end;
 * returns the length or -1 */
static int b64_decode(const char *s, size_t n, uint8_t *out, size_t cap)
{
    while (n > 0 && s[n - 1] == '=') n--;
    uint32_t acc = 0;
    int bits = 0;
    size_t j = 0;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        int v;
        if (c >= 'A' && c <= 'Z') v = c - 'A';
        else if (c >= 'a' && c <= 'z') v = c - 'a' + 26;
        else if (c >= '0' && c <= '9') v = c - '0' + 52;
        else if (c == '-' || c == '+') v = 62;
        else if (c == '_' || c == '/') v = 63;
        else return -1;
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (j >= cap) return -1;
            out[j++] = (uint8_t)(acc >> bits);
        }
    }
    if (bits >= 6) return -1;                       /* a lone trailing char */
    if (bits > 0 && (acc & ((1u << bits) - 1))) return -1;  /* non-zero tail bits */
    return (int)j;
}

static int b64_encode(const uint8_t *in, size_t n, char *out, size_t cap)
{
    static const char A[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    size_t j = 0;
    for (size_t i = 0; i < n; i += 3) {
        uint32_t t = (uint32_t)in[i] << 16;
        if (i + 1 < n) t |= (uint32_t)in[i + 1] << 8;
        if (i + 2 < n) t |= in[i + 2];
        size_t k = (n - i >= 3) ? 4 : (n - i == 2 ? 3 : 2);
        for (size_t m = 0; m < k; m++) {
            if (j + 1 >= cap) return -1;
            out[j++] = A[(t >> (18 - 6 * m)) & 0x3f];
        }
    }
    if (j >= cap) return -1;
    out[j] = '\0';
    return (int)j;
}

bool sl_preset_key_hash(const char *host, uint8_t key_hash[32])
{
    for (size_t i = 0; i < sizeof(PRESETS) / sizeof(PRESETS[0]); i++) {
        if (strcmp(PRESETS[i].host, host) == 0) {
            const char *k = PRESETS[i].key_hash;
            return b64_decode(k, strlen(k), key_hash, 32) == 32;
        }
    }
    return false;
}

const char *sl_use_host(const sl_link_t *l)
{
    const char *plain = NULL;
    for (int i = 0; i < l->n_hosts; i++) {
        size_t n = strlen(l->hosts[i]);
        bool onion = n >= 6 && strcmp(l->hosts[i] + n - 6, ".onion") == 0;
        if (onion && smp_onion_allowed()) return l->hosts[i];
        if (!onion && !plain) plain = l->hosts[i];
    }
    return plain;
}

/* ---------------- link string ---------------- */

static int hexv(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* percent-decode s[0..n) into out; returns the length or -1 */
static int pct_decode(const char *s, size_t n, char *out, size_t cap)
{
    size_t j = 0;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (c == '%') {
            if (i + 2 >= n) return -1;
            int h = hexv(s[i + 1]), l = hexv(s[i + 2]);
            if (h < 0 || l < 0) return -1;
            c = (char)(h * 16 + l);
            i += 2;
        }
        if (j + 1 >= cap) return -1;
        out[j++] = c;
    }
    out[j] = '\0';
    return (int)j;
}

static bool valid_host(const char *h)
{
    if (!*h) return false;
    for (const char *p = h; *p; p++) {
        char c = *p;
        if (!(isalnum((unsigned char)c) || c == '.' || c == '-' || c == '_' || c == ':' ||
              c == '[' || c == ']')) return false;
    }
    return true;
}

static bool add_host(sl_link_t *l, const char *h, size_t n)
{
    if (n == 0 || n >= SL_HOST_MAX || l->n_hosts >= SL_MAX_HOSTS) return false;
    char *d = l->hosts[l->n_hosts];
    for (size_t i = 0; i < n; i++) d[i] = (char)tolower((unsigned char)h[i]);
    d[n] = '\0';
    if (!valid_host(d)) return false;
    l->n_hosts++;
    return true;
}

sl_err_t sl_parse(const char *s, size_t len, sl_link_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!s) return SL_ERR_FORMAT;
    while (len > 0 && isspace((unsigned char)s[0])) { s++; len--; }
    while (len > 0 && isspace((unsigned char)s[len - 1])) len--;
    if (len > 1024) return SL_ERR_FORMAT;

    const char *p = s, *end = s + len;
    if (len > 8 && strncmp(p, "https://", 8) == 0) {
        p += 8;
        const char *h = p;
        while (p < end && *p != '/' && *p != '?' && *p != '#') p++;
        if (p >= end || *p != '/') return SL_ERR_FORMAT;
        /* a port in the authority is not part of the format */
        if (!add_host(out, h, (size_t)(p - h))) return SL_ERR_FORMAT;
    } else if (len > 8 && strncmp(p, "simplex:", 8) == 0) {
        p += 8;
        if (p >= end || *p != '/') return SL_ERR_FORMAT;
    } else {
        return SL_ERR_FORMAT;
    }
    p++;                                            /* '/' */
    if (p >= end) return SL_ERR_FORMAT;
    char t = *p++;
    if (t != 'i' && t != 'a' && t != 'c' && t != 'g' && t != 'r') return SL_ERR_FORMAT;
    if (p < end && *p == '/') p++;
    if (p >= end || *p != '#') return SL_ERR_FORMAT;
    p++;
    out->type = t;

    /* fragment: [linkId '/'] key, up to '?' */
    const char *q = p;
    while (q < end && *q != '?') q++;
    const char *slash = memchr(p, '/', (size_t)(q - p));
    if (t == 'i') {
        if (!slash) return SL_ERR_FORMAT;
        if (b64_decode(p, (size_t)(slash - p), out->link_id, SL_LINK_ID_LEN) != SL_LINK_ID_LEN)
            return SL_ERR_FORMAT;
        p = slash + 1;
    } else if (slash) {
        return SL_ERR_FORMAT;
    }
    if (b64_decode(p, (size_t)(q - p), out->link_key, SL_KEY_LEN) != SL_KEY_LEN)
        return SL_ERR_FORMAT;

    /* query: h, p, c (other parameters ignored) */
    bool has_kh = false, has_port = false;
    if (q < end) {
        p = q + 1;
        while (p < end) {
            const char *a = p;
            while (p < end && *p != '&') p++;
            const char *eq = memchr(a, '=', (size_t)(p - a));
            if (eq) {
                char val[SL_MAX_HOSTS * SL_HOST_MAX + 16];
                int vn = pct_decode(eq + 1, (size_t)(p - eq - 1), val, sizeof(val));
                if (vn < 0) return SL_ERR_FORMAT;
                size_t kn = (size_t)(eq - a);
                if (kn == 1 && a[0] == 'h') {
                    const char *v = val;
                    while (*v) {
                        const char *c = strchr(v, ',');
                        size_t n = c ? (size_t)(c - v) : strlen(v);
                        if (!add_host(out, v, n)) return SL_ERR_FORMAT;
                        v += n + (c ? 1 : 0);
                    }
                } else if (kn == 1 && a[0] == 'p') {
                    if (vn == 0 || vn > 5) return SL_ERR_FORMAT;
                    unsigned long port = 0;
                    for (int i = 0; i < vn; i++) {
                        if (!isdigit((unsigned char)val[i])) return SL_ERR_FORMAT;
                        port = port * 10 + (unsigned long)(val[i] - '0');
                    }
                    if (port == 0 || port > 65535) return SL_ERR_FORMAT;
                    out->port = (uint16_t)port;
                    has_port = true;
                } else if (kn == 1 && a[0] == 'c') {
                    if (b64_decode(val, (size_t)vn, out->key_hash, 32) != 32) return SL_ERR_FORMAT;
                    has_kh = true;
                }
            }
            if (p < end) p++;
        }
    }
    if (out->n_hosts == 0) return SL_ERR_FORMAT;
    if (t != 'i' && t != 'a') return SL_ERR_TYPE;
    if (!has_port) out->port = SL_DEFAULT_PORT;
    if (!has_kh) {
        if (!sl_preset_key_hash(out->hosts[0], out->key_hash)) return SL_ERR_SERVER;
        out->preset = true;
    }
    if (!sl_use_host(out)) return SL_ERR_SERVER;
    derive_keys(out);
    return SL_OK;
}

static bool link_ok(const char *s, size_t n)
{
    sl_link_t l;
    bool ok = sl_parse(s, n, &l) == SL_OK;
    sodium_memzero(&l, sizeof(l));
    return ok;
}

bool sl_find(const char *text, size_t *off, size_t *len)
{
    if (!text) return false;
    for (const char *p = text; *p; p++) {
        if (strncmp(p, "https://", 8) != 0 && strncmp(p, "simplex:/", 9) != 0) continue;
        if (p > text && !isspace((unsigned char)p[-1]) && p[-1] != '(' && p[-1] != '<') continue;
        size_t n = 0;
        while (p[n] && !isspace((unsigned char)p[n]) && n <= 1024) n++;
        /* a link at the end of a sentence or in brackets */
        bool ok = link_ok(p, n);
        while (!ok && n > 0 && strchr(".,;:!?)>\"'", p[n - 1])) {
            n--;
            ok = link_ok(p, n);
        }
        if (ok) {
            *off = (size_t)(p - text);
            *len = n;
            return true;
        }
    }
    return false;
}

/* ---------------- binary reader ---------------- */

typedef struct {
    const uint8_t *p;
    size_t n, i;
    bool err;
} rd_t;

static bool rd_need(rd_t *r, size_t k)
{
    if (r->err || r->n - r->i < k) { r->err = true; return false; }
    return true;
}

static uint8_t rd_u8(rd_t *r)
{
    if (!rd_need(r, 1)) return 0;
    return r->p[r->i++];
}

static uint16_t rd_u16(rd_t *r)
{
    if (!rd_need(r, 2)) return 0;
    uint16_t v = (uint16_t)((r->p[r->i] << 8) | r->p[r->i + 1]);
    r->i += 2;
    return v;
}

static const uint8_t *rd_take(rd_t *r, size_t k)
{
    if (!rd_need(r, k)) return NULL;
    const uint8_t *q = r->p + r->i;
    r->i += k;
    return q;
}

static const uint8_t *rd_short(rd_t *r, size_t *len)
{
    *len = rd_u8(r);
    return rd_take(r, *len);
}

static const uint8_t *rd_large(rd_t *r, size_t *len)
{
    *len = rd_u16(r);
    return rd_take(r, *len);
}

static int rd_peek(rd_t *r)
{
    if (r->err || r->i >= r->n) return -1;
    return r->p[r->i];
}

/* shortString SPKI of a known algorithm; copies the raw key */
static bool rd_spki(rd_t *r, const uint8_t hdr[12], size_t key_len, uint8_t *key)
{
    size_t n;
    const uint8_t *s = rd_short(r, &n);
    if (!s || n != 12 + key_len || memcmp(s, hdr, 12) != 0) { r->err = true; return false; }
    memcpy(key, s + 12, key_len);
    return true;
}

/* SMPServer: hosts (NonEmpty), port, key hash */
static bool rd_server(rd_t *r, char hosts[][SL_HOST_MAX], uint8_t *n_hosts)
{
    uint8_t cnt = rd_u8(r);
    if (cnt == 0) { r->err = true; return false; }
    if (n_hosts) *n_hosts = 0;
    for (uint8_t i = 0; i < cnt; i++) {
        size_t n;
        const uint8_t *h = rd_short(r, &n);
        if (!h) return false;
        if (hosts && n_hosts && *n_hosts < SL_MAX_HOSTS && n < SL_HOST_MAX) {
            for (size_t k = 0; k < n; k++)
                hosts[*n_hosts][k] = (char)tolower(h[k]);
            hosts[*n_hosts][n] = '\0';
            (*n_hosts)++;
        }
    }
    size_t n;
    rd_short(r, &n);                                /* port */
    rd_short(r, &n);                                /* key hash */
    return !r->err;
}

/* VersionRange: two Word16, min <= max */
static bool rd_vrange(rd_t *r, uint16_t *lo, uint16_t *hi)
{
    *lo = rd_u16(r);
    *hi = rd_u16(r);
    if (r->err || *lo > *hi) { r->err = true; return false; }
    return true;
}

/* ConnReqUriData; the first queue goes to d */
static bool rd_conn_req_data(rd_t *r, sl_data_t *d, char q_hosts[][SL_HOST_MAX], uint8_t *q_n_hosts)
{
    uint16_t lo, hi;
    if (!rd_vrange(r, &lo, &hi)) return false;
    uint8_t nq = rd_u8(r);
    if (nq == 0) { r->err = true; return false; }
    for (uint8_t q = 0; q < nq; q++) {
        uint16_t cmin, cmax;
        if (!rd_vrange(r, &cmin, &cmax)) return false;
        if (!rd_server(r, q == 0 ? q_hosts : NULL, q == 0 ? q_n_hosts : NULL)) return false;
        size_t sn;
        const uint8_t *sid = rd_short(r, &sn);
        uint8_t dh[32];
        if (!sid || !rd_spki(r, SPKI_X25519, 32, dh)) return false;
        char mode = 'C';                            /* no mode: a contact queue */
        int c = rd_peek(r);
        if (c == 'M' || c == 'C') { mode = (char)c; r->i++; }
        else if (c == 'T') { mode = 'M'; r->i++; }
        else if (c == 'F') { mode = 'C'; r->i++; }
        if (q == 0) {
            if (sn == 0 || sn > SL_MAX_QUEUE_ID) { r->err = true; return false; }
            d->q_min = cmin;
            d->q_max = cmax;
            memcpy(d->q_snd_id, sid, sn);
            d->q_snd_id_len = (uint8_t)sn;
            memcpy(d->q_dh_public, dh, 32);
            d->q_mode = mode;
        }
    }
    /* client data: Maybe Large */
    uint8_t m = rd_u8(r);
    if (m == '1') { size_t n; rd_large(r, &n); }
    else if (m != '0') r->err = true;
    return !r->err;
}

/* E2E ratchet params of an invitation */
static bool rd_e2e(rd_t *r, sl_data_t *d)
{
    if (!rd_vrange(r, &d->e2e_min, &d->e2e_max)) return false;
    if (!rd_spki(r, SPKI_X448, 56, d->e2e_key1)) return false;
    if (!rd_spki(r, SPKI_X448, 56, d->e2e_key2)) return false;
    uint8_t m = rd_u8(r);
    if (m == '1') {
        size_t n;
        uint8_t k = rd_u8(r);
        if (k == 'P') { rd_large(r, &n); }
        else if (k == 'A') { rd_large(r, &n); rd_large(r, &n); }
        else r->err = true;
        d->e2e_kem = !r->err;
    } else if (m != '0') {
        r->err = true;
    }
    return !r->err;
}

/* ---------------- decrypt and verify ---------------- */

/* The link data box (sbEncrypt in simplexmq) is NaCl crypto_box with the
 * 32-byte key in place of the DH secret: secretbox under HSalsa20(key, 0).
 * Not crypto_secretbox with the key itself. */
static void box_key(const uint8_t *key, uint8_t out[crypto_secretbox_KEYBYTES])
{
    static const uint8_t zero[16] = {0};
    crypto_core_hsalsa20(out, zero, key, NULL);
}

/* nonce || box -> unpadded plaintext in out; returns its length or -1 */
static int open_part(const uint8_t *key, const uint8_t *enc, size_t enc_len,
                     size_t pad_len, uint8_t *out)
{
    if (enc_len != 24 + crypto_secretbox_MACBYTES + pad_len) return -1;
    uint8_t k[crypto_secretbox_KEYBYTES];
    box_key(key, k);
    int rc = crypto_secretbox_open_easy(out, enc + 24, enc_len - 24, enc, k);
    sodium_memzero(k, sizeof(k));
    if (rc != 0) return -1;
    size_t n = ((size_t)out[0] << 8) | out[1];
    if (n > pad_len - 2) return -1;
    memmove(out, out + 2, n);
    return (int)n;
}

/* signature (shortString 64) || data */
static bool split_sig(const uint8_t *p, size_t n, const uint8_t **sig,
                      const uint8_t **data, size_t *data_len)
{
    if (n < 65 || p[0] != 64) return false;
    *sig = p + 1;
    *data = p + 65;
    *data_len = n - 65;
    return true;
}

static bool verify(const uint8_t *pk, const uint8_t *sig, const uint8_t *m, size_t n)
{
    return crypto_sign_verify_detached(sig, m, (unsigned long long)n, pk) == 0;
}

#define MAX_OWNERS 16

typedef struct {
    const uint8_t *id;
    size_t id_len;
    uint8_t key[32];
    const uint8_t *key_spki;                        /* 44 bytes */
    const uint8_t *sig;                             /* 64 bytes */
} owner_t;

/* skip a ConnShortLink (binary) */
static bool rd_skip_short_link(rd_t *r)
{
    size_t n;
    uint8_t m = rd_u8(r);
    if (m == 'I') {
        if (!rd_server(r, NULL, NULL)) return false;
        rd_short(r, &n);
        rd_short(r, &n);
    } else if (m == 'C') {
        uint8_t ct = rd_u8(r);
        if (ct != 'A' && ct != 'C' && ct != 'G' && ct != 'R') r->err = true;
        if (!rd_server(r, NULL, NULL)) return false;
        rd_short(r, &n);
    } else {
        r->err = true;
    }
    return !r->err;
}

static const uint8_t *rd_user_link_data(rd_t *r, size_t *len)
{
    if (rd_peek(r) == 0xFF) {
        r->i++;
        return rd_large(r, len);
    }
    return rd_short(r, len);
}

static sl_err_t check_owners(const uint8_t *root, const owner_t *o, int n)
{
    for (int i = 0; i < n; i++) {
        if (memcmp(o[i].key, root, 32) == 0) return SL_ERR_OWNERS;
        bool signed_ok = false;
        uint8_t msg[255 + 44];
        memcpy(msg, o[i].id, o[i].id_len);
        memcpy(msg + o[i].id_len, o[i].key_spki, 44);
        size_t mlen = o[i].id_len + 44;
        if (verify(root, o[i].sig, msg, mlen)) signed_ok = true;
        for (int j = 0; j < i; j++) {
            if ((o[j].id_len == o[i].id_len && memcmp(o[j].id, o[i].id, o[i].id_len) == 0) ||
                memcmp(o[j].key, o[i].key, 32) == 0)
                return SL_ERR_OWNERS;
            if (!signed_ok && verify(o[j].key, o[i].sig, msg, mlen)) signed_ok = true;
        }
        if (!signed_ok) return SL_ERR_OWNERS;
    }
    return SL_OK;
}

sl_err_t sl_decrypt(const sl_link_t *link,
                    const uint8_t *snd_id, size_t snd_id_len,
                    const uint8_t *enc_fixed, size_t enc_fixed_len,
                    const uint8_t *enc_user, size_t enc_user_len,
                    uint8_t *work, size_t work_cap, sl_data_t *out)
{
    memset(out, 0, sizeof(*out));
    if (work_cap < SL_WORK_LEN) return SL_ERR_SIZE;
    uint8_t *fp = work, *up = work + SL_FIXED_PAD_LEN;
    int fn = open_part(link->sb_key, enc_fixed, enc_fixed_len, SL_FIXED_PAD_LEN, fp);
    if (fn < 0) return SL_ERR_DECRYPT;
    int un = open_part(link->sb_key, enc_user, enc_user_len, SL_USER_PAD_LEN, up);
    if (un < 0) return SL_ERR_DECRYPT;

    const uint8_t *sig1, *fd, *sig2, *md;
    size_t fd_len, md_len;
    if (!split_sig(fp, (size_t)fn, &sig1, &fd, &fd_len)) return SL_ERR_PARSE;
    if (!split_sig(up, (size_t)un, &sig2, &md, &md_len)) return SL_ERR_PARSE;

    /* fixed data */
    char q_hosts[SL_MAX_HOSTS][SL_HOST_MAX];
    uint8_t q_n_hosts = 0;
    rd_t r = { fd, fd_len, 0, false };
    if (!rd_vrange(&r, &out->agent_min, &out->agent_max)) return SL_ERR_PARSE;
    if (!rd_spki(&r, SPKI_ED25519, 32, out->root_key)) return SL_ERR_PARSE;
    out->mode = (char)rd_u8(&r);
    if (out->mode != 'I' && out->mode != 'C') return SL_ERR_PARSE;
    if (!rd_conn_req_data(&r, out, q_hosts, &q_n_hosts)) return SL_ERR_PARSE;
    if (out->mode == 'I' && !rd_e2e(&r, out)) return SL_ERR_PARSE;
    /* linkEntityId and any later extension are ignored */

    /* user data */
    owner_t owners[MAX_OWNERS];
    int n_owners = 0;
    rd_t u = { md, md_len, 0, false };
    char umode = (char)rd_u8(&u);
    uint16_t ulo, uhi;
    if (!rd_vrange(&u, &ulo, &uhi)) return SL_ERR_PARSE;
    if (umode == 'I') {
        out->user_data = rd_user_link_data(&u, &out->user_data_len);
    } else if (umode == 'C') {
        uint8_t b = rd_u8(&u);
        if (b != 'T' && b != 'F') return SL_ERR_PARSE;
        out->direct = (b == 'T');
        uint8_t no = rd_u8(&u);
        if (no > MAX_OWNERS) return SL_ERR_OWNERS;
        for (uint8_t i = 0; i < no; i++) {
            size_t wn;
            const uint8_t *w = rd_short(&u, &wn);
            if (!w) return SL_ERR_PARSE;
            rd_t ow = { w, wn, 0, false };
            owner_t *o = &owners[n_owners];
            o->id = rd_short(&ow, &o->id_len);
            size_t kn;
            const uint8_t *ks = rd_short(&ow, &kn);
            size_t sn;
            o->sig = rd_short(&ow, &sn);
            if (ow.err || !o->id || !ks || kn != 44 || memcmp(ks, SPKI_ED25519, 12) != 0 ||
                !o->sig || sn != 64)
                return SL_ERR_PARSE;
            o->key_spki = ks;
            memcpy(o->key, ks + 12, 32);
            n_owners++;
        }
        uint8_t nr = rd_u8(&u);
        for (uint8_t i = 0; i < nr; i++)
            if (!rd_skip_short_link(&u)) return SL_ERR_PARSE;
        out->user_data = rd_user_link_data(&u, &out->user_data_len);
        if (rd_peek(&u) == '1') out->ratchet_keys = true;
    } else {
        return SL_ERR_PARSE;
    }
    if (u.err || !out->user_data) return SL_ERR_PARSE;

    /* hash and signatures */
    uint8_t h[32];
    sl_sha3_256(fd, fd_len, h);
    if (sodium_memcmp(h, link->link_key, 32) != 0) return SL_ERR_HASH;
    if (!verify(out->root_key, sig1, fd, fd_len)) return SL_ERR_SIGNATURE;
    if (umode == 'I') {
        if (!verify(out->root_key, sig2, md, md_len)) return SL_ERR_USER_SIG;
    } else {
        sl_err_t e = check_owners(out->root_key, owners, n_owners);
        if (e != SL_OK) return e;
        bool ok = verify(out->root_key, sig2, md, md_len);
        for (int i = 0; !ok && i < n_owners; i++)
            ok = verify(owners[i].key, sig2, md, md_len);
        if (!ok) return SL_ERR_USER_SIG;
    }

    /* kind and address */
    char want = (link->type == 'i') ? 'I' : 'C';
    if (out->mode != want || umode != want) return SL_ERR_MODE;
    if (want == 'I' && out->q_mode != 'M') return SL_ERR_MODE;
    if (want == 'C' && out->q_mode != 'C') return SL_ERR_MODE;
    bool host_ok = false;
    for (int i = 0; i < q_n_hosts; i++)
        if (strcmp(q_hosts[i], link->hosts[0]) == 0) host_ok = true;
    if (!host_ok) return SL_ERR_ADDRESS;
    if (snd_id_len != out->q_snd_id_len || memcmp(snd_id, out->q_snd_id, snd_id_len) != 0)
        return SL_ERR_ADDRESS;
    return SL_OK;
}

/* ---------------- own invitation ---------------- */

typedef struct {
    uint8_t *p;
    size_t cap, n;
    bool err;
} wr_t;

static void w_bytes(wr_t *w, const void *b, size_t n)
{
    if (w->err || w->cap - w->n < n) { w->err = true; return; }
    memcpy(w->p + w->n, b, n);
    w->n += n;
}

static void w_u8(wr_t *w, uint8_t v) { w_bytes(w, &v, 1); }

static void w_u16(wr_t *w, uint16_t v)
{
    uint8_t b[2] = { (uint8_t)(v >> 8), (uint8_t)v };
    w_bytes(w, b, 2);
}

static void w_short(wr_t *w, const void *b, size_t n)
{
    if (n > 255) { w->err = true; return; }
    w_u8(w, (uint8_t)n);
    w_bytes(w, b, n);
}

static void w_spki(wr_t *w, const uint8_t hdr[12], const uint8_t *key, size_t key_len)
{
    w_u8(w, (uint8_t)(12 + key_len));
    w_bytes(w, hdr, 12);
    w_bytes(w, key, key_len);
}

/* pad(sig || data) and seal into out (nonce || box) */
static sl_err_t seal_part(const uint8_t *key, const uint8_t *sk, const uint8_t *data,
                          size_t data_len, size_t pad_len, uint8_t *pad, uint8_t *out)
{
    size_t m = 1 + 64 + data_len;
    if (m > pad_len - 2) return SL_ERR_SIZE;
    pad[0] = (uint8_t)(m >> 8);
    pad[1] = (uint8_t)m;
    pad[2] = 64;
    crypto_sign_detached(pad + 3, NULL, data, (unsigned long long)data_len, sk);
    memmove(pad + 67, data, data_len);
    memset(pad + 2 + m, '#', pad_len - 2 - m);
    randombytes_buf(out, 24);
    uint8_t k[crypto_secretbox_KEYBYTES];
    box_key(key, k);
    crypto_secretbox_easy(out + 24, pad, pad_len, out, k);
    sodium_memzero(k, sizeof(k));
    return SL_OK;
}

sl_err_t sl_encode_invitation(const sl_own_inv_t *in, uint8_t link_key[SL_KEY_LEN],
                              uint8_t *enc_fixed, uint8_t *enc_user,
                              uint8_t *work, size_t work_cap)
{
    if (work_cap < SL_USER_PAD_LEN || in->snd_id_len == 0 || in->snd_id_len > SL_MAX_QUEUE_ID ||
        strlen(in->host) >= SL_HOST_MAX)
        return SL_ERR_SIZE;

    /* fixed data, built after room for the signature */
    uint8_t *fd = work + 67;
    wr_t w = { fd, SL_FIXED_PAD_LEN - 67, 0, false };
    w_u16(&w, OWN_AGENT_MIN); w_u16(&w, OWN_AGENT_MAX);
    w_spki(&w, SPKI_ED25519, in->root_public, 32);
    w_u8(&w, 'I');
    /* ConnReqUriData */
    w_u16(&w, OWN_AGENT_MIN); w_u16(&w, OWN_AGENT_MAX);
    w_u8(&w, 1);                                    /* one queue */
    w_u16(&w, OWN_CLIENT_MIN); w_u16(&w, OWN_CLIENT_MAX);
    w_u8(&w, 1);                                    /* one host */
    w_short(&w, in->host, strlen(in->host));
    char port[8];
    int pn = snprintf(port, sizeof(port), "%u", (unsigned)in->port);
    w_short(&w, port, (size_t)pn);
    w_short(&w, in->key_hash, 32);
    w_short(&w, in->snd_id, in->snd_id_len);
    w_spki(&w, SPKI_X25519, in->dh_public, 32);
    w_u8(&w, 'T');                                  /* sender can secure */
    w_u8(&w, '0');                                  /* no client data */
    /* E2E ratchet params, no KEM */
    w_u16(&w, OWN_E2E_MIN); w_u16(&w, OWN_E2E_MAX);
    w_spki(&w, SPKI_X448, in->e2e_key1, 56);
    w_spki(&w, SPKI_X448, in->e2e_key2, 56);
    w_u8(&w, '0');
    if (w.err) return SL_ERR_SIZE;
    size_t fd_len = w.n;
    sl_sha3_256(fd, fd_len, link_key);

    uint8_t sb_key[SL_KEY_LEN];
    hkdf512(link_key, SL_KEY_LEN, "SimpleXInvLink", sb_key, SL_KEY_LEN);
    /* the data sits at work + 67, behind the room for the length and the
     * signature that seal_part writes */
    sl_err_t e = seal_part(sb_key, in->root_secret, fd, fd_len, SL_FIXED_PAD_LEN, work, enc_fixed);
    if (e != SL_OK) goto done;

    /* user data: 'I' agent range UserLinkData */
    uint8_t *md = work + 67;
    wr_t u = { md, SL_USER_PAD_LEN - 67, 0, false };
    w_u8(&u, 'I');
    w_u16(&u, OWN_AGENT_MIN); w_u16(&u, OWN_AGENT_MAX);
    if (in->user_data_len <= 254) {
        w_short(&u, in->user_data, in->user_data_len);
    } else {
        if (in->user_data_len > 0xFFFF) { e = SL_ERR_SIZE; goto done; }
        w_u8(&u, 0xFF);
        w_u16(&u, (uint16_t)in->user_data_len);
        w_bytes(&u, in->user_data, in->user_data_len);
    }
    if (u.err) { e = SL_ERR_SIZE; goto done; }
    e = seal_part(sb_key, in->root_secret, md, u.n, SL_USER_PAD_LEN, work, enc_user);
done:
    sodium_memzero(sb_key, sizeof(sb_key));
    sodium_memzero(work, SL_USER_PAD_LEN);
    return e;
}

int sl_format_invitation(const char *host, uint16_t port, const uint8_t key_hash[32],
                         const uint8_t link_id[SL_LINK_ID_LEN],
                         const uint8_t link_key[SL_KEY_LEN], char *out, size_t cap)
{
    char id[40], key[48], kh[48];
    if (b64_encode(link_id, SL_LINK_ID_LEN, id, sizeof(id)) < 0 ||
        b64_encode(link_key, SL_KEY_LEN, key, sizeof(key)) < 0 ||
        b64_encode(key_hash, 32, kh, sizeof(kh)) < 0)
        return -1;
    int n;
    if (port != SL_DEFAULT_PORT)
        n = snprintf(out, cap, "https://%s/i#%s/%s?p=%u&c=%s", host, id, key, (unsigned)port, kh);
    else
        n = snprintf(out, cap, "https://%s/i#%s/%s?c=%s", host, id, key, kh);
    if (n < 0 || (size_t)n >= cap) {
        if (cap) out[0] = '\0';
        return -1;
    }
    return n;
}

/* ---- full invitation URI ---- */

typedef struct {
    char  *o;
    size_t cap;
    size_t n;
    bool   err;
} sb_t;

static void sb_raw(sb_t *b, const char *s, size_t len)
{
    if (b->err || b->n + len + 1 > b->cap) { b->err = true; return; }
    memcpy(b->o + b->n, s, len);
    b->n += len;
    b->o[b->n] = '\0';
}

static void sb_str(sb_t *b, const char *s) { sb_raw(b, s, strlen(s)); }

/* Query escaping as the apps render a query string: unreserved characters
 * (letters, digits, - _ . ~) stay, everything else becomes %XX. */
static void sb_esc(sb_t *b, const char *s, size_t len)
{
    static const char H[] = "0123456789ABCDEF";
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        bool keep = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                    (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~';
        if (keep) {
            sb_raw(b, &s[i], 1);
        } else {
            char e[3] = { '%', H[c >> 4], H[c & 15] };
            sb_raw(b, e, 3);
        }
    }
}

/* base64url with padding, as the apps encode keys and ids in URIs */
static int b64_encode_padded(const uint8_t *in, size_t n, char *out, size_t cap)
{
    int k = b64_encode(in, n, out, cap);
    if (k < 0) return -1;
    size_t j = (size_t)k;
    while (j % 4) {
        if (j + 1 >= cap) return -1;
        out[j++] = '=';
    }
    out[j] = '\0';
    return (int)j;
}

static const uint8_t X25519_SPKI_PFX[12] = {
    0x30, 0x2a, 0x30, 0x05, 0x06, 0x03, 0x2b, 0x65, 0x6e, 0x03, 0x21, 0x00
};
static const uint8_t X448_SPKI_PFX[12] = {
    0x30, 0x42, 0x30, 0x05, 0x06, 0x03, 0x2b, 0x65, 0x6f, 0x03, 0x39, 0x00
};

int sl_format_invitation_uri(const char *host, uint16_t port,
                             const uint8_t *key_hash, size_t key_hash_len,
                             const uint8_t *snd_id, size_t snd_id_len,
                             const uint8_t dh_public[32],
                             const uint8_t e2e_key1[56], const uint8_t e2e_key2[56],
                             char *out, size_t cap)
{
    if (!out || cap == 0) return -1;
    out[0] = '\0';
    if (!host || !host[0] || !key_hash || !key_hash_len || key_hash_len > 32 ||
        !snd_id || !snd_id_len || snd_id_len > SL_MAX_QUEUE_ID || !dh_public ||
        !e2e_key1 || !e2e_key2)
        return -1;

    char kh[48], sid[48], dh[64], k1[96], k2[96];
    uint8_t spki[68];
    if (b64_encode_padded(key_hash, key_hash_len, kh, sizeof(kh)) < 0 ||
        b64_encode_padded(snd_id, snd_id_len, sid, sizeof(sid)) < 0)
        return -1;
    memcpy(spki, X25519_SPKI_PFX, 12);
    memcpy(spki + 12, dh_public, 32);
    if (b64_encode_padded(spki, 44, dh, sizeof(dh)) < 0) return -1;
    memcpy(spki, X448_SPKI_PFX, 12);
    memcpy(spki + 12, e2e_key1, 56);
    if (b64_encode_padded(spki, 68, k1, sizeof(k1)) < 0) return -1;
    memcpy(spki + 12, e2e_key2, 56);
    if (b64_encode_padded(spki, 68, k2, sizeof(k2)) < 0) return -1;

    /* the queue: smp://keyHash@host:port/senderId#/?v=1-4&dh=..&q=m&k=s,
     * its own query escaped once */
    char q[400];
    sb_t qb = { q, sizeof(q), 0, false };
    char port_s[8];
    snprintf(port_s, sizeof(port_s), "%u", (unsigned)port);
    sb_str(&qb, "smp://");
    sb_str(&qb, kh);
    sb_str(&qb, "@");
    sb_str(&qb, host);
    sb_str(&qb, ":");
    sb_str(&qb, port_s);
    sb_str(&qb, "/");
    sb_str(&qb, sid);
    sb_str(&qb, "#/?v=1-4&dh=");
    sb_esc(&qb, dh, strlen(dh));
    sb_str(&qb, "&q=m&k=s");
    if (qb.err) return -1;

    /* e2e: v=3&x3dh=k1,k2 (not escaped inside) */
    char e[256];
    sb_t eb = { e, sizeof(e), 0, false };
    sb_str(&eb, "v=3&x3dh=");
    sb_str(&eb, k1);
    sb_str(&eb, ",");
    sb_str(&eb, k2);
    if (eb.err) return -1;

    sb_t b = { out, cap, 0, false };
    sb_str(&b, "simplex:/invitation#/?v=6-8&smp=");
    sb_esc(&b, q, qb.n);
    sb_str(&b, "&e2e=");
    sb_esc(&b, e, eb.n);
    if (b.err) {
        out[0] = '\0';
        return -1;
    }
    return (int)b.n;
}
