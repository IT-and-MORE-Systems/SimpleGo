/**
 * SimpleGo - xftp_proto.c
 * XFTP wire format, see xftp_proto.h
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "xftp_proto.h"

#include <string.h>
#include "sodium.h"
#include <wolfssl/wolfcrypt/settings.h>
#include <wolfssl/wolfcrypt/ed448.h>

/* DER prefixes of the keys the protocol carries */
static const uint8_t X25519_SPKI[12] = { 0x30, 0x2a, 0x30, 0x05, 0x06, 0x03, 0x2b, 0x65, 0x6e, 0x03, 0x21, 0x00 };

/* ---------------------------------------------------------------------
 * Reader
 * ------------------------------------------------------------------- */

typedef struct {
    const uint8_t *b;
    size_t len, pos;
    bool bad;
} rd_t;

static const uint8_t *take(rd_t *r, size_t n)
{
    if (r->bad || n > r->len - r->pos) { r->bad = true; return NULL; }
    const uint8_t *p = r->b + r->pos;
    r->pos += n;
    return p;
}

static uint16_t w16(rd_t *r)
{
    const uint8_t *p = take(r, 2);
    return p ? (uint16_t)((p[0] << 8) | p[1]) : 0;
}

static const uint8_t *short_str(rd_t *r, size_t *n)
{
    const uint8_t *l = take(r, 1);
    *n = l ? *l : 0;
    return take(r, *n);
}

static const uint8_t *large_str(rd_t *r, size_t *n)
{
    *n = w16(r);
    return take(r, *n);
}

/* ---------------------------------------------------------------------
 * Blocks
 * ------------------------------------------------------------------- */

int xftp_pad(const uint8_t *msg, size_t len, uint8_t block[XFTP_BLOCK_SIZE])
{
    if (len > XFTP_BLOCK_SIZE - 2 || (len && !msg)) return XFTP_E_TOO_LARGE;
    block[0] = (uint8_t)(len >> 8);
    block[1] = (uint8_t)len;
    if (len) memmove(block + 2, msg, len);
    memset(block + 2 + len, '#', XFTP_BLOCK_SIZE - 2 - len);
    return XFTP_E_OK;
}

const uint8_t *xftp_unpad(const uint8_t *block, size_t block_len, size_t *msg_len)
{
    if (!block || block_len < 2) return NULL;
    size_t n = ((size_t)block[0] << 8) | block[1];
    if (n > block_len - 2) return NULL;
    *msg_len = n;
    return block + 2;
}

/* ---------------------------------------------------------------------
 * Handshake
 * ------------------------------------------------------------------- */

int xftp_parse_server_hello(const uint8_t *msg, size_t len, xftp_server_hello_t *out)
{
    if (!msg || !out) return XFTP_E_MALFORMED;
    memset(out, 0, sizeof(*out));
    rd_t r = { .b = msg, .len = len };
    out->vmin = w16(&r);
    out->vmax = w16(&r);
    size_t sl;
    const uint8_t *sid = short_str(&r, &sl);
    if (r.bad || sl != XFTP_SESSION_ID_LEN || out->vmin > out->vmax) return XFTP_E_MALFORMED;
    memcpy(out->session_id, sid, sl);
    const uint8_t *nc = take(&r, 1);
    if (!nc) return XFTP_E_MALFORMED;
    out->ncerts = *nc;
    for (unsigned i = 0; i < out->ncerts; i++) {
        size_t cl;
        const uint8_t *c = large_str(&r, &cl);
        if (!c || cl == 0) return XFTP_E_MALFORMED;
        if (i == 1) {
            out->ca_off = (size_t)(c - msg);
            out->ca_len = cl;
        }
    }
    size_t kl, wl;
    const uint8_t *k = large_str(&r, &kl);   /* signed X25519 key */
    (void)short_str(&r, &wl);            /* web identity proof */
    if (r.bad) return XFTP_E_MALFORMED;
    out->key_off = (size_t)(k - msg);
    out->key_len = kl;
    if (out->vmax >= 4) {
        const uint8_t *f = take(&r, 1);
        if (f && *f == '1') out->has_server_info = true;
    }
    /* the server info itself and anything after it: not needed, ignored */
    return XFTP_E_OK;
}

int xftp_check_server_hello(const uint8_t *msg, const xftp_server_hello_t *h,
                            const uint8_t tls_unique[XFTP_SESSION_ID_LEN],
                            const uint8_t key_hash[XFTP_KEY_HASH_LEN], uint16_t *version)
{
    if (!msg || !h || !tls_unique || !key_hash || !version) return XFTP_E_MALFORMED;
    if (sodium_memcmp(h->session_id, tls_unique, XFTP_SESSION_ID_LEN) != 0) return XFTP_E_SESSION;
    if (h->ncerts != 2 || h->ca_len == 0) return XFTP_E_IDENTITY;
    uint8_t d[crypto_hash_sha256_BYTES];
    crypto_hash_sha256(d, msg + h->ca_off, h->ca_len);
    int same = sodium_memcmp(d, key_hash, XFTP_KEY_HASH_LEN);
    sodium_memzero(d, sizeof(d));
    if (same != 0) return XFTP_E_IDENTITY;
    uint16_t lo = h->vmin > XFTP_VERSION_MIN ? h->vmin : XFTP_VERSION_MIN;
    uint16_t hi = h->vmax < XFTP_VERSION_MAX ? h->vmax : XFTP_VERSION_MAX;
    if (lo > hi) return XFTP_E_VERSION;
    *version = hi;
    return XFTP_E_OK;
}

/* One DER element at *pos (inside [0, end)): its tag and content. */
static bool der_next(const uint8_t *d, size_t end, size_t *pos, uint8_t *tag, size_t *c_off, size_t *c_len)
{
    size_t p = *pos;
    if (p + 2 > end) return false;
    *tag = d[p++];
    size_t n = d[p++];
    if (n & 0x80) {
        size_t k = n & 0x7f;
        if (k == 0 || k > 2 || p + k > end) return false;
        n = 0;
        for (size_t i = 0; i < k; i++) n = (n << 8) | d[p++];
    }
    if (n > end - p) return false;
    *c_off = p;
    *c_len = n;
    *pos = p + n;
    return true;
}

int xftp_check_signed_key(const uint8_t *msg, const xftp_server_hello_t *h, int alg,
                          const uint8_t *key, size_t key_len, uint8_t x25519[32])
{
    static const uint8_t ALG_ED25519[] = { 0x06, 0x03, 0x2b, 0x65, 0x70 };
    static const uint8_t ALG_ED448[] = { 0x06, 0x03, 0x2b, 0x65, 0x71 };
    if (!msg || !h || !key || h->key_len == 0) return XFTP_E_SIGNED_KEY;
    const uint8_t *d = msg + h->key_off;
    size_t len = h->key_len, pos = 0, off, n;
    uint8_t tag;
    /* SignedExact ::= SEQUENCE { object, AlgorithmIdentifier, BIT STRING },
     * the whole of the key field */
    if (!der_next(d, len, &pos, &tag, &off, &n) || tag != 0x30 || pos != len) return XFTP_E_SIGNED_KEY;
    size_t end = off + n;
    pos = off;
    /* the object: SEQUENCE { X25519 SubjectPublicKeyInfo }, as the servers
     * write it; its exact bytes are signed */
    size_t obj = pos;
    if (!der_next(d, end, &pos, &tag, &off, &n) || tag != 0x30) return XFTP_E_SIGNED_KEY;
    size_t obj_len = pos - obj;
    if (obj_len != 2 + sizeof(X25519_SPKI) + 32 || d[obj + 1] != sizeof(X25519_SPKI) + 32 ||
        memcmp(d + obj + 2, X25519_SPKI, sizeof(X25519_SPKI)) != 0)
        return XFTP_E_SIGNED_KEY;
    /* the signature algorithm: the leaf key's type, no parameters */
    if (!der_next(d, end, &pos, &tag, &off, &n) || tag != 0x30) return XFTP_E_SIGNED_KEY;
    const uint8_t *want = alg == XFTP_LEAF_ED25519 ? ALG_ED25519 : alg == XFTP_LEAF_ED448 ? ALG_ED448 : NULL;
    if (!want || n != sizeof(ALG_ED25519) || memcmp(d + off, want, n) != 0) return XFTP_E_SIGNED_KEY;
    /* the signature: a BIT STRING without unused bits */
    if (!der_next(d, end, &pos, &tag, &off, &n) || tag != 0x03 || n < 1 || d[off] != 0 || pos != end)
        return XFTP_E_SIGNED_KEY;
    const uint8_t *sig = d + off + 1;
    size_t sig_len = n - 1;
    int ok = 0;
    if (alg == XFTP_LEAF_ED25519) {
        ok = key_len == crypto_sign_ed25519_PUBLICKEYBYTES && sig_len == crypto_sign_ed25519_BYTES &&
             crypto_sign_ed25519_verify_detached(sig, d + obj, obj_len, key) == 0;
    } else {
        ed448_key k;
        int res = 0;
        if (key_len == ED448_PUB_KEY_SIZE && sig_len == ED448_SIG_SIZE && wc_ed448_init(&k) == 0) {
            if (wc_ed448_import_public(key, (word32)key_len, &k) == 0 &&
                wc_ed448_verify_msg(sig, (word32)sig_len, d + obj, (word32)obj_len, &res, &k, NULL, 0) == 0)
                ok = res == 1;
            wc_ed448_free(&k);
        }
    }
    if (!ok) return XFTP_E_SIGNED_KEY;
    if (x25519) memcpy(x25519, d + obj + 2 + sizeof(X25519_SPKI), 32);
    return XFTP_E_OK;
}

int xftp_client_hello(uint16_t version, const uint8_t key_hash[XFTP_KEY_HASH_LEN],
                      uint8_t *out, size_t cap)
{
    size_t need = 2 + 1 + XFTP_KEY_HASH_LEN + (version >= 4 ? 1 : 0);
    if (!out || !key_hash || cap < need || version < XFTP_VERSION_MIN || version > XFTP_VERSION_MAX)
        return -1;
    out[0] = (uint8_t)(version >> 8);
    out[1] = (uint8_t)version;
    out[2] = XFTP_KEY_HASH_LEN;
    memcpy(out + 3, key_hash, XFTP_KEY_HASH_LEN);
    if (version >= 4) out[3 + XFTP_KEY_HASH_LEN] = '0';   /* no entitlement proof */
    return (int)need;
}

/* ---------------------------------------------------------------------
 * Transmissions
 * ------------------------------------------------------------------- */

/* t = short(sess) || short(corrId "") || short(entity) || cmd: the signed
 * part. Then block = pad(0x01 || Large(short(auth) || t)). */
static int build_block(const uint8_t *session_id, const uint8_t *ent, size_t ent_len,
                       const uint8_t *cmd, size_t cmd_len, const uint8_t *ed25519_sk,
                       uint8_t block[XFTP_BLOCK_SIZE])
{
    if (ent_len > XFTP_ID_MAX) return XFTP_E_TOO_LARGE;
    uint8_t t[1 + XFTP_SESSION_ID_LEN + 1 + 1 + XFTP_ID_MAX + 192];
    size_t tl = 0;
    t[tl++] = XFTP_SESSION_ID_LEN;
    memcpy(t + tl, session_id, XFTP_SESSION_ID_LEN);
    tl += XFTP_SESSION_ID_LEN;
    t[tl++] = 0;                         /* corrId: empty, as the reference client */
    t[tl++] = (uint8_t)ent_len;
    if (ent_len) memcpy(t + tl, ent, ent_len);
    tl += ent_len;
    if (cmd_len > sizeof(t) - tl) return XFTP_E_TOO_LARGE;
    memcpy(t + tl, cmd, cmd_len);
    tl += cmd_len;

    uint8_t sig[crypto_sign_ed25519_BYTES];
    size_t al = 0;
    if (ed25519_sk) {
        if (crypto_sign_ed25519_detached(sig, NULL, t, tl, ed25519_sk) != 0) return XFTP_E_MALFORMED;
        al = sizeof(sig);
    }
    size_t inner = 1 + al + tl;
    uint8_t m[3 + 1 + crypto_sign_ed25519_BYTES + sizeof(t)];
    size_t ml = 0;
    m[ml++] = 1;                         /* one transmission */
    m[ml++] = (uint8_t)(inner >> 8);
    m[ml++] = (uint8_t)inner;
    m[ml++] = (uint8_t)al;
    if (al) memcpy(m + ml, sig, al);
    ml += al;
    memcpy(m + ml, t, tl);
    ml += tl;
    int rc = xftp_pad(m, ml, block);
    sodium_memzero(sig, sizeof(sig));
    sodium_memzero(m, sizeof(m));
    sodium_memzero(t, sizeof(t));
    return rc;
}

int xftp_fget_block(const uint8_t *session_id, const uint8_t *rcp_id, size_t rcp_id_len,
                    const uint8_t ed25519_sk[64], const uint8_t x25519_pub[32],
                    uint8_t block[XFTP_BLOCK_SIZE])
{
    if (!session_id || !rcp_id || !rcp_id_len || !ed25519_sk || !x25519_pub || !block)
        return XFTP_E_MALFORMED;
    uint8_t cmd[5 + 1 + sizeof(X25519_SPKI) + 32];
    memcpy(cmd, "FGET ", 5);
    cmd[5] = (uint8_t)(sizeof(X25519_SPKI) + 32);
    memcpy(cmd + 6, X25519_SPKI, sizeof(X25519_SPKI));
    memcpy(cmd + 6 + sizeof(X25519_SPKI), x25519_pub, 32);
    return build_block(session_id, rcp_id, rcp_id_len, cmd, sizeof(cmd), ed25519_sk, block);
}

static const uint8_t ED25519_SPKI[12] = { 0x30, 0x2a, 0x30, 0x05, 0x06, 0x03, 0x2b, 0x65, 0x70, 0x03, 0x21, 0x00 };

int xftp_fnew_block(const uint8_t *session_id, uint16_t version, const uint8_t snd_sk[64],
                    const uint8_t snd_pk[32], const uint8_t rcp_pk[32], uint32_t size,
                    const uint8_t digest[32], uint8_t block[XFTP_BLOCK_SIZE])
{
    if (!session_id || !snd_sk || !snd_pk || !rcp_pk || !digest || !block) return XFTP_E_MALFORMED;
    uint8_t cmd[5 + 1 + 44 + 4 + 1 + 32 + 1 + 1 + 44 + 1 + 1];
    size_t n = 0;
    memcpy(cmd, "FNEW ", 5);
    n = 5;
    cmd[n++] = 44;
    memcpy(cmd + n, ED25519_SPKI, sizeof(ED25519_SPKI));
    memcpy(cmd + n + sizeof(ED25519_SPKI), snd_pk, 32);
    n += 44;
    cmd[n++] = (uint8_t)(size >> 24);
    cmd[n++] = (uint8_t)(size >> 16);
    cmd[n++] = (uint8_t)(size >> 8);
    cmd[n++] = (uint8_t)size;
    cmd[n++] = 32;
    memcpy(cmd + n, digest, 32);
    n += 32;
    cmd[n++] = 1;                        /* one recipient */
    cmd[n++] = 44;
    memcpy(cmd + n, ED25519_SPKI, sizeof(ED25519_SPKI));
    memcpy(cmd + n + sizeof(ED25519_SPKI), rcp_pk, 32);
    n += 44;
    cmd[n++] = '0';                      /* no basic auth */
    if (version >= 4) cmd[n++] = '0';    /* the server's storage time */
    return build_block(session_id, NULL, 0, cmd, n, snd_sk, block);
}

int xftp_fput_block(const uint8_t *session_id, const uint8_t *snd_id, size_t snd_id_len,
                    const uint8_t snd_sk[64], uint8_t block[XFTP_BLOCK_SIZE])
{
    if (!session_id || !snd_id || !snd_id_len || !snd_sk || !block) return XFTP_E_MALFORMED;
    return build_block(session_id, snd_id, snd_id_len, (const uint8_t *)"FPUT", 4, snd_sk, block);
}

int xftp_fdel_block(const uint8_t *session_id, const uint8_t *snd_id, size_t snd_id_len,
                    const uint8_t snd_sk[64], uint8_t block[XFTP_BLOCK_SIZE])
{
    if (!session_id || !snd_id || !snd_id_len || !snd_sk || !block) return XFTP_E_MALFORMED;
    return build_block(session_id, snd_id, snd_id_len, (const uint8_t *)"FDEL", 4, snd_sk, block);
}

int xftp_ping_block(const uint8_t *session_id, uint8_t block[XFTP_BLOCK_SIZE])
{
    if (!session_id || !block) return XFTP_E_MALFORMED;
    return build_block(session_id, NULL, 0, (const uint8_t *)"PING", 4, NULL, block);
}

/* ---------------------------------------------------------------------
 * Responses
 * ------------------------------------------------------------------- */

int xftp_error_code(const uint8_t *name, size_t len)
{
    struct { const char *n; int c; } map[] = {
        { "AUTH", XFTP_E_SRV_AUTH }, { "NO_FILE", XFTP_E_SRV_NO_FILE },
        { "BLOCKED", XFTP_E_SRV_BLOCKED }, { "SIZE", XFTP_E_SRV_SIZE },
        { "TIMEOUT", XFTP_E_SRV_TIMEOUT }, { "DIGEST", XFTP_E_SRV_DIGEST }, { "QUOTA", XFTP_E_SRV_QUOTA },
    };
    /* the name ends at a space (BLOCKED and CMD carry details) */
    size_t n = 0;
    while (n < len && name[n] != ' ') n++;
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
        if (strlen(map[i].n) == n && memcmp(map[i].n, name, n) == 0) return map[i].c;
    }
    return XFTP_E_SRV_OTHER;
}

int xftp_parse_response(const uint8_t *block, size_t block_len,
                        const uint8_t session_id[XFTP_SESSION_ID_LEN], xftp_resp_t *out)
{
    if (!out || !session_id) return XFTP_E_MALFORMED;
    memset(out, 0, sizeof(*out));
    if (block_len != XFTP_BLOCK_SIZE) return XFTP_E_MALFORMED;
    size_t ml;
    const uint8_t *m = xftp_unpad(block, block_len, &ml);
    if (!m) return XFTP_E_MALFORMED;
    rd_t r = { .b = m, .len = ml };
    const uint8_t *cnt = take(&r, 1);
    if (!cnt || *cnt != 1) return XFTP_E_MALFORMED;
    size_t tl;
    const uint8_t *t = large_str(&r, &tl);
    if (!t) return XFTP_E_MALFORMED;
    rd_t q = { .b = t, .len = tl };
    size_t al, sl, cl, el;
    (void)short_str(&q, &al);            /* auth: empty from the server */
    const uint8_t *sid = short_str(&q, &sl);
    (void)short_str(&q, &cl);            /* corrId */
    const uint8_t *ent = short_str(&q, &el);
    if (q.bad) return XFTP_E_MALFORMED;
    if (sl != XFTP_SESSION_ID_LEN || sodium_memcmp(sid, session_id, XFTP_SESSION_ID_LEN) != 0)
        return XFTP_E_SESSION;
    if (el > XFTP_ID_MAX) return XFTP_E_MALFORMED;
    memcpy(out->entity, ent, el);
    out->entity_len = el;
    const uint8_t *c = q.b + q.pos;
    size_t rest = q.len - q.pos;
    if (rest >= 5 && memcmp(c, "FILE ", 5) == 0) {
        rd_t f = { .b = c + 5, .len = rest - 5 };
        size_t kl;
        const uint8_t *k = short_str(&f, &kl);
        const uint8_t *nonce = take(&f, XFTP_NONCE_LEN);
        if (f.bad || kl != sizeof(X25519_SPKI) + 32 ||
            memcmp(k, X25519_SPKI, sizeof(X25519_SPKI)) != 0)
            return XFTP_E_MALFORMED;
        memcpy(out->srv_dh_pub, k + sizeof(X25519_SPKI), 32);
        memcpy(out->nonce, nonce, XFTP_NONCE_LEN);
        out->type = XFTP_RESP_FILE;
        return XFTP_E_OK;
    }
    if (rest >= 4 && memcmp(c, "ERR ", 4) == 0) {
        out->type = XFTP_RESP_ERR;
        out->err = xftp_error_code(c + 4, rest - 4);
        return XFTP_E_OK;
    }
    if (rest >= 5 && memcmp(c, "SIDS ", 5) == 0) {
        /* short(sId) NonEmpty(count, short(rId)...) [v4: Maybe('T' Int64)] */
        rd_t f = { .b = c + 5, .len = rest - 5 };
        size_t sl2, rl;
        const uint8_t *snd = short_str(&f, &sl2);
        const uint8_t *cnt2 = take(&f, 1);
        if (f.bad || !sl2 || sl2 > XFTP_ID_MAX || !cnt2 || *cnt2 < 1) return XFTP_E_MALFORMED;
        memcpy(out->snd_id, snd, sl2);
        out->snd_id_len = sl2;
        for (unsigned i = 0; i < *cnt2; i++) {
            const uint8_t *rid = short_str(&f, &rl);
            if (f.bad || !rl || rl > XFTP_ID_MAX) return XFTP_E_MALFORMED;
            if (i == 0) {
                memcpy(out->rcp_id, rid, rl);
                out->rcp_id_len = rl;
            }
        }
        if (f.pos < f.len) {
            const uint8_t *m = take(&f, 1);
            if (m && *m == '1') {
                const uint8_t *tt = take(&f, 1);
                const uint8_t *ts = take(&f, 8);
                if (f.bad || !tt || *tt != 'T' || !ts) return XFTP_E_MALFORMED;
                uint64_t v = 0;
                for (int i = 0; i < 8; i++) v = (v << 8) | ts[i];
                out->expires = (int64_t)v;
            } else if (!m || *m != '0') {
                return XFTP_E_MALFORMED;
            }
        }
        out->type = XFTP_RESP_SIDS;
        return XFTP_E_OK;
    }
    if (rest == 2 && memcmp(c, "OK", 2) == 0) { out->type = XFTP_RESP_OK; return XFTP_E_OK; }
    if (rest == 4 && memcmp(c, "PONG", 4) == 0) { out->type = XFTP_RESP_PONG; return XFTP_E_OK; }
    return XFTP_E_MALFORMED;
}

const char *xftp_proto_strerror(int rc)
{
    switch (rc) {
    case XFTP_E_OK:          return "ok";
    case XFTP_E_MALFORMED:   return "malformed XFTP data";
    case XFTP_E_SESSION:     return "session id is not this TLS connection's";
    case XFTP_E_IDENTITY:    return "server hello names another server";
    case XFTP_E_SIGNED_KEY:  return "server hello key not signed by the server's certificate";
    case XFTP_E_VERSION:     return "no common XFTP version";
    case XFTP_E_TOO_LARGE:   return "too large for a block";
    case XFTP_E_UNEXPECTED:  return "unexpected response";
    case XFTP_E_SRV_AUTH:    return "server: AUTH (expired, deleted or wrong key)";
    case XFTP_E_SRV_NO_FILE: return "server: NO_FILE (not uploaded)";
    case XFTP_E_SRV_BLOCKED: return "server: BLOCKED";
    case XFTP_E_SRV_SIZE:    return "server: SIZE";
    case XFTP_E_SRV_TIMEOUT: return "server: TIMEOUT";
    case XFTP_E_SRV_OTHER:   return "server error";
    }
    return "?";
}
