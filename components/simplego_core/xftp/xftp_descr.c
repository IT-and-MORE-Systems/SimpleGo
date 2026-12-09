/**
 * SimpleGo - xftp_descr.c
 * The XFTP file description of a recipient, see xftp_descr.h
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "xftp_descr.h"
#include "xftp_mem.h"

#include <string.h>
#include "sodium.h"

/* PKCS#8 of an Ed25519 private key: this prefix, then the 32-byte seed */
static const uint8_t ED25519_PKCS8[16] = {
    0x30, 0x2e, 0x02, 0x01, 0x00, 0x30, 0x05, 0x06, 0x03, 0x2b, 0x65, 0x70, 0x04, 0x22, 0x04, 0x20,
};

static const uint32_t SERVER_CHUNK_SIZES[4] = { 64u << 10, 256u << 10, 1u << 20, 4u << 20 };

#define SCALAR_MAX 600     /* one unquoted value (a chunk line is < 200) */

/* ---------------------------------------------------------------------
 * Small parsers
 * ------------------------------------------------------------------- */

int xftp_b64_decode(const char *in, size_t len, uint8_t *out, size_t cap)
{
    uint32_t acc = 0;
    int bits = 0;
    size_t n = 0;
    bool pad = false;
    for (size_t i = 0; i < len; i++) {
        char c = in[i];
        int v;
        if (c == '=') { pad = true; continue; }
        if (pad) return -1;                      /* data after padding */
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
            if (n >= cap) return -1;
            out[n++] = (uint8_t)(acc >> bits);
        }
    }
    if (bits >= 6) return -1;                    /* a dangling character */
    return (int)n;
}

bool xftp_size_parse(const char *s, size_t len, uint64_t max, uint64_t *out)
{
    uint64_t mul = 1;
    if (len > 2 && s[len - 1] == 'b') {
        char u = s[len - 2];
        if (u == 'k') mul = 1ull << 10;
        else if (u == 'm') mul = 1ull << 20;
        else if (u == 'g') mul = 1ull << 30;
        else return false;
        len -= 2;
    }
    if (len == 0 || len > 12) return false;
    uint64_t v = 0;
    for (size_t i = 0; i < len; i++) {
        if (s[i] < '0' || s[i] > '9') return false;
        v = v * 10 + (uint64_t)(s[i] - '0');
    }
    if (v > max / mul) return false;
    *out = v * mul;
    return true;
}

int xftp_server_parse(const char *s, size_t len, xftp_server_t *out)
{
    memset(out, 0, sizeof(*out));
    static const char scheme[] = "xftp://";
    if (len < sizeof(scheme) || memcmp(s, scheme, sizeof(scheme) - 1) != 0) return XFTP_D_ERR_SERVER;
    s += sizeof(scheme) - 1;
    len -= sizeof(scheme) - 1;
    const char *at = memchr(s, '@', len);
    if (!at) return XFTP_D_ERR_SERVER;
    if (xftp_b64_decode(s, (size_t)(at - s), out->key_hash, sizeof(out->key_hash)) != XFTP_KEY_HASH_LEN)
        return XFTP_D_ERR_SERVER;
    const char *h = at + 1;
    size_t hl = len - (size_t)(h - s);
    /* ":port" at the end applies to every host */
    out->port = 443;
    for (size_t i = hl; i > 0; i--) {
        char c = h[i - 1];
        if (c == ':') {
            size_t pl = hl - i;
            uint32_t p = 0;
            if (pl == 0 || pl > 5) return XFTP_D_ERR_SERVER;
            for (size_t k = i; k < hl; k++) p = p * 10 + (uint32_t)(h[k] - '0');
            if (p == 0 || p > 65535) return XFTP_D_ERR_SERVER;
            out->port = (uint16_t)p;
            hl = i - 1;
            break;
        }
        if (c < '0' || c > '9') break;
    }
    if (hl == 0 || hl >= sizeof(out->hosts)) return XFTP_D_ERR_SERVER;
    for (size_t i = 0; i < hl; i++) {
        char c = h[i];
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                  c == '.' || c == '-' || c == ',';
        if (!ok) return XFTP_D_ERR_SERVER;       /* no IPv6 literals, no paths */
    }
    if (h[0] == ',' || h[hl - 1] == ',') return XFTP_D_ERR_SERVER;
    memcpy(out->hosts, h, hl);
    return XFTP_D_OK;
}

static bool is_onion(const char *h, size_t n)
{
    return n > 6 && memcmp(h + n - 6, ".onion", 6) == 0;
}

int xftp_server_host(const xftp_server_t *srv, bool tor, char *out, size_t cap)
{
    if (!srv || !out || cap == 0) return -1;
    out[0] = '\0';
    const char *first = NULL;
    size_t first_len = 0;
    const char *p = srv->hosts;
    while (*p) {
        const char *e = strchr(p, ',');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        bool onion = is_onion(p, n);
        if (!first && (tor || !onion)) { first = p; first_len = n; }
        if (tor && onion) { first = p; first_len = n; break; }
        p += n + (e ? 1 : 0);
    }
    if (!first || first_len >= cap) return -1;
    memcpy(out, first, first_len);
    out[first_len] = '\0';
    return 0;
}

/* ---------------------------------------------------------------------
 * YAML lines
 * ------------------------------------------------------------------- */

typedef struct {
    uint32_t chunk_no;
    uint16_t server;
    uint8_t id_len;
    uint8_t id[XFTP_ID_MAX];
    uint8_t seed[32];
    bool has_digest, has_size;
    uint8_t digest[32];
    uint32_t size;
} tmp_replica_t;

typedef struct {
    char val[SCALAR_MAX];
    size_t vlen;
    tmp_replica_t *tmp;
    size_t ntmp, cap_tmp;
    xftp_server_t *servers;
    size_t nservers, cap_servers;
    /* top-level fields seen */
    bool have_chunk_size, have_digest, have_key, have_nonce, have_party, have_size;
} pctx_t;

/* Unquote a scalar into c->val. */
static int scalar(pctx_t *c, const char *v, size_t n)
{
    while (n && (v[n - 1] == ' ')) n--;
    c->vlen = 0;
    if (n == 0) { c->val[0] = '\0'; return XFTP_D_OK; }
    if (v[0] == '\'' || v[0] == '"') {
        char q = v[0];
        if (n < 2 || v[n - 1] != q) return XFTP_D_ERR_SYNTAX;
        for (size_t i = 1; i < n - 1; i++) {
            char ch = v[i];
            if (q == '\'' && ch == '\'') {
                if (i + 1 >= n - 1 || v[i + 1] != '\'') return XFTP_D_ERR_SYNTAX;
                i++;
            } else if (q == '"' && ch == '\\') {
                if (i + 1 >= n - 1 || (v[i + 1] != '"' && v[i + 1] != '\\')) return XFTP_D_ERR_SYNTAX;
                ch = v[++i];
            } else if (q == '"' && ch == '"') {
                return XFTP_D_ERR_SYNTAX;
            }
            if (c->vlen >= SCALAR_MAX - 1) return XFTP_D_ERR_LIMIT;
            c->val[c->vlen++] = ch;
        }
    } else {
        /* plain: no flow collections, tags, block scalars or comments */
        if (strchr("[]{}!|>%@`#", v[0])) return XFTP_D_ERR_SYNTAX;
        if (n >= SCALAR_MAX) return XFTP_D_ERR_LIMIT;
        for (size_t i = 0; i < n; i++) {
            if (v[i] == '#' && i > 0 && v[i - 1] == ' ') return XFTP_D_ERR_SYNTAX;
            if (v[i] == ':' && i + 1 < n && v[i + 1] == ' ') return XFTP_D_ERR_SYNTAX;
        }
        memcpy(c->val, v, n);
        c->vlen = n;
    }
    c->val[c->vlen] = '\0';
    return XFTP_D_OK;
}

/* "key: value" or "key:" → key span and value span. */
static bool split_kv(const char *s, size_t n, const char **k, size_t *kl, const char **v, size_t *vl)
{
    for (size_t i = 0; i < n; i++) {
        if (s[i] == ':' && (i + 1 == n || s[i + 1] == ' ')) {
            if (i == 0) return false;
            *k = s;
            *kl = i;
            size_t j = i + 1;
            while (j < n && s[j] == ' ') j++;
            *v = s + j;
            *vl = n - j;
            return true;
        }
        if (s[i] == ' ' || s[i] == '"' || s[i] == '\'') return false;
    }
    return false;
}

static bool key_is(const char *k, size_t kl, const char *name)
{
    return strlen(name) == kl && memcmp(k, name, kl) == 0;
}

static int chunk_line(pctx_t *c, uint16_t server_slot)
{
    if (c->ntmp >= c->cap_tmp) return XFTP_D_ERR_LIMIT;
    tmp_replica_t *r = &c->tmp[c->ntmp];
    memset(r, 0, sizeof(*r));
    const char *f[6];
    size_t fl[6];
    size_t nf = 0;
    const char *p = c->val;
    const char *end = c->val + c->vlen;
    while (nf < 6) {
        const char *e = memchr(p, ':', (size_t)(end - p));
        f[nf] = p;
        fl[nf] = e ? (size_t)(e - p) : (size_t)(end - p);
        nf++;
        if (!e) break;
        p = e + 1;
    }
    if (nf < 3 || nf > 5) return XFTP_D_ERR_FIELD;
    uint64_t no;
    if (fl[0] > 5 || !xftp_size_parse(f[0], fl[0], XFTP_DESCR_MAX_CHUNKS, &no) || no == 0 ||
        f[0][fl[0] - 1] == 'b')
        return XFTP_D_ERR_FIELD;
    r->chunk_no = (uint32_t)no;
    int il = xftp_b64_decode(f[1], fl[1], r->id, sizeof(r->id));
    if (il <= 0) return XFTP_D_ERR_FIELD;
    r->id_len = (uint8_t)il;
    uint8_t pk[64];
    int kl = xftp_b64_decode(f[2], fl[2], pk, sizeof(pk));
    if (kl != (int)sizeof(ED25519_PKCS8) + 32 || memcmp(pk, ED25519_PKCS8, sizeof(ED25519_PKCS8)) != 0) {
        sodium_memzero(pk, sizeof(pk));
        return XFTP_D_ERR_FIELD;                 /* only Ed25519 replica keys */
    }
    memcpy(r->seed, pk + sizeof(ED25519_PKCS8), 32);
    sodium_memzero(pk, sizeof(pk));
    if (nf >= 4) {
        if (xftp_b64_decode(f[3], fl[3], r->digest, sizeof(r->digest)) != 32) return XFTP_D_ERR_FIELD;
        r->has_digest = true;
    }
    if (nf == 5) {
        uint64_t sz;
        if (!xftp_size_parse(f[4], fl[4], 4u << 20, &sz)) return XFTP_D_ERR_FIELD;
        r->size = (uint32_t)sz;
        r->has_size = true;
    }
    r->server = server_slot;
    c->ntmp++;
    return XFTP_D_OK;
}

static const char *xstrnstr(const char *h, size_t n, const char *needle)
{
    size_t nl = strlen(needle);
    for (size_t i = 0; i + nl <= n; i++)
        if (memcmp(h + i, needle, nl) == 0) return h + i;
    return NULL;
}

/* ---------------------------------------------------------------------
 * Parse
 * ------------------------------------------------------------------- */

void xftp_descr_free(xftp_descr_t *d)
{
    if (!d) return;
    xftp_free(d->chunks, (size_t)d->nchunks * sizeof(xftp_chunk_t));
    xftp_free(d->replicas, (size_t)d->nreplicas * sizeof(xftp_replica_t));
    xftp_free(d->servers, (size_t)d->nservers * sizeof(xftp_server_t));
    sodium_memzero(d, sizeof(*d));
}

static int pre_checks(const char *text, size_t len, size_t *dash_lines, size_t *server_lines)
{
    if (!text || len == 0) return XFTP_D_ERR_SYNTAX;
    if (len > XFTP_DESCR_TEXT_MAX) return XFTP_D_ERR_LIMIT;
    unsigned hexrun = 0;
    *dash_lines = 0;
    *server_lines = 0;
    bool line_start = true;
    for (size_t i = 0; i < len; i++) {
        char ch = text[i];
        if (ch == '\0' || ch == '\t') return XFTP_D_ERR_SYNTAX;
        if (ch == '*' || ch == '&') return XFTP_D_ERR_ALIAS;
        bool hex = (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F');
        if (hex) {
            if (hexrun >= 64) return XFTP_D_ERR_LIMIT;     /* upstream hasLongNumber */
            hexrun++;
        } else {
            hexrun = 0;
        }
        if (line_start) {
            size_t j = i;
            while (j < len && text[j] == ' ') j++;
            if (j + 1 < len && text[j] == '-' && text[j + 1] == ' ') (*dash_lines)++;
            if (xstrnstr(text + j, len - j < 8 ? len - j : 8, "server:")) (*server_lines)++;
            if (j + 2 < len && text[j] == '-' && text[j + 1] == ' ' &&
                xstrnstr(text + j + 2, len - j - 2 < 8 ? len - j - 2 : 8, "server:"))
                (*server_lines)++;
        }
        line_start = ch == '\n';
    }
    if (*dash_lines > XFTP_DESCR_MAX_REPLICAS + XFTP_DESCR_MAX_SERVERS) return XFTP_D_ERR_LIMIT;
    if (*server_lines > XFTP_DESCR_MAX_SERVERS) return XFTP_D_ERR_LIMIT;
    return XFTP_D_OK;
}

static int top_scalar(pctx_t *c, xftp_descr_t *d, const char *k, size_t kl)
{
    if (key_is(k, kl, "chunkSize")) {
        uint64_t v;
        if (c->have_chunk_size || !xftp_size_parse(c->val, c->vlen, 4u << 20, &v)) return XFTP_D_ERR_FIELD;
        d->chunk_size = (uint32_t)v;
        c->have_chunk_size = true;
    } else if (key_is(k, kl, "size")) {
        if (c->have_size || !xftp_size_parse(c->val, c->vlen, XFTP_FILE_SIZE_MAX, &d->size)) return XFTP_D_ERR_FIELD;
        c->have_size = true;
    } else if (key_is(k, kl, "digest")) {
        if (c->have_digest || xftp_b64_decode(c->val, c->vlen, d->digest, sizeof(d->digest)) != 64)
            return XFTP_D_ERR_FIELD;
        c->have_digest = true;
    } else if (key_is(k, kl, "key")) {
        if (c->have_key || xftp_b64_decode(c->val, c->vlen, d->key, sizeof(d->key)) != 32)
            return XFTP_D_ERR_FIELD;
        c->have_key = true;
    } else if (key_is(k, kl, "nonce")) {
        if (c->have_nonce || xftp_b64_decode(c->val, c->vlen, d->nonce, sizeof(d->nonce)) != 24)
            return XFTP_D_ERR_FIELD;
        c->have_nonce = true;
    } else if (key_is(k, kl, "party")) {
        if (c->have_party) return XFTP_D_ERR_FIELD;
        if (c->vlen != 9 || memcmp(c->val, "recipient", 9) != 0) return XFTP_D_ERR_PARTY;
        c->have_party = true;
    } else if (key_is(k, kl, "redirect")) {
        if (!(c->vlen == 4 && memcmp(c->val, "null", 4) == 0) && !(c->vlen == 1 && c->val[0] == '~'))
            return XFTP_D_ERR_REDIRECT;
    }
    /* other scalars: later additions, ignored */
    return XFTP_D_OK;
}

static int parse_lines(pctx_t *c, xftp_descr_t *d, const char *text, size_t len)
{
    enum { TOP, REPL } state = TOP;
    bool in_item = false, item_has_server = false, in_chunks = false;
    size_t item_first = 0;
    uint16_t item_server = 0;
    bool replicas_seen = false;
    size_t pos = 0;

    while (pos <= len) {
        const char *ln = text + pos;
        const char *nl = memchr(ln, '\n', len - pos);
        size_t n = nl ? (size_t)(nl - ln) : len - pos;
        pos += n + 1;
        if (n && ln[n - 1] == '\r') n--;
        size_t ind = 0;
        while (ind < n && ln[ind] == ' ') ind++;
        const char *s = ln + ind;
        size_t sn = n - ind;
        bool last = !nl;
        if (sn == 0 || s[0] == '#' || (ind == 0 && (key_is(s, sn, "---") || key_is(s, sn, "...")))) {
            if (last) break;
            continue;
        }

        bool dash = sn >= 2 && s[0] == '-' && s[1] == ' ';
        if (ind == 0 && !dash) {
            /* a top-level line: ends the replicas list */
            if (in_item && (!item_has_server || c->ntmp == item_first)) return XFTP_D_ERR_SYNTAX;
            in_item = false;
            state = TOP;
            const char *k, *v;
            size_t kl, vl;
            if (!split_kv(s, sn, &k, &kl, &v, &vl)) return XFTP_D_ERR_SYNTAX;
            if (key_is(k, kl, "replicas")) {
                if (vl || replicas_seen) return XFTP_D_ERR_SYNTAX;
                replicas_seen = true;
                state = REPL;
            } else if (vl == 0) {
                if (key_is(k, kl, "redirect")) return XFTP_D_ERR_REDIRECT;
                return XFTP_D_ERR_SYNTAX;            /* no other nested blocks */
            } else {
                int r = scalar(c, v, vl);
                if (r) return r;
                r = top_scalar(c, d, k, kl);
                if (r) return r;
            }
            if (last) break;
            continue;
        }
        if (state != REPL) return XFTP_D_ERR_SYNTAX;

        if (ind == 0 && dash) {
            /* a new {chunks, server} item */
            if (in_item && (!item_has_server || c->ntmp == item_first)) return XFTP_D_ERR_SYNTAX;
            in_item = true;
            item_has_server = false;
            in_chunks = false;
            item_first = c->ntmp;
            item_server = 0;
            s += 2; sn -= 2; ind = 2;
            while (sn && s[0] == ' ') { s++; sn--; ind++; }
            if (ind != 2) return XFTP_D_ERR_SYNTAX;
            dash = false;
        } else if (!in_item) {
            return XFTP_D_ERR_SYNTAX;
        }

        if (dash) {
            /* a chunk line of the item */
            if (!in_chunks || ind < 2) return XFTP_D_ERR_SYNTAX;
            int r = scalar(c, s + 2, sn - 2);
            if (r) return r;
            r = chunk_line(c, item_server);
            if (r) return r;
        } else {
            if (ind != 2) return XFTP_D_ERR_SYNTAX;
            const char *k, *v;
            size_t kl, vl;
            if (!split_kv(s, sn, &k, &kl, &v, &vl)) return XFTP_D_ERR_SYNTAX;
            if (key_is(k, kl, "chunks")) {
                if (vl) return XFTP_D_ERR_SYNTAX;
                in_chunks = true;
            } else if (key_is(k, kl, "server")) {
                if (item_has_server || !vl) return XFTP_D_ERR_SYNTAX;
                int r = scalar(c, v, vl);
                if (r) return r;
                xftp_server_t srv;
                r = xftp_server_parse(c->val, c->vlen, &srv);
                if (r) return r;
                /* the same server in two items is one server */
                size_t si = 0;
                while (si < c->nservers && memcmp(&c->servers[si], &srv, sizeof(srv)) != 0) si++;
                if (si == c->nservers) {
                    if (c->nservers >= c->cap_servers) return XFTP_D_ERR_LIMIT;
                    c->servers[c->nservers++] = srv;
                }
                item_server = (uint16_t)si;
                item_has_server = true;
                in_chunks = false;
                for (size_t i = item_first; i < c->ntmp; i++) c->tmp[i].server = item_server;
            } else {
                return XFTP_D_ERR_SYNTAX;
            }
        }
        if (last) break;
    }
    if (in_item && (!item_has_server || c->ntmp == item_first)) return XFTP_D_ERR_SYNTAX;
    if (!replicas_seen || c->ntmp == 0) return XFTP_D_ERR_FIELD;
    return XFTP_D_OK;
}

static int build(pctx_t *c, xftp_descr_t *d)
{
    if (!c->have_chunk_size || !c->have_digest || !c->have_key || !c->have_nonce ||
        !c->have_party || !c->have_size)
        return XFTP_D_ERR_FIELD;
    uint32_t nchunks = 0;
    for (size_t i = 0; i < c->ntmp; i++)
        if (c->tmp[i].chunk_no > nchunks) nchunks = c->tmp[i].chunk_no;
    if (nchunks == 0 || nchunks > XFTP_DESCR_MAX_CHUNKS || c->ntmp > XFTP_DESCR_MAX_REPLICAS)
        return XFTP_D_ERR_LIMIT;

    d->chunks = xftp_alloc((size_t)nchunks * sizeof(xftp_chunk_t));
    d->replicas = xftp_alloc(c->ntmp * sizeof(xftp_replica_t));
    d->servers = xftp_alloc(c->nservers * sizeof(xftp_server_t));
    if (!d->chunks || !d->replicas || !d->servers) return XFTP_D_ERR_NOMEM;
    d->nchunks = (uint16_t)nchunks;
    d->nreplicas = (uint32_t)c->ntmp;
    d->nservers = (uint16_t)c->nservers;
    memcpy(d->servers, c->servers, c->nservers * sizeof(xftp_server_t));

    uint64_t total = 0;
    uint32_t out = 0;
    for (uint32_t no = 1; no <= nchunks; no++) {
        xftp_chunk_t *ch = &d->chunks[no - 1];
        bool has_digest = false, has_size = false;
        ch->first = out;
        for (size_t i = 0; i < c->ntmp; i++) {
            tmp_replica_t *r = &c->tmp[i];
            if (r->chunk_no != no) continue;
            if (ch->nreplicas >= XFTP_REPLICAS_PER_CHUNK) return XFTP_D_ERR_LIMIT;
            if (r->has_digest) {
                if (has_digest && sodium_memcmp(ch->digest, r->digest, 32) != 0) return XFTP_D_ERR_CHUNKS;
                memcpy(ch->digest, r->digest, 32);
                has_digest = true;
            }
            if (r->has_size) {
                if (has_size && ch->size != r->size) return XFTP_D_ERR_CHUNKS;
                ch->size = r->size;
                has_size = true;
            }
            xftp_replica_t *o = &d->replicas[out++];
            o->server = r->server;
            o->id_len = r->id_len;
            memcpy(o->id, r->id, r->id_len);
            memcpy(o->key_seed, r->seed, 32);
            ch->nreplicas++;
        }
        if (ch->nreplicas == 0 || !has_digest) return XFTP_D_ERR_CHUNKS;   /* not sequential */
        if (!has_size) ch->size = d->chunk_size;
        bool ok = false;
        for (unsigned k = 0; k < 4; k++) ok |= ch->size == SERVER_CHUNK_SIZES[k];
        if (!ok) return XFTP_D_ERR_CHUNKS;
        total += ch->size;
    }
    if (total != d->size) return XFTP_D_ERR_CHUNKS;
    return XFTP_D_OK;
}

int xftp_descr_parse(const char *text, size_t len, xftp_descr_t *d)
{
    if (!d) return XFTP_D_ERR_FIELD;
    memset(d, 0, sizeof(*d));
    size_t dashes, servers;
    int rc = pre_checks(text, len, &dashes, &servers);
    if (rc) return rc;

    pctx_t *c = xftp_alloc(sizeof(pctx_t));
    if (!c) return XFTP_D_ERR_NOMEM;
    c->cap_tmp = dashes ? dashes : 1;
    c->cap_servers = servers ? servers : 1;
    c->tmp = xftp_alloc(c->cap_tmp * sizeof(tmp_replica_t));
    c->servers = xftp_alloc(c->cap_servers * sizeof(xftp_server_t));
    if (!c->tmp || !c->servers) {
        rc = XFTP_D_ERR_NOMEM;
    } else {
        rc = parse_lines(c, d, text, len);
        if (rc == XFTP_D_OK) rc = build(c, d);
    }
    xftp_free(c->tmp, c->cap_tmp * sizeof(tmp_replica_t));
    xftp_free(c->servers, c->cap_servers * sizeof(xftp_server_t));
    xftp_free(c, sizeof(*c));
    if (rc) xftp_descr_free(d);
    return rc;
}

const char *xftp_descr_strerror(int rc)
{
    switch (rc) {
    case XFTP_D_OK:           return "ok";
    case XFTP_D_ERR_SYNTAX:   return "description: not the expected YAML";
    case XFTP_D_ERR_ALIAS:    return "description: YAML aliases are not allowed";
    case XFTP_D_ERR_LIMIT:    return "description: over a limit";
    case XFTP_D_ERR_FIELD:    return "description: missing or bad field";
    case XFTP_D_ERR_PARTY:    return "description: not for a recipient";
    case XFTP_D_ERR_REDIRECT: return "description: redirect not allowed";
    case XFTP_D_ERR_CHUNKS:   return "description: chunks inconsistent";
    case XFTP_D_ERR_SERVER:   return "description: bad server address";
    case XFTP_D_ERR_NOMEM:    return "description: out of memory";
    }
    return "?";
}
