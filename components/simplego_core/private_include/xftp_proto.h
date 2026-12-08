/**
 * SimpleGo - xftp_proto.h
 * XFTP wire format: blocks, handshake, transmissions, responses
 *
 * simplexmq src/Simplex/FileTransfer/{Transport,Protocol,Client}.hs at
 * 85d0202d (Phone 16 report, 2.1.2 and 2.1.3):
 *  - every request and response body starts with a block of 16,384 bytes:
 *    2-byte length, message, '#' padding;
 *  - server hello: version range (2 x Word16), session id (short), the
 *    certificate chain (count, then Large DER each), the signed X25519
 *    key (Large), web identity proof (short), from v4 server info ('0' or
 *    '1' + Large JSON); anything after the chain is not needed here and
 *    trailing bytes are ignored;
 *  - client hello: version (Word16), key hash (short), from v4 '0' (no
 *    entitlement proof);
 *  - transmission: 0x01 || Large( short(auth) || short(sessionId) ||
 *    short(corrId) || short(entityId) || command ); the Ed25519 signature
 *    covers everything after the auth field.
 *
 * Pure C apart from libsodium (Ed25519, SHA-256).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#ifndef XFTP_PROTO_H
#define XFTP_PROTO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define XFTP_BLOCK_SIZE     16384
#define XFTP_VERSION_MIN    2        /* no v1 client key */
#define XFTP_VERSION_MAX    4
#define XFTP_SESSION_ID_LEN 32       /* tls-unique with a SHA-256 suite */
#define XFTP_KEY_HASH_LEN   32
#define XFTP_ID_MAX         32       /* replica ids are 24 bytes upstream */
#define XFTP_NONCE_LEN      24

/* Result codes of the protocol layer (negative). The XFTP errors the
 * server sends map to XFTP_E_SRV_*. */
typedef enum {
    XFTP_E_OK = 0,
    XFTP_E_MALFORMED = -1,       /* a block or field does not parse */
    XFTP_E_SESSION = -2,         /* session id is not this TLS connection's */
    XFTP_E_IDENTITY = -3,        /* hello chain is not [leaf, pinned CA] */
    XFTP_E_VERSION = -4,         /* no common version in 2..4 */
    XFTP_E_TOO_LARGE = -5,       /* does not fit the block */
    XFTP_E_UNEXPECTED = -6,      /* a valid response, not the one expected */
    XFTP_E_SRV_AUTH = -20,       /* ERR AUTH: unknown id (expired after 48 h and
                                  * deleted, or deleted) or a wrong key */
    XFTP_E_SRV_NO_FILE = -21,    /* ERR NO_FILE: created, never uploaded */
    XFTP_E_SRV_BLOCKED = -22,    /* ERR BLOCKED: blocked by moderation */
    XFTP_E_SRV_SIZE = -23,
    XFTP_E_SRV_TIMEOUT = -24,
    XFTP_E_SRV_OTHER = -25,      /* any other server error */
} xftp_proto_result_t;

/* Pad msg to one block: 2-byte length, msg, '#'. */
int xftp_pad(const uint8_t *msg, size_t len, uint8_t block[XFTP_BLOCK_SIZE]);

/* The message inside a block, or NULL if the length is impossible. */
const uint8_t *xftp_unpad(const uint8_t *block, size_t block_len, size_t *msg_len);

typedef struct {
    uint16_t vmin, vmax;
    uint8_t session_id[XFTP_SESSION_ID_LEN];
    uint8_t ncerts;
    size_t ca_off, ca_len;       /* the second certificate in the hello */
    bool has_server_info;        /* v4 server info present (not read) */
} xftp_server_hello_t;

/* Parse a server hello message (unpadded). Checks the field structure up
 * to the certificate chain and the signed key; the rest is ignored. */
int xftp_parse_server_hello(const uint8_t *msg, size_t len, xftp_server_hello_t *out);

/* Check a parsed hello against this connection: session id == tls-unique,
 * exactly two certificates, SHA-256 of the CA == key_hash, and a common
 * version in XFTP_VERSION_MIN..MAX (*version: the highest). */
int xftp_check_server_hello(const uint8_t *msg, const xftp_server_hello_t *h,
                            const uint8_t tls_unique[XFTP_SESSION_ID_LEN],
                            const uint8_t key_hash[XFTP_KEY_HASH_LEN], uint16_t *version);

/* The client hello message (unpadded). Returns its length or -1. */
int xftp_client_hello(uint16_t version, const uint8_t key_hash[XFTP_KEY_HASH_LEN],
                      uint8_t *out, size_t cap);

/* The FGET transmission block: recipient id, the recipient's Ed25519
 * private key (libsodium form, 64 bytes), its ephemeral X25519 public
 * key. */
int xftp_fget_block(const uint8_t *session_id, const uint8_t *rcp_id, size_t rcp_id_len,
                    const uint8_t ed25519_sk[64], const uint8_t x25519_pub[32],
                    uint8_t block[XFTP_BLOCK_SIZE]);

/* The unsigned PING transmission block. */
int xftp_ping_block(const uint8_t *session_id, uint8_t block[XFTP_BLOCK_SIZE]);

typedef enum {
    XFTP_RESP_FILE = 1,
    XFTP_RESP_OK,
    XFTP_RESP_PONG,
    XFTP_RESP_ERR,
} xftp_resp_type_t;

typedef struct {
    xftp_resp_type_t type;
    uint8_t entity[XFTP_ID_MAX];
    size_t entity_len;
    uint8_t srv_dh_pub[32];          /* FILE: the server's X25519 key */
    uint8_t nonce[XFTP_NONCE_LEN];   /* FILE */
    int err;                         /* ERR: XFTP_E_SRV_* */
} xftp_resp_t;

/* Decode a response block: one transmission whose session id must be
 * ours. */
int xftp_parse_response(const uint8_t *block, size_t block_len,
                        const uint8_t session_id[XFTP_SESSION_ID_LEN], xftp_resp_t *out);

/* An XFTP error name ("AUTH", "NO_FILE", ...) as XFTP_E_SRV_*. */
int xftp_error_code(const uint8_t *name, size_t len);

const char *xftp_proto_strerror(int rc);

#ifdef __cplusplus
}
#endif

#endif /* XFTP_PROTO_H */
