/*
 * Host test for the XFTP client of the core (components/simplego_core/xftp):
 * HPACK (RFC 7541 Appendix C, Huffman, limits) and HTTP/2 against a
 * scripted peer (SETTINGS, PING, GOAWAY, RST_STREAM, CONTINUATION, padding,
 * flow control, timeouts, cancel).
 *
 * Every heap block of the XFTP code is counted (xftp_host_alloc): each case
 * must give back what it took.
 *
 * SPDX-License-Identifier: AGPL-3.0
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sodium.h"
#include "xftp_hpack.h"
#include "xftp_h2.h"

static int g_fail;
#define CHECK(cond, name) do { \
    if (cond) { printf("ok   %s\n", name); } \
    else { printf("FAIL %s (line %d)\n", name, __LINE__); g_fail++; } \
} while (0)

/* ---------------------------------------------------------------------
 * Counted heap of the XFTP code
 * ------------------------------------------------------------------- */
static long s_blocks;
static size_t s_bytes, s_peak;
typedef struct { size_t n; size_t pad; } mhdr_t;
void *xftp_host_alloc(size_t n)
{
    mhdr_t *h = calloc(1, sizeof(mhdr_t) + n);
    if (!h) return NULL;
    h->n = n;
    s_blocks++;
    s_bytes += n;
    if (s_bytes > s_peak) s_peak = s_bytes;
    return h + 1;
}
void xftp_host_free(void *p)
{
    if (!p) return;
    mhdr_t *h = (mhdr_t *)p - 1;
    s_blocks--;
    s_bytes -= h->n;
    free(h);
}

static size_t unhex(const char *hx, uint8_t *out, size_t cap)
{
    size_t n = 0;
    for (; hx[0] && hx[1] && n < cap; hx += 2) {
        unsigned v;
        sscanf(hx, "%2x", &v);
        out[n++] = (uint8_t)v;
    }
    return n;
}

/* =====================================================================
 * HPACK
 * =================================================================== */
typedef struct { char s[4096]; size_t n; } hdrs_t;
static int collect(const uint8_t *nm, size_t nl, const uint8_t *v, size_t vl, void *ctx)
{
    hdrs_t *h = ctx;
    h->n += (size_t)snprintf(h->s + h->n, sizeof(h->s) - h->n, "%.*s: %.*s\n", (int)nl, nm, (int)vl, v);
    return 0;
}

static int dec(hpack_dec_t *d, const char *hx, hdrs_t *out)
{
    static uint8_t in[4096], scratch[4096];
    size_t n = unhex(hx, in, sizeof(in));
    memset(out, 0, sizeof(*out));
    return hpack_decode_block(d, in, n, scratch, sizeof(scratch), collect, out);
}

static void test_hpack(void)
{
    /* C.1 integers */
    uint8_t b[8];
    size_t pos;
    uint32_t v;
    b[0] = 0x0a; pos = 0;
    CHECK(hpack_int_decode(b, 1, &pos, 5, &v) == 0 && v == 10 && pos == 1, "hpack C.1.1 10 in 5 bits");
    b[0] = 0x1f; b[1] = 0x9a; b[2] = 0x0a; pos = 0;
    CHECK(hpack_int_decode(b, 3, &pos, 5, &v) == 0 && v == 1337 && pos == 3, "hpack C.1.2 1337 in 5 bits");
    b[0] = 0x2a; pos = 0;
    CHECK(hpack_int_decode(b, 1, &pos, 8, &v) == 0 && v == 42, "hpack C.1.3 42 in 8 bits");
    memcpy(b, "\x1f\xff\xff\xff\xff\x0f", 6); pos = 0;
    CHECK(hpack_int_decode(b, 6, &pos, 5, &v) < 0, "hpack integer over 2^24 refused");
    b[0] = 0x1f; b[1] = 0x9a; pos = 0;
    CHECK(hpack_int_decode(b, 2, &pos, 5, &v) < 0, "hpack integer cut refused");

    /* Huffman */
    uint8_t in[64], out[64];
    size_t n = unhex("f1e3c2e5f23a6ba0ab90f4ff", in, sizeof(in));
    int l = hpack_huffman_decode(in, n, out, sizeof(out));
    CHECK(l == 15 && memcmp(out, "www.example.com", 15) == 0, "hpack Huffman www.example.com");
    n = unhex("f1e3c2e5f23a6ba0ab90f4ffff", in, sizeof(in));
    CHECK(hpack_huffman_decode(in, n, out, sizeof(out)) < 0, "hpack Huffman padding over 7 bits refused");
    in[0] = 0x18;      /* 'a' = 00011, padding 000 */
    CHECK(hpack_huffman_decode(in, 1, out, sizeof(out)) < 0, "hpack Huffman padding not ones refused");
    in[0] = 0x1f;      /* 'a', padding 111 */
    CHECK(hpack_huffman_decode(in, 1, out, sizeof(out)) == 1 && out[0] == 'a', "hpack Huffman padding ones");
    memset(in, 0xff, 4);   /* EOS (30 ones) */
    CHECK(hpack_huffman_decode(in, 4, out, sizeof(out)) < 0, "hpack Huffman EOS refused");
    n = unhex("f1e3c2e5f23a6ba0ab90f4ff", in, sizeof(in));
    CHECK(hpack_huffman_decode(in, n, out, 10) < 0, "hpack Huffman output over cap refused");

    hpack_dec_t d;
    hdrs_t h;
    /* C.2.1 literal with indexing */
    hpack_dec_init(&d, 4096);
    CHECK(dec(&d, "400a637573746f6d2d6b65790d637573746f6d2d686561646572", &h) == 0 &&
          strcmp(h.s, "custom-key: custom-header\n") == 0 && d.size == 55 && d.count == 1,
          "hpack C.2.1 literal with indexing");
    hpack_dec_free(&d);
    /* C.2.2 without indexing, C.2.3 never indexed, C.2.4 indexed */
    hpack_dec_init(&d, 4096);
    CHECK(dec(&d, "040c2f73616d706c652f70617468", &h) == 0 && strcmp(h.s, ":path: /sample/path\n") == 0 &&
          d.size == 0, "hpack C.2.2 literal without indexing");
    CHECK(dec(&d, "100870617373776f726406736563726574", &h) == 0 && strcmp(h.s, "password: secret\n") == 0 &&
          d.size == 0, "hpack C.2.3 never indexed");
    CHECK(dec(&d, "82", &h) == 0 && strcmp(h.s, ":method: GET\n") == 0, "hpack C.2.4 indexed");
    hpack_dec_free(&d);

    static const char *REQ[3] = {
        ":method: GET\n:scheme: http\n:path: /\n:authority: www.example.com\n",
        ":method: GET\n:scheme: http\n:path: /\n:authority: www.example.com\ncache-control: no-cache\n",
        ":method: GET\n:scheme: https\n:path: /index.html\n:authority: www.example.com\ncustom-key: custom-value\n",
    };
    static const size_t REQ_SIZE[3] = { 57, 110, 164 };
    static const char *C3[3] = {
        "828684410f7777772e6578616d706c652e636f6d",
        "828684be58086e6f2d6361636865",
        "828785bf400a637573746f6d2d6b65790c637573746f6d2d76616c7565",
    };
    static const char *C4[3] = {
        "828684418cf1e3c2e5f23a6ba0ab90f4ff",
        "828684be5886a8eb10649cbf",
        "828785bf408825a849e95ba97d7f8925a849e95bb8e8b4bf",
    };
    for (int pass = 0; pass < 2; pass++) {
        hpack_dec_init(&d, 4096);
        bool ok = true;
        for (int i = 0; i < 3; i++) {
            ok &= dec(&d, pass ? C4[i] : C3[i], &h) == 0 && strcmp(h.s, REQ[i]) == 0 && d.size == REQ_SIZE[i];
        }
        CHECK(ok, pass ? "hpack C.4 requests with Huffman" : "hpack C.3 requests without Huffman");
        hpack_dec_free(&d);
    }
    static const char *RESP[3] = {
        ":status: 302\ncache-control: private\ndate: Mon, 21 Oct 2013 20:13:21 GMT\nlocation: https://www.example.com\n",
        ":status: 307\ncache-control: private\ndate: Mon, 21 Oct 2013 20:13:21 GMT\nlocation: https://www.example.com\n",
        ":status: 200\ncache-control: private\ndate: Mon, 21 Oct 2013 20:13:22 GMT\nlocation: https://www.example.com\n"
        "content-encoding: gzip\nset-cookie: foo=ASDJKHQKBZXOQWEOPIUAXQWEOIU; max-age=3600; version=1\n",
    };
    static const size_t RESP_SIZE[3] = { 222, 222, 215 };
    static const char *C5[3] = {
        "4803333032580770726976617465611d4d6f6e2c203231204f637420323031332032303a31333a323120474d546e1768747470733a2f2f7777772e6578616d706c652e636f6d",
        "4803333037c1c0bf",
        "88c1611d4d6f6e2c203231204f637420323031332032303a31333a323220474d54c05a04677a69707738666f6f3d4153444a4b48514b425a584f5157454f50495541585157454f49553b206d61782d6167653d333630303b2076657273696f6e3d31",
    };
    static const char *C6[3] = {
        "488264025885aec3771a4b6196d07abe941054d444a8200595040b8166e082a62d1bff6e919d29ad171863c78f0b97c8e9ae82ae43d3",
        "4883640effc1c0bf",
        "88c16196d07abe941054d444a8200595040b8166e084a62d1bffc05a839bd9ab77ad94e7821dd7f2e6c7b335dfdfcd5b3960d5af27087f3672c1ab270fb5291f9587316065c003ed4ee5b1063d5007",
    };
    for (int pass = 0; pass < 2; pass++) {
        hpack_dec_init(&d, 256);
        bool ok = true;
        for (int i = 0; i < 3; i++) {
            ok &= dec(&d, pass ? C6[i] : C5[i], &h) == 0 && strcmp(h.s, RESP[i]) == 0 && d.size == RESP_SIZE[i];
        }
        CHECK(ok && d.count == 3, pass ? "hpack C.6 responses with Huffman, eviction" : "hpack C.5 responses, eviction");
        hpack_dec_free(&d);
    }

    hpack_dec_init(&d, 4096);
    CHECK(dec(&d, "80", &h) != 0, "hpack index 0 refused");
    CHECK(dec(&d, "be", &h) != 0, "hpack index past the tables refused");
    CHECK(dec(&d, "3fe11f82", &h) == 0 && d.max_size == 4096, "hpack size update to the maximum");
    CHECK(dec(&d, "3fe21f82", &h) != 0, "hpack size update over SETTINGS refused");
    CHECK(dec(&d, "8220", &h) != 0, "hpack size update after a field refused");
    CHECK(dec(&d, "400a637573746f6d2d6b6579", &h) != 0, "hpack literal without value refused");
    CHECK(dec(&d, "400a6375", &h) != 0, "hpack name cut refused");
    CHECK(dec(&d, "4085ffffffff", &h) != 0, "hpack Huffman name with EOS refused");
    hpack_dec_free(&d);
    /* an entry larger than the table empties it */
    hpack_dec_init(&d, 64);
    dec(&d, "400a637573746f6d2d6b65790d637573746f6d2d686561646572", &h);
    bool ok = d.count == 1;
    CHECK(dec(&d, "400a637573746f6d2d6b65791e2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d", &h) == 0 &&
          ok && d.count == 0 && d.size == 0, "hpack entry over the table size empties it");
    CHECK(dec(&d, "400a637573746f6d2d6b65790d637573746f6d2d686561646572", &h) == 0 &&
          dec(&d, "400a637573746f6d2d6b65790d637573746f6d2d68656164657a", &h) == 0 && d.count == 1 &&
          dec(&d, "be", &h) == 0 && strcmp(h.s, "custom-key: custom-headez\n") == 0, "hpack eviction keeps the newest");
    CHECK(dec(&d, "20be", &h) != 0, "hpack size update 0 empties the table");
    hpack_dec_free(&d);
}

/* =====================================================================
 * HTTP/2 against a scripted peer
 * =================================================================== */
typedef struct {
    uint8_t *in;  size_t in_len, in_pos, in_cap;
    uint8_t *out; size_t out_len, out_cap;
    size_t chunk;          /* bytes per read, 0: all */
    bool stall;            /* nothing left: wait (0) instead of closed */
    int cancel_after;      /* cancelled() true after this many calls, -1 never */
} mock_t;
static mock_t M;
static int64_t s_now;
static int m_read(void *io, uint8_t *b, size_t n)
{
    mock_t *m = io;
    if (m->in_pos >= m->in_len) {
        if (m->stall) { s_now += 100; return 0; }
        return -1;
    }
    size_t k = m->in_len - m->in_pos;
    if (k > n) k = n;
    if (m->chunk && k > m->chunk) k = m->chunk;
    memcpy(b, m->in + m->in_pos, k);
    m->in_pos += k;
    return (int)k;
}
static int m_write(void *io, const uint8_t *b, size_t n)
{
    mock_t *m = io;
    if (m->out_len + n > m->out_cap) return -1;
    memcpy(m->out + m->out_len, b, n);
    m->out_len += n;
    return (int)n;
}
static int64_t m_now(void) { s_now += 1; return s_now; }
static bool m_cancelled(void *ctx)
{
    mock_t *m = ctx;
    if (m->cancel_after < 0) return false;
    return m->cancel_after-- == 0;
}
static const xftp_h2_io_t MIO = { m_read, m_write, m_now, &M };

static void mock_reset(void)
{
    if (!M.in) {
        M.in_cap = 4u << 20;
        M.out_cap = 1u << 20;
        M.in = malloc(M.in_cap);
        M.out = malloc(M.out_cap);
    }
    M.in_len = M.in_pos = M.out_len = 0;
    M.chunk = 0;
    M.stall = false;
    M.cancel_after = -1;
}

static void fr(uint8_t type, uint8_t flags, uint32_t sid, const void *p, size_t n)
{
    uint8_t *o = M.in + M.in_len;
    o[0] = (uint8_t)(n >> 16); o[1] = (uint8_t)(n >> 8); o[2] = (uint8_t)n;
    o[3] = type; o[4] = flags;
    o[5] = (uint8_t)(sid >> 24); o[6] = (uint8_t)(sid >> 16); o[7] = (uint8_t)(sid >> 8); o[8] = (uint8_t)sid;
    if (n) memcpy(o + 9, p, n);
    M.in_len += 9 + n;
}
static void fr_settings(uint16_t id, uint32_t v)
{
    uint8_t p[6] = { (uint8_t)(id >> 8), (uint8_t)id, (uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v };
    fr(0x4, 0, 0, p, 6);
}
static void fr_u32(uint8_t type, uint32_t sid, uint32_t v)
{
    uint8_t p[4] = { (uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v };
    fr(type, 0, sid, p, 4);
}
static void fr_ok(uint32_t sid, const char *data)
{
    fr(0x1, 0x4, sid, "\x88", 1);
    fr(0x0, 0x1, sid, data, strlen(data));
}

/* the frames the client wrote, after the preface */
typedef struct { uint8_t type, flags; uint32_t sid; const uint8_t *p; size_t n; } wf_t;
static int out_frames(wf_t *f, int max)
{
    size_t pos = 24;
    int k = 0;
    while (pos + 9 <= M.out_len && k < max) {
        const uint8_t *o = M.out + pos;
        size_t n = ((size_t)o[0] << 16) | ((size_t)o[1] << 8) | o[2];
        f[k].type = o[3]; f[k].flags = o[4];
        f[k].sid = (((uint32_t)o[5] & 0x7f) << 24) | ((uint32_t)o[6] << 16) | ((uint32_t)o[7] << 8) | o[8];
        f[k].p = o + 9; f[k].n = n;
        k++;
        pos += 9 + n;
    }
    return k;
}
static int count_frames(uint8_t type, uint32_t sid, size_t *bytes)
{
    static wf_t f[4096];
    int k = out_frames(f, 4096), c = 0;
    if (bytes) *bytes = 0;
    for (int i = 0; i < k; i++)
        if (f[i].type == type && (sid == 0xffffffffu || f[i].sid == sid)) {
            c++;
            if (bytes) *bytes += f[i].n;
        }
    return c;
}

typedef struct { uint8_t buf[1 << 20]; size_t n; int refuse_at; } sinkbuf_t;
static sinkbuf_t SB;
static int sb_cb(const uint8_t *d, size_t n, void *ctx)
{
    sinkbuf_t *s = ctx;
    if (s->refuse_at >= 0 && s->n + n > (size_t)s->refuse_at) return 1;
    if (s->n + n <= sizeof(s->buf)) memcpy(s->buf + s->n, d, n);
    s->n += n;
    return 0;
}

static int run_post(xftp_h2_t *h, size_t body_len)
{
    static uint8_t body[70000];
    for (size_t i = 0; i < sizeof(body); i++) body[i] = (uint8_t)i;
    SB.n = 0;
    SB.refuse_at = -1;
    return xftp_h2_post(h, body, body_len, sb_cb, &SB, 60000);
}

static void test_h2(void)
{
    xftp_h2_t h;
    long blocks0 = s_blocks;

    /* a normal exchange */
    mock_reset();
    fr_settings(0x5, 32759);
    fr_settings(0x4, 1048575);
    fr(0x4, 0x1, 0, NULL, 0);
    fr(0x6, 0, 0, "pingpong", 8);
    fr(0x1, 0x4, 1, "\x88", 1);
    fr(0x0, 0x8, 1, "\x03hello\0\0\0", 9);
    fr(0x0, 0x1, 1, "world", 5);
    int rc = xftp_h2_open(&h, &MIO, "192.0.2.1", NULL, NULL);
    CHECK(rc == H2_OK && M.out_len >= 24 && memcmp(M.out, "PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n", 24) == 0,
          "h2 preface");
    rc = run_post(&h, 16384);
    wf_t f[64];
    int k = out_frames(f, 64);
    bool set_ok = k >= 2 && f[0].type == 0x4 && f[0].n == 12 && memcmp(f[0].p, "\x00\x02\x00\x00\x00\x00\x00\x04\x00\x10\x00\x00", 12) == 0;
    bool wu_ok = f[1].type == 0x8 && f[1].sid == 0 && memcmp(f[1].p, "\x00\x0f\x00\x01", 4) == 0;
    CHECK(set_ok && wu_ok, "h2 SETTINGS (no push, 1 MB window) and connection WINDOW_UPDATE");
    CHECK(f[2].type == 0x1 && f[2].sid == 1 && f[2].flags == 0x4 && f[2].n == 5 + 9 &&
          memcmp(f[2].p, "\x83\x87\x84\x01\x09" "192.0.2.1", 14) == 0, "h2 HEADERS POST https / authority");
    size_t db;
    int dn = count_frames(0x0, 1, &db);
    CHECK(rc == H2_OK && SB.n == 10 && memcmp(SB.buf, "helloworld", 10) == 0, "h2 response data, padding removed");
    CHECK(dn == 1 && db == 16384, "h2 request body in one DATA frame");
    size_t pb;
    CHECK(count_frames(0x6, 0, &pb) == 1 && h.pings == 1, "h2 PING answered");
    {
        int k2 = out_frames(f, 64);
        bool ack = false, pingack = false;
        for (int i = 0; i < k2; i++) {
            if (f[i].type == 0x4 && f[i].flags == 1 && f[i].n == 0) ack = true;
            if (f[i].type == 0x6 && f[i].flags == 1 && f[i].n == 8 && memcmp(f[i].p, "pingpong", 8) == 0) pingack = true;
        }
        CHECK(ack && pingack && h.peer_max_frame == 32759, "h2 SETTINGS ACK sent, PING ACK echoes the data");
    }
    /* the second request on the connection: CONTINUATION, Huffman,
     * dynamic table, trailers */
    fr(0x1, 0x0, 3, "\x88\x40\x0a" "custom-k", 11);
    fr(0x9, 0x0, 3, "ey\x0d" "custom-he", 12);
    fr(0x9, 0x4, 3, "ader", 4);
    fr(0x0, 0x0, 3, "abc", 3);
    fr(0x1, 0x5, 3, "\xbe", 1);   /* trailers: the indexed entry, END_STREAM */
    rc = run_post(&h, 0);
    CHECK(rc == H2_OK && SB.n == 3 && h.hpack.count == 1 && count_frames(0x1, 3, NULL) == 1,
          "h2 second stream: CONTINUATION, dynamic table, trailers");
    /* an informational response first */
    fr(0x1, 0x4, 5, "\x08\x03" "100", 5);
    fr_ok(5, "x");
    rc = run_post(&h, 10);
    CHECK(rc == H2_OK && SB.n == 1, "h2 1xx response skipped");
    /* unknown frame types and PRIORITY ignored */
    fr(0xfa, 0, 0, "zz", 2);
    fr(0x2, 0, 7, "\0\0\0\0\x10", 5);
    fr_ok(7, "y");
    CHECK(run_post(&h, 1) == H2_OK && SB.n == 1, "h2 unknown frame and PRIORITY ignored");
    xftp_h2_close(&h);
    CHECK(s_blocks == blocks0, "h2 close frees every block");

    struct { const char *name; int want; void (*script)(void); } C[] = { { 0 } };
    (void)C;

    /* errors, each on a fresh connection */
#define FRESH() do { mock_reset(); xftp_h2_open(&h, &MIO, "x", m_cancelled, &M); } while (0)
    FRESH();
    fr(0x3, 0, 1, "\0\0\0\x08", 4);
    CHECK(run_post(&h, 5) == H2_ERR_RESET && !h.broken, "h2 RST_STREAM: the request fails, the connection stays");
    fr_ok(3, "z");
    CHECK(run_post(&h, 5) == H2_OK, "h2 next request after RST_STREAM");
    xftp_h2_close(&h);

    FRESH();
    fr(0x7, 0, 0, "\0\0\0\0\0\0\0\0", 8);
    CHECK(run_post(&h, 5) == H2_ERR_GOAWAY, "h2 GOAWAY before our stream");
    CHECK(run_post(&h, 5) == H2_ERR_GOAWAY, "h2 no new request after GOAWAY");
    xftp_h2_close(&h);

    FRESH();
    fr(0x1, 0x5, 1, "\x8d", 1);    /* 404 */
    CHECK(run_post(&h, 5) == H2_ERR_STATUS, "h2 status 404 refused");
    xftp_h2_close(&h);

    FRESH();
    {
        static uint8_t big[16385];
        fr(0x0, 0, 1, big, sizeof(big));
    }
    rc = run_post(&h, 5);
    {
        int k2 = out_frames(f, 64);
        bool ga = k2 > 0 && f[k2 - 1].type == 0x7 && f[k2 - 1].n == 8 && f[k2 - 1].p[7] == 0x6;
        CHECK(rc == H2_ERR_PROTOCOL && ga && h.broken, "h2 frame over 16384 bytes: GOAWAY FRAME_SIZE_ERROR");
    }
    CHECK(run_post(&h, 5) == H2_ERR_IO, "h2 a broken connection takes no request");
    xftp_h2_close(&h);

    FRESH(); fr(0x5, 0x4, 1, "\0\0\0\x02\x88", 5);
    CHECK(run_post(&h, 5) == H2_ERR_PROTOCOL, "h2 PUSH_PROMISE refused");
    xftp_h2_close(&h);
    FRESH(); fr(0x0, 0x1, 1, "a", 1);
    CHECK(run_post(&h, 5) == H2_ERR_PROTOCOL, "h2 DATA before HEADERS refused");
    xftp_h2_close(&h);
    FRESH(); fr(0x9, 0x4, 1, "\x88", 1);
    CHECK(run_post(&h, 5) == H2_ERR_PROTOCOL, "h2 CONTINUATION without HEADERS refused");
    xftp_h2_close(&h);
    FRESH(); fr(0x1, 0x0, 1, "\x88", 1); fr(0x0, 0x1, 1, "a", 1);
    CHECK(run_post(&h, 5) == H2_ERR_PROTOCOL, "h2 a frame inside a header block refused");
    xftp_h2_close(&h);
    FRESH(); fr(0x1, 0x4, 3, "\x88", 1); fr_ok(1, "a");
    CHECK(run_post(&h, 5) == H2_OK, "h2 HEADERS of a stream never opened: decoded, ignored");
    xftp_h2_close(&h);
    FRESH(); fr(0x0, 0x1, 9, "a", 1);
    CHECK(run_post(&h, 5) == H2_ERR_PROTOCOL, "h2 DATA on a stream never opened refused");
    xftp_h2_close(&h);
    FRESH(); fr_u32(0x8, 0, 0);
    CHECK(run_post(&h, 5) == H2_ERR_PROTOCOL, "h2 WINDOW_UPDATE of 0 refused");
    xftp_h2_close(&h);
    FRESH(); fr_u32(0x8, 0, 0x7fffffff);
    CHECK(run_post(&h, 5) == H2_ERR_PROTOCOL, "h2 window over 2^31-1 refused");
    xftp_h2_close(&h);
    FRESH(); fr_settings(0x2, 2);
    CHECK(run_post(&h, 5) == H2_ERR_PROTOCOL, "h2 SETTINGS ENABLE_PUSH 2 refused");
    xftp_h2_close(&h);
    FRESH(); fr_settings(0x5, 100);
    CHECK(run_post(&h, 5) == H2_ERR_PROTOCOL, "h2 SETTINGS MAX_FRAME_SIZE under 16384 refused");
    xftp_h2_close(&h);
    FRESH(); fr(0x4, 0, 0, "\0\x02\0\0\0", 5);
    CHECK(run_post(&h, 5) == H2_ERR_PROTOCOL, "h2 SETTINGS length not 6n refused");
    xftp_h2_close(&h);
    FRESH(); fr(0x6, 0, 0, "short", 5);
    CHECK(run_post(&h, 5) == H2_ERR_PROTOCOL, "h2 PING not 8 bytes refused");
    xftp_h2_close(&h);
    FRESH(); fr(0x1, 0x4, 1, "\x41\x85\xff\xff\xff\xff\xff", 7);
    CHECK(run_post(&h, 5) == H2_ERR_PROTOCOL, "h2 HPACK error is a connection error");
    xftp_h2_close(&h);
    FRESH(); fr(0x1, 0x4, 1, "\x08\x02" "20", 4);
    CHECK(run_post(&h, 5) == H2_ERR_PROTOCOL, "h2 malformed :status refused");
    xftp_h2_close(&h);
    FRESH(); fr(0x1, 0x4, 1, "\x82", 1);
    CHECK(run_post(&h, 5) == H2_ERR_PROTOCOL, "h2 response without :status refused");
    xftp_h2_close(&h);
    FRESH(); fr(0x0, 0x8, 1, "\x05" "ab", 3);
    CHECK(run_post(&h, 5) == H2_ERR_PROTOCOL, "h2 padding longer than the frame refused");
    xftp_h2_close(&h);

    /* the stream below closes in the middle of a frame */
    FRESH(); fr(0x1, 0x4, 1, "\x88", 1); M.in_len -= 1;
    CHECK(run_post(&h, 5) == H2_ERR_IO, "h2 connection closed mid-frame");
    xftp_h2_close(&h);
    /* one byte per read */
    FRESH(); M.chunk = 1; fr_settings(0x4, 65535); fr_ok(1, "slowly");
    CHECK(run_post(&h, 5) == H2_OK && SB.n == 6, "h2 one byte per read");
    xftp_h2_close(&h);
    /* nothing arrives: idle timeout */
    FRESH(); M.stall = true; h.idle_ms = 1000;
    int64_t t0 = s_now;
    rc = run_post(&h, 5);
    CHECK(rc == H2_ERR_TIMEOUT && s_now - t0 >= 1000 && s_now - t0 < 2000, "h2 idle timeout");
    xftp_h2_close(&h);
    /* cancelled while waiting */
    FRESH(); M.stall = true; M.cancel_after = 3;
    CHECK(run_post(&h, 5) == H2_ERR_CANCELLED, "h2 cancel while waiting");
    xftp_h2_close(&h);
    /* cancelled while data flows: ends within one read, not at the end */
    FRESH();
    fr(0x1, 0x4, 1, "\x88", 1);
    {
        static uint8_t dd[16384];
        for (int i = 0; i < 40; i++) fr(0x0, i == 39 ? 0x1 : 0, 1, dd, sizeof(dd));
    }
    M.cancel_after = 10;
    rc = run_post(&h, 5);
    CHECK(rc == H2_ERR_CANCELLED && SB.n < 10u * 16384, "h2 cancel while data flows");
    xftp_h2_close(&h);
    /* the data callback refuses: RST_STREAM CANCEL */
    FRESH(); fr(0x1, 0x4, 1, "\x88", 1); fr(0x0, 0, 1, "0123456789", 10); fr(0x0, 0x1, 1, "x", 1);
    SB.n = 0; SB.refuse_at = 4;
    rc = xftp_h2_post(&h, (const uint8_t *)"q", 1, sb_cb, &SB, 60000);
    {
        int k2 = out_frames(f, 64);
        bool rst = k2 > 0 && f[k2 - 1].type == 0x3 && f[k2 - 1].sid == 1 && f[k2 - 1].p[3] == 0x8;
        CHECK(rc == H2_ERR_SINK && rst, "h2 sink refuses: RST_STREAM CANCEL");
    }
    xftp_h2_close(&h);

    /* send flow control: the peer's window is 1000 bytes */
    FRESH();
    fr_settings(0x4, 1000);
    fr_ok(1, "a");
    run_post(&h, 0);
    fr_u32(0x8, 3, 15384);
    fr_ok(3, "b");
    size_t before = M.out_len;
    rc = run_post(&h, 16384);
    {
        static wf_t g[64];
        int k2 = out_frames(g, 64);
        size_t first = 0, total = 0;
        for (int i = 0; i < k2; i++) {
            if (g[i].type != 0x0 || g[i].sid != 3) continue;
            if (!first) first = g[i].n;
            total += g[i].n;
        }
        CHECK(rc == H2_OK && first == 1000 && total == 16384 && M.out_len > before,
              "h2 send window: 1000 bytes, then the rest after WINDOW_UPDATE");
    }
    xftp_h2_close(&h);
    /* the connection window of the peer (65535) is shared by requests */
    FRESH();
    fr_ok(1, "a"); fr_ok(3, "b");
    fr_u32(0x8, 0, 100000);
    fr_ok(5, "c");
    run_post(&h, 30000);
    run_post(&h, 30000);
    rc = run_post(&h, 30000);
    {
        size_t b5;
        count_frames(0x0, 5, &b5);
        CHECK(rc == H2_OK && b5 == 30000, "h2 connection send window waits for WINDOW_UPDATE");
    }
    xftp_h2_close(&h);

    /* receive flow control: 1.5 MB of data, WINDOW_UPDATE at half the window */
    FRESH();
    fr(0x1, 0x4, 1, "\x88", 1);
    {
        static uint8_t d[16384];
        for (int i = 0; i < 96; i++) fr(0x0, i == 95 ? 0x1 : 0, 1, d, sizeof(d));
    }
    rc = run_post(&h, 1);
    {
        size_t wb;
        int conn = 0, strm = 0;
        int k2 = out_frames(f, 64);
        (void)wb;
        for (int i = 0; i < k2; i++) {
            if (f[i].type == 0x8 && f[i].sid == 0) conn++;
            if (f[i].type == 0x8 && f[i].sid == 1) strm++;
        }
        CHECK(rc == H2_OK && SB.n == 96u * 16384 && conn >= 3 && strm >= 2,
              "h2 receive window: WINDOW_UPDATE for the connection and the stream");
    }
    xftp_h2_close(&h);
    /* the peer ignores our window */
    FRESH();
    fr(0x1, 0x4, 1, "\x88", 1);
    {
        /* the stream window is 1 MB: send 1 MB + 1 frame on a stream
         * whose updates the peer ignores (we only count what we got) */
        static uint8_t d[16384];
        for (int i = 0; i < 66; i++) fr(0x0, 0, 1, d, sizeof(d));
    }
    h.recv_unacked_stream = 0;
    rc = run_post(&h, 1);
    CHECK(rc == H2_ERR_IO, "h2 long response: windows given back, no false flow error");
    xftp_h2_close(&h);

    CHECK(s_blocks == blocks0, "h2 every connection freed");
#undef FRESH
}

int main(void)
{
    if (sodium_init() < 0) return 2;
    test_hpack();
    test_h2();
    CHECK(s_blocks == 0, "every XFTP block freed");
    printf("%s\n", g_fail ? "FAIL" : "PASS");
    return g_fail ? 1 : 0;
}
