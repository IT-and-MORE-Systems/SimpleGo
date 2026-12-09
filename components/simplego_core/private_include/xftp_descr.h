/**
 * SimpleGo - xftp_descr.h
 * The XFTP file description of a recipient (simplexmq Description.hs)
 *
 * The text is the YAML the agent writes (Data.Yaml): top-level scalars
 * chunkSize, digest, key, nonce, party, size, an optional redirect, and
 * replicas, a list of {chunks: [..], server: xftp://keyhash@hosts[:port]}.
 * A chunk line is number:replicaId:replicaKey[:digest[:size]], where the
 * first replica of a chunk carries the digest and, if it differs from
 * chunkSize, the size.
 *
 * The parser accepts exactly that shape (plain, single- and double-quoted
 * scalars, block sequences) and refuses anything else, with the checks of
 * upstream validateFileDescription and strDecode:
 *  - YAML aliases ('*' anywhere) and anchors ('&') refused;
 *  - a run of 64 or more hex digits refused (upstream hasLongNumber);
 *  - party must be "recipient";
 *  - a redirect is refused, as chat 7.1.5 refuses one;
 *  - chunk numbers sequential from 1, every chunk size one of 64 KB,
 *    256 KB, 1 MB, 4 MB, their sum equal to size;
 *  - at most 16 replicas per chunk; one digest and one size per chunk;
 *  - keys: 32-byte key, 24-byte nonce, 64-byte digest, Ed25519 replica
 *    keys (PKCS#8), 32-byte chunk digests.
 * Our own limits come first, before anything is allocated: the text
 * length, the number of chunk lines, servers and replicas.
 *
 * Pure C apart from libsodium (key checks).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#ifndef XFTP_DESCR_H
#define XFTP_DESCR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "xftp_proto.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XFTP_DESCR_TEXT_MAX      (1024u * 1024u)  /* the chat's 1 M characters */
#define XFTP_DESCR_MAX_CHUNKS    1280u            /* 5 GB in 4 MB chunks */
#define XFTP_DESCR_MAX_REPLICAS  4096u            /* all chunk lines */
#define XFTP_DESCR_MAX_SERVERS   64u
#define XFTP_REPLICAS_PER_CHUNK  16u
#define XFTP_HOSTS_MAX           256u             /* "host1,host2" as in the address */
#define XFTP_FILE_SIZE_MAX       (5ull << 30)     /* upstream maxFileSizeHard */

typedef enum {
    XFTP_D_OK = 0,
    XFTP_D_ERR_SYNTAX = -1,     /* not the YAML shape the agent writes */
    XFTP_D_ERR_ALIAS = -2,      /* aliases or anchors */
    XFTP_D_ERR_LIMIT = -3,      /* over one of our limits or upstream's */
    XFTP_D_ERR_FIELD = -4,      /* a field missing or with a bad value */
    XFTP_D_ERR_PARTY = -5,      /* not a recipient description */
    XFTP_D_ERR_REDIRECT = -6,   /* redirect descriptions are not accepted */
    XFTP_D_ERR_CHUNKS = -7,     /* chunk numbers, sizes or digests inconsistent */
    XFTP_D_ERR_SERVER = -8,     /* a server address does not parse */
    XFTP_D_ERR_NOMEM = -9,
} xftp_descr_result_t;

typedef struct {
    uint8_t key_hash[XFTP_KEY_HASH_LEN];
    char hosts[XFTP_HOSTS_MAX];          /* comma-separated */
    uint16_t port;
} xftp_server_t;

typedef struct {
    uint16_t server;                     /* index into servers */
    uint8_t id_len;
    uint8_t id[XFTP_ID_MAX];
    uint8_t key_seed[32];                /* Ed25519 seed of the replica key */
} xftp_replica_t;

typedef struct {
    uint32_t size;                       /* encrypted chunk size */
    uint8_t digest[32];                  /* SHA-256 of the encrypted chunk */
    uint32_t first;                      /* index of its first replica */
    uint16_t nreplicas;
} xftp_chunk_t;

typedef struct {
    uint64_t size;                       /* encrypted (padded) file size */
    uint8_t digest[64];                  /* SHA-512 of the encrypted file */
    uint8_t key[32];                     /* file key (secretbox) */
    uint8_t nonce[24];
    uint32_t chunk_size;
    uint16_t nchunks;
    uint16_t nservers;
    uint32_t nreplicas;
    xftp_chunk_t *chunks;
    xftp_replica_t *replicas;            /* grouped by chunk, in order */
    xftp_server_t *servers;
} xftp_descr_t;

/* Parse and validate. On success d owns PSRAM blocks: free with
 * xftp_descr_free (which zeroes them; they hold keys). */
int xftp_descr_parse(const char *text, size_t len, xftp_descr_t *d);
void xftp_descr_free(xftp_descr_t *d);

/* An XFTP server address xftp://keyhash@host[,host...][:port]. */
int xftp_server_parse(const char *s, size_t len, xftp_server_t *out);

/* The host to connect to: in Tor mode the first onion host (else the first
 * host), otherwise the first host that is not an onion. Returns 0, or -1
 * if there is none for the mode. */
int xftp_server_host(const xftp_server_t *srv, bool tor, char *out, size_t cap);

/* "64kb", "1mb", "320kb", "3500": a size; false if malformed or > max. */
bool xftp_size_parse(const char *s, size_t len, uint64_t max, uint64_t *out);

/* base64url (with or without padding, '+' and '/' also accepted). Returns
 * the length or -1. */
int xftp_b64_decode(const char *in, size_t len, uint8_t *out, size_t cap);

const char *xftp_descr_strerror(int rc);

#ifdef __cplusplus
}
#endif

#endif /* XFTP_DESCR_H */
