/**
 * SimpleGo - smp_network.h
 * TCP, TLS and SMP transport handshake for all relay connections
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#ifndef SMP_NETWORK_H
#define SMP_NETWORK_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "smp_tls.h"
#include "sg_transport.h"

/* Longest wait for a relay's transport stream to open (DNS and TCP on the
 * direct transport). The API's maximum: before API version 1 a blocking
 * lwIP connect() gave up only after its SYN retries. */
#define SMP_CONNECT_TIMEOUT_MS  SG_STREAM_TIMEOUT_MAX_MS

// Block I/O
/**
 * Read exactly len bytes. Returns len, -2 on timeout before the first
 * byte, -4 if a started block does not complete (stream out of sync),
 * or -1 on a connection error. A partial read is never returned as data.
 */
int read_exact(smp_tls_t *ssl, uint8_t *buf, size_t len, int timeout_ms);
int smp_read_block(smp_tls_t *ssl, uint8_t *block, int timeout_ms);
int smp_write_handshake_block(smp_tls_t *ssl, uint8_t *block,
                               const uint8_t *content, size_t content_len);
int smp_write_command_block(smp_tls_t *ssl, uint8_t *block,
                             const uint8_t *transmission, size_t trans_len);
/* Phone 19b: a block already made (several transmissions, smp_sub_batch.h):
 * [contentLen:2][count][...] padded to SMP_BLOCK_SIZE. 0 or an error. */
int smp_write_built_block(smp_tls_t *ssl, uint8_t *block);

/**
 * The command of the first transmission in a received block. content and
 * content_len are what smp_read_block() gives (block + 2, its result).
 * Layout: [count][transLen:2][authLen][auth][corrLen][corrId]
 * [entLen][entityId][command]; there is no sessionId. Returns 0 and sets
 * *cmd and *cmd_len (bounded by transLen), or -1 if the block is malformed.
 */
int smp_response_command(const uint8_t *content, int content_len,
                         const uint8_t **cmd, int *cmd_len);

/* true if the first transmission's command is "OK" (or "SOK", the reply
 * to SUB from v16). */
bool smp_response_is_ok(const uint8_t *content, int content_len);

// Certificate parsing (bounded; returns -1 if no complete certificate)
int parse_cert_chain(const uint8_t *data, int len,
                     int *cert1_off, int *cert1_len,
                     int *cert2_off, int *cert2_len);

/* ServerHello: smpVersionRange(4) + sessionId length(1) + sessionId(32) */
#define SMP_HELLO_CERTS_START  37

/**
 * Compute the server keyHash (SHA-256 of the CA certificate) from a
 * ServerHello. Returns 0, or -1 if the hello holds no complete
 * certificate; the caller must then close the connection.
 */
int smp_server_key_hash(const uint8_t *hello, int hello_len, uint8_t key_hash[32]);

// ============== SMP relay connection ==============

typedef enum {
    SMP_CONN_OK            =  0,
    SMP_CONN_ERR_ARG       = -1,
    SMP_CONN_ERR_NO_KEYHASH = -2,  /* no keyHash for this relay: refused */
    SMP_CONN_ERR_TCP       = -3,
    SMP_CONN_ERR_TLS       = -4,   /* TLS failed or relay not authenticated */
    SMP_CONN_ERR_HELLO     = -5,   /* no or malformed server hello */
    SMP_CONN_ERR_SESSION   = -6,   /* sessionId is not the TLS channel binding */
    SMP_CONN_ERR_IDENTITY  = -7,   /* hello certificate is not the pinned CA */
    SMP_CONN_ERR_VERSION   = -8,   /* no common SMP version */
    SMP_CONN_ERR_IO        = -9,
    SMP_CONN_ERR_NOT_READY = -10,  /* transport not ready (TOR_STRICT: Tor not ready or none) */
    SMP_CONN_ERR_CANCELLED = -11,  /* open cancelled by a transport mode change */
    SMP_CONN_ERR_UNREACHABLE = -12, /* the transport cannot reach this host (onion on direct) */
} smp_conn_result_t;

typedef struct {
    smp_tls_t *tls;
    uint8_t session_id[32];
    uint16_t version;          /* negotiated SMP version */
    uint16_t server_min;       /* relay's announced range */
    uint16_t server_max;
} smp_session_t;

/**
 * The one way to open a relay connection. A stream through the transport
 * of the current mode (sg_core_net(): direct, or Tor in TOR_STRICT), TLS
 * 1.3 with the relay authenticated against key_hash (smp_tls.c), server
 * hello: sessionId must equal the TLS channel binding, the hello's CA must
 * be the pinned one, the version ranges must overlap. Then the client hello
 * with the chosen version. Any failure closes the connection and returns an
 * error; key_hash NULL or all zero is refused (no keyHash, no connection).
 *
 * purpose and peer_slot form the isolation tuple with key_hash
 * (SG_PURPOSE_PEER: the contact slot, -1 before one exists; else ignored).
 * SMP_CONN_ERR_NOT_READY and _CANCELLED are not failures of the relay: the
 * reconnect logic does not count them into its back-off.
 *
 * block: SMP_BLOCK_SIZE scratch buffer.
 */
int smp_server_connect(const char *host, int port, const uint8_t key_hash[32],
                       sg_stream_purpose_t purpose, int peer_slot,
                       uint8_t *block, smp_session_t *out);

/* Close the TLS connection and clear the session. NULL-safe. */
void smp_server_disconnect(smp_session_t *s);

/* Short text for logs. */
const char *smp_conn_strerror(int err);

/* Short text for the UI status line. */
const char *smp_conn_ui_text(int err);

#endif // SMP_NETWORK_H
