/**
 * SimpleGo - smp_network.h
 * TLS/TCP networking interface for SMP protocol
 *
 * Copyright (c) 2025-2026 Sascha Dämgen, IT and More Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#ifndef SMP_NETWORK_H
#define SMP_NETWORK_H

#include <stdint.h>
#include <stddef.h>
#include "mbedtls/ssl.h"

// TCP connection
int smp_tcp_connect(const char *host, int port);

// mbedTLS I/O callbacks
int my_send_cb(void *ctx, const unsigned char *buf, size_t len);
int my_recv_cb(void *ctx, unsigned char *buf, size_t len);

// Block I/O
/**
 * Read exactly len bytes. Returns len, -2 on timeout before the first
 * byte, -4 if a started block does not complete (stream out of sync),
 * or -1 on a connection error. A partial read is never returned as data.
 */
int read_exact(mbedtls_ssl_context *ssl, uint8_t *buf, size_t len, int timeout_ms);
int smp_read_block(mbedtls_ssl_context *ssl, uint8_t *block, int timeout_ms);
int smp_write_handshake_block(mbedtls_ssl_context *ssl, uint8_t *block,
                               const uint8_t *content, size_t content_len);
int smp_write_command_block(mbedtls_ssl_context *ssl, uint8_t *block,
                             const uint8_t *transmission, size_t trans_len);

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

// Ciphersuites
extern const int ciphersuites[];

#endif // SMP_NETWORK_H
