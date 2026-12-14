/**
 * SimpleGo - xftp_client.h
 * Download, verify and decrypt one XFTP file
 *
 * For every chunk in order, for each replica until one works:
 *   1. the server must be allowed (policy) and is reached through
 *      sg_transport (SG_PURPOSE_PEER, relay_id = its key hash), TLS 1.3
 *      with ALPN "xftp/1" and no SNI, the CA pinned by the key hash
 *      (smp_tls.c), then HTTP/2 (xftp_h2.c) and the XFTP hello for
 *      versions 2 to 4: session id == tls-unique, the hello's chain
 *      [leaf, pinned CA], a common version. One connection per server is
 *      kept while consecutive chunks use it;
 *   2. FGET, signed with the replica's Ed25519 key, with a fresh X25519
 *      key; the server answers FILE (its X25519 key and a nonce) and the
 *      chunk, encrypted with crypto_box (tag at the end);
 *   3. the transit layer is decrypted into a staging buffer while it
 *      arrives; then its tag and the chunk's SHA-256 are checked. A chunk
 *      that fails any check is dropped and the next replica tried;
 *   4. only then: the file SHA-512 is updated with it, the file layer
 *      (secretbox with the file key and nonce, tag at the end of the
 *      file) decrypted in place, the header (length, name) read, and the
 *      plaintext handed to the sink.
 * At the end the file SHA-512 and the file tag are checked; only then the
 * sink is told to commit. Any failure, cancel or lock makes the sink
 * abort (it wipes what it got) and the client wipes keys and buffers.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#ifndef XFTP_CLIENT_H
#define XFTP_CLIENT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "sg_meta.h"
#include "sg_transport.h"
#include "sg_xftp.h"
#include "xftp_descr.h"

#ifdef __cplusplus
extern "C" {
#endif

/* the largest chunk staged in PSRAM before it goes on; larger chunks (4
 * MB, files over about 3 MB) are streamed on and checked at their end, and
 * a failed one ends the download instead of trying another replica */
#define XFTP_STAGE_MAX            (1u << 20)
#define XFTP_TLS_HANDSHAKE_MS     15000u    /* one wait in the TLS handshake */
#define XFTP_TLS_STEP_MS          500u      /* one read wait afterwards (cancel checks) */
#define XFTP_CONNECT_TIMEOUT_MS   30000u
#define XFTP_HELLO_TIMEOUT_MS     30000u

typedef struct {
    const sg_transport_t *tr;     /* the transport of the current mode */
    bool tor;                     /* Tor mode: onion hosts first, no approval question */
    int16_t peer_slot;            /* the contact's slot (isolation), -1 if none */
    uint32_t slot_generation;
    uint64_t expect_size;         /* fileSize of the chat message; 0: not checked */
    uint64_t max_size;            /* refuse larger encrypted files before connecting */
    const volatile bool *cancel;  /* set by another task to stop (may be NULL) */
    /* the server check before any connection; NULL: sg_xftp_server_allowed */
    bool (*allowed)(const xftp_server_t *srv, bool tor, void *ctx);
    void *allowed_ctx;
    uint32_t idle_ms;             /* no byte for this long ends a request (0: 30 s) */
} xftp_get_opts_t;

/* Download d into sink. Returns SG_XFTP_OK or a negative SG_XFTP_ERR_*. */
int xftp_download(const xftp_descr_t *d, const xftp_get_opts_t *o, const sg_xftp_sink_t *sink,
                  sg_xftp_stats_t *stats);

/* ---------------------------------------------------------------------
 * Phone 18f: upload one file (simplexmq Agent.hs, Crypto.hs, Client.hs)
 *
 * The file layer is what the apps write: secretbox with a random key and
 * nonce over Int64(len) || FileHeader(short(name) '0') || content || '#'
 * padding, the tag at the end; the encrypted size is the sum of the
 * apps' chunk sizes (prepareChunkSizes) for the payload. Nothing of it is
 * stored: the plaintext comes from src->produce, which the client calls
 * twice (more after a failure), and its encryption is fed on as it comes:
 *   pass 1: the SHA-512 of the encrypted file and the SHA-256 of each
 *           chunk (FNEW needs a chunk's digest before its upload);
 *   FNEW:   per chunk a fresh Ed25519 sender key and one recipient key, on
 *           the first candidate server that answers (all chunks there);
 *   pass 2: each chunk streamed as the body of its FPUT, its SHA-256
 *           compared with pass 1's at its end (the source must give the
 *           same bytes again);
 * then the recipient's description (YAML, as Description.hs writes it).
 * A failed request is tried again (a new connection, a pause), the pass
 * starting over and skipping what is uploaded; a cancel (or the lock)
 * ends it, and the chunks created so far are deleted (FDEL, best effort).
 * Keys, ids and buffers are wiped.
 * ------------------------------------------------------------------- */

#define XFTP_SEND_MAX        (1ull << 30)   /* the apps' maxFileSize: 1 GB */
#define XFTP_CHUNKS_MAX      XFTP_DESCR_MAX_CHUNKS

typedef struct {
    /* write the whole content, in order, into out (0: done) */
    int (*produce)(void *ctx, const sg_meta_out_t *out);
    void *ctx;
    uint64_t size;                /* the bytes produce writes, every time */
    const char *name;             /* the name in the file header (1..255 bytes) */
} xftp_put_src_t;

typedef struct {
    const sg_transport_t *tr;
    bool tor;                     /* Tor mode: onion hosts first */
    int16_t peer_slot;            /* isolation as for downloads */
    uint32_t slot_generation;
    const xftp_server_t *servers; /* candidates */
    int nservers;
    int first;                    /* the one tried first (then the next ones) */
    const volatile bool *cancel;
    /* bytes uploaded of the encrypted size (any task: the caller's) */
    void (*progress)(void *ctx, uint64_t done, uint64_t total);
    void *progress_ctx;
    uint32_t idle_ms;             /* 0: 30 s */
    uint8_t tries;                /* attempts per request; 0: 3 */
    uint32_t retry_ms;            /* pause before another attempt; 0: 2 s */
} xftp_put_opts_t;

typedef struct {
    char *descr;                  /* the recipient's description, NUL-terminated (xftp_alloc) */
    size_t descr_len;
    int server;                   /* the candidate used, -1 */
    int64_t expires;              /* the earliest the server deletes a chunk (Unix s), 0 */
    uint32_t chunks;
    uint64_t enc_size;
    uint32_t connections;
    uint32_t retries;
    uint32_t passes;              /* times produce ran */
    uint32_t ms_digest, ms_create, ms_upload, ms_total;
    uint16_t version;
} xftp_put_result_t;

/* Upload src. SG_XFTP_OK with res->descr set, or SG_XFTP_ERR_*. */
int xftp_upload(const xftp_put_src_t *src, const xftp_put_opts_t *o, xftp_put_result_t *res);
/* Wipe and free the description. */
void xftp_put_free(xftp_put_result_t *res);
/* The apps' chunk sizes for an encrypted payload of payload bytes
 * (prepareChunkSizes): their number (at most cap written), -1 if too
 * many. */
int xftp_chunk_sizes(uint64_t payload, uint32_t *out, int cap);
/* "4mb", "256kb", "1gb" or the bytes (strEncode of FileSize) */
void xftp_size_str(uint64_t v, char out[24]);

/* Stop every download in progress (any task): the cancel flag of each,
 * and its stream is shut down. Used by the lock. */
void xftp_client_cancel_all(void);

/* True while a download runs. */
bool xftp_client_busy(void);

/* Allow downloads again after xftp_client_cancel_all (the next unlock). */
void xftp_client_resume(void);

#ifdef __cplusplus
}
#endif

#endif /* XFTP_CLIENT_H */
