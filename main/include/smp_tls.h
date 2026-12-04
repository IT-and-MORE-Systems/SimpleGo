/**
 * SimpleGo - smp_tls.h
 * TLS 1.3 transport to SMP relays with server authentication (wolfSSL)
 *
 * A relay is accepted only when:
 *  - the TLS certificate chain is exactly [leaf, CA],
 *  - SHA-256 of the CA certificate (DER) equals the keyHash of the relay
 *    address,
 *  - the leaf certificate is signed by that CA,
 *  - the server proves possession of the leaf key (TLS 1.3 CertificateVerify),
 *  - ALPN "smp/1" was selected.
 * Any failure closes the connection.
 *
 * Copyright (c) 2025-2026 Sascha Dämgen, IT and More Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#ifndef SMP_TLS_H
#define SMP_TLS_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SMP_TLS_KEY_HASH_LEN   32
#define SMP_TLS_BINDING_LEN    32   /* tls-unique with a SHA-256 suite */

/* Results. Negative values are errors; the connection is closed. */
typedef enum {
    SMP_TLS_OK              =  0,
    SMP_TLS_WANT_IO         = -1,   /* read: nothing arrived in time */
    SMP_TLS_CLOSED          = -2,   /* peer closed the connection */
    SMP_TLS_ERR_IO          = -3,   /* socket or TLS record error */
    SMP_TLS_ERR_ARG         = -10,
    SMP_TLS_ERR_NOMEM       = -11,
    SMP_TLS_ERR_INIT        = -12,
    SMP_TLS_ERR_HANDSHAKE   = -13,  /* TLS handshake failed (see reason) */
    SMP_TLS_ERR_ALPN        = -14,
    SMP_TLS_ERR_BINDING     = -15,
} smp_tls_result_t;

/* Why the server was not authenticated, for the log. */
typedef enum {
    SMP_TLS_REASON_NONE = 0,
    SMP_TLS_REASON_CHAIN_LENGTH,    /* not exactly [leaf, CA] */
    SMP_TLS_REASON_CA_MISMATCH,     /* CA hash differs from keyHash */
    SMP_TLS_REASON_LEAF_NOT_SIGNED, /* leaf not signed by the pinned CA */
    SMP_TLS_REASON_CERT_DATE,       /* outside validity, clock is set */
    SMP_TLS_REASON_CERT_INVALID,    /* any other certificate error */
} smp_tls_reason_t;

typedef struct smp_tls smp_tls_t;

/* Initialise wolfSSL once. Call at boot before any task opens a
 * connection; smp_tls_open() also calls it. */
int smp_tls_global_init(void);

/* Run the TLS 1.3 handshake on a connected socket and authenticate the
 * server against key_hash. On success *out owns the socket. On failure the
 * socket is closed, *out is NULL and *reason says why (may be NULL). */
int smp_tls_open(int sock, const char *host,
                 const uint8_t key_hash[SMP_TLS_KEY_HASH_LEN],
                 smp_tls_t **out, smp_tls_reason_t *reason);

/* Read up to len bytes. Returns the number of bytes (> 0), SMP_TLS_WANT_IO
 * when the socket receive timeout passed without data, SMP_TLS_CLOSED or
 * SMP_TLS_ERR_IO. */
int smp_tls_read(smp_tls_t *t, uint8_t *buf, size_t len);

/* Write up to len bytes. Returns the number written (> 0), SMP_TLS_WANT_IO
 * or SMP_TLS_ERR_IO. */
int smp_tls_write(smp_tls_t *t, const uint8_t *buf, size_t len);

/* Bytes already decrypted and waiting in the TLS layer. */
size_t smp_tls_pending(const smp_tls_t *t);

/* tls-unique of this connection: the client's TLS 1.3 Finished
 * verify_data. SMP relays send it as the sessionId of the server hello. */
int smp_tls_binding(const smp_tls_t *t, uint8_t out[SMP_TLS_BINDING_LEN]);

int smp_tls_socket(const smp_tls_t *t);

/* The SMP version agreed on this connection (set by smp_server_connect,
 * read by the block writer, which encodes transmissions for it). */
void smp_tls_set_smp_version(smp_tls_t *t, uint16_t version);
uint16_t smp_tls_smp_version(const smp_tls_t *t);

/* Send close_notify, free everything and close the socket. NULL is fine. */
void smp_tls_close(smp_tls_t *t);

const char *smp_tls_reason_str(smp_tls_reason_t r);

#ifdef __cplusplus
}
#endif

#endif /* SMP_TLS_H */
