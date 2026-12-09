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
