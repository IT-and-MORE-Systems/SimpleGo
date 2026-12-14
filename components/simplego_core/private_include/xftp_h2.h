/**
 * SimpleGo - xftp_h2.h
 * A minimal HTTP/2 client (RFC 9113) for XFTP
 *
 * One request at a time on one connection: POST / with a body, the
 * response streamed to a callback as DATA arrives. Handles the preface,
 * SETTINGS (applied and acknowledged), PING (answered), WINDOW_UPDATE and
 * flow control both ways, GOAWAY, RST_STREAM, padding, CONTINUATION and
 * HPACK (xftp_hpack.h). Server push is switched off; a PUSH_PROMISE is a
 * protocol error. Unknown frame types are ignored as RFC 9113 4.1 says.
 *
 * The byte stream below is abstract (xftp_h2_io_t): the XFTP client runs
 * it over TLS (smp_tls.c), the host tests over memory and sockets.
 *
 * Pure C: no ESP-IDF.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#ifndef XFTP_H2_H
#define XFTP_H2_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "xftp_hpack.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Results (negative: the connection is unusable unless noted). */
#define H2_OK              0
#define H2_ERR_IO        (-1)   /* the stream below failed or closed */
#define H2_ERR_PROTOCOL  (-2)   /* the peer broke RFC 9113 (or HPACK) */
#define H2_ERR_TIMEOUT   (-3)   /* the request's deadline passed */
#define H2_ERR_CANCELLED (-4)   /* the cancel flag was set */
#define H2_ERR_RESET     (-5)   /* the peer reset our stream (connection stays usable) */
#define H2_ERR_GOAWAY    (-6)   /* the peer is closing the connection */
#define H2_ERR_STATUS    (-7)   /* response status not 200 */
#define H2_ERR_NOMEM     (-8)
#define H2_ERR_ARG       (-9)
#define H2_ERR_SINK      (-10)  /* the data callback refused */

/* Our side: the largest frame we accept (the protocol minimum, so one frame
 * buffer of 16 KB), the receive windows we grant. */
#define H2_MAX_FRAME          16384u
#define H2_RECV_WINDOW        (1u << 20)   /* per stream and per connection */
#define H2_HEADER_BLOCK_MAX   8192u        /* one response header block */
#define H2_IDLE_DEFAULT_MS    30000u       /* no byte moving for this long ends a request */

/* The byte stream: read returns > 0 bytes, 0 when one wait passed without
 * data (the deadline and the cancel flag are checked between waits), or a
 * negative value when the stream failed or closed. write returns > 0
 * bytes accepted, 0 after a wait without progress, or negative. */
typedef struct {
    int (*read)(void *io, uint8_t *buf, size_t len);
    int (*write)(void *io, const uint8_t *buf, size_t len);
    int64_t (*now_ms)(void);       /* monotonic clock */
    void *io;
} xftp_h2_io_t;

/* Response data as it arrives (padding and frame headers removed).
 * Return 0 to go on, anything else to abort the request (H2_ERR_SINK; the
 * stream is reset, the connection stays usable). */
typedef int (*xftp_h2_data_cb)(const uint8_t *data, size_t len, void *ctx);

typedef struct {
    xftp_h2_io_t io;
    bool (*cancelled)(void *ctx);  /* checked between waits; may be NULL */
    void *cancel_ctx;
    uint32_t idle_ms;              /* a wait without a byte moving this long: H2_ERR_TIMEOUT */
    int64_t last_progress;         /* monotonic ms of the last byte moved */
    char authority[64];            /* :authority of every request */

    uint8_t *frame;                /* H2_MAX_FRAME + 9 bytes */
    uint8_t *hdr_block;            /* H2_HEADER_BLOCK_MAX bytes */
    uint8_t *scratch;              /* HPACK field scratch, H2_HEADER_BLOCK_MAX bytes */
    hpack_dec_t hpack;

    uint32_t peer_max_frame;       /* SETTINGS_MAX_FRAME_SIZE of the peer */
    uint32_t peer_initial_window;  /* SETTINGS_INITIAL_WINDOW_SIZE of the peer */
    int64_t send_window_conn;      /* what we may still send */
    int64_t send_window_stream;
    uint32_t recv_unacked_conn;    /* received, not yet given back by WINDOW_UPDATE */
    uint32_t recv_unacked_stream;
    uint32_t next_stream;          /* odd, from 1 */
    uint32_t goaway_last;          /* last stream the peer processes after GOAWAY */
    bool goaway;
    bool broken;                   /* a connection error happened */

    /* the stream in progress */
    uint32_t sid;
    int status;                    /* :status of the response, 0 before */
    bool headers_done;
    bool end_stream;
    bool in_headers;               /* a header block waits for CONTINUATION */
    bool end_stream_pending;       /* its HEADERS frame had END_STREAM */
    uint32_t end_stream_pending_sid; /* its stream */
    size_t hdr_len;

    /* Phone 18f: a request whose body is written in parts (req_*) */
    int64_t req_deadline;
    uint64_t req_left;             /* body bytes still to send */
    xftp_h2_data_cb req_cb;
    void *req_ctx;
    bool req_open;

    /* counters for the tests and the report */
    uint32_t pings, settings_frames, window_updates_sent, frames_in;
} xftp_h2_t;

/* Start the connection: preface, our SETTINGS, a connection WINDOW_UPDATE.
 * authority: the host name sent as :authority (cut to 63 bytes).
 * cancelled (may be NULL) is asked between waits: true ends the request
 * with H2_ERR_CANCELLED. */
int xftp_h2_open(xftp_h2_t *h, const xftp_h2_io_t *io, const char *authority,
                 bool (*cancelled)(void *ctx), void *cancel_ctx);

/* POST / with body (len may be 0), then read the response; every DATA
 * payload of it goes to cb. timeout_ms bounds the whole request. Returns
 * H2_OK when the response ended with status 200. */
int xftp_h2_post(xftp_h2_t *h, const uint8_t *body, size_t len,
                 xftp_h2_data_cb cb, void *ctx, uint32_t timeout_ms);

/* Phone 18f: POST / with a body of len bytes written in parts (an XFTP
 * chunk is streamed from its encryption, never held whole):
 *   begin   sends HEADERS (END_STREAM when len is 0);
 *   write   sends the next part as DATA frames within the peer's windows,
 *           waiting for WINDOW_UPDATE meanwhile (and answering PING and
 *           SETTINGS); the last byte carries END_STREAM. Returns H2_OK,
 *           1 when the server already answered (send no more, call end),
 *           or an error;
 *   end     reads the response (cb gets its DATA); H2_OK with status 200.
 * More bytes than announced are refused (H2_ERR_ARG). timeout_ms bounds
 * the whole request from begin. */
int xftp_h2_req_begin(xftp_h2_t *h, uint64_t len, xftp_h2_data_cb cb, void *ctx, uint32_t timeout_ms);
int xftp_h2_req_write(xftp_h2_t *h, const uint8_t *data, size_t n);
int xftp_h2_req_end(xftp_h2_t *h);

/* Send GOAWAY (best effort) and free the buffers. The stream below is the
 * caller's. */
void xftp_h2_close(xftp_h2_t *h);

#ifdef __cplusplus
}
#endif

#endif /* XFTP_H2_H */
