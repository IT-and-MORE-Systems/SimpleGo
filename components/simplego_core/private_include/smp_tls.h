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
 *  - ALPN "smp/1" was selected (smp_tls_open_ex: the ALPN given).
 * Any failure closes the connection.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#ifndef SMP_TLS_H
#define SMP_TLS_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "sg_transport.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SMP_TLS_KEY_HASH_LEN   32
#define SMP_TLS_BINDING_LEN    32   /* tls-unique with a SHA-256 suite */

/* One wait of the TLS layer on its stream: what the socket receive
 * timeout (SO_RCVTIMEO) was before API version 1. */
#define SMP_TLS_IO_TIMEOUT_MS  15000u

/* Results. Negative values are errors; the connection is closed. */
typedef enum {
    SMP_TLS_OK              =  0,
    SMP_TLS_WANT_IO         = -1,   /* one stream timeout passed without progress */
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

/* A lock without a restart: wolfSSL's global state goes; the next
 * smp_tls_global_init() starts it again. No connection may be open. */
void smp_tls_global_cleanup(void);

/* Run the TLS 1.3 handshake on an open stream of transport tr and
 * authenticate the server against key_hash. Every wait on the stream is at
 * most io_timeout_ms (reads and writes; SMP_TLS_IO_TIMEOUT_MS on the
 * device). On success *out owns the stream (smp_tls_close closes it). On
 * failure the stream is closed, *out is NULL and *reason says why (may be
 * NULL). */
int smp_tls_open(const sg_transport_t *tr, sg_stream_t *stream, const char *host,
                 const uint8_t key_hash[SMP_TLS_KEY_HASH_LEN], uint32_t io_timeout_ms,
                 smp_tls_t **out, smp_tls_reason_t *reason);

/* Per-connection options of smp_tls_open_ex(). */
typedef struct {
    const char *alpn;   /* the only protocol offered and accepted, 1..15 chars */
    bool sni;           /* send host as SNI (SMP: yes; XFTP: no) */
} smp_tls_opts_t;

/* smp_tls_open() with other options: XFTP uses ALPN "xftp/1" and no SNI.
 * smp_tls_open() is this with ALPN "smp/1" and SNI on. */
int smp_tls_open_ex(const sg_transport_t *tr, sg_stream_t *stream, const char *host,
                    const uint8_t key_hash[SMP_TLS_KEY_HASH_LEN], uint32_t io_timeout_ms,
                    const smp_tls_opts_t *opts, smp_tls_t **out, smp_tls_reason_t *reason);

/* The wolfSSL custom I/O mapping of a stream result (sg_transport.h):
 * > 0 count, SG_STREAM_TIMEOUT -> WANT_READ / WANT_WRITE, SG_STREAM_CLOSED
 * -> CONN_CLOSE (read) / CONN_RST (write), other negatives -> GENERAL.
 * Exposed for the tests. */
int smp_tls_map_read(int stream_result);
int smp_tls_map_write(int stream_result);

/* Read up to len bytes. Returns the number of bytes (> 0), SMP_TLS_WANT_IO
 * when one read timeout passed without data, SMP_TLS_CLOSED or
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

/* The longest single wait of a read on the stream (default io_timeout_ms
 * of smp_tls_open). The network task reads the main connection in 1 s
 * steps. Owner task only. */
void smp_tls_set_read_timeout(smp_tls_t *t, uint32_t ms);

/* End the stream from any task (sg_transport_t.shutdown): the owner's
 * pending and later reads and writes fail and it reconnects. Does not
 * free anything; the owner still calls smp_tls_close(). */
void smp_tls_shutdown(smp_tls_t *t);

/* The SMP version agreed on this connection (set by smp_server_connect,
 * read by the block writer, which encodes transmissions for it). */
void smp_tls_set_smp_version(smp_tls_t *t, uint16_t version);
uint16_t smp_tls_smp_version(const smp_tls_t *t);

/* The leaf certificate's public key (Phone 18: the XFTP server hello's
 * signed X25519 key is verified with it, as upstream verifies it with the
 * TLS peer's leaf key). */
#define SMP_TLS_KEY_ED25519    1
#define SMP_TLS_KEY_ED448      2
#define SMP_TLS_LEAF_KEY_MAX   57

/* The key of the leaf the handshake verified: *alg one of the above, len
 * 32 (Ed25519) or 57 (Ed448). SMP_TLS_OK or SMP_TLS_ERR_ARG (no key). */
int smp_tls_peer_key(const smp_tls_t *t, int *alg, uint8_t key[SMP_TLS_LEAF_KEY_MAX], size_t *len);

/* The Ed25519 or Ed448 public key of a certificate (DER): its
 * SubjectPublicKeyInfo. SMP_TLS_OK, or SMP_TLS_ERR_ARG for any other key
 * type or a malformed certificate. Exposed for the tests. */
int smp_tls_cert_key(const uint8_t *der, size_t der_len, int *alg, uint8_t key[SMP_TLS_LEAF_KEY_MAX],
                     size_t *len);

/* An SMP command was written on this connection: from now on an answer is
 * awaited (smp_rx_watch.h). Any byte received ends the wait. */
void smp_tls_note_command(smp_tls_t *t);

/* Milliseconds since the first command that no received byte followed,
 * 0 if none is waiting. At SMP_RX_DEAD_MS the connection is lost. */
uint32_t smp_tls_unanswered_ms(const smp_tls_t *t);

/* Phone 27c: milliseconds since a byte last moved on the stream either
 * way (TLS records included), 0 for NULL. The PING waits for this. */
uint32_t smp_tls_idle_ms(const smp_tls_t *t);

/* Send close_notify, free everything and close the stream. NULL is fine. */
void smp_tls_close(smp_tls_t *t);

const char *smp_tls_reason_str(smp_tls_reason_t r);

#ifdef __cplusplus
}
#endif

#endif /* SMP_TLS_H */
