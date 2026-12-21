/**
 * SimpleGo - smp_tls.c
 * TLS 1.3 transport to SMP relays with server authentication (wolfSSL)
 *
 * SimpleX relays authenticate with a two-certificate chain: an offline CA
 * whose SHA-256 (over the DER certificate) is the keyHash in the relay
 * address, and an online leaf certificate signed by it. The keys are
 * Ed25519 or Ed448. The relay proves possession of the leaf key in the
 * TLS 1.3 CertificateVerify message, and the SMP sessionId is the TLS
 * channel binding (tls-unique, the client's Finished). See
 * .simplego/reports/phone-02b-tls-design.md.
 *
 * Trust model: every connection gets a fresh WOLFSSL_CTX with no CA
 * loaded. The CA in the chain is accepted by the verify callback only when
 * its hash equals the pinned keyHash; wolfSSL then adds it to this
 * context's certificate manager and verifies the leaf signature with it.
 * The leaf is accepted only when wolfSSL verified it against that CA.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "smp_tls.h"
#include "smp_rx_watch.h"
#include "sg_time.h"

#include <string.h>
#include <time.h>

/* The TLS handshake is given up after this many stream timeouts' worth of
 * time (each io_timeout_ms long) without a byte moving. */
#define SMP_TLS_HANDSHAKE_WAITS 2

#ifndef WOLFSSL_USER_SETTINGS
#define WOLFSSL_USER_SETTINGS
#endif
#include <wolfssl/wolfcrypt/settings.h>
#include <wolfssl/ssl.h>
#include <wolfssl/wolfcrypt/error-crypt.h>
#include <wolfssl/wolfcrypt/hash.h>

#ifdef ESP_PLATFORM
#include "esp_log.h"
#include "esp_heap_caps.h"
static const char *TAG = "SMP_TLS";
#define TLS_LOGI(...) ESP_LOGI(TAG, __VA_ARGS__)
#define TLS_LOGW(...) ESP_LOGW(TAG, __VA_ARGS__)
#define TLS_LOGE(...) ESP_LOGE(TAG, __VA_ARGS__)
#define TLS_ALLOC(sz) heap_caps_calloc(1, (sz), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#define TLS_FREE(p)   heap_caps_free(p)
#include "esp_timer.h"
static int64_t now_ms(void) { return esp_timer_get_time() / 1000; }
#else
#include <stdio.h>
#include <stdlib.h>
#define TLS_LOGI(...) do { printf("I SMP_TLS: " __VA_ARGS__); printf("\n"); } while (0)
#define TLS_LOGW(...) do { printf("W SMP_TLS: " __VA_ARGS__); printf("\n"); } while (0)
#define TLS_LOGE(...) do { printf("E SMP_TLS: " __VA_ARGS__); printf("\n"); } while (0)
#define TLS_ALLOC(sz) calloc(1, (sz))
#define TLS_FREE(p)   free(p)
#ifdef _WIN32
#include <windows.h>
static int64_t now_ms(void) { return (int64_t)GetTickCount64(); }
#else
static int64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}
#endif
#endif

#ifndef WC_NO_ERR_TRACE
#define WC_NO_ERR_TRACE(x) (x)
#endif

/* SMP relays offer exactly this (simplexmq defaultSupportedParams):
 * TLS 1.3, ChaCha20-Poly1305 with SHA-256, groups X448 and X25519,
 * signatures Ed448 and Ed25519. A SHA-256 suite also keeps tls-unique at
 * 32 bytes, the sessionId length the SMP code expects. */
static const char SMP_TLS_CIPHERS[] = "TLS13-CHACHA20-POLY1305-SHA256";
static const char SMP_TLS_ALPN[] = "smp/1";
#define SMP_TLS_ALPN_MAX 15


struct smp_tls {
    WOLFSSL_CTX *ctx;
    WOLFSSL *ssl;
    const sg_transport_t *tr;   /* the stream's transport */
    sg_stream_t *stream;        /* owned: closed with the TLS object */
    uint32_t rd_timeout_ms;     /* one wait of io_recv (SMP_TLS_WANT_IO after it) */
    uint32_t wr_timeout_ms;     /* one wait of io_send */
    int64_t last_io_ms;         /* monotonic time a byte last moved */
    uint8_t key_hash[SMP_TLS_KEY_HASH_LEN];
    bool ca_pinned;          /* the verify callback accepted the CA */
    bool leaf_verified;      /* wolfSSL verified the leaf against it */
    int leaf_alg;            /* SMP_TLS_KEY_*: the leaf's key (0: none read) */
    size_t leaf_key_len;
    uint8_t leaf_key[SMP_TLS_LEAF_KEY_MAX];
    smp_tls_reason_t reason;
    uint16_t smp_version;    /* SMP version agreed on this connection */
    char alpn[SMP_TLS_ALPN_MAX + 1];  /* the protocol the server must select */
    smp_rx_watch_t rx_watch; /* an unanswered command (smp_rx_watch.h) */
};

static bool s_wolfssl_ready;

int smp_tls_global_init(void) {
    if (s_wolfssl_ready) return SMP_TLS_OK;
    if (wolfSSL_Init() != WOLFSSL_SUCCESS) return SMP_TLS_ERR_INIT;
    s_wolfssl_ready = true;
    return SMP_TLS_OK;
}

void smp_tls_global_cleanup(void) {
    if (!s_wolfssl_ready) return;
    wolfSSL_Cleanup();
    s_wolfssl_ready = false;
}

/* Stream I/O for wolfSSL, mapped as sg_transport.h prescribes:
 *   > 0                 -> that count
 *   SG_STREAM_TIMEOUT   -> WANT_READ / WANT_WRITE (one wait passed, the
 *                          stream is intact; the caller decides to retry)
 *   SG_STREAM_CLOSED    -> CONN_CLOSE on read, CONN_RST on write
 *   any other negative  -> GENERAL (the connection is closed and
 *                          reconnected by the caller)
 * A stream never returns 0 for a non-zero length; 0 is taken as GENERAL. */
int smp_tls_map_read(int n) {
    if (n > 0) return n;
    if (n == SG_STREAM_TIMEOUT) return WOLFSSL_CBIO_ERR_WANT_READ;
    if (n == SG_STREAM_CLOSED) return WOLFSSL_CBIO_ERR_CONN_CLOSE;
    return WOLFSSL_CBIO_ERR_GENERAL;
}

int smp_tls_map_write(int n) {
    if (n > 0) return n;
    if (n == SG_STREAM_TIMEOUT) return WOLFSSL_CBIO_ERR_WANT_WRITE;
    if (n == SG_STREAM_CLOSED) return WOLFSSL_CBIO_ERR_CONN_RST;
    return WOLFSSL_CBIO_ERR_GENERAL;
}

static int io_recv(WOLFSSL *ssl, char *buf, int sz, void *ctx) {
    (void)ssl;
    smp_tls_t *t = ctx;
    if (sz <= 0) return 0;
    int n = t->tr->read(t->stream, (uint8_t *)buf, (size_t)sz, t->rd_timeout_ms);
    if (n > 0) t->last_io_ms = now_ms();
    return smp_tls_map_read(n);
}

static int io_send(WOLFSSL *ssl, char *buf, int sz, void *ctx) {
    (void)ssl;
    smp_tls_t *t = ctx;
    if (sz <= 0) return 0;
    int n = t->tr->write(t->stream, (const uint8_t *)buf, (size_t)sz, t->wr_timeout_ms);
    if (n > 0) t->last_io_ms = now_ms();
    return smp_tls_map_write(n);
}

static void secure_zero(void *p, size_t n) {
    volatile uint8_t *v = (volatile uint8_t *)p;
    while (n--) *v++ = 0;
}

static bool ct_equal(const uint8_t *a, const uint8_t *b, size_t n) {
    uint8_t d = 0;
    for (size_t i = 0; i < n; i++) d |= (uint8_t)(a[i] ^ b[i]);
    return d == 0;
}

/* Certificate dates are checked once the clock is at least plausible
 * (sg_time.h: set, and not before the firmware's build date). */
static bool clock_is_set(void) {
    sg_time_status_t st;
    sg_time_status(&st);
    return st.validity >= SG_TIME_PLAUSIBLE;
}

const char *smp_tls_reason_str(smp_tls_reason_t r) {
    switch (r) {
    case SMP_TLS_REASON_NONE:            return "none";
    case SMP_TLS_REASON_CHAIN_LENGTH:    return "certificate chain is not [leaf, CA]";
    case SMP_TLS_REASON_CA_MISMATCH:     return "CA certificate does not match the relay keyHash";
    case SMP_TLS_REASON_LEAF_NOT_SIGNED: return "server certificate not signed by the pinned CA";
    case SMP_TLS_REASON_CERT_DATE:       return "certificate outside its validity period";
    case SMP_TLS_REASON_CERT_INVALID:    return "invalid certificate";
    }
    return "?";
}

/* ---- the leaf's public key (DER, X.509) ---- */

/* One DER element at *pos: its tag and the content's place. */
static bool der_next(const uint8_t *d, size_t len, size_t *pos, uint8_t *tag, size_t *c_off, size_t *c_len) {
    size_t p = *pos;
    if (p + 2 > len) return false;
    *tag = d[p++];
    size_t n = d[p++];
    if (n & 0x80) {
        size_t k = n & 0x7f;
        if (k == 0 || k > 3 || p + k > len) return false;
        n = 0;
        for (size_t i = 0; i < k; i++) n = (n << 8) | d[p++];
    }
    if (n > len - p) return false;
    *c_off = p;
    *c_len = n;
    *pos = p + n;
    return true;
}

int smp_tls_cert_key(const uint8_t *der, size_t der_len, int *alg, uint8_t key[SMP_TLS_LEAF_KEY_MAX],
                     size_t *len) {
    static const uint8_t OID_ED25519[] = { 0x2b, 0x65, 0x70 }, OID_ED448[] = { 0x2b, 0x65, 0x71 };
    if (!der || !alg || !key || !len) return SMP_TLS_ERR_ARG;
    uint8_t tag;
    size_t pos = 0, off, n;
    /* Certificate ::= SEQUENCE { tbsCertificate SEQUENCE { ... } ... } */
    if (!der_next(der, der_len, &pos, &tag, &off, &n) || tag != 0x30) return SMP_TLS_ERR_ARG;
    size_t end = off + n;
    pos = off;
    if (!der_next(der, end, &pos, &tag, &off, &n) || tag != 0x30) return SMP_TLS_ERR_ARG;
    end = off + n;
    pos = off;
    /* [0] version (optional), serial, signature, issuer, validity, subject */
    if (!der_next(der, end, &pos, &tag, &off, &n)) return SMP_TLS_ERR_ARG;
    if (tag == 0xa0 && !der_next(der, end, &pos, &tag, &off, &n)) return SMP_TLS_ERR_ARG;
    if (tag != 0x02) return SMP_TLS_ERR_ARG;
    for (int i = 0; i < 4; i++) {
        if (!der_next(der, end, &pos, &tag, &off, &n) || tag != 0x30) return SMP_TLS_ERR_ARG;
    }
    /* subjectPublicKeyInfo ::= SEQUENCE { SEQUENCE { OID }, BIT STRING } */
    if (!der_next(der, end, &pos, &tag, &off, &n) || tag != 0x30) return SMP_TLS_ERR_ARG;
    size_t spki_end = off + n;
    pos = off;
    if (!der_next(der, spki_end, &pos, &tag, &off, &n) || tag != 0x30) return SMP_TLS_ERR_ARG;
    size_t ap = off, alg_end = off + n;
    if (!der_next(der, alg_end, &ap, &tag, &off, &n) || tag != 0x06 || n != 3 || ap != alg_end)
        return SMP_TLS_ERR_ARG;
    size_t want;
    if (memcmp(der + off, OID_ED25519, 3) == 0) {
        *alg = SMP_TLS_KEY_ED25519;
        want = 32;
    } else if (memcmp(der + off, OID_ED448, 3) == 0) {
        *alg = SMP_TLS_KEY_ED448;
        want = 57;
    } else {
        return SMP_TLS_ERR_ARG;
    }
    if (!der_next(der, spki_end, &pos, &tag, &off, &n) || tag != 0x03 || n != want + 1 || der[off] != 0 ||
        pos != spki_end)
        return SMP_TLS_ERR_ARG;
    memcpy(key, der + off + 1, want);
    *len = want;
    return SMP_TLS_OK;
}

int smp_tls_peer_key(const smp_tls_t *t, int *alg, uint8_t key[SMP_TLS_LEAF_KEY_MAX], size_t *len) {
    if (!t || !alg || !key || !len || !t->leaf_alg) return SMP_TLS_ERR_ARG;
    *alg = t->leaf_alg;
    *len = t->leaf_key_len;
    memcpy(key, t->leaf_key, t->leaf_key_len);
    return SMP_TLS_OK;
}

static int fail(smp_tls_t *t, smp_tls_reason_t r) {
    if (t->reason == SMP_TLS_REASON_NONE) t->reason = r;
    return 0;
}

/* Called by wolfSSL for every certificate of the chain, top first, with
 * preverify = 1 when wolfSSL verified it and 0 with store->error set when
 * not (WOLFSSL_ALWAYS_VERIFY_CB). Returning 1 accepts the certificate. */
static int verify_cb(int preverify, WOLFSSL_X509_STORE_CTX *store) {
    smp_tls_t *t = (smp_tls_t *)store->userCtx;
    if (!t) return 0;

    const int depth = store->error_depth;   /* 0 = leaf */
    const int err = preverify ? 0 : store->error;

    if (store->totalCerts != 2 || depth < 0 || depth > 1 || !store->certs) {
        return fail(t, SMP_TLS_REASON_CHAIN_LENGTH);
    }

    if (depth == 1) {
        /* The CA. Its identity is its exact DER encoding, pinned by hash. */
        const WOLFSSL_BUFFER_INFO *ca = &store->certs[1];
        uint8_t h[WC_SHA256_DIGEST_SIZE];
        if (!ca->buffer || ca->length == 0 ||
            wc_Sha256Hash(ca->buffer, ca->length, h) != 0) {
            return fail(t, SMP_TLS_REASON_CERT_INVALID);
        }
        if (!ct_equal(h, t->key_hash, sizeof(h))) {
            return fail(t, SMP_TLS_REASON_CA_MISMATCH);
        }
        /* Not in any trust store: wolfSSL reports it as self-signed (or
         * without signer). That is the only error waived; the pinned hash
         * is the trust anchor. */
        if (preverify ||
            err == WC_NO_ERR_TRACE(ASN_SELF_SIGNED_E) ||
            err == WC_NO_ERR_TRACE(ASN_NO_SIGNER_E)) {
            t->ca_pinned = true;
            return 1;
        }
        return fail(t, SMP_TLS_REASON_CERT_INVALID);
    }

    /* depth 0: the leaf. wolfSSL can only have verified it against the CA
     * accepted above: this context holds no other CA. */
    if (!t->ca_pinned) return fail(t, SMP_TLS_REASON_CA_MISMATCH);
    /* its key, for a protocol that signs with it (XFTP's hello) */
    const WOLFSSL_BUFFER_INFO *leaf = &store->certs[0];
    if (leaf->buffer && smp_tls_cert_key(leaf->buffer, leaf->length, &t->leaf_alg, t->leaf_key,
                                         &t->leaf_key_len) != SMP_TLS_OK) {
        t->leaf_alg = 0;
        t->leaf_key_len = 0;
    }
    if (preverify) {
        t->leaf_verified = true;
        return 1;
    }
    if (err == WC_NO_ERR_TRACE(ASN_BEFORE_DATE_E) ||
        err == WC_NO_ERR_TRACE(ASN_AFTER_DATE_E)) {
        /* wolfSSL reports a date error only after the signature verified.
         * Without a set clock (no NTP yet) dates cannot be checked. */
        if (!clock_is_set()) {
            TLS_LOGW("Clock not set: certificate dates not checked");
            t->leaf_verified = true;
            return 1;
        }
        return fail(t, SMP_TLS_REASON_CERT_DATE);
    }
    if (err == WC_NO_ERR_TRACE(ASN_NO_SIGNER_E) ||
        err == WC_NO_ERR_TRACE(ASN_SIG_CONFIRM_E)) {
        return fail(t, SMP_TLS_REASON_LEAF_NOT_SIGNED);
    }
    return fail(t, SMP_TLS_REASON_CERT_INVALID);
}

static void tls_free(smp_tls_t *t) {
    if (!t) return;
    if (t->ssl) wolfSSL_free(t->ssl);
    if (t->ctx) wolfSSL_CTX_free(t->ctx);
    if (t->stream) t->tr->close(t->stream);
    secure_zero(t, sizeof(*t));
    TLS_FREE(t);
}

int smp_tls_open(const sg_transport_t *tr, sg_stream_t *stream, const char *host,
                 const uint8_t key_hash[SMP_TLS_KEY_HASH_LEN], uint32_t io_timeout_ms,
                 smp_tls_t **out, smp_tls_reason_t *reason) {
    const smp_tls_opts_t smp = { .alpn = SMP_TLS_ALPN, .sni = true };
    return smp_tls_open_ex(tr, stream, host, key_hash, io_timeout_ms, &smp, out, reason);
}

int smp_tls_open_ex(const sg_transport_t *tr, sg_stream_t *stream, const char *host,
                    const uint8_t key_hash[SMP_TLS_KEY_HASH_LEN], uint32_t io_timeout_ms,
                    const smp_tls_opts_t *opts, smp_tls_t **out, smp_tls_reason_t *reason) {
    if (reason) *reason = SMP_TLS_REASON_NONE;
    if (out) *out = NULL;
    size_t alpn_len = (opts && opts->alpn) ? strlen(opts->alpn) : 0;
    if (!tr || !stream || !key_hash || !out || io_timeout_ms > SG_STREAM_TIMEOUT_MAX_MS ||
        alpn_len == 0 || alpn_len > SMP_TLS_ALPN_MAX) {
        if (tr && stream) tr->close(stream);
        return SMP_TLS_ERR_ARG;
    }

    if (smp_tls_global_init() != SMP_TLS_OK) {
        tr->close(stream);
        return SMP_TLS_ERR_INIT;
    }

    smp_tls_t *t = TLS_ALLOC(sizeof(*t));
    if (!t) {
        tr->close(stream);
        return SMP_TLS_ERR_NOMEM;
    }
    t->tr = tr;
    t->stream = stream;
    t->rd_timeout_ms = io_timeout_ms;
    t->wr_timeout_ms = io_timeout_ms;
    memcpy(t->key_hash, key_hash, SMP_TLS_KEY_HASH_LEN);
    memcpy(t->alpn, opts->alpn, alpn_len + 1);

    int rc = SMP_TLS_ERR_INIT;

    /* A fresh context per connection: the CA accepted for this relay must
     * never become a trust anchor for another one. */
    t->ctx = wolfSSL_CTX_new(wolfTLSv1_3_client_method());
    if (!t->ctx) { rc = SMP_TLS_ERR_NOMEM; goto out_fail; }
    if (wolfSSL_CTX_set_cipher_list(t->ctx, SMP_TLS_CIPHERS) != WOLFSSL_SUCCESS) goto out_fail;
    wolfSSL_CTX_set_verify(t->ctx, WOLFSSL_VERIFY_PEER, verify_cb);
    wolfSSL_CTX_SetIORecv(t->ctx, io_recv);
    wolfSSL_CTX_SetIOSend(t->ctx, io_send);

    t->ssl = wolfSSL_new(t->ctx);
    if (!t->ssl) { rc = SMP_TLS_ERR_NOMEM; goto out_fail; }
    wolfSSL_SetCertCbCtx(t->ssl, t);

    if (wolfSSL_UseALPN(t->ssl, t->alpn, (unsigned)alpn_len,
                        WOLFSSL_ALPN_FAILED_ON_MISMATCH) != WOLFSSL_SUCCESS) goto out_fail;
    /* SNI is per connection: SMP sends the host name, XFTP sends none (a
     * server with web credentials answers SNI with its web chain, which
     * fails the keyHash check). */
    if (opts->sni && host && host[0] &&
        wolfSSL_UseSNI(t->ssl, WOLFSSL_SNI_HOST_NAME, host,
                       (unsigned short)strlen(host)) != WOLFSSL_SUCCESS) goto out_fail;
    if (wolfSSL_UseSupportedCurve(t->ssl, WOLFSSL_ECC_X25519) != WOLFSSL_SUCCESS) goto out_fail;
    if (wolfSSL_UseSupportedCurve(t->ssl, WOLFSSL_ECC_X448) != WOLFSSL_SUCCESS) goto out_fail;
    if (wolfSSL_UseKeyShare(t->ssl, WOLFSSL_ECC_X25519) != WOLFSSL_SUCCESS) goto out_fail;
    wolfSSL_SetIOReadCtx(t->ssl, t);
    wolfSSL_SetIOWriteCtx(t->ssl, t);

    /* A "want" result means a stream wait passed without data (at most
     * io_timeout_ms, 15 s on the device as the socket receive timeout
     * before; a transport may also return earlier after partial progress).
     * A server that stalls in the handshake is given up once
     * SMP_TLS_HANDSHAKE_WAITS such waits' worth of time passed since a byte
     * last moved, measured on the monotonic clock. */
    int ret;
    const int64_t stall_ms = (int64_t)SMP_TLS_HANDSHAKE_WAITS * io_timeout_ms;
    t->last_io_ms = now_ms();
    while ((ret = wolfSSL_connect(t->ssl)) != WOLFSSL_SUCCESS) {
        int e = wolfSSL_get_error(t->ssl, ret);
        if ((e == WOLFSSL_ERROR_WANT_READ || e == WOLFSSL_ERROR_WANT_WRITE) &&
            now_ms() - t->last_io_ms < stall_ms) {
            continue;
        }
        TLS_LOGE("TLS handshake failed: wolfSSL error %d", e);
        if (t->reason != SMP_TLS_REASON_NONE) {
            TLS_LOGE("Server not authenticated: %s", smp_tls_reason_str(t->reason));
        }
        rc = SMP_TLS_ERR_HANDSHAKE;
        goto out_fail;
    }

    /* The handshake can only succeed through the callback, but check that
     * both certificates went through it. */
    if (!t->ca_pinned || !t->leaf_verified) {
        if (t->reason == SMP_TLS_REASON_NONE) t->reason = SMP_TLS_REASON_CERT_INVALID;
        TLS_LOGE("Server not authenticated: %s", smp_tls_reason_str(t->reason));
        rc = SMP_TLS_ERR_HANDSHAKE;
        goto out_fail;
    }

    char *proto = NULL;
    unsigned short proto_len = 0;
    if (wolfSSL_ALPN_GetProtocol(t->ssl, &proto, &proto_len) != WOLFSSL_SUCCESS ||
        proto_len != alpn_len ||
        memcmp(proto, t->alpn, proto_len) != 0) {
        TLS_LOGE("Relay did not select ALPN %s", t->alpn);
        rc = SMP_TLS_ERR_ALPN;
        goto out_fail;
    }

    uint8_t b[SMP_TLS_BINDING_LEN];
    if (smp_tls_binding(t, b) != SMP_TLS_OK) {
        TLS_LOGE("No TLS channel binding");
        rc = SMP_TLS_ERR_BINDING;
        goto out_fail;
    }
    secure_zero(b, sizeof(b));

    TLS_LOGI("TLS 1.3 OK, %s, server authenticated (CA pinned by keyHash)",
             wolfSSL_get_cipher_name(t->ssl));
    *out = t;
    return SMP_TLS_OK;

out_fail:
    if (reason) *reason = t->reason;
    tls_free(t);
    return rc;
}

int smp_tls_read(smp_tls_t *t, uint8_t *buf, size_t len) {
    if (!t || !t->ssl || !buf || len == 0) return SMP_TLS_ERR_ARG;
    int n = wolfSSL_read(t->ssl, buf, (int)(len > 0x7fffffff ? 0x7fffffff : len));
    if (n > 0) {
        smp_rx_watch_received(&t->rx_watch);
        return n;
    }
    int e = wolfSSL_get_error(t->ssl, n);
    if (e == WOLFSSL_ERROR_WANT_READ || e == WOLFSSL_ERROR_WANT_WRITE) return SMP_TLS_WANT_IO;
    if (e == WOLFSSL_ERROR_ZERO_RETURN || e == WC_NO_ERR_TRACE(SOCKET_PEER_CLOSED_E)) return SMP_TLS_CLOSED;
    return SMP_TLS_ERR_IO;
}

int smp_tls_write(smp_tls_t *t, const uint8_t *buf, size_t len) {
    if (!t || !t->ssl || !buf || len == 0) return SMP_TLS_ERR_ARG;
    int n = wolfSSL_write(t->ssl, buf, (int)(len > 0x7fffffff ? 0x7fffffff : len));
    if (n > 0) return n;
    int e = wolfSSL_get_error(t->ssl, n);
    if (e == WOLFSSL_ERROR_WANT_READ || e == WOLFSSL_ERROR_WANT_WRITE) return SMP_TLS_WANT_IO;
    return SMP_TLS_ERR_IO;
}

size_t smp_tls_pending(const smp_tls_t *t) {
    if (!t || !t->ssl) return 0;
    int p = wolfSSL_pending((WOLFSSL *)t->ssl);
    return p > 0 ? (size_t)p : 0;
}

int smp_tls_binding(const smp_tls_t *t, uint8_t out[SMP_TLS_BINDING_LEN]) {
    if (!t || !t->ssl || !out) return SMP_TLS_ERR_ARG;
    uint8_t fin[64];
    size_t n = wolfSSL_get_finished(t->ssl, fin, sizeof(fin));
    if (n != SMP_TLS_BINDING_LEN) {
        secure_zero(fin, sizeof(fin));
        return SMP_TLS_ERR_BINDING;
    }
    memcpy(out, fin, SMP_TLS_BINDING_LEN);
    secure_zero(fin, sizeof(fin));
    return SMP_TLS_OK;
}

void smp_tls_set_read_timeout(smp_tls_t *t, uint32_t ms) {
    if (t && ms <= SG_STREAM_TIMEOUT_MAX_MS) t->rd_timeout_ms = ms;
}

void smp_tls_shutdown(smp_tls_t *t) {
    if (t && t->stream) t->tr->shutdown(t->stream);
}

void smp_tls_set_smp_version(smp_tls_t *t, uint16_t version) {
    if (t) t->smp_version = version;
}

uint16_t smp_tls_smp_version(const smp_tls_t *t) {
    return t ? t->smp_version : 0;
}

void smp_tls_note_command(smp_tls_t *t) {
    if (t) smp_rx_watch_sent(&t->rx_watch, now_ms());
}

uint32_t smp_tls_unanswered_ms(const smp_tls_t *t) {
    return t ? smp_rx_watch_waiting(&t->rx_watch, now_ms()) : 0;
}

uint32_t smp_tls_idle_ms(const smp_tls_t *t) {
    if (!t) return 0;
    int64_t d = now_ms() - t->last_io_ms;
    if (d <= 0) return 0;
    return d > 0x7fffffff ? 0x7fffffffu : (uint32_t)d;
}

void smp_tls_close(smp_tls_t *t) {
    if (!t) return;
    if (t->ssl) wolfSSL_shutdown(t->ssl);
    tls_free(t);
}
