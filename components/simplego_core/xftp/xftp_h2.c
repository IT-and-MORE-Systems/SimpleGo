/**
 * SimpleGo - xftp_h2.c
 * A minimal HTTP/2 client for XFTP, see xftp_h2.h
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "xftp_h2.h"
#include "xftp_mem.h"

#include <string.h>

/* frame types (RFC 9113 6) */
#define FT_DATA          0x0
#define FT_HEADERS       0x1
#define FT_PRIORITY      0x2
#define FT_RST_STREAM    0x3
#define FT_SETTINGS      0x4
#define FT_PUSH_PROMISE  0x5
#define FT_PING          0x6
#define FT_GOAWAY        0x7
#define FT_WINDOW_UPDATE 0x8
#define FT_CONTINUATION  0x9

#define FL_END_STREAM  0x01
#define FL_ACK         0x01
#define FL_END_HEADERS 0x04
#define FL_PADDED      0x08
#define FL_PRIORITY    0x20

/* error codes (RFC 9113 7) */
#define EC_NO_ERROR          0x0
#define EC_PROTOCOL_ERROR    0x1
#define EC_FLOW_CONTROL      0x3
#define EC_FRAME_SIZE        0x6
#define EC_CANCEL            0x8
#define EC_COMPRESSION       0x9

#define WINDOW_MAX 0x7fffffffLL

static const uint8_t PREFACE[] = "PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n";

/* ---------------------------------------------------------------------
 * I/O with deadline and cancel flag
 * ------------------------------------------------------------------- */

static int check_wait(xftp_h2_t *h, int64_t deadline)
{
    if (h->cancelled && h->cancelled(h->cancel_ctx)) return H2_ERR_CANCELLED;
    int64_t now = h->io.now_ms();
    if (now >= deadline) return H2_ERR_TIMEOUT;
    if (h->idle_ms && now - h->last_progress >= (int64_t)h->idle_ms) return H2_ERR_TIMEOUT;
    return H2_OK;
}

static int write_all(xftp_h2_t *h, const uint8_t *b, size_t n, int64_t deadline)
{
    while (n) {
        int w = h->io.write(h->io.io, b, n);
        if (w < 0) { h->broken = true; return H2_ERR_IO; }
        if (w == 0) {
            int c = check_wait(h, deadline);
            if (c) { h->broken = true; return c; }
            continue;
        }
        b += w;
        n -= (size_t)w;
        h->last_progress = h->io.now_ms();
    }
    return H2_OK;
}

static int read_exact(xftp_h2_t *h, uint8_t *b, size_t n, int64_t deadline)
{
    while (n) {
        /* also while data flows: a cancel ends the request within one read */
        if (h->cancelled && h->cancelled(h->cancel_ctx)) { h->broken = true; return H2_ERR_CANCELLED; }
        int r = h->io.read(h->io.io, b, n);
        if (r < 0) { h->broken = true; return H2_ERR_IO; }
        if (r == 0) {
            int c = check_wait(h, deadline);
            if (c) { h->broken = true; return c; }
            continue;
        }
        b += r;
        n -= (size_t)r;
        h->last_progress = h->io.now_ms();
    }
    return H2_OK;
}

static int send_frame(xftp_h2_t *h, uint8_t type, uint8_t flags, uint32_t sid,
                      const uint8_t *payload, size_t len, int64_t deadline)
{
    uint8_t fh[9] = {
        (uint8_t)(len >> 16), (uint8_t)(len >> 8), (uint8_t)len, type, flags,
        (uint8_t)((sid >> 24) & 0x7f), (uint8_t)(sid >> 16), (uint8_t)(sid >> 8), (uint8_t)sid,
    };
    int rc = write_all(h, fh, sizeof(fh), deadline);
    if (rc == H2_OK && len) rc = write_all(h, payload, len, deadline);
    return rc;
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}

static uint32_t get32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

/* A connection error: tell the peer (best effort) and give up. */
static int conn_error(xftp_h2_t *h, uint32_t code, int64_t deadline)
{
    if (!h->broken) {
        uint8_t p[8];
        put32(p, h->next_stream > 1 ? h->next_stream - 2 : 0);
        put32(p + 4, code);
        h->broken = true;
        uint8_t fh[9] = { 0, 0, 8, FT_GOAWAY, 0, 0, 0, 0, 0 };
        (void)deadline;
        /* one attempt each, a dead stream is no reason to wait */
        if (h->io.write(h->io.io, fh, sizeof(fh)) == (int)sizeof(fh)) (void)h->io.write(h->io.io, p, sizeof(p));
    }
    return H2_ERR_PROTOCOL;
}

static int send_window_update(xftp_h2_t *h, uint32_t sid, uint32_t inc, int64_t deadline)
{
    uint8_t p[4];
    put32(p, inc & 0x7fffffffu);
    h->window_updates_sent++;
    return send_frame(h, FT_WINDOW_UPDATE, 0, sid, p, 4, deadline);
}

/* ---------------------------------------------------------------------
 * Open and close
 * ------------------------------------------------------------------- */

int xftp_h2_open(xftp_h2_t *h, const xftp_h2_io_t *io, const char *authority,
                 bool (*cancelled)(void *ctx), void *cancel_ctx)
{
    if (!h || !io || !io->read || !io->write || !io->now_ms) return H2_ERR_ARG;
    memset(h, 0, sizeof(*h));
    h->io = *io;
    h->cancelled = cancelled;
    h->cancel_ctx = cancel_ctx;
    if (authority) {
        size_t n = strlen(authority);
        if (n > sizeof(h->authority) - 1) n = sizeof(h->authority) - 1;
        memcpy(h->authority, authority, n);
    }
    h->frame = xftp_alloc(H2_MAX_FRAME + 9);
    h->hdr_block = xftp_alloc(H2_HEADER_BLOCK_MAX);
    h->scratch = xftp_alloc(H2_HEADER_BLOCK_MAX);
    if (!h->frame || !h->hdr_block || !h->scratch ||
        hpack_dec_init(&h->hpack, HPACK_TABLE_SIZE_DEFAULT) != HPACK_OK) {
        xftp_h2_close(h);
        return H2_ERR_NOMEM;
    }
    h->peer_max_frame = 16384;
    h->peer_initial_window = 65535;
    h->send_window_conn = 65535;
    h->next_stream = 1;
    h->idle_ms = H2_IDLE_DEFAULT_MS;
    h->last_progress = h->io.now_ms();

    int64_t deadline = h->io.now_ms() + 30000;
    /* preface, then SETTINGS: no push, our stream window */
    uint8_t s[12];
    s[0] = 0; s[1] = 0x2; put32(s + 2, 0);                 /* ENABLE_PUSH 0 */
    s[6] = 0; s[7] = 0x4; put32(s + 8, H2_RECV_WINDOW);    /* INITIAL_WINDOW_SIZE */
    int rc = write_all(h, PREFACE, sizeof(PREFACE) - 1, deadline);
    if (rc == H2_OK) rc = send_frame(h, FT_SETTINGS, 0, 0, s, sizeof(s), deadline);
    /* the connection window starts at 65535; raise it to ours */
    if (rc == H2_OK) rc = send_window_update(h, 0, H2_RECV_WINDOW - 65535u, deadline);
    if (rc != H2_OK) {
        xftp_h2_close(h);
        return rc;
    }
    return H2_OK;
}

void xftp_h2_close(xftp_h2_t *h)
{
    if (!h) return;
    if (h->frame && !h->broken) {
        uint8_t p[8];
        put32(p, 0);
        put32(p + 4, EC_NO_ERROR);
        uint8_t fh[9] = { 0, 0, 8, FT_GOAWAY, 0, 0, 0, 0, 0 };
        if (h->io.write && h->io.write(h->io.io, fh, sizeof(fh)) == (int)sizeof(fh))
            (void)h->io.write(h->io.io, p, sizeof(p));
    }
    xftp_free(h->frame, H2_MAX_FRAME + 9);
    xftp_free(h->hdr_block, H2_HEADER_BLOCK_MAX);
    xftp_free(h->scratch, H2_HEADER_BLOCK_MAX);
    hpack_dec_free(&h->hpack);
    memset(h, 0, sizeof(*h));
}

/* ---------------------------------------------------------------------
 * Incoming frames
 * ------------------------------------------------------------------- */

typedef struct {
    xftp_h2_t *h;
    bool ours;      /* the block belongs to the stream in progress */
    bool bad;
} hdr_ctx_t;

static int on_header(const uint8_t *n, size_t nl, const uint8_t *v, size_t vl, void *ctx)
{
    hdr_ctx_t *c = ctx;
    if (!c->ours) return 0;
    if (nl == 7 && memcmp(n, ":status", 7) == 0) {
        if (c->h->headers_done) return 0;      /* trailers carry no status */
        if (vl != 3 || v[0] < '1' || v[0] > '5' || v[1] < '0' || v[1] > '9' ||
            v[2] < '0' || v[2] > '9') {
            c->bad = true;
            return 1;
        }
        c->h->status = (v[0] - '0') * 100 + (v[1] - '0') * 10 + (v[2] - '0');
    }
    return 0;
}

static int finish_header_block(xftp_h2_t *h, uint32_t sid, bool end_stream, int64_t deadline)
{
    hdr_ctx_t c = { .h = h, .ours = (sid == h->sid && h->sid != 0), .bad = false };
    int r = hpack_decode_block(&h->hpack, h->hdr_block, h->hdr_len, h->scratch,
                               H2_HEADER_BLOCK_MAX, on_header, &c);
    h->hdr_len = 0;
    h->in_headers = false;
    if (r != HPACK_OK) {
        if (c.bad) return conn_error(h, EC_PROTOCOL_ERROR, deadline);
        return conn_error(h, EC_COMPRESSION, deadline);
    }
    if (c.ours) {
        if (!h->headers_done) {
            if (h->status == 0) return conn_error(h, EC_PROTOCOL_ERROR, deadline);
            if (h->status >= 100 && h->status < 200) {
                h->status = 0;                 /* informational: the real one follows */
                return H2_OK;
            }
            h->headers_done = true;
        } else if (!end_stream) {
            return conn_error(h, EC_PROTOCOL_ERROR, deadline);  /* trailers must end it */
        }
        if (end_stream) h->end_stream = true;
    }
    return H2_OK;
}

/* Read and handle one frame. */
static int process_frame(xftp_h2_t *h, xftp_h2_data_cb cb, void *ctx, int64_t deadline)
{
    uint8_t *f = h->frame;
    int rc = read_exact(h, f, 9, deadline);
    if (rc) return rc;
    uint32_t len = ((uint32_t)f[0] << 16) | ((uint32_t)f[1] << 8) | f[2];
    uint8_t type = f[3], flags = f[4];
    uint32_t sid = get32(f + 5) & 0x7fffffffu;
    if (len > H2_MAX_FRAME) return conn_error(h, EC_FRAME_SIZE, deadline);
    uint8_t *p = f + 9;
    rc = read_exact(h, p, len, deadline);
    if (rc) return rc;
    h->frames_in++;

    if (h->in_headers && type != FT_CONTINUATION) return conn_error(h, EC_PROTOCOL_ERROR, deadline);

    switch (type) {
    case FT_DATA: {
        if (sid == 0) return conn_error(h, EC_PROTOCOL_ERROR, deadline);
        h->recv_unacked_conn += len;
        if (h->recv_unacked_conn > H2_RECV_WINDOW) return conn_error(h, EC_FLOW_CONTROL, deadline);
        const uint8_t *d = p;
        size_t dl = len;
        if (flags & FL_PADDED) {
            if (len < 1 || p[0] >= len) return conn_error(h, EC_PROTOCOL_ERROR, deadline);
            d = p + 1;
            dl = len - 1 - p[0];
        }
        bool ours = sid == h->sid && h->sid != 0 && !h->end_stream;
        if (ours) {
            if (!h->headers_done) return conn_error(h, EC_PROTOCOL_ERROR, deadline);
            h->recv_unacked_stream += len;
            if (h->recv_unacked_stream > H2_RECV_WINDOW) return conn_error(h, EC_FLOW_CONTROL, deadline);
        } else if (sid >= h->next_stream) {
            return conn_error(h, EC_PROTOCOL_ERROR, deadline);  /* a stream never opened */
        }
        if (h->recv_unacked_conn >= H2_RECV_WINDOW / 2) {
            rc = send_window_update(h, 0, h->recv_unacked_conn, deadline);
            if (rc) return rc;
            h->recv_unacked_conn = 0;
        }
        if (!ours) return H2_OK;      /* data of a finished or reset stream */
        if (flags & FL_END_STREAM) h->end_stream = true;
        else if (h->recv_unacked_stream >= H2_RECV_WINDOW / 2) {
            rc = send_window_update(h, sid, h->recv_unacked_stream, deadline);
            if (rc) return rc;
            h->recv_unacked_stream = 0;
        }
        if (dl && cb && cb(d, dl, ctx) != 0) {
            if (!h->end_stream) {
                uint8_t e[4];
                put32(e, EC_CANCEL);
                (void)send_frame(h, FT_RST_STREAM, 0, sid, e, 4, deadline);
            }
            h->sid = 0;
            return H2_ERR_SINK;
        }
        return H2_OK;
    }
    case FT_HEADERS: {
        if (sid == 0) return conn_error(h, EC_PROTOCOL_ERROR, deadline);
        const uint8_t *b = p;
        size_t bl = len;
        size_t pad = 0;
        if (flags & FL_PADDED) {
            if (bl < 1) return conn_error(h, EC_PROTOCOL_ERROR, deadline);
            pad = b[0];
            b++; bl--;
        }
        if (flags & FL_PRIORITY) {
            if (bl < 5) return conn_error(h, EC_PROTOCOL_ERROR, deadline);
            b += 5; bl -= 5;
        }
        if (pad > bl) return conn_error(h, EC_PROTOCOL_ERROR, deadline);
        bl -= pad;
        if (bl > H2_HEADER_BLOCK_MAX) return conn_error(h, EC_PROTOCOL_ERROR, deadline);
        memcpy(h->hdr_block, b, bl);
        h->hdr_len = bl;
        h->in_headers = true;
        /* END_STREAM is kept until END_HEADERS (a CONTINUATION may follow) */
        h->end_stream_pending_sid = sid;
        h->end_stream_pending = (flags & FL_END_STREAM) != 0;
        if (flags & FL_END_HEADERS)
            return finish_header_block(h, sid, h->end_stream_pending, deadline);
        return H2_OK;
    }
    case FT_CONTINUATION: {
        if (!h->in_headers || sid != h->end_stream_pending_sid)
            return conn_error(h, EC_PROTOCOL_ERROR, deadline);
        if (len > H2_HEADER_BLOCK_MAX - h->hdr_len) return conn_error(h, EC_PROTOCOL_ERROR, deadline);
        memcpy(h->hdr_block + h->hdr_len, p, len);
        h->hdr_len += len;
        if (flags & FL_END_HEADERS)
            return finish_header_block(h, sid, h->end_stream_pending, deadline);
        return H2_OK;
    }
    case FT_PRIORITY:
        if (sid == 0 || len != 5) return conn_error(h, EC_PROTOCOL_ERROR, deadline);
        return H2_OK;
    case FT_RST_STREAM:
        if (sid == 0 || len != 4) return conn_error(h, EC_PROTOCOL_ERROR, deadline);
        if (sid == h->sid && !h->end_stream) {
            h->sid = 0;
            return H2_ERR_RESET;
        }
        return H2_OK;
    case FT_SETTINGS: {
        if (sid != 0) return conn_error(h, EC_PROTOCOL_ERROR, deadline);
        if (flags & FL_ACK) {
            if (len) return conn_error(h, EC_FRAME_SIZE, deadline);
            return H2_OK;
        }
        if (len % 6) return conn_error(h, EC_FRAME_SIZE, deadline);
        for (uint32_t i = 0; i < len; i += 6) {
            uint16_t id = (uint16_t)((p[i] << 8) | p[i + 1]);
            uint32_t v = get32(p + i + 2);
            if (id == 0x2 && v > 1) return conn_error(h, EC_PROTOCOL_ERROR, deadline);
            if (id == 0x4) {
                if (v > 0x7fffffffu) return conn_error(h, EC_FLOW_CONTROL, deadline);
                /* 6.9.2: the change applies to open streams too */
                int64_t delta = (int64_t)v - (int64_t)h->peer_initial_window;
                if (h->sid && h->send_window_stream + delta > WINDOW_MAX)
                    return conn_error(h, EC_FLOW_CONTROL, deadline);
                h->send_window_stream += delta;
                h->peer_initial_window = v;
            }
            if (id == 0x5) {
                if (v < 16384 || v > 16777215) return conn_error(h, EC_PROTOCOL_ERROR, deadline);
                h->peer_max_frame = v;
            }
            /* HEADER_TABLE_SIZE: we never index what we send;
             * MAX_CONCURRENT_STREAMS: one at a time; others ignored */
        }
        h->settings_frames++;
        return send_frame(h, FT_SETTINGS, FL_ACK, 0, NULL, 0, deadline);
    }
    case FT_PUSH_PROMISE:
        return conn_error(h, EC_PROTOCOL_ERROR, deadline);   /* push is off */
    case FT_PING:
        if (sid != 0) return conn_error(h, EC_PROTOCOL_ERROR, deadline);
        if (len != 8) return conn_error(h, EC_FRAME_SIZE, deadline);
        if (flags & FL_ACK) return H2_OK;
        h->pings++;
        return send_frame(h, FT_PING, FL_ACK, 0, p, 8, deadline);
    case FT_GOAWAY:
        if (sid != 0 || len < 8) return conn_error(h, EC_PROTOCOL_ERROR, deadline);
        h->goaway = true;
        h->goaway_last = get32(p) & 0x7fffffffu;
        if (h->sid && h->sid > h->goaway_last && !h->end_stream) return H2_ERR_GOAWAY;
        return H2_OK;
    case FT_WINDOW_UPDATE: {
        if (len != 4) return conn_error(h, EC_FRAME_SIZE, deadline);
        uint32_t inc = get32(p) & 0x7fffffffu;
        if (inc == 0) return conn_error(h, EC_PROTOCOL_ERROR, deadline);
        if (sid == 0) {
            if (h->send_window_conn + inc > WINDOW_MAX) return conn_error(h, EC_FLOW_CONTROL, deadline);
            h->send_window_conn += inc;
        } else if (sid == h->sid) {
            if (h->send_window_stream + inc > WINDOW_MAX) return conn_error(h, EC_FLOW_CONTROL, deadline);
            h->send_window_stream += inc;
        }
        return H2_OK;
    }
    default:
        return H2_OK;        /* unknown types are ignored */
    }
}

/* ---------------------------------------------------------------------
 * Requests
 * ------------------------------------------------------------------- */

int xftp_h2_req_begin(xftp_h2_t *h, uint64_t len, xftp_h2_data_cb cb, void *ctx, uint32_t timeout_ms)
{
    if (!h || !h->frame || h->req_open) return H2_ERR_ARG;
    if (h->broken) return H2_ERR_IO;
    if (h->goaway || h->next_stream > 0x7ffffffdu) return H2_ERR_GOAWAY;
    h->req_deadline = h->io.now_ms() + timeout_ms;
    h->last_progress = h->io.now_ms();

    h->sid = h->next_stream;
    h->next_stream += 2;
    h->status = 0;
    h->headers_done = false;
    h->end_stream = false;
    h->recv_unacked_stream = 0;
    h->send_window_stream = h->peer_initial_window;
    h->req_left = len;
    h->req_cb = cb;
    h->req_ctx = ctx;

    /* HEADERS: :method POST (static 3), :scheme https (7), :path / (4),
     * :authority as a literal without indexing (name: static 1) */
    uint8_t hb[8 + sizeof(h->authority)];
    size_t al = strlen(h->authority);
    size_t n = 0;
    hb[n++] = 0x83;
    hb[n++] = 0x87;
    hb[n++] = 0x84;
    hb[n++] = 0x01;
    hb[n++] = (uint8_t)al;          /* < 127: one byte, no Huffman */
    memcpy(hb + n, h->authority, al);
    n += al;
    int rc = send_frame(h, FT_HEADERS, FL_END_HEADERS | (len ? 0 : FL_END_STREAM), h->sid,
                        hb, n, h->req_deadline);
    if (rc) return rc;
    h->req_open = true;
    return H2_OK;
}

int xftp_h2_req_write(xftp_h2_t *h, const uint8_t *data, size_t len)
{
    if (!h || !h->req_open || (len && !data)) return H2_ERR_ARG;
    if ((uint64_t)len > h->req_left) return H2_ERR_ARG;
    int rc;
    size_t sent = 0;
    while (sent < len) {
        if (h->end_stream) return 1;     /* the server answered early */
        int64_t allow = (int64_t)(len - sent);
        if (allow > (int64_t)h->peer_max_frame) allow = h->peer_max_frame;
        if (allow > (int64_t)H2_MAX_FRAME) allow = H2_MAX_FRAME;
        if (allow > h->send_window_conn) allow = h->send_window_conn;
        if (allow > h->send_window_stream) allow = h->send_window_stream;
        if (allow <= 0) {
            /* wait for WINDOW_UPDATE (or an early response) */
            rc = process_frame(h, h->req_cb, h->req_ctx, h->req_deadline);
            if (rc) return rc;
            continue;
        }
        /* END_STREAM with the last byte of the whole body */
        bool last = sent + (size_t)allow == len && h->req_left == (uint64_t)len;
        rc = send_frame(h, FT_DATA, last ? FL_END_STREAM : 0, h->sid, data + sent, (size_t)allow,
                        h->req_deadline);
        if (rc) return rc;
        sent += (size_t)allow;
        h->send_window_conn -= allow;
        h->send_window_stream -= allow;
    }
    h->req_left -= len;
    return H2_OK;
}

int xftp_h2_req_end(xftp_h2_t *h)
{
    if (!h || !h->req_open) return H2_ERR_ARG;
    int rc = H2_OK;
    h->req_open = false;
    if (h->req_left && !h->end_stream) {
        /* body not complete and no answer yet: nothing more can follow */
        h->broken = true;
        return H2_ERR_ARG;
    }
    while (!h->end_stream) {
        rc = process_frame(h, h->req_cb, h->req_ctx, h->req_deadline);
        if (rc) return rc;
    }
    if (h->req_left) {
        /* answered before the whole body went: our half of the stream is
         * closed with RST_STREAM (NO_ERROR), RFC 9113 8.1 */
        uint8_t p[4] = { 0, 0, 0, 0 };
        rc = send_frame(h, FT_RST_STREAM, 0, h->sid, p, 4, h->req_deadline);
        if (rc) return rc;
    }
    h->sid = 0;
    return h->status == 200 ? H2_OK : H2_ERR_STATUS;
}

int xftp_h2_post(xftp_h2_t *h, const uint8_t *body, size_t len,
                 xftp_h2_data_cb cb, void *ctx, uint32_t timeout_ms)
{
    if (!h || !h->frame || (len && !body)) return H2_ERR_ARG;
    int rc = xftp_h2_req_begin(h, len, cb, ctx, timeout_ms);
    if (rc) return rc;
    if (len) {
        rc = xftp_h2_req_write(h, body, len);
        if (rc < 0) {
            h->req_open = false;
            return rc;
        }
    }
    return xftp_h2_req_end(h);
}
