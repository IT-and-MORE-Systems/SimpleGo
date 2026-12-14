/**
 * SimpleGo - xftp_client.c
 * Download, verify and decrypt one XFTP file, see xftp_client.h
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "xftp_client.h"
#include "xftp_h2.h"
#include "xftp_mem.h"
#include "xftp_policy.h"
#include "xftp_proto.h"
#include "smp_tls.h"

_Static_assert(SMP_TLS_KEY_ED25519 == XFTP_LEAF_ED25519 && SMP_TLS_KEY_ED448 == XFTP_LEAF_ED448,
               "leaf key types of smp_tls.h and xftp_proto.h");

#include <string.h>
#include "sodium.h"

#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"
static const char *TAG = "XFTP";
#define XLOGI(...) ESP_LOGI(TAG, __VA_ARGS__)
#define XLOGW(...) ESP_LOGW(TAG, __VA_ARGS__)
static int64_t now_ms(void) { return esp_timer_get_time() / 1000; }
#include "esp_heap_caps.h"
#define IRAM_KB() ((unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024))
#else
#include <stdio.h>
#define XLOGI(...) do { printf("I XFTP: " __VA_ARGS__); printf("\n"); } while (0)
#define XLOGW(...) do { printf("W XFTP: " __VA_ARGS__); printf("\n"); } while (0)
#define IRAM_KB() 0u
#ifdef _WIN32
#include <windows.h>
static int64_t now_ms(void) { return (int64_t)GetTickCount64(); }
#else
#include <time.h>
static int64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}
#endif
#endif

static const char XFTP_ALPN[] = "xftp/1";

/* ---------------------------------------------------------------------
 * Cancel: per download and for all (the lock)
 * ------------------------------------------------------------------- */

static volatile bool s_cancel_all;
static volatile int s_busy;

void xftp_client_cancel_all(void) { __atomic_store_n(&s_cancel_all, true, __ATOMIC_SEQ_CST); }
void xftp_client_resume(void) { __atomic_store_n(&s_cancel_all, false, __ATOMIC_SEQ_CST); }
bool xftp_client_busy(void) { return __atomic_load_n(&s_busy, __ATOMIC_SEQ_CST) > 0; }

typedef struct {
    const xftp_get_opts_t *o;
} cancel_ctx_t;

static bool is_cancelled(void *ctx)
{
    const cancel_ctx_t *c = ctx;
    if (__atomic_load_n(&s_cancel_all, __ATOMIC_SEQ_CST)) return true;
    return c->o->cancel && *c->o->cancel;
}

/* ---------------------------------------------------------------------
 * XSalsa20-Poly1305 as a stream, tag at the end (simplexmq sbInit_):
 * key k2 = HSalsa20(secret, 0) (crypto_box_beforenm for a DH secret),
 * subkey = HSalsa20(k2, nonce[0..16]), Salsa20 with nonce[16..24], the
 * first 32 keystream bytes are the Poly1305 key, the text starts at 32.
 * ------------------------------------------------------------------- */

typedef struct {
    uint8_t subkey[32];
    uint8_t n8[8];
    uint8_t ks[64];
    uint64_t pos;           /* keystream bytes used */
    crypto_onetimeauth_poly1305_state mac;
} sbx_t;

static void sbx_block(sbx_t *s, uint64_t block)
{
    static const uint8_t zero[64];
    crypto_stream_salsa20_xor_ic(s->ks, zero, 64, s->n8, block, s->subkey);
}

static void sbx_init(sbx_t *s, const uint8_t k2[32], const uint8_t nonce[24])
{
    crypto_core_hsalsa20(s->subkey, nonce, k2, NULL);
    memcpy(s->n8, nonce + 16, 8);
    sbx_block(s, 0);
    crypto_onetimeauth_poly1305_init(&s->mac, s->ks);
    s->pos = 32;
}

/* Decrypt in place; the MAC covers the ciphertext. */
static void sbx_decrypt(sbx_t *s, uint8_t *d, size_t n)
{
    crypto_onetimeauth_poly1305_update(&s->mac, d, n);
    while (n && (s->pos & 63)) {
        *d++ ^= s->ks[s->pos & 63];
        s->pos++;
        n--;
    }
    size_t full = n & ~(size_t)63;
    if (full) {
        crypto_stream_salsa20_xor_ic(d, d, full, s->n8, s->pos / 64, s->subkey);
        d += full;
        n -= full;
        s->pos += full;
    }
    if (n) {
        sbx_block(s, s->pos / 64);
        for (size_t i = 0; i < n; i++) d[i] ^= s->ks[i];
        s->pos += n;
    }
}

static bool sbx_verify(sbx_t *s, const uint8_t tag[16])
{
    uint8_t t[16];
    crypto_onetimeauth_poly1305_final(&s->mac, t);
    bool ok = crypto_verify_16(t, tag) == 0;
    sodium_memzero(t, sizeof(t));
    return ok;
}

static void sbx_wipe(sbx_t *s) { sodium_memzero(s, sizeof(*s)); }

/* ---------------------------------------------------------------------
 * One connection: TLS, HTTP/2, hello
 * ------------------------------------------------------------------- */

typedef struct {
    int server;                 /* index in the description, -1: none */
    smp_tls_t *tls;
    xftp_h2_t h2;
    bool h2_open;
    uint8_t session[XFTP_SESSION_ID_LEN];
    uint16_t version;
} xconn_t;

static int tls_io_read(void *io, uint8_t *b, size_t n)
{
    int r = smp_tls_read((smp_tls_t *)io, b, n);
    if (r > 0) return r;
    return r == SMP_TLS_WANT_IO ? 0 : -1;
}

static int tls_io_write(void *io, const uint8_t *b, size_t n)
{
    int r = smp_tls_write((smp_tls_t *)io, b, n);
    if (r > 0) return r;
    return r == SMP_TLS_WANT_IO ? 0 : -1;
}

static void conn_close(xconn_t *c)
{
    if (c->h2_open) xftp_h2_close(&c->h2);
    c->h2_open = false;
    if (c->tls) smp_tls_close(c->tls);
    c->tls = NULL;
    c->server = -1;
    sodium_memzero(c->session, sizeof(c->session));
}

static int map_h2(int r)
{
    switch (r) {
    case H2_OK:            return SG_XFTP_OK;
    case H2_ERR_TIMEOUT:   return SG_XFTP_ERR_TIMEOUT;
    case H2_ERR_CANCELLED: return SG_XFTP_ERR_CANCELLED;
    case H2_ERR_NOMEM:     return SG_XFTP_ERR_NOMEM;
    case H2_ERR_IO:        return SG_XFTP_ERR_IO;
    case H2_ERR_SINK:      return SG_XFTP_ERR_PROTOCOL;
    default:               return SG_XFTP_ERR_PROTOCOL;
    }
}

static int map_proto(int r)
{
    switch (r) {
    case XFTP_E_OK:          return SG_XFTP_OK;
    case XFTP_E_SESSION:
    case XFTP_E_IDENTITY:
    case XFTP_E_VERSION:     return SG_XFTP_ERR_HANDSHAKE;
    case XFTP_E_SRV_AUTH:    return SG_XFTP_ERR_AUTH;
    case XFTP_E_SRV_NO_FILE: return SG_XFTP_ERR_NO_FILE;
    case XFTP_E_SRV_BLOCKED: return SG_XFTP_ERR_BLOCKED;
    case XFTP_E_SRV_TIMEOUT: return SG_XFTP_ERR_TIMEOUT;
    case XFTP_E_SRV_DIGEST:  return SG_XFTP_ERR_CHUNK_DIGEST;
    case XFTP_E_SRV_QUOTA:
    case XFTP_E_SRV_SIZE:
    case XFTP_E_SRV_OTHER:   return SG_XFTP_ERR_SERVER;
    default:                 return SG_XFTP_ERR_PROTOCOL;
    }
}

typedef struct {
    uint8_t *buf;
    size_t len, cap;
    bool overflow;
} collect_t;

static int collect_cb(const uint8_t *d, size_t n, void *ctx)
{
    collect_t *c = ctx;
    if (n > c->cap - c->len) { c->overflow = true; return 1; }
    memcpy(c->buf + c->len, d, n);
    c->len += n;
    return 0;
}

static int conn_open(xconn_t *c, const xftp_server_t *srv, int si, const xftp_get_opts_t *o,
                     cancel_ctx_t *cc, uint8_t *block, sg_xftp_stats_t *st)
{
    char host[XFTP_HOSTS_MAX];
    if (xftp_server_host(srv, o->tor, host, sizeof(host)) != 0) return SG_XFTP_ERR_CONNECT;
    int64_t t0 = now_ms();

    sg_stream_opts_t so;
    memset(&so, 0, sizeof(so));
    sg_stream_isolation_init(&so.isolation, srv->key_hash, SG_PURPOSE_PEER,
                             o->peer_slot, o->slot_generation);
    so.connect_timeout_ms = XFTP_CONNECT_TIMEOUT_MS;
    sg_stream_t *stream = NULL;
    int orc = o->tr->open(host, srv->port, &so, &stream);
    if (orc != SG_STREAM_OK) {
        if (orc == SG_STREAM_NOT_READY) return SG_XFTP_ERR_NOT_READY;
        if (orc == SG_STREAM_CANCELLED) return SG_XFTP_ERR_CANCELLED;
        return SG_XFTP_ERR_CONNECT;
    }
    if (is_cancelled(cc)) {
        o->tr->close(stream);
        return SG_XFTP_ERR_CANCELLED;
    }
    int64_t t_tcp = now_ms();
    const smp_tls_opts_t to = { .alpn = XFTP_ALPN, .sni = false };
    smp_tls_reason_t why = SMP_TLS_REASON_NONE;
    int rc = smp_tls_open_ex(o->tr, stream, host, srv->key_hash, XFTP_TLS_HANDSHAKE_MS, &to,
                             &c->tls, &why);                /* closes the stream on error */
    if (rc != SMP_TLS_OK) {
        c->tls = NULL;
        if (why == SMP_TLS_REASON_NONE) {
            /* no certificate was refused: the connection broke during the
             * handshake (a reset, a timeout), worth another try */
            XLOGW("TLS handshake broke off (%d)", rc);
            return is_cancelled(cc) ? SG_XFTP_ERR_CANCELLED : SG_XFTP_ERR_CONNECT;
        }
        XLOGW("server not authenticated: TLS %d (%s)", rc, smp_tls_reason_str(why));
        return SG_XFTP_ERR_TLS;
    }
    st->connections++;
    int64_t t_tls = now_ms();
    smp_tls_set_read_timeout(c->tls, XFTP_TLS_STEP_MS);
    uint8_t binding[SMP_TLS_BINDING_LEN];
    if (smp_tls_binding(c->tls, binding) != SMP_TLS_OK) {
        conn_close(c);
        return SG_XFTP_ERR_TLS;
    }

    xftp_h2_io_t io = { .read = tls_io_read, .write = tls_io_write, .now_ms = now_ms, .io = c->tls };
    rc = xftp_h2_open(&c->h2, &io, host, is_cancelled, cc);
    if (rc != H2_OK) {
        sodium_memzero(binding, sizeof(binding));
        conn_close(c);
        return map_h2(rc);
    }
    c->h2_open = true;
    if (o->idle_ms) c->h2.idle_ms = o->idle_ms;

    /* server hello: POST with no body, answered by one padded block */
    collect_t col = { .buf = block, .cap = XFTP_BLOCK_SIZE };
    rc = xftp_h2_post(&c->h2, NULL, 0, collect_cb, &col, XFTP_HELLO_TIMEOUT_MS);
    int res = SG_XFTP_OK;
    size_t ml = 0;
    const uint8_t *m = NULL;
    xftp_server_hello_t sh;
    if (rc != H2_OK) res = col.overflow ? SG_XFTP_ERR_PROTOCOL : map_h2(rc);
    else if (col.len != XFTP_BLOCK_SIZE || !(m = xftp_unpad(block, col.len, &ml)))
        res = SG_XFTP_ERR_PROTOCOL;
    else if (xftp_parse_server_hello(m, ml, &sh) != XFTP_E_OK)
        res = SG_XFTP_ERR_PROTOCOL;
    else {
        int pr = xftp_check_server_hello(m, &sh, binding, srv->key_hash, &c->version);
        /* Phone 18: the hello's X25519 key must be signed by the TLS
         * leaf's key (upstream: C.verifyX509 with the peer's leaf key) */
        if (pr == XFTP_E_OK) {
            int alg = 0;
            size_t kl = 0;
            uint8_t lk[SMP_TLS_LEAF_KEY_MAX];
            if (smp_tls_peer_key(c->tls, &alg, lk, &kl) != SMP_TLS_OK)
                pr = XFTP_E_SIGNED_KEY;
            else
                pr = xftp_check_signed_key(m, &sh, alg, lk, kl, NULL);
            sodium_memzero(lk, sizeof(lk));
        }
        if (pr != XFTP_E_OK) {
            XLOGW("server hello refused: %s", xftp_proto_strerror(pr));
            res = SG_XFTP_ERR_HANDSHAKE;
        }
    }
    if (res == SG_XFTP_OK) {
        memcpy(c->session, sh.session_id, XFTP_SESSION_ID_LEN);
        uint8_t ch[40];
        int chl = xftp_client_hello(c->version, srv->key_hash, ch, sizeof(ch));
        if (chl < 0 || xftp_pad(ch, (size_t)chl, block) != XFTP_E_OK) {
            res = SG_XFTP_ERR_PROTOCOL;
        } else {
            uint8_t none[1];
            collect_t empty = { .buf = none, .cap = 0 };
            rc = xftp_h2_post(&c->h2, block, XFTP_BLOCK_SIZE, collect_cb, &empty, XFTP_HELLO_TIMEOUT_MS);
            if (rc != H2_OK) res = empty.overflow ? SG_XFTP_ERR_PROTOCOL : map_h2(rc);
        }
    }
    sodium_memzero(binding, sizeof(binding));
    sodium_memzero(&sh, sizeof(sh));
    if (res != SG_XFTP_OK) {
        conn_close(c);
        return res;
    }
    c->server = si;
    st->version = c->version;
    int64_t t_end = now_ms();
    /* the phases, for the throughput measurements (no host) */
    XLOGI("connected: TCP %u ms, TLS %u ms, HTTP/2 and hellos %u ms, XFTP v%u (internal RAM %u KB)",
          (unsigned)(t_tcp - t0), (unsigned)(t_tls - t_tcp), (unsigned)(t_end - t_tls), (unsigned)c->version,
          IRAM_KB());
    uint32_t ms = (uint32_t)(t_end - t0);
    if (ms > st->ms_connect_max) st->ms_connect_max = ms;
    return SG_XFTP_OK;
}

/* ---------------------------------------------------------------------
 * FGET of one chunk replica into the staging buffer
 * ------------------------------------------------------------------- */

typedef struct filedec filedec_t;
static int file_chunk(filedec_t *f, uint8_t *c, size_t n, const sg_xftp_sink_t *sink,
                      const xftp_get_opts_t *o);

typedef struct {
    uint8_t *block;             /* the response block */
    size_t block_len;
    const uint8_t *session;
    const uint8_t *entity;
    size_t entity_len;
    uint8_t *eph_sk;            /* our X25519 secret for this request */
    int resp_err;               /* SG_XFTP_ERR_* from the response block */
    bool file;                  /* FILE received: the body follows */
    sbx_t sb;
    uint8_t *stage;             /* NULL: the chunk is streamed (below) */
    uint32_t chunk_size;
    size_t body;                /* body bytes received */
    uint8_t tag[16];
    /* Phone 18: a chunk over XFTP_STAGE_MAX (the 4 MB chunks of files over
     * about 3 MB) goes on to the file layer as it arrives, through the
     * block buffer; its SHA-256 is summed meanwhile. Its transit tag and
     * SHA-256 are checked at its end as for a staged chunk, but a failure
     * then ends the download (the file layer has moved on: no other
     * replica). Nothing counts before the file's SHA-512 and tag anyway. */
    crypto_hash_sha256_state sha;
    filedec_t *fd;
    const sg_xftp_sink_t *sink;
    const xftp_get_opts_t *o;
    int file_err;               /* the file layer's error while streaming */
    bool fed;                   /* bytes went on to the file layer */
} fget_t;

static int fget_cb(const uint8_t *d, size_t n, void *ctx)
{
    fget_t *f = ctx;
    while (n) {
        if (f->block_len < XFTP_BLOCK_SIZE) {
            size_t k = XFTP_BLOCK_SIZE - f->block_len;
            if (k > n) k = n;
            memcpy(f->block + f->block_len, d, k);
            f->block_len += k;
            d += k;
            n -= k;
            if (f->block_len < XFTP_BLOCK_SIZE) return 0;
            xftp_resp_t r;
            int pr = xftp_parse_response(f->block, XFTP_BLOCK_SIZE, f->session, &r);
            if (pr != XFTP_E_OK) { f->resp_err = map_proto(pr); return 1; }
            if (r.type == XFTP_RESP_ERR) { f->resp_err = map_proto(r.err); continue; }
            if (r.type != XFTP_RESP_FILE || r.entity_len != f->entity_len ||
                memcmp(r.entity, f->entity, r.entity_len) != 0) {
                f->resp_err = SG_XFTP_ERR_PROTOCOL;
                return 1;
            }
            uint8_t k2[32];
            if (crypto_box_beforenm(k2, r.srv_dh_pub, f->eph_sk) != 0) {
                f->resp_err = SG_XFTP_ERR_PROTOCOL;   /* a low-order point */
                sodium_memzero(&r, sizeof(r));
                return 1;
            }
            sbx_init(&f->sb, k2, r.nonce);
            sodium_memzero(k2, sizeof(k2));
            sodium_memzero(&r, sizeof(r));
            f->file = true;
            continue;
        }
        if (!f->file || f->resp_err) return 1;          /* a body after ERR */
        size_t total = (size_t)f->chunk_size + 16;
        if (n > total - f->body) { f->resp_err = SG_XFTP_ERR_PROTOCOL; return 1; }
        /* ciphertext into the staging buffer, the last 16 bytes are the tag */
        size_t ct = 0;
        if (f->body < f->chunk_size) {
            ct = f->chunk_size - f->body;
            if (ct > n) ct = n;
            if (f->stage) {
                memcpy(f->stage + f->body, d, ct);
                sbx_decrypt(&f->sb, f->stage + f->body, ct);
            } else {
                /* streamed: through the block buffer, on to the file layer */
                for (size_t off = 0; off < ct;) {
                    size_t k = ct - off < XFTP_BLOCK_SIZE ? ct - off : XFTP_BLOCK_SIZE;
                    memcpy(f->block, d + off, k);
                    sbx_decrypt(&f->sb, f->block, k);
                    crypto_hash_sha256_update(&f->sha, f->block, k);
                    f->fed = true;
                    int e = file_chunk(f->fd, f->block, k, f->sink, f->o);
                    sodium_memzero(f->block, k);
                    if (e != SG_XFTP_OK) {
                        f->file_err = e;
                        return 1;
                    }
                    off += k;
                }
            }
            f->body += ct;
        }
        for (size_t i = ct; i < n; i++) f->tag[f->body++ - f->chunk_size] = d[i];
        n = 0;
    }
    return 0;
}

/* One replica of a chunk: into stage, or with stage NULL streamed on to
 * fd (*fed: bytes went on, so no other replica can follow) */
static int fget(xconn_t *c, const xftp_replica_t *rep, const xftp_chunk_t *ch, uint8_t *block,
                uint8_t *stage, filedec_t *fd, const sg_xftp_sink_t *sink, const xftp_get_opts_t *o,
                bool *fed, sg_xftp_stats_t *st)
{
    uint8_t ed_pk[32], ed_sk[64], x_pk[32], x_sk[32];
    crypto_sign_ed25519_seed_keypair(ed_pk, ed_sk, rep->key_seed);
    crypto_box_keypair(x_pk, x_sk);
    int rc = xftp_fget_block(c->session, rep->id, rep->id_len, ed_sk, x_pk, block);
    sodium_memzero(ed_sk, sizeof(ed_sk));
    if (rc != XFTP_E_OK) {
        sodium_memzero(x_sk, sizeof(x_sk));
        return SG_XFTP_ERR_PROTOCOL;
    }
    fget_t f;
    memset(&f, 0, sizeof(f));
    /* the request block is sent before the response arrives: the same
     * buffer takes the response */
    uint8_t *req = xftp_alloc(XFTP_BLOCK_SIZE);
    if (!req) {
        sodium_memzero(x_sk, sizeof(x_sk));
        return SG_XFTP_ERR_NOMEM;
    }
    memcpy(req, block, XFTP_BLOCK_SIZE);
    f.block = block;
    f.session = c->session;
    f.entity = rep->id;
    f.entity_len = rep->id_len;
    f.eph_sk = x_sk;
    f.stage = stage;
    f.chunk_size = ch->size;
    f.fd = fd;
    f.sink = sink;
    f.o = o;
    crypto_hash_sha256_init(&f.sha);
    /* a generous deadline (Tor, a slow link); a stall ends it sooner */
    uint64_t t = 60000u + (uint64_t)ch->size / 2u;   /* 2 KB/s at least */
    if (t > 900000u) t = 900000u;
    int64_t t_get = now_ms();
    int hr = xftp_h2_post(&c->h2, req, XFTP_BLOCK_SIZE, fget_cb, &f, (uint32_t)t);
    XLOGI("chunk of %u bytes: %u ms (internal RAM %u KB)", (unsigned)ch->size, (unsigned)(now_ms() - t_get),
          IRAM_KB());
    xftp_free(req, XFTP_BLOCK_SIZE);
    sodium_memzero(x_sk, sizeof(x_sk));
    st->replicas_tried++;
    st->bytes_in += f.body;

    int res = SG_XFTP_OK;
    if (f.file_err) res = f.file_err;
    else if (f.resp_err) res = f.resp_err;
    else if (hr != H2_OK) res = map_h2(hr);
    else if (f.block_len != XFTP_BLOCK_SIZE || !f.file) res = SG_XFTP_ERR_PROTOCOL;
    else if (f.body != (size_t)ch->size + 16) res = SG_XFTP_ERR_PROTOCOL;
    else if (!sbx_verify(&f.sb, f.tag)) res = SG_XFTP_ERR_TRANSIT_TAG;
    else {
        uint8_t h[32];
        if (stage) crypto_hash_sha256(h, stage, ch->size);
        else crypto_hash_sha256_final(&f.sha, h);
        if (sodium_memcmp(h, ch->digest, 32) != 0) res = SG_XFTP_ERR_CHUNK_DIGEST;
        sodium_memzero(h, sizeof(h));
    }
    if (fed) *fed = f.fed;
    sbx_wipe(&f.sb);
    sodium_memzero(&f, sizeof(f));
    if (res != SG_XFTP_OK && stage) sodium_memzero(stage, ch->size);   /* nothing unverified stays */
    return res;
}

/* ---------------------------------------------------------------------
 * The file layer
 * ------------------------------------------------------------------- */

struct filedec {
    sbx_t sb;
    crypto_hash_sha512_state sha;
    uint64_t enc_pos;           /* encrypted file bytes processed */
    uint64_t ct_len;            /* ciphertext length = size - 16 */
    uint8_t tag[16];
    uint8_t hdr[8 + 1 + 255 + 1 + 1 + 255];
    size_t hdr_have, hdr_need;  /* header bytes collected, needed (0: unknown) */
    int hdr_stage;              /* 0: up to the flag, 1: extra length, 2: extra */
    bool hdr_done;
    uint64_t content_left;      /* content bytes still to hand to the sink */
    uint64_t content_len;
    bool begun;
};

/* Plaintext p of length n: header first, then content to the sink, then
 * padding (ignored; the tag covers it). */
static int file_plain(filedec_t *f, const uint8_t *p, size_t n, const sg_xftp_sink_t *sink,
                      const xftp_get_opts_t *o)
{
    /* the length (8 bytes), the name (short), the extra flag ('0' or '1'),
     * with '1' the extra (short) */
    while (n && !f->hdr_done) {
        if (f->hdr_have >= sizeof(f->hdr)) return SG_XFTP_ERR_HEADER;
        f->hdr[f->hdr_have++] = *p++;
        n--;
        size_t h = f->hdr_have;
        if (h == 9) f->hdr_need = 10u + f->hdr[8];
        if (!f->hdr_need || h != f->hdr_need) continue;
        if (f->hdr_stage == 0) {                     /* the flag */
            uint8_t flag = f->hdr[h - 1];
            if (flag == '0') f->hdr_done = true;
            else if (flag == '1') { f->hdr_need++; f->hdr_stage = 1; }
            else return SG_XFTP_ERR_HEADER;
        } else if (f->hdr_stage == 1) {              /* the extra's length */
            f->hdr_need += f->hdr[h - 1];
            f->hdr_stage = 2;
            if (f->hdr_need == h) f->hdr_done = true;
        } else {
            f->hdr_done = true;
        }
    }
    if (f->hdr_done && !f->begun) {
        uint64_t l = 0;
        for (int i = 0; i < 8; i++) l = (l << 8) | f->hdr[i];
        size_t hl = f->hdr_have - 8;
        if (l < hl || l > f->ct_len - 8) return SG_XFTP_ERR_HEADER;
        f->content_len = l - hl;
        f->content_left = f->content_len;
        if (o->expect_size && f->content_len != o->expect_size) return SG_XFTP_ERR_HEADER;
        char name[256];
        size_t nl = f->hdr[8];
        memcpy(name, f->hdr + 9, nl);
        name[nl] = '\0';
        for (size_t i = 0; i < nl; i++)
            if ((uint8_t)name[i] < 0x20 || name[i] == '/' || name[i] == '\\') name[i] = '_';
        f->begun = true;
        if (sink->begin && sink->begin(sink->ctx, f->content_len, name) != 0) return SG_XFTP_ERR_SINK;
    }
    if (n && f->content_left) {
        size_t k = n < f->content_left ? n : (size_t)f->content_left;
        if (sink->write && sink->write(sink->ctx, p, k) != 0) return SG_XFTP_ERR_SINK;
        f->content_left -= k;
    }
    return SG_XFTP_OK;
}

/* A verified chunk: SHA-512, then decrypt in place and hand it on. */
static int file_chunk(filedec_t *f, uint8_t *c, size_t n, const sg_xftp_sink_t *sink,
                      const xftp_get_opts_t *o)
{
    crypto_hash_sha512_update(&f->sha, c, n);
    size_t ct = 0;
    if (f->enc_pos < f->ct_len) {
        uint64_t left = f->ct_len - f->enc_pos;
        ct = left < n ? (size_t)left : n;
    }
    for (size_t i = ct; i < n; i++) f->tag[f->enc_pos + i - f->ct_len] = c[i];
    if (ct) sbx_decrypt(&f->sb, c, ct);
    f->enc_pos += n;
    return ct ? file_plain(f, c, ct, sink, o) : SG_XFTP_OK;
}

/* ---------------------------------------------------------------------
 * Download
 * ------------------------------------------------------------------- */

static bool default_allowed(const xftp_server_t *srv, bool tor, void *ctx);

int xftp_download(const xftp_descr_t *d, const xftp_get_opts_t *o, const sg_xftp_sink_t *sink,
                  sg_xftp_stats_t *stats)
{
    sg_xftp_stats_t st_local;
    sg_xftp_stats_t *st = stats ? stats : &st_local;
    memset(st, 0, sizeof(*st));
    if (!d || !o || !o->tr || !sink || !d->nchunks || d->size < 16 + 8) return SG_XFTP_ERR_ARG;
    if (o->max_size && d->size > o->max_size) return SG_XFTP_ERR_TOO_LARGE;
    /* chunks up to XFTP_STAGE_MAX are staged, larger ones streamed */
    uint32_t stage_cap = 0;
    for (unsigned i = 0; i < d->nchunks; i++)
        if (d->chunks[i].size <= XFTP_STAGE_MAX && d->chunks[i].size > stage_cap) stage_cap = d->chunks[i].size;

    bool (*allowed)(const xftp_server_t *, bool, void *) = o->allowed ? o->allowed : default_allowed;
    /* every chunk needs at least one allowed server before anything opens */
    for (unsigned i = 0; i < d->nchunks; i++) {
        bool any = false;
        const xftp_chunk_t *ch = &d->chunks[i];
        for (unsigned r = 0; r < ch->nreplicas && !any; r++)
            any = allowed(&d->servers[d->replicas[ch->first + r].server], o->tor, o->allowed_ctx);
        if (!any) return SG_XFTP_ERR_NOT_APPROVED;
    }

    __atomic_add_fetch(&s_busy, 1, __ATOMIC_SEQ_CST);
    int64_t t0 = now_ms();
    cancel_ctx_t cc = { .o = o };
    uint8_t *block = xftp_alloc(XFTP_BLOCK_SIZE);
    uint8_t *stage = stage_cap ? xftp_alloc(stage_cap) : NULL;
    filedec_t *fd = xftp_alloc(sizeof(filedec_t));
    xconn_t conn = { .server = -1 };
    int res = SG_XFTP_OK;
    if (!block || (stage_cap && !stage) || !fd) {
        res = SG_XFTP_ERR_NOMEM;
        goto done;
    }
    uint8_t k2[32];
    crypto_core_hsalsa20(k2, (const uint8_t[16]){ 0 }, d->key, NULL);
    sbx_init(&fd->sb, k2, d->nonce);
    sodium_memzero(k2, sizeof(k2));
    crypto_hash_sha512_init(&fd->sha);
    fd->ct_len = d->size - 16;

    for (unsigned i = 0; i < d->nchunks && res == SG_XFTP_OK; i++) {
        const xftp_chunk_t *ch = &d->chunks[i];
        uint8_t *cs = ch->size <= XFTP_STAGE_MAX ? stage : NULL;    /* NULL: streamed */
        int err = SG_XFTP_ERR_CONNECT;
        bool got = false, fed = false;
        for (unsigned r = 0; r < ch->nreplicas && !got; r++) {
            if (is_cancelled(&cc)) { err = SG_XFTP_ERR_CANCELLED; break; }
            const xftp_replica_t *rep = &d->replicas[ch->first + r];
            if (!allowed(&d->servers[rep->server], o->tor, o->allowed_ctx)) {
                err = SG_XFTP_ERR_NOT_APPROVED;
                continue;
            }
            int e = SG_XFTP_OK;
            if (conn.server != rep->server) {
                conn_close(&conn);
                e = conn_open(&conn, &d->servers[rep->server], rep->server, o, &cc, block, st);
            }
            if (e == SG_XFTP_OK) e = fget(&conn, rep, ch, block, cs, fd, sink, o, &fed, st);
            if (e == SG_XFTP_OK) { got = true; break; }
            st->last_error = e;
            err = e;
            XLOGW("chunk %u, replica %u: %s", i + 1, r + 1, sg_xftp_strerror(e));
            /* a broken or doubtful connection is not used again */
            conn_close(&conn);
            if (e == SG_XFTP_ERR_CANCELLED || e == SG_XFTP_ERR_NOMEM || fed) break;
        }
        if (!got) { res = err; break; }
        st->chunks++;
        if (cs) {
            res = file_chunk(fd, cs, ch->size, sink, o);
            sodium_memzero(cs, ch->size);
        }
    }

    if (res == SG_XFTP_OK) {
        uint8_t h[64];
        crypto_hash_sha512_final(&fd->sha, h);
        bool dig = sodium_memcmp(h, d->digest, 64) == 0;
        sodium_memzero(h, sizeof(h));
        if (fd->enc_pos != d->size) res = SG_XFTP_ERR_PROTOCOL;
        else if (!dig) res = SG_XFTP_ERR_FILE_DIGEST;
        else if (!sbx_verify(&fd->sb, fd->tag)) res = SG_XFTP_ERR_FILE_TAG;
        else if (!fd->begun || fd->content_left) res = SG_XFTP_ERR_HEADER;
        else if (sink->commit && sink->commit(sink->ctx) != 0) res = SG_XFTP_ERR_SINK;
    }

done:
    conn_close(&conn);
    if (res != SG_XFTP_OK && sink->abort) sink->abort(sink->ctx);
    if (fd) sbx_wipe(&fd->sb);
    xftp_free(fd, sizeof(filedec_t));
    xftp_free(stage, stage_cap);
    xftp_free(block, XFTP_BLOCK_SIZE);
    st->ms_total = (uint32_t)(now_ms() - t0);
    __atomic_sub_fetch(&s_busy, 1, __ATOMIC_SEQ_CST);
    if (res == SG_XFTP_OK)
        XLOGI("file verified: %u chunks, %u ms", (unsigned)st->chunks, (unsigned)st->ms_total);
    else
        XLOGW("file refused: %s", sg_xftp_strerror(res));
    return res;
}

static bool default_allowed(const xftp_server_t *srv, bool tor, void *ctx)
{
    (void)ctx;
    return xftp_policy_allowed(srv, tor);
}

/* =====================================================================
 * Phone 18f: upload (see xftp_client.h)
 * ===================================================================== */

#define KB64   (64u * 1024u)
#define KB256  (256u * 1024u)
#define MB1    (1024u * 1024u)
#define MB4    (4u * 1024u * 1024u)

int xftp_chunk_sizes(uint64_t payload, uint32_t *out, int cap)
{
    uint32_t small, big;
    if (payload > (uint64_t)MB4 * 3 / 4) { small = MB1; big = MB4; }
    else if (payload > (uint64_t)MB1 * 3 / 4) { small = KB256; big = MB1; }
    else { small = KB64; big = KB256; }
    int n = 0;
    uint64_t size = payload;
    while (size) {
        if (size >= big) {
            uint64_t n1 = size / big;
            for (uint64_t i = 0; i < n1; i++) {
                if (n >= (int)XFTP_CHUNKS_MAX) return -1;
                if (out && n < cap) out[n] = big;
                n++;
            }
            size %= big;
        } else if (size > (uint64_t)big * 3 / 4) {
            if (n >= (int)XFTP_CHUNKS_MAX) return -1;
            if (out && n < cap) out[n] = big;
            n++;
            size = 0;
        } else {
            uint64_t n2 = (size + small - 1) / small;
            for (uint64_t i = 0; i < n2; i++) {
                if (n >= (int)XFTP_CHUNKS_MAX) return -1;
                if (out && n < cap) out[n] = small;
                n++;
            }
            size = 0;
        }
    }
    return n;
}

void xftp_size_str(uint64_t v, char out[24])
{
    if (v % 1024) snprintf(out, 24, "%llu", (unsigned long long)v);
    else if ((v / 1024) % 1024) snprintf(out, 24, "%llukb", (unsigned long long)(v / 1024));
    else if ((v / MB1) % 1024) snprintf(out, 24, "%llumb", (unsigned long long)(v / MB1));
    else snprintf(out, 24, "%llugb", (unsigned long long)(v / (1024ull * MB1)));
}

/* The MAC covers the ciphertext: XOR first, then authenticate. */
static void sbx_encrypt(sbx_t *s, uint8_t *d, size_t n)
{
    uint8_t *p = d;
    size_t m = n;
    while (m && (s->pos & 63)) {
        *p++ ^= s->ks[s->pos & 63];
        s->pos++;
        m--;
    }
    size_t full = m & ~(size_t)63;
    if (full) {
        crypto_stream_salsa20_xor_ic(p, p, full, s->n8, s->pos / 64, s->subkey);
        p += full;
        m -= full;
        s->pos += full;
    }
    if (m) {
        sbx_block(s, s->pos / 64);
        for (size_t i = 0; i < m; i++) p[i] ^= s->ks[i];
        s->pos += m;
    }
    crypto_onetimeauth_poly1305_update(&s->mac, d, n);
}

#define ENC_WORK 16384u

/* The file layer as a stream: plaintext in, ciphertext out to emit */
typedef struct {
    sbx_t sb;
    uint8_t *work;
    uint64_t content_left;
    uint64_t pad_left;
    int (*emit)(void *ctx, const uint8_t *d, size_t n);
    void *ectx;
    int err;
} enc_t;

static int enc_out(enc_t *e, const uint8_t *p, size_t n)
{
    while (n) {
        size_t k = n < ENC_WORK ? n : ENC_WORK;
        memcpy(e->work, p, k);
        sbx_encrypt(&e->sb, e->work, k);
        int r = e->emit(e->ectx, e->work, k);
        sodium_memzero(e->work, k);
        if (r) return r;
        p += k;
        n -= k;
    }
    return 0;
}

static int enc_write(void *ctx, const uint8_t *d, size_t n)
{
    enc_t *e = ctx;
    if (e->err) return 1;
    if ((uint64_t)n > e->content_left) { e->err = SG_XFTP_ERR_HEADER; return 1; }  /* the source grew */
    e->content_left -= n;
    int r = enc_out(e, d, n);
    if (r) { if (!e->err) e->err = r < 0 ? r : SG_XFTP_ERR_IO; return 1; }
    return 0;
}

typedef struct {
    uint8_t key[32];
    uint8_t nonce[24];
    uint8_t hdr[8 + 1 + 255 + 1];
    size_t hdr_len;
    uint64_t size;            /* content */
    uint64_t enc_size;
    uint64_t pad;
} filecfg_t;

/* One pass: header, the produced content, padding, tag */
static int enc_pass(const filecfg_t *f, const xftp_put_src_t *src, uint8_t *work,
                    int (*emit)(void *, const uint8_t *, size_t), void *ectx)
{
    enc_t e;
    memset(&e, 0, sizeof(e));
    e.work = work;
    e.emit = emit;
    e.ectx = ectx;
    e.content_left = f->size;
    e.pad_left = f->pad;
    uint8_t k2[32];
    crypto_core_hsalsa20(k2, (const uint8_t[16]){ 0 }, f->key, NULL);
    sbx_init(&e.sb, k2, f->nonce);
    sodium_memzero(k2, sizeof(k2));
    int res = SG_XFTP_OK;
    int r = enc_out(&e, f->hdr, f->hdr_len);
    if (r) res = r < 0 ? r : SG_XFTP_ERR_IO;
    if (res == SG_XFTP_OK) {
        sg_meta_out_t out = { .write = enc_write, .ctx = &e };
        int pr = src->produce(src->ctx, &out);
        if (e.err) res = e.err;
        else if (pr) res = SG_XFTP_ERR_SINK;            /* the source failed */
        else if (e.content_left) res = SG_XFTP_ERR_HEADER;  /* fewer bytes than announced */
    }
    while (res == SG_XFTP_OK && e.pad_left) {
        size_t k = e.pad_left < ENC_WORK ? (size_t)e.pad_left : ENC_WORK;
        memset(e.work, '#', k);
        sbx_encrypt(&e.sb, e.work, k);
        r = emit(ectx, e.work, k);
        if (r) res = r < 0 ? r : SG_XFTP_ERR_IO;
        e.pad_left -= k;
    }
    if (res == SG_XFTP_OK) {
        uint8_t tag[16];
        crypto_onetimeauth_poly1305_final(&e.sb.mac, tag);
        r = emit(ectx, tag, sizeof(tag));
        sodium_memzero(tag, sizeof(tag));
        if (r) res = r < 0 ? r : SG_XFTP_ERR_IO;
    }
    sbx_wipe(&e.sb);
    sodium_memzero(work, ENC_WORK);
    return res;
}

typedef struct {
    uint32_t size;
    uint64_t off;
    uint8_t digest[32];
    uint8_t snd_sk[64];
    uint8_t snd_id[XFTP_ID_MAX];
    uint8_t snd_id_len;
    uint8_t rcp_seed[32];
    uint8_t rcp_id[XFTP_ID_MAX];
    uint8_t rcp_id_len;
    bool created, uploaded;
} upchunk_t;

/* pass 1: digests */
typedef struct {
    upchunk_t *ch;
    uint32_t n, cur;
    uint64_t pos;
    crypto_hash_sha512_state file;
    crypto_hash_sha256_state chunk;
    const volatile bool *cancel;
} dig_t;

static int dig_emit(void *ctx, const uint8_t *d, size_t n)
{
    dig_t *g = ctx;
    if (__atomic_load_n(&s_cancel_all, __ATOMIC_SEQ_CST) || (g->cancel && *g->cancel))
        return SG_XFTP_ERR_CANCELLED;
    crypto_hash_sha512_update(&g->file, d, n);
    while (n) {
        if (g->cur >= g->n) return SG_XFTP_ERR_PROTOCOL;
        upchunk_t *c = &g->ch[g->cur];
        uint64_t end = c->off + c->size;
        size_t k = (uint64_t)n < end - g->pos ? n : (size_t)(end - g->pos);
        crypto_hash_sha256_update(&g->chunk, d, k);
        g->pos += k;
        d += k;
        n -= k;
        if (g->pos == end) {
            crypto_hash_sha256_final(&g->chunk, c->digest);
            crypto_hash_sha256_init(&g->chunk);
            g->cur++;
        }
    }
    return 0;
}

/* pass 2: the uploads */
typedef struct {
    upchunk_t *ch;
    uint32_t n, cur;          /* the chunk being uploaded */
    uint64_t pos;             /* encrypted bytes seen in this pass */
    uint64_t total;
    xconn_t *conn;
    uint8_t *block;
    uint8_t *resp;
    collect_t col;
    bool open;
    crypto_hash_sha256_state sha;
    const xftp_put_opts_t *o;
    cancel_ctx_t *cc;
    uint64_t done;            /* uploaded bytes (whole chunks) */
    int err;
} put_t;

static uint32_t req_timeout(uint32_t size)
{
    uint64_t t = 60000u + (uint64_t)size / 2u;   /* 2 KB/s at least */
    return t > 900000u ? 900000u : (uint32_t)t;
}

static int put_finish(put_t *p, upchunk_t *c)
{
    int hr = xftp_h2_req_end(&p->conn->h2);
    p->open = false;
    if (p->col.overflow) return SG_XFTP_ERR_PROTOCOL;
    xftp_resp_t r;
    if (p->col.len != XFTP_BLOCK_SIZE) return hr != H2_OK ? map_h2(hr) : SG_XFTP_ERR_PROTOCOL;
    int pr = xftp_parse_response(p->resp, XFTP_BLOCK_SIZE, p->conn->session, &r);
    if (pr != XFTP_E_OK) return map_proto(pr);
    if (r.type == XFTP_RESP_ERR) return map_proto(r.err);
    if (hr != H2_OK) return map_h2(hr);
    if (r.type != XFTP_RESP_OK) return SG_XFTP_ERR_PROTOCOL;
    uint8_t h[32];
    crypto_hash_sha256_final(&p->sha, h);
    bool same = sodium_memcmp(h, c->digest, 32) == 0;
    sodium_memzero(h, sizeof(h));
    if (!same) return SG_XFTP_ERR_CHUNK_DIGEST;   /* the source gave other bytes */
    c->uploaded = true;
    p->done += c->size;
    if (p->o->progress) p->o->progress(p->o->progress_ctx, p->done, p->total);
    return SG_XFTP_OK;
}

static int put_emit(void *ctx, const uint8_t *d, size_t n)
{
    put_t *p = ctx;
    if (is_cancelled(p->cc)) return SG_XFTP_ERR_CANCELLED;
    while (n) {
        if (p->cur >= p->n) return SG_XFTP_ERR_PROTOCOL;
        upchunk_t *c = &p->ch[p->cur];
        uint64_t end = c->off + c->size;
        size_t k = (uint64_t)n < end - p->pos ? n : (size_t)(end - p->pos);
        if (c->uploaded) {
            /* uploaded before a failure: skipped (still encrypted, for the tag) */
            p->pos += k;
            d += k;
            n -= k;
            if (p->pos == end) p->cur++;
            continue;
        }
        if (!p->open) {
            if (xftp_fput_block(p->conn->session, c->snd_id, c->snd_id_len, c->snd_sk, p->block) != XFTP_E_OK)
                return SG_XFTP_ERR_PROTOCOL;
            p->col.buf = p->resp;
            p->col.len = 0;
            p->col.cap = XFTP_BLOCK_SIZE;
            p->col.overflow = false;
            int hr = xftp_h2_req_begin(&p->conn->h2, (uint64_t)XFTP_BLOCK_SIZE + c->size, collect_cb, &p->col,
                                       req_timeout(c->size));
            if (hr == H2_OK) hr = xftp_h2_req_write(&p->conn->h2, p->block, XFTP_BLOCK_SIZE);
            if (hr < 0) return map_h2(hr);
            p->open = true;
            crypto_hash_sha256_init(&p->sha);
            if (hr == 1) {
                int e = put_finish(p, c);
                return e == SG_XFTP_OK ? SG_XFTP_ERR_PROTOCOL : e;
            }
        }
        crypto_hash_sha256_update(&p->sha, d, k);
        int hr = xftp_h2_req_write(&p->conn->h2, d, k);
        if (hr < 0) { p->open = false; return map_h2(hr); }
        if (hr == 1) {
            /* the server answered before the body ended: its error */
            int e = put_finish(p, c);
            return e == SG_XFTP_OK ? SG_XFTP_ERR_PROTOCOL : e;
        }
        p->pos += k;
        d += k;
        n -= k;
        if (p->pos == end) {
            int e = put_finish(p, c);
            if (e != SG_XFTP_OK) return e;
            p->cur++;
        }
    }
    return 0;
}

static void pause_ms(const cancel_ctx_t *cc, uint32_t ms)
{
#ifdef ESP_PLATFORM
    for (uint32_t t = 0; t < ms && !is_cancelled((void *)cc); t += 100) vTaskDelay(pdMS_TO_TICKS(100));
#elif defined(_WIN32)
    for (uint32_t t = 0; t < ms && !is_cancelled((void *)cc); t += 100) Sleep(100);
#else
    for (uint32_t t = 0; t < ms && !is_cancelled((void *)cc); t += 100) {
        struct timespec ts = { 0, 100 * 1000000L };
        nanosleep(&ts, NULL);
    }
#endif
}

/* FNEW of one chunk on the open connection */
static int fnew(xconn_t *c, upchunk_t *ch, uint8_t *block, uint8_t *resp, int64_t *expires)
{
    uint8_t snd_pk[32], rcp_pk[32], rcp_sk[64];
    crypto_sign_ed25519_keypair(snd_pk, ch->snd_sk);
    crypto_sign_ed25519_keypair(rcp_pk, rcp_sk);
    crypto_sign_ed25519_sk_to_seed(ch->rcp_seed, rcp_sk);
    sodium_memzero(rcp_sk, sizeof(rcp_sk));
    int rc = xftp_fnew_block(c->session, c->version, ch->snd_sk, snd_pk, rcp_pk, ch->size, ch->digest, block);
    if (rc != XFTP_E_OK) return SG_XFTP_ERR_PROTOCOL;
    collect_t col = { .buf = resp, .cap = XFTP_BLOCK_SIZE };
    int hr = xftp_h2_post(&c->h2, block, XFTP_BLOCK_SIZE, collect_cb, &col, 60000);
    if (col.overflow) return SG_XFTP_ERR_PROTOCOL;
    if (col.len != XFTP_BLOCK_SIZE) return hr != H2_OK ? map_h2(hr) : SG_XFTP_ERR_PROTOCOL;
    xftp_resp_t r;
    int pr = xftp_parse_response(resp, XFTP_BLOCK_SIZE, c->session, &r);
    if (pr != XFTP_E_OK) return map_proto(pr);
    if (r.type == XFTP_RESP_ERR) return map_proto(r.err);
    if (hr != H2_OK) return map_h2(hr);
    if (r.type != XFTP_RESP_SIDS) return SG_XFTP_ERR_PROTOCOL;
    memcpy(ch->snd_id, r.snd_id, r.snd_id_len);
    ch->snd_id_len = (uint8_t)r.snd_id_len;
    memcpy(ch->rcp_id, r.rcp_id, r.rcp_id_len);
    ch->rcp_id_len = (uint8_t)r.rcp_id_len;
    ch->created = true;
    if (r.expires && (!*expires || r.expires < *expires)) *expires = r.expires;
    sodium_memzero(&r, sizeof(r));
    return SG_XFTP_OK;
}

/* FDEL of every chunk created (a cancel, a failure): best effort */
static void fdel_all(xconn_t *c, upchunk_t *ch, uint32_t n, uint8_t *block, uint8_t *resp)
{
    if (!c->h2_open) return;
    for (uint32_t i = 0; i < n; i++) {
        if (!ch[i].created) continue;
        if (xftp_fdel_block(c->session, ch[i].snd_id, ch[i].snd_id_len, ch[i].snd_sk, block) != XFTP_E_OK)
            continue;
        collect_t col = { .buf = resp, .cap = XFTP_BLOCK_SIZE };
        if (xftp_h2_post(&c->h2, block, XFTP_BLOCK_SIZE, collect_cb, &col, 15000) != H2_OK) break;
    }
}

/* base64url with padding (strEncode of a ByteString) */
static int b64(const uint8_t *bin, size_t n, char *out, size_t cap)
{
    size_t need = sodium_base64_encoded_len(n, sodium_base64_VARIANT_URLSAFE);
    if (need > cap) return -1;
    sodium_bin2base64(out, cap, bin, n, sodium_base64_VARIANT_URLSAFE);
    return (int)strlen(out);
}

static const uint8_t ED25519_PKCS8_PFX[16] = {
    0x30, 0x2e, 0x02, 0x01, 0x00, 0x30, 0x05, 0x06, 0x03, 0x2b, 0x65, 0x70, 0x04, 0x22, 0x04, 0x20,
};

typedef struct {
    char *b;
    size_t len, cap;
    bool bad;
} sbuf_t;

static void sb_add(sbuf_t *s, const char *t, size_t n)
{
    if (s->bad || n > s->cap - s->len - 1) { s->bad = true; return; }
    memcpy(s->b + s->len, t, n);
    s->len += n;
    s->b[s->len] = '\0';
}
static void sb_str(sbuf_t *s, const char *t) { sb_add(s, t, strlen(t)); }

/* A plain YAML scalar unless it reads as a number (Data.Yaml quotes it) */
static void sb_scalar(sbuf_t *s, const char *t)
{
    bool digits = *t != '\0';
    for (const char *p = t; *p; p++)
        if (*p < '0' || *p > '9') digits = false;
    if (digits) { sb_str(s, "'"); sb_str(s, t); sb_str(s, "'"); }
    else sb_str(s, t);
}

static void sb_b64(sbuf_t *s, const uint8_t *bin, size_t n)
{
    char t[180];
    if (b64(bin, n, t, sizeof(t)) < 0) { s->bad = true; return; }
    sb_scalar(s, t);
    sodium_memzero(t, sizeof(t));
}

/* "xftp://keyhash@hosts[:port]" of a server */
static void sb_server(sbuf_t *s, const xftp_server_t *srv)
{
    sb_str(s, "xftp://");
    sb_b64(s, srv->key_hash, XFTP_KEY_HASH_LEN);
    sb_str(s, "@");
    sb_str(s, srv->hosts);
    if (srv->port != 443) {
        char p[8];
        snprintf(p, sizeof(p), ":%u", (unsigned)srv->port);
        sb_str(s, p);
    }
}

/* The recipient's description, as Data.Yaml writes encodeFileDescription
 * (keys in order, one server: one replicas entry) */
static int descr_build(const filecfg_t *f, const uint8_t digest[64], const upchunk_t *ch, uint32_t n,
                       const xftp_server_t *srv, char **out, size_t *out_len)
{
    size_t cap = 512 + (size_t)n * 220 + strlen(srv->hosts);
    sbuf_t s = { .b = xftp_alloc(cap), .cap = cap };
    if (!s.b) return SG_XFTP_ERR_NOMEM;
    char z[24];
    xftp_size_str(ch[0].size, z);
    sb_str(&s, "chunkSize: ");
    sb_scalar(&s, z);
    sb_str(&s, "\ndigest: ");
    sb_b64(&s, digest, 64);
    sb_str(&s, "\nkey: ");
    sb_b64(&s, f->key, 32);
    sb_str(&s, "\nnonce: ");
    sb_b64(&s, f->nonce, 24);
    sb_str(&s, "\nparty: recipient\nreplicas:\n- chunks:\n");
    for (uint32_t i = 0; i < n; i++) {
        char t[200];
        int k = snprintf(t, sizeof(t), "  - %u:", (unsigned)(i + 1));
        sb_add(&s, t, (size_t)k);
        if (b64(ch[i].rcp_id, ch[i].rcp_id_len, t, sizeof(t)) < 0) s.bad = true;
        else sb_str(&s, t);
        sb_str(&s, ":");
        uint8_t der[48];
        memcpy(der, ED25519_PKCS8_PFX, sizeof(ED25519_PKCS8_PFX));
        memcpy(der + 16, ch[i].rcp_seed, 32);
        if (b64(der, sizeof(der), t, sizeof(t)) < 0) s.bad = true;
        else sb_str(&s, t);
        sodium_memzero(der, sizeof(der));
        sb_str(&s, ":");
        if (b64(ch[i].digest, 32, t, sizeof(t)) < 0) s.bad = true;
        else sb_str(&s, t);
        if (ch[i].size != ch[0].size) {
            xftp_size_str(ch[i].size, z);
            sb_str(&s, ":");
            sb_str(&s, z);
        }
        sb_str(&s, "\n");
        sodium_memzero(t, sizeof(t));
    }
    sb_str(&s, "  server: ");
    sb_server(&s, srv);
    xftp_size_str(f->enc_size, z);
    sb_str(&s, "\nsize: ");
    sb_scalar(&s, z);
    sb_str(&s, "\n");
    if (s.bad) {
        xftp_free(s.b, cap);
        return SG_XFTP_ERR_PROTOCOL;
    }
    /* the exact size, so xftp_put_free knows what to wipe */
    char *exact = xftp_alloc(s.len + 1);
    if (!exact) {
        xftp_free(s.b, cap);
        return SG_XFTP_ERR_NOMEM;
    }
    memcpy(exact, s.b, s.len + 1);
    *out_len = s.len;
    *out = exact;
    xftp_free(s.b, cap);
    return SG_XFTP_OK;
}

void xftp_put_free(xftp_put_result_t *res)
{
    if (!res || !res->descr) return;
    xftp_free(res->descr, res->descr_len + 1);
    res->descr = NULL;
    res->descr_len = 0;
}

int xftp_upload(const xftp_put_src_t *src, const xftp_put_opts_t *o, xftp_put_result_t *res)
{
    if (!src || !o || !res || !src->produce || !o->tr || !o->servers || o->nservers <= 0 || !src->name)
        return SG_XFTP_ERR_ARG;
    memset(res, 0, sizeof(*res));
    res->server = -1;
    size_t nl = strlen(src->name);
    if (nl == 0 || nl > 255) return SG_XFTP_ERR_ARG;
    if (src->size > XFTP_SEND_MAX) return SG_XFTP_ERR_TOO_LARGE;

    /* the file layer: Int64(len) FileHeader(short(name) '0') content pad tag */
    filecfg_t *f = xftp_alloc(sizeof(filecfg_t));
    if (!f) return SG_XFTP_ERR_NOMEM;
    f->size = src->size;
    uint64_t fsz = 1 + nl + 1 + src->size;          /* fileSize' = header + content */
    for (int i = 0; i < 8; i++) f->hdr[i] = (uint8_t)(fsz >> (56 - 8 * i));
    f->hdr[8] = (uint8_t)nl;
    memcpy(f->hdr + 9, src->name, nl);
    f->hdr[9 + nl] = '0';
    f->hdr_len = 10 + nl;
    uint64_t payload = fsz + 8 + 16;
    int nch = xftp_chunk_sizes(payload, NULL, 0);
    if (nch <= 0) {
        xftp_free(f, sizeof(*f));
        return SG_XFTP_ERR_TOO_LARGE;
    }
    uint32_t *sizes = xftp_alloc(sizeof(uint32_t) * (size_t)nch);
    upchunk_t *ch = xftp_alloc(sizeof(upchunk_t) * (size_t)nch);
    uint8_t *work = xftp_alloc(ENC_WORK);
    uint8_t *block = xftp_alloc(XFTP_BLOCK_SIZE);
    uint8_t *resp = xftp_alloc(XFTP_BLOCK_SIZE);
    dig_t *dg = xftp_alloc(sizeof(dig_t));
    put_t *pt = xftp_alloc(sizeof(put_t));
    xconn_t conn = { .server = -1 };
    int rc = SG_XFTP_OK;
    int si = -1;
    uint8_t file_digest[64] = { 0 };
    if (!sizes || !ch || !work || !block || !resp || !dg || !pt) { rc = SG_XFTP_ERR_NOMEM; goto out; }
    xftp_chunk_sizes(payload, sizes, nch);
    uint64_t off = 0;
    for (int i = 0; i < nch; i++) {
        ch[i].size = sizes[i];
        ch[i].off = off;
        off += sizes[i];
    }
    f->enc_size = off;
    f->pad = off - 16 - 8 - fsz;
    randombytes_buf(f->key, sizeof(f->key));
    randombytes_buf(f->nonce, sizeof(f->nonce));
    res->enc_size = off;
    res->chunks = (uint32_t)nch;

    __atomic_add_fetch(&s_busy, 1, __ATOMIC_SEQ_CST);
    int64_t t0 = now_ms();
    xftp_get_opts_t go;
    memset(&go, 0, sizeof(go));
    go.tr = o->tr;
    go.tor = o->tor;
    go.peer_slot = o->peer_slot;
    go.slot_generation = o->slot_generation;
    go.cancel = o->cancel;
    go.idle_ms = o->idle_ms;
    cancel_ctx_t cc = { .o = &go };
    sg_xftp_stats_t st;
    memset(&st, 0, sizeof(st));
    unsigned tries = o->tries ? o->tries : 3;
    uint32_t retry = o->retry_ms ? o->retry_ms : 2000;

    /* pass 1: the digests */
    dg->ch = ch;
    dg->n = (uint32_t)nch;
    dg->cancel = o->cancel;
    crypto_hash_sha512_init(&dg->file);
    crypto_hash_sha256_init(&dg->chunk);
    res->passes++;
    rc = enc_pass(f, src, work, dig_emit, dg);
    crypto_hash_sha512_final(&dg->file, file_digest);
    if (rc == SG_XFTP_OK && dg->cur != (uint32_t)nch) rc = SG_XFTP_ERR_PROTOCOL;
    res->ms_digest = (uint32_t)(now_ms() - t0);
    if (rc != SG_XFTP_OK) goto done;

    /* FNEW: the first candidate that answers takes every chunk */
    int64_t t1 = now_ms();
    for (int k = 0; k < o->nservers && si < 0 && rc != SG_XFTP_ERR_CANCELLED; k++) {
        int cand = (o->first + k) % o->nservers;
        rc = conn_open(&conn, &o->servers[cand], cand, &go, &cc, block, &st);
        if (rc == SG_XFTP_OK) rc = fnew(&conn, &ch[0], block, resp, &res->expires);
        if (rc == SG_XFTP_OK) si = cand;
        else {
            XLOGW("upload: server %d of %d: %s", k + 1, o->nservers, sg_xftp_strerror(rc));
            conn_close(&conn);
            if (is_cancelled(&cc)) rc = SG_XFTP_ERR_CANCELLED;
        }
    }
    if (si < 0) goto done;
    res->server = si;
    for (int i = 1; i < nch && rc == SG_XFTP_OK; i++) {
        for (unsigned a = 0; a < tries; a++) {
            if (!conn.h2_open) rc = conn_open(&conn, &o->servers[si], si, &go, &cc, block, &st);
            if (rc == SG_XFTP_OK) rc = fnew(&conn, &ch[i], block, resp, &res->expires);
            if (rc == SG_XFTP_OK || rc == SG_XFTP_ERR_CANCELLED || is_cancelled(&cc)) break;
            XLOGW("upload: FNEW %d: %s", i + 1, sg_xftp_strerror(rc));
            conn_close(&conn);
            res->retries++;
            if (a + 1 < tries) { pause_ms(&cc, retry); rc = SG_XFTP_OK; }
        }
        if (is_cancelled(&cc)) rc = SG_XFTP_ERR_CANCELLED;
    }
    res->ms_create = (uint32_t)(now_ms() - t1);
    if (rc != SG_XFTP_OK) goto done;

    /* pass 2: FPUT, chunk by chunk as the encryption gives them */
    int64_t t2 = now_ms();
    if (o->progress) o->progress(o->progress_ctx, 0, f->enc_size);
    unsigned fails = 0;
    uint32_t last_failed = UINT32_MAX;
    for (;;) {
        if (!conn.h2_open) {
            rc = conn_open(&conn, &o->servers[si], si, &go, &cc, block, &st);
            if (rc != SG_XFTP_OK) {
                if (rc == SG_XFTP_ERR_CANCELLED || ++fails >= tries) break;
                res->retries++;
                pause_ms(&cc, retry);
                continue;
            }
        }
        memset(pt, 0, sizeof(*pt));
        pt->ch = ch;
        pt->n = (uint32_t)nch;
        pt->total = f->enc_size;
        pt->conn = &conn;
        pt->block = block;
        pt->resp = resp;
        pt->o = o;
        pt->cc = &cc;
        for (int i = 0; i < nch; i++)
            if (ch[i].uploaded) pt->done += ch[i].size;
        res->passes++;
        rc = enc_pass(f, src, work, put_emit, pt);
        if (rc == SG_XFTP_OK) break;
        XLOGW("upload: chunk %u of %d: %s", (unsigned)(pt->cur + 1), nch, sg_xftp_strerror(rc));
        conn_close(&conn);
        if (rc == SG_XFTP_ERR_CANCELLED || is_cancelled(&cc) || rc == SG_XFTP_ERR_CHUNK_DIGEST ||
            rc == SG_XFTP_ERR_HEADER || rc == SG_XFTP_ERR_SINK || rc == SG_XFTP_ERR_NOMEM) break;
        /* the same chunk failing again counts; progress starts the count again */
        if (pt->cur != last_failed) { fails = 0; last_failed = pt->cur; }
        if (++fails >= tries) break;
        res->retries++;
        pause_ms(&cc, retry);
    }
    res->ms_upload = (uint32_t)(now_ms() - t2);
    if (is_cancelled(&cc)) rc = SG_XFTP_ERR_CANCELLED;
    if (rc == SG_XFTP_OK) rc = descr_build(f, file_digest, ch, (uint32_t)nch, &o->servers[si], &res->descr,
                                           &res->descr_len);

done:
    if (rc != SG_XFTP_OK && si >= 0) {
        /* nothing of it may stay on the server: delete what was created */
        bool any = false;
        for (int i = 0; i < nch; i++) any = any || ch[i].created;
        /* after the user's cancel too, not after the lock's (cancel_all) */
        xftp_get_opts_t gd = go;
        gd.cancel = NULL;
        cancel_ctx_t cd = { .o = &gd };
        if (any && !is_cancelled(&cd)) {
            conn_close(&conn);
            if (conn_open(&conn, &o->servers[si], si, &gd, &cd, block, &st) == SG_XFTP_OK) {
                fdel_all(&conn, ch, (uint32_t)nch, block, resp);
                XLOGI("upload: the chunks created were deleted");
            }
        }
    }
    sodium_memzero(file_digest, sizeof(file_digest));
    res->connections = st.connections;
    res->version = st.version;
    res->ms_total = (uint32_t)(now_ms() - t0);
    conn_close(&conn);
    __atomic_sub_fetch(&s_busy, 1, __ATOMIC_SEQ_CST);
    if (rc == SG_XFTP_OK)
        XLOGI("file uploaded: %u chunks, %llu bytes, %u passes, %u ms", (unsigned)nch,
              (unsigned long long)f->enc_size, (unsigned)res->passes, (unsigned)res->ms_total);
    else
        XLOGW("upload failed: %s", sg_xftp_strerror(rc));
out:
    xftp_free(pt, sizeof(put_t));
    xftp_free(dg, sizeof(dig_t));
    xftp_free(resp, XFTP_BLOCK_SIZE);
    xftp_free(block, XFTP_BLOCK_SIZE);
    xftp_free(work, ENC_WORK);
    xftp_free(ch, sizeof(upchunk_t) * (size_t)(nch > 0 ? nch : 0));
    xftp_free(sizes, sizeof(uint32_t) * (size_t)(nch > 0 ? nch : 0));
    xftp_free(f, sizeof(*f));
    return rc;
}

const char *sg_xftp_strerror(int rc)
{
    switch (rc) {
    case SG_XFTP_OK:               return "ok";
    case SG_XFTP_ERR_ARG:          return "invalid arguments";
    case SG_XFTP_ERR_NOMEM:        return "out of memory";
    case SG_XFTP_ERR_CANCELLED:    return "cancelled";
    case SG_XFTP_ERR_NOT_APPROVED: return "server not approved";
    case SG_XFTP_ERR_TOO_LARGE:    return "file too large";
    case SG_XFTP_ERR_DESCR:        return "file description invalid";
    case SG_XFTP_ERR_CONNECT:      return "server not reachable";
    case SG_XFTP_ERR_TLS:          return "server not authenticated";
    case SG_XFTP_ERR_HANDSHAKE:    return "XFTP handshake refused";
    case SG_XFTP_ERR_PROTOCOL:     return "protocol error";
    case SG_XFTP_ERR_AUTH:         return "server: AUTH (expired, deleted or wrong key)";
    case SG_XFTP_ERR_NO_FILE:      return "server: NO_FILE (not uploaded)";
    case SG_XFTP_ERR_BLOCKED:      return "server: blocked";
    case SG_XFTP_ERR_SERVER:       return "server error";
    case SG_XFTP_ERR_TIMEOUT:      return "timeout";
    case SG_XFTP_ERR_CHUNK_DIGEST: return "chunk SHA-256 mismatch";
    case SG_XFTP_ERR_TRANSIT_TAG:  return "chunk not authentic";
    case SG_XFTP_ERR_FILE_DIGEST:  return "file SHA-512 mismatch";
    case SG_XFTP_ERR_FILE_TAG:     return "file not authentic (key)";
    case SG_XFTP_ERR_HEADER:       return "file header invalid";
    case SG_XFTP_ERR_SINK:         return "sink refused";
    case SG_XFTP_ERR_NOT_READY:    return "transport not ready";
    case SG_XFTP_ERR_IO:           return "connection lost";
    }
    return "?";
}
