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
 * Copyright (c) 2025-2026 Sascha Dämgen, IT and More Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "smp_tls.h"

#include <string.h>
#include <time.h>

/* Socket receive timeouts allowed during the TLS handshake. */
#define SMP_TLS_HANDSHAKE_WAITS 2

#ifndef WOLFSSL_USER_SETTINGS
#define WOLFSSL_USER_SETTINGS
#endif
#include <wolfssl/wolfcrypt/settings.h>
#include <wolfssl/ssl.h>
#include <wolfssl/wolfcrypt/error-crypt.h>
#include <wolfssl/wolfcrypt/hash.h>

#ifdef ESP_PLATFORM
#include <unistd.h>
#include <errno.h>
#include <sys/socket.h>
#include "esp_log.h"
#include "esp_heap_caps.h"
static const char *TAG = "SMP_TLS";
#define TLS_LOGI(...) ESP_LOGI(TAG, __VA_ARGS__)
#define TLS_LOGW(...) ESP_LOGW(TAG, __VA_ARGS__)
#define TLS_LOGE(...) ESP_LOGE(TAG, __VA_ARGS__)
#define TLS_ALLOC(sz) heap_caps_calloc(1, (sz), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#define TLS_FREE(p)   heap_caps_free(p)
#define TLS_CLOSE_SOCKET(s) close(s)
#else
#include <stdio.h>
#include <stdlib.h>
#ifdef _WIN32
#include <winsock2.h>
#define TLS_CLOSE_SOCKET(s) closesocket(s)
#else
#include <unistd.h>
#include <errno.h>
#include <sys/socket.h>
#define TLS_CLOSE_SOCKET(s) close(s)
#endif
#define TLS_LOGI(...) do { printf("I SMP_TLS: " __VA_ARGS__); printf("\n"); } while (0)
#define TLS_LOGW(...) do { printf("W SMP_TLS: " __VA_ARGS__); printf("\n"); } while (0)
#define TLS_LOGE(...) do { printf("E SMP_TLS: " __VA_ARGS__); printf("\n"); } while (0)
#define TLS_ALLOC(sz) calloc(1, (sz))
#define TLS_FREE(p)   free(p)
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

/* Before this time the clock is taken as not set (no NTP yet). */
#define SMP_TLS_CLOCK_VALID_AFTER  1735689600   /* 2025-01-01T00:00:00Z */

struct smp_tls {
    WOLFSSL_CTX *ctx;
    WOLFSSL *ssl;
    int sock;
    uint8_t key_hash[SMP_TLS_KEY_HASH_LEN];
    bool ca_pinned;          /* the verify callback accepted the CA */
    bool leaf_verified;      /* wolfSSL verified the leaf against it */
    smp_tls_reason_t reason;
    uint16_t smp_version;    /* SMP version agreed on this connection */
};

static bool s_wolfssl_ready;

int smp_tls_global_init(void) {
    if (s_wolfssl_ready) return SMP_TLS_OK;
    if (wolfSSL_Init() != WOLFSSL_SUCCESS) return SMP_TLS_ERR_INIT;
    s_wolfssl_ready = true;
    return SMP_TLS_OK;
}

/* Socket I/O for wolfSSL. The socket is blocking with SO_RCVTIMEO set by
 * the callers, so a receive timeout shows up as EAGAIN (lwIP) or
 * WSAETIMEDOUT (Windows host tests) and is reported as "want read". */
static int io_would_block(void) {
#ifdef _WIN32
    int e = WSAGetLastError();
    return e == WSAEWOULDBLOCK || e == WSAETIMEDOUT;
#else
    return errno == EAGAIN || errno == EWOULDBLOCK;
#endif
}

static int io_recv(WOLFSSL *ssl, char *buf, int sz, void *ctx) {
    (void)ssl;
    int sock = *(int *)ctx;
    int n = (int)recv(sock, buf, sz, 0);
    if (n > 0) return n;
    if (n == 0) return WOLFSSL_CBIO_ERR_CONN_CLOSE;
    if (io_would_block()) return WOLFSSL_CBIO_ERR_WANT_READ;
#ifndef _WIN32
    if (errno == EINTR) return WOLFSSL_CBIO_ERR_ISR;
    if (errno == ECONNRESET) return WOLFSSL_CBIO_ERR_CONN_RST;
#endif
    return WOLFSSL_CBIO_ERR_GENERAL;
}

static int io_send(WOLFSSL *ssl, char *buf, int sz, void *ctx) {
    (void)ssl;
    int sock = *(int *)ctx;
    int n = (int)send(sock, buf, sz, 0);
    if (n > 0) return n;
    if (n < 0 && io_would_block()) return WOLFSSL_CBIO_ERR_WANT_WRITE;
#ifndef _WIN32
    if (n < 0 && errno == EINTR) return WOLFSSL_CBIO_ERR_ISR;
    if (n < 0 && (errno == ECONNRESET || errno == EPIPE)) return WOLFSSL_CBIO_ERR_CONN_RST;
#endif
    return WOLFSSL_CBIO_ERR_GENERAL;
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

static bool clock_is_set(void) {
    return time(NULL) > (time_t)SMP_TLS_CLOCK_VALID_AFTER;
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
    if (t->sock >= 0) TLS_CLOSE_SOCKET(t->sock);
    secure_zero(t, sizeof(*t));
    TLS_FREE(t);
}

int smp_tls_open(int sock, const char *host,
                 const uint8_t key_hash[SMP_TLS_KEY_HASH_LEN],
                 smp_tls_t **out, smp_tls_reason_t *reason) {
    if (reason) *reason = SMP_TLS_REASON_NONE;
    if (out) *out = NULL;
    if (sock < 0 || !key_hash || !out) {
        if (sock >= 0) TLS_CLOSE_SOCKET(sock);
        return SMP_TLS_ERR_ARG;
    }

    if (smp_tls_global_init() != SMP_TLS_OK) {
        TLS_CLOSE_SOCKET(sock);
        return SMP_TLS_ERR_INIT;
    }

    smp_tls_t *t = TLS_ALLOC(sizeof(*t));
    if (!t) {
        TLS_CLOSE_SOCKET(sock);
        return SMP_TLS_ERR_NOMEM;
    }
    t->sock = sock;
    memcpy(t->key_hash, key_hash, SMP_TLS_KEY_HASH_LEN);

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

    if (wolfSSL_UseALPN(t->ssl, (char *)SMP_TLS_ALPN, sizeof(SMP_TLS_ALPN) - 1,
                        WOLFSSL_ALPN_FAILED_ON_MISMATCH) != WOLFSSL_SUCCESS) goto out_fail;
    if (host && host[0] &&
        wolfSSL_UseSNI(t->ssl, WOLFSSL_SNI_HOST_NAME, host,
                       (unsigned short)strlen(host)) != WOLFSSL_SUCCESS) goto out_fail;
    if (wolfSSL_UseSupportedCurve(t->ssl, WOLFSSL_ECC_X25519) != WOLFSSL_SUCCESS) goto out_fail;
    if (wolfSSL_UseSupportedCurve(t->ssl, WOLFSSL_ECC_X448) != WOLFSSL_SUCCESS) goto out_fail;
    if (wolfSSL_UseKeyShare(t->ssl, WOLFSSL_ECC_X25519) != WOLFSSL_SUCCESS) goto out_fail;
    wolfSSL_SetIOReadCtx(t->ssl, &t->sock);
    wolfSSL_SetIOWriteCtx(t->ssl, &t->sock);

    /* Each "want" result means one full socket receive timeout passed
     * without data (15 s on the device). A server that stalls in the
     * handshake is given up after SMP_TLS_HANDSHAKE_WAITS of them. */
    int ret;
    int waits = 0;
    while ((ret = wolfSSL_connect(t->ssl)) != WOLFSSL_SUCCESS) {
        int e = wolfSSL_get_error(t->ssl, ret);
        if ((e == WOLFSSL_ERROR_WANT_READ || e == WOLFSSL_ERROR_WANT_WRITE) &&
            ++waits < SMP_TLS_HANDSHAKE_WAITS) {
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
        proto_len != sizeof(SMP_TLS_ALPN) - 1 ||
        memcmp(proto, SMP_TLS_ALPN, proto_len) != 0) {
        TLS_LOGE("Relay did not select ALPN %s", SMP_TLS_ALPN);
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
    if (n > 0) return n;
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

int smp_tls_socket(const smp_tls_t *t) {
    return t ? t->sock : -1;
}

void smp_tls_set_smp_version(smp_tls_t *t, uint16_t version) {
    if (t) t->smp_version = version;
}

uint16_t smp_tls_smp_version(const smp_tls_t *t) {
    return t ? t->smp_version : 0;
}

void smp_tls_close(smp_tls_t *t) {
    if (!t) return;
    if (t->ssl) wolfSSL_shutdown(t->ssl);
    tls_free(t);
}
