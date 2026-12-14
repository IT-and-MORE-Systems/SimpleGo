/*
 * Host test for the XFTP client of the core (components/simplego_core/xftp):
 * HPACK (RFC 7541 Appendix C, Huffman, limits), HTTP/2 against a scripted
 * peer (SETTINGS, PING, GOAWAY, RST_STREAM, CONTINUATION, padding, flow
 * control, timeouts, cancel), the XFTP blocks (hello, FGET, responses), the
 * file description parser and its limits, the chat events of a file, the
 * table of received files and the server policy.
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
#include "xftp_proto.h"
#include "xftp_descr.h"
#include "xftp_policy.h"
#include "xftp_rx.h"
#include "xftp_client.h"
#include "smp_chat.h"
#include "smp_tls.h"
#include <wolfssl/wolfcrypt/settings.h>
#include <wolfssl/wolfcrypt/ed448.h>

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

static const char *b64(const uint8_t *b, size_t n)
{
    static char ring[8][2048];
    static int k;
    char *o = ring[k++ & 7];
    sodium_bin2base64(o, 2048, b, n, sodium_base64_VARIANT_URLSAFE);
    return o;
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

/* =====================================================================
 * XFTP blocks
 * =================================================================== */
static size_t put_large(uint8_t *o, const void *p, size_t n)
{
    o[0] = (uint8_t)(n >> 8); o[1] = (uint8_t)n;
    memcpy(o + 2, p, n);
    return 2 + n;
}

/* the signed key the next server_hello carries (NULL: a dummy) */
static const uint8_t *s_skey;
static size_t s_skey_len;

static size_t server_hello(uint8_t *o, uint16_t vmin, uint16_t vmax, const uint8_t sess[32], int ncerts,
                           const uint8_t *ca, size_t ca_len, bool v4info)
{
    size_t n = 0;
    o[n++] = (uint8_t)(vmin >> 8); o[n++] = (uint8_t)vmin;
    o[n++] = (uint8_t)(vmax >> 8); o[n++] = (uint8_t)vmax;
    o[n++] = 32; memcpy(o + n, sess, 32); n += 32;
    o[n++] = (uint8_t)ncerts;
    if (ncerts >= 1) n += put_large(o + n, "leaf certificate", 16);
    if (ncerts >= 2) n += put_large(o + n, ca, ca_len);
    for (int i = 2; i < ncerts; i++) n += put_large(o + n, "extra", 5);
    if (s_skey) n += put_large(o + n, s_skey, s_skey_len);
    else n += put_large(o + n, "signed x25519 key", 17);
    o[n++] = 0;                    /* no web proof */
    if (v4info) {
        o[n++] = '1';
        n += put_large(o + n, "{\"info\":1}", 10);
    }
    memcpy(o + n, "trailing", 8);  /* later fields: ignored */
    n += 8;
    return n;
}

static size_t resp_block(uint8_t *blk, const uint8_t sess[32], const uint8_t *ent, size_t el,
                         const void *cmd, size_t cl)
{
    uint8_t t[600], m[700];
    size_t tl = 0;
    t[tl++] = 0;                       /* no auth */
    t[tl++] = 32; memcpy(t + tl, sess, 32); tl += 32;
    t[tl++] = 0;                       /* corrId */
    t[tl++] = (uint8_t)el; memcpy(t + tl, ent, el); tl += el;
    memcpy(t + tl, cmd, cl); tl += cl;
    size_t ml = 0;
    m[ml++] = 1;
    ml += put_large(m + ml, t, tl);
    xftp_pad(m, ml, blk);
    return XFTP_BLOCK_SIZE;
}

/* DER: tag, length (short or long form), content */
static size_t der(uint8_t *o, uint8_t tag, const uint8_t *c, size_t n)
{
    size_t k = 0;
    o[k++] = tag;
    if (n < 128) {
        o[k++] = (uint8_t)n;
    } else if (n < 256) {
        o[k++] = 0x81;
        o[k++] = (uint8_t)n;
    } else {
        o[k++] = 0x82;
        o[k++] = (uint8_t)(n >> 8);
        o[k++] = (uint8_t)n;
    }
    memmove(o + k, c, n);
    return k + n;
}

/* SignedExact of an X25519 SubjectPublicKeyInfo: alg 1 Ed25519, 2 Ed448;
 * the signature from sign (64 or 114 bytes) */
static size_t signed_key(uint8_t *o, const uint8_t x[32], int alg, const uint8_t *sig, size_t sig_len,
                         uint8_t *obj_out, size_t *obj_len)
{
    static const uint8_t spki_hdr[12] = { 0x30, 0x2a, 0x30, 0x05, 0x06, 0x03, 0x2b, 0x65, 0x6e, 0x03, 0x21, 0x00 };
    /* the object as the servers write it: SEQUENCE { X25519 SPKI } */
    uint8_t body[400], spki[44];
    memcpy(spki, spki_hdr, 12);
    memcpy(spki + 12, x, 32);
    size_t b = der(body, 0x30, spki, 44);
    if (obj_out) {
        memcpy(obj_out, body, b);
        *obj_len = b;
    }
    uint8_t oid[5] = { 0x06, 0x03, 0x2b, 0x65, (uint8_t)(alg == 2 ? 0x71 : 0x70) };
    b += der(body + b, 0x30, oid, 5);
    uint8_t bs[130];
    bs[0] = 0;
    memcpy(bs + 1, sig, sig_len);
    b += der(body + b, 0x03, bs, sig_len + 1);
    return der(o, 0x30, body, b);
}

/* a certificate's shape: SEQ { SEQ { [0] v3, serial, 4 x SEQ, SPKI }, alg, sig } */
static size_t cert_with_key(uint8_t *o, int alg, const uint8_t *key, size_t kl)
{
    uint8_t tbs[400], t[300];
    size_t n = 0;
    static const uint8_t ver[] = { 0xa0, 0x03, 0x02, 0x01, 0x02 };
    memcpy(tbs, ver, 5);
    n = 5;
    uint8_t one = 1;
    n += der(tbs + n, 0x02, &one, 1);
    for (int i = 0; i < 4; i++) n += der(tbs + n, 0x30, (const uint8_t *)"\x05\x00", 2);
    uint8_t oid[5] = { 0x06, 0x03, 0x2b, 0x65, (uint8_t)(alg == 2 ? 0x71 : alg == 1 ? 0x70 : 0x6e) };
    size_t sp = der(t, 0x30, oid, 5);
    uint8_t bs[60];
    bs[0] = 0;
    memcpy(bs + 1, key, kl);
    sp += der(t + sp, 0x03, bs, kl + 1);
    n += der(tbs + n, 0x30, t, sp);
    uint8_t whole[600];
    size_t w = der(whole, 0x30, tbs, n);
    w += der(whole + w, 0x30, oid, 5);
    uint8_t sig[65] = { 0 };
    w += der(whole + w, 0x03, sig, 65);
    return der(o, 0x30, whole, w);
}

/* Phone 18: the hello's X25519 key signed by the TLS leaf's key */
static void test_signed_key(void)
{
    static uint8_t msg[2000], sk_der[400];
    uint8_t sess[32], ca[300], hk[32], x[32], obj[46], sig[114];
    size_t obj_len = 0;
    randombytes_buf(sess, 32);
    randombytes_buf(ca, sizeof(ca));
    randombytes_buf(x, 32);
    crypto_hash_sha256(hk, ca, sizeof(ca));
    xftp_server_hello_t sh;
    uint16_t ver;
    uint8_t got[32];

    /* Ed25519 (the lab server and Flux: Ed448; Ed25519 as the protocol allows) */
    uint8_t pk[32], sk[64], pk2[32], sk2[64];
    crypto_sign_ed25519_keypair(pk, sk);
    crypto_sign_ed25519_keypair(pk2, sk2);
    signed_key(sk_der, x, 1, sig, 64, obj, &obj_len);       /* the object's bytes first */
    crypto_sign_ed25519_detached(sig, NULL, obj, obj_len, sk);
    s_skey_len = signed_key(sk_der, x, 1, sig, 64, NULL, NULL);
    s_skey = sk_der;
    size_t ln = server_hello(msg, 1, 4, sess, 2, ca, sizeof(ca), true);
    CHECK(xftp_parse_server_hello(msg, ln, &sh) == 0 && xftp_check_server_hello(msg, &sh, sess, hk, &ver) == 0 &&
          sh.key_len == s_skey_len && xftp_check_signed_key(msg, &sh, XFTP_LEAF_ED25519, pk, 32, got) == 0 &&
          memcmp(got, x, 32) == 0, "signed key: Ed25519 signature by the leaf key verifies, X25519 key read");
    CHECK(xftp_check_signed_key(msg, &sh, XFTP_LEAF_ED25519, pk2, 32, got) == XFTP_E_SIGNED_KEY,
          "signed key: another leaf key refused");
    CHECK(xftp_check_signed_key(msg, &sh, XFTP_LEAF_ED448, pk, 32, got) == XFTP_E_SIGNED_KEY,
          "signed key: Ed25519 signature with an Ed448 leaf refused");
    /* tampered: every byte of the field flipped in turn */
    bool all = true;
    for (size_t i = 0; i < sh.key_len; i++) {
        msg[sh.key_off + i] ^= 0x01;
        if (xftp_check_signed_key(msg, &sh, XFTP_LEAF_ED25519, pk, 32, got) == 0) all = false;
        msg[sh.key_off + i] ^= 0x01;
    }
    CHECK(all, "signed key: a hello tampered at any byte of the key field refused");
    /* the X25519 key replaced by another, signature kept (an attacker's key) */
    uint8_t x2[32];
    randombytes_buf(x2, 32);
    s_skey_len = signed_key(sk_der, x2, 1, sig, 64, NULL, NULL);
    ln = server_hello(msg, 1, 4, sess, 2, ca, sizeof(ca), true);
    CHECK(xftp_parse_server_hello(msg, ln, &sh) == 0 &&
          xftp_check_signed_key(msg, &sh, XFTP_LEAF_ED25519, pk, 32, got) == XFTP_E_SIGNED_KEY,
          "signed key: another X25519 key under the old signature refused");
    /* a bare SubjectPublicKeyInfo as the object, signed: not the servers'
     * form, refused */
    {
        static const uint8_t hdr[12] = { 0x30, 0x2a, 0x30, 0x05, 0x06, 0x03, 0x2b, 0x65, 0x6e, 0x03, 0x21, 0x00 };
        static const uint8_t ed[5] = { 0x06, 0x03, 0x2b, 0x65, 0x70 };
        uint8_t body[200], bs[65];
        memcpy(body, hdr, 12);
        memcpy(body + 12, x, 32);
        crypto_sign_ed25519_detached(bs + 1, NULL, body, 44, sk);
        bs[0] = 0;
        size_t b = 44;
        b += der(body + b, 0x30, ed, 5);
        b += der(body + b, 0x03, bs, 65);
        s_skey_len = der(sk_der, 0x30, body, b);
        ln = server_hello(msg, 1, 4, sess, 2, ca, sizeof(ca), true);
        CHECK(xftp_parse_server_hello(msg, ln, &sh) == 0 &&
              xftp_check_signed_key(msg, &sh, XFTP_LEAF_ED25519, pk, 32, got) == XFTP_E_SIGNED_KEY,
              "signed key: a bare key info as the object refused");
    }
    /* a key signed by the attacker's own key */
    signed_key(sk_der, x2, 1, sig, 64, obj, &obj_len);
    crypto_sign_ed25519_detached(sig, NULL, obj, obj_len, sk2);
    s_skey_len = signed_key(sk_der, x2, 1, sig, 64, NULL, NULL);
    ln = server_hello(msg, 1, 4, sess, 2, ca, sizeof(ca), true);
    CHECK(xftp_parse_server_hello(msg, ln, &sh) == 0 &&
          xftp_check_signed_key(msg, &sh, XFTP_LEAF_ED25519, pk, 32, got) == XFTP_E_SIGNED_KEY,
          "signed key: a key signed by another key than the leaf's refused");
    /* the dummy of the older tests: refused */
    s_skey = NULL;
    ln = server_hello(msg, 1, 4, sess, 2, ca, sizeof(ca), true);
    CHECK(xftp_parse_server_hello(msg, ln, &sh) == 0 &&
          xftp_check_signed_key(msg, &sh, XFTP_LEAF_ED25519, pk, 32, got) == XFTP_E_SIGNED_KEY,
          "signed key: a field that is no signed key refused");

    /* Ed448, as the preset and lab servers sign */
    ed448_key k448;
    uint8_t priv[57], pub[57];
    randombytes_buf(priv, sizeof(priv));
    word32 pl = sizeof(pub), sl = sizeof(sig);
    bool made = wc_ed448_init(&k448) == 0 && wc_ed448_import_private_only(priv, 57, &k448) == 0 &&
                wc_ed448_make_public(&k448, pub, pl) == 0 && wc_ed448_import_private_key(priv, 57, pub, 57, &k448) == 0;
    signed_key(sk_der, x, 2, sig, 114, obj, &obj_len);
    made = made && wc_ed448_sign_msg(obj, (word32)obj_len, sig, &sl, &k448, NULL, 0) == 0 && sl == 114;
    wc_ed448_free(&k448);
    s_skey_len = signed_key(sk_der, x, 2, sig, 114, NULL, NULL);
    s_skey = sk_der;
    ln = server_hello(msg, 1, 4, sess, 2, ca, sizeof(ca), true);
    CHECK(made && xftp_parse_server_hello(msg, ln, &sh) == 0 &&
          xftp_check_signed_key(msg, &sh, XFTP_LEAF_ED448, pub, 57, got) == 0 && memcmp(got, x, 32) == 0,
          "signed key: Ed448 signature by the leaf key verifies");
    msg[sh.key_off + sh.key_len - 3] ^= 0x40;
    CHECK(xftp_check_signed_key(msg, &sh, XFTP_LEAF_ED448, pub, 57, got) == XFTP_E_SIGNED_KEY,
          "signed key: tampered Ed448 signature refused");
    msg[sh.key_off + sh.key_len - 3] ^= 0x40;
    pub[3] ^= 1;
    CHECK(xftp_check_signed_key(msg, &sh, XFTP_LEAF_ED448, pub, 57, got) == XFTP_E_SIGNED_KEY,
          "signed key: another Ed448 leaf key refused");
    s_skey = NULL;
    s_skey_len = 0;

    /* the leaf's key from a certificate (smp_tls_cert_key) */
    static uint8_t cert[800];
    int alg = 0;
    uint8_t key[SMP_TLS_LEAF_KEY_MAX];
    size_t kl = 0;
    size_t cl = cert_with_key(cert, 2, pub, 57);
    CHECK(smp_tls_cert_key(cert, cl, &alg, key, &kl) == SMP_TLS_OK && alg == SMP_TLS_KEY_ED448 && kl == 57 &&
          memcmp(key, pub, 57) == 0, "leaf key: Ed448 from a certificate");
    cl = cert_with_key(cert, 1, pk, 32);
    CHECK(smp_tls_cert_key(cert, cl, &alg, key, &kl) == SMP_TLS_OK && alg == SMP_TLS_KEY_ED25519 && kl == 32 &&
          memcmp(key, pk, 32) == 0, "leaf key: Ed25519 from a certificate");
    cl = cert_with_key(cert, 0, pk, 32);
    CHECK(smp_tls_cert_key(cert, cl, &alg, key, &kl) != SMP_TLS_OK, "leaf key: an X25519 certificate key refused");
    cl = cert_with_key(cert, 1, pk, 32);
    bool cuts = true;
    for (size_t i = 0; i < cl; i++) {
        if (smp_tls_cert_key(cert, i, &alg, key, &kl) == SMP_TLS_OK) cuts = false;
    }
    CHECK(cuts, "leaf key: a certificate cut at every byte refused");
}

static void test_proto(void)
{
    static uint8_t blk[XFTP_BLOCK_SIZE];
    size_t ml;
    CHECK(xftp_pad((const uint8_t *)"abc", 3, blk) == 0 && blk[0] == 0 && blk[1] == 3 && blk[5] == '#' &&
          blk[XFTP_BLOCK_SIZE - 1] == '#' && xftp_unpad(blk, XFTP_BLOCK_SIZE, &ml) && ml == 3, "xftp pad and unpad");
    CHECK(xftp_pad(blk, XFTP_BLOCK_SIZE - 1, blk) != 0, "xftp pad over the block refused");
    blk[0] = 0x40; blk[1] = 0;
    CHECK(xftp_unpad(blk, XFTP_BLOCK_SIZE, &ml) == NULL, "xftp unpad length over the block refused");

    uint8_t kh[32], out[64];
    for (int i = 0; i < 32; i++) kh[i] = (uint8_t)(0xa0 + i);
    int n = xftp_client_hello(4, kh, out, sizeof(out));
    CHECK(n == 36 && out[0] == 0 && out[1] == 4 && out[2] == 32 && memcmp(out + 3, kh, 32) == 0 && out[35] == '0',
          "xftp client hello v4 (key hash, no proof)");
    n = xftp_client_hello(2, kh, out, sizeof(out));
    CHECK(n == 35 && out[1] == 2, "xftp client hello v2");
    CHECK(xftp_client_hello(5, kh, out, sizeof(out)) < 0 && xftp_client_hello(1, kh, out, sizeof(out)) < 0,
          "xftp client hello outside 2..4 refused");

    uint8_t sess[32], ca[300], hk[32];
    randombytes_buf(sess, 32);
    randombytes_buf(ca, sizeof(ca));
    crypto_hash_sha256(hk, ca, sizeof(ca));
    static uint8_t msg[2000];
    size_t ln = server_hello(msg, 1, 4, sess, 2, ca, sizeof(ca), true);
    xftp_server_hello_t sh;
    uint16_t ver = 0;
    CHECK(xftp_parse_server_hello(msg, ln, &sh) == 0 && sh.has_server_info && sh.ncerts == 2 &&
          xftp_check_server_hello(msg, &sh, sess, hk, &ver) == 0 && ver == 4,
          "xftp server hello v1-4 with server info and trailing bytes: version 4");
    ln = server_hello(msg, 1, 3, sess, 2, ca, sizeof(ca), false);
    CHECK(xftp_parse_server_hello(msg, ln, &sh) == 0 && xftp_check_server_hello(msg, &sh, sess, hk, &ver) == 0 &&
          ver == 3, "xftp server hello v1-3: version 3");
    ln = server_hello(msg, 1, 1, sess, 2, ca, sizeof(ca), false);
    CHECK(xftp_parse_server_hello(msg, ln, &sh) == 0 &&
          xftp_check_server_hello(msg, &sh, sess, hk, &ver) == XFTP_E_VERSION, "xftp server hello v1 only refused");
    ln = server_hello(msg, 5, 7, sess, 2, ca, sizeof(ca), false);
    CHECK(xftp_parse_server_hello(msg, ln, &sh) == 0 &&
          xftp_check_server_hello(msg, &sh, sess, hk, &ver) == XFTP_E_VERSION, "xftp server hello v5+ refused");
    ln = server_hello(msg, 1, 4, sess, 2, ca, sizeof(ca), true);
    hk[0] ^= 1;
    CHECK(xftp_parse_server_hello(msg, ln, &sh) == 0 &&
          xftp_check_server_hello(msg, &sh, sess, hk, &ver) == XFTP_E_IDENTITY, "xftp server hello other CA refused");
    hk[0] ^= 1;
    sess[5] ^= 1;
    CHECK(xftp_check_server_hello(msg, &sh, sess, hk, &ver) == XFTP_E_SESSION, "xftp server hello other session refused");
    sess[5] ^= 1;
    ln = server_hello(msg, 1, 4, sess, 1, ca, sizeof(ca), false);
    CHECK(xftp_parse_server_hello(msg, ln, &sh) == 0 &&
          xftp_check_server_hello(msg, &sh, sess, hk, &ver) == XFTP_E_IDENTITY, "xftp server hello leaf only refused");
    ln = server_hello(msg, 1, 4, sess, 3, ca, sizeof(ca), false);
    CHECK(xftp_parse_server_hello(msg, ln, &sh) == 0 &&
          xftp_check_server_hello(msg, &sh, sess, hk, &ver) == XFTP_E_IDENTITY, "xftp server hello three certificates refused");
    ln = server_hello(msg, 1, 4, sess, 2, ca, sizeof(ca), false) - 8;
    bool cut_ok = true;
    for (size_t i = 0; i < ln - 1; i++) {
        int r = xftp_parse_server_hello(msg, i, &sh);
        /* without the v4 flag the hello may end after the web proof */
        if (r == 0 && i < ln - 1) cut_ok = false;
    }
    CHECK(cut_ok, "xftp server hello cut at every byte refused");

    /* FGET: signature over everything after the authorization */
    uint8_t pk[32], sk[64], xpk[32] = { 9 };
    crypto_sign_ed25519_keypair(pk, sk);
    uint8_t rid[24];
    randombytes_buf(rid, sizeof(rid));
    CHECK(xftp_fget_block(sess, rid, sizeof(rid), sk, xpk, blk) == 0, "xftp FGET block");
    {
        const uint8_t *m = xftp_unpad(blk, XFTP_BLOCK_SIZE, &ml);
        size_t tl = ((size_t)m[1] << 8) | m[2];
        const uint8_t *t = m + 3;
        bool shape = m[0] == 1 && t[0] == 64 && tl == 1 + 64 + 1 + 32 + 1 + 1 + 24 + 5 + 1 + 44;
        const uint8_t *signed_part = t + 65;
        size_t sl = tl - 65;
        bool sig = crypto_sign_ed25519_verify_detached(t + 1, signed_part, sl, pk) == 0;
        bool fields = signed_part[0] == 32 && memcmp(signed_part + 1, sess, 32) == 0 && signed_part[33] == 0 &&
                      signed_part[34] == 24 && memcmp(signed_part + 35, rid, 24) == 0 &&
                      memcmp(signed_part + 59, "FGET ", 5) == 0 && signed_part[64] == 44 &&
                      memcmp(signed_part + 65, "\x30\x2a\x30\x05\x06\x03\x2b\x65\x6e\x03\x21\x00", 12) == 0 &&
                      memcmp(signed_part + 77, xpk, 32) == 0;
        CHECK(shape && sig && fields, "xftp FGET: session, corrId, id, X25519 key, Ed25519 signature");
    }
    CHECK(xftp_ping_block(sess, blk) == 0, "xftp PING block");

    /* responses */
    uint8_t cmd[200];
    size_t cl = 0;
    memcpy(cmd, "FILE ", 5); cl = 5;
    cmd[cl++] = 44;
    memcpy(cmd + cl, "\x30\x2a\x30\x05\x06\x03\x2b\x65\x6e\x03\x21\x00", 12); cl += 12;
    memset(cmd + cl, 0x55, 32); cl += 32;
    memset(cmd + cl, 0x77, 24); cl += 24;
    xftp_resp_t r;
    resp_block(blk, sess, rid, sizeof(rid), cmd, cl);
    CHECK(xftp_parse_response(blk, XFTP_BLOCK_SIZE, sess, &r) == 0 && r.type == XFTP_RESP_FILE &&
          r.srv_dh_pub[0] == 0x55 && r.nonce[23] == 0x77 && r.entity_len == 24, "xftp response FILE");
    sess[0] ^= 1;
    CHECK(xftp_parse_response(blk, XFTP_BLOCK_SIZE, sess, &r) == XFTP_E_SESSION, "xftp response of another session refused");
    sess[0] ^= 1;
    resp_block(blk, sess, rid, sizeof(rid), cmd, cl - 1);
    CHECK(xftp_parse_response(blk, XFTP_BLOCK_SIZE, sess, &r) == XFTP_E_MALFORMED, "xftp response FILE cut refused");
    cmd[6] = 0x31;
    resp_block(blk, sess, rid, sizeof(rid), cmd, cl);
    CHECK(xftp_parse_response(blk, XFTP_BLOCK_SIZE, sess, &r) == XFTP_E_MALFORMED, "xftp response FILE non-X25519 key refused");
    static const struct { const char *t; int e; } ERRS[] = {
        { "ERR AUTH", XFTP_E_SRV_AUTH }, { "ERR NO_FILE", XFTP_E_SRV_NO_FILE },
        { "ERR BLOCKED {\"reason\":\"spam\"}", XFTP_E_SRV_BLOCKED }, { "ERR SIZE", XFTP_E_SRV_SIZE },
        { "ERR TIMEOUT", XFTP_E_SRV_TIMEOUT }, { "ERR INTERNAL", XFTP_E_SRV_OTHER }, { "ERR CMD SYNTAX", XFTP_E_SRV_OTHER },
    };
    bool eok = true;
    for (size_t i = 0; i < sizeof(ERRS) / sizeof(ERRS[0]); i++) {
        resp_block(blk, sess, rid, sizeof(rid), ERRS[i].t, strlen(ERRS[i].t));
        eok &= xftp_parse_response(blk, XFTP_BLOCK_SIZE, sess, &r) == 0 && r.type == XFTP_RESP_ERR && r.err == ERRS[i].e;
    }
    CHECK(eok, "xftp response ERR AUTH, NO_FILE, BLOCKED, SIZE, TIMEOUT, others");
    resp_block(blk, sess, NULL, 0, "PONG", 4);
    CHECK(xftp_parse_response(blk, XFTP_BLOCK_SIZE, sess, &r) == 0 && r.type == XFTP_RESP_PONG, "xftp response PONG");
    resp_block(blk, sess, NULL, 0, "WHAT", 4);
    CHECK(xftp_parse_response(blk, XFTP_BLOCK_SIZE, sess, &r) == XFTP_E_MALFORMED, "xftp unknown response refused");
    blk[2] = 2;
    CHECK(xftp_parse_response(blk, XFTP_BLOCK_SIZE, sess, &r) == XFTP_E_MALFORMED, "xftp two transmissions refused");
    CHECK(xftp_parse_response(blk, 100, sess, &r) == XFTP_E_MALFORMED, "xftp response not one block refused");
}

/* =====================================================================
 * Descriptions
 * =================================================================== */
static uint8_t KH1[32], KH2[32], DIG[64], KEY[32], NONCE[24], CD[3][32], RID[40][24], SEED[32];

static const char *pkcs8(void)
{
    uint8_t p[48];
    memcpy(p, "\x30\x2e\x02\x01\x00\x30\x05\x06\x03\x2b\x65\x70\x04\x22\x04\x20", 16);
    memcpy(p + 16, SEED, 32);
    return b64(p, 48);
}

/* a description of nchunks 64 KB chunks: every chunk on server 1 (with
 * digest) and, if two, on server 2 (without) */
static size_t mk_descr(char *o, size_t cap, int nchunks, bool two)
{
    size_t n = 0;
    n += (size_t)snprintf(o + n, cap - n, "chunkSize: 64kb\ndigest: %s\nkey: %s\nnonce: %s\nparty: recipient\nreplicas:\n",
                          b64(DIG, 64), b64(KEY, 32), b64(NONCE, 24));
    n += (size_t)snprintf(o + n, cap - n, "- chunks:\n");
    for (int i = 0; i < nchunks; i++)
        n += (size_t)snprintf(o + n, cap - n, "  - %d:%s:%s:%s\n", i + 1, b64(RID[i], 24), pkcs8(), b64(CD[i % 3], 32));
    n += (size_t)snprintf(o + n, cap - n, "  server: xftp://%s@a.example,bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb.onion:443\n", b64(KH1, 32));
    if (two) {
        n += (size_t)snprintf(o + n, cap - n, "- chunks:\n");
        for (int i = 0; i < nchunks; i++)
            n += (size_t)snprintf(o + n, cap - n, "  - %d:%s:%s\n", i + 1, b64(RID[20 + i], 24), pkcs8());
        n += (size_t)snprintf(o + n, cap - n, "  server: xftp://%s@c.example:5443\n", b64(KH2, 32));
    }
    n += (size_t)snprintf(o + n, cap - n, "size: %dkb\n", 64 * nchunks);
    return n;
}

static int parse_str(const char *s)
{
    xftp_descr_t d;
    int r = xftp_descr_parse(s, strlen(s), &d);
    if (r == 0) xftp_descr_free(&d);
    return r;
}

/* replace the first "from" in t by "to" */
static void repl(char *t, const char *from, const char *to)
{
    char *p = strstr(t, from);
    if (!p) { printf("     (repl: '%s' not found)\n", from); return; }
    size_t fl = strlen(from), tl = strlen(to);
    memmove(p + tl, p + fl, strlen(p + fl) + 1);
    memcpy(p, to, tl);
}

static void test_descr(void)
{
    long blocks0 = s_blocks;
    randombytes_buf(KH1, 32); randombytes_buf(KH2, 32); randombytes_buf(DIG, 64);
    randombytes_buf(KEY, 32); randombytes_buf(NONCE, 24); randombytes_buf(CD, sizeof(CD));
    randombytes_buf(RID, sizeof(RID)); randombytes_buf(SEED, 32);
    static char t[1 << 21], u[1 << 21];
    size_t n = mk_descr(t, sizeof(t), 3, true);
    xftp_descr_t d;
    int r = xftp_descr_parse(t, n, &d);
    bool ok = r == 0 && d.nchunks == 3 && d.nservers == 2 && d.nreplicas == 6 && d.size == 192u << 10 &&
              d.chunk_size == 64u << 10 && memcmp(d.key, KEY, 32) == 0 && memcmp(d.nonce, NONCE, 24) == 0 &&
              memcmp(d.digest, DIG, 64) == 0;
    ok = ok && d.chunks[1].nreplicas == 2 && d.replicas[d.chunks[1].first].server == 0 &&
         d.replicas[d.chunks[1].first + 1].server == 1 && memcmp(d.chunks[1].digest, CD[1], 32) == 0 &&
         memcmp(d.replicas[d.chunks[1].first + 1].id, RID[21], 24) == 0 &&
         memcmp(d.replicas[0].key_seed, SEED, 32) == 0 && d.servers[1].port == 5443 && d.servers[0].port == 443;
    char host[300];
    ok = ok && xftp_server_host(&d.servers[0], false, host, sizeof(host)) == 0 && strcmp(host, "a.example") == 0;
    ok = ok && xftp_server_host(&d.servers[0], true, host, sizeof(host)) == 0 && strstr(host, ".onion");
    ok = ok && xftp_server_host(&d.servers[1], true, host, sizeof(host)) == 0 && strcmp(host, "c.example") == 0;
    CHECK(ok, "descr: 3 chunks on 2 servers, digests, keys, hosts");
    if (r == 0) xftp_descr_free(&d);

    /* the agent's own output: one server, last chunk smaller (as in the
     * lab: 1mb + 256kb + 256kb) */
    {
        char *p = u;
        p += sprintf(p, "chunkSize: 1mb\ndigest: %s\nkey: %s\nnonce: %s\nparty: recipient\nreplicas:\n- chunks:\n",
                     b64(DIG, 64), b64(KEY, 32), b64(NONCE, 24));
        p += sprintf(p, "  - 1:%s:%s:%s\n", b64(RID[0], 24), pkcs8(), b64(CD[0], 32));
        p += sprintf(p, "  - 2:%s:%s:%s:256kb\n", b64(RID[1], 24), pkcs8(), b64(CD[1], 32));
        p += sprintf(p, "  - 3:%s:%s:%s:256kb\n", b64(RID[2], 24), pkcs8(), b64(CD[2], 32));
        p += sprintf(p, "  server: xftp://%s@192.168.1.10:5443\nsize: 1536kb\n", b64(KH1, 32));
        r = xftp_descr_parse(u, strlen(u), &d);
        CHECK(r == 0 && d.chunks[0].size == 1u << 20 && d.chunks[2].size == 256u << 10, "descr: chunk sizes 1mb, 256kb");
        if (r == 0) xftp_descr_free(&d);
    }

    /* variants */
#define VAR(from, to, want, name) do { mk_descr(t, sizeof(t), 3, true); repl(t, from, to); \
        int rr = parse_str(t); CHECK(rr == (want), name); if (rr != (want)) printf("     got %d\n", rr); } while (0)
    VAR("party: recipient", "party: sender", XFTP_D_ERR_PARTY, "descr: sender description refused");
    VAR("size: 192kb", "size: 256kb", XFTP_D_ERR_CHUNKS, "descr: size not the chunks' sum refused");
    VAR("chunkSize: 64kb", "chunkSize: 100kb", XFTP_D_ERR_CHUNKS, "descr: chunk size not a server size refused");
    VAR("  - 2:", "  - 4:", XFTP_D_ERR_CHUNKS, "descr: chunks not sequential refused");
    VAR("party: recipient\n", "party: recipient\nredirect:\n  size: 1mb\n", XFTP_D_ERR_REDIRECT, "descr: redirect refused");
    VAR("party: recipient\n", "party: recipient\nredirect: null\n", 0, "descr: redirect null accepted");
    VAR("party: recipient", "party: &a recipient", XFTP_D_ERR_ALIAS, "descr: anchor refused");
    VAR("party: recipient", "party: *a", XFTP_D_ERR_ALIAS, "descr: alias refused");
    VAR("party: recipient", "party: !!str recipient", XFTP_D_ERR_SYNTAX, "descr: tag refused");
    VAR("party: recipient", "party: {a: b}", XFTP_D_ERR_SYNTAX, "descr: flow mapping refused");
    VAR("party: recipient", "party: |\n  recipient", XFTP_D_ERR_SYNTAX, "descr: block scalar refused");
    VAR("party: recipient", "party:\trecipient", XFTP_D_ERR_SYNTAX, "descr: tab refused");
    VAR("party: recipient", "party: 'recipient'", 0, "descr: single-quoted scalar");
    VAR("party: recipient", "party: \"recipient\"", 0, "descr: double-quoted scalar");
    VAR("party: recipient", "party: recipient # comment", XFTP_D_ERR_SYNTAX, "descr: comment after a value refused");
    VAR("party: recipient", "party: recipient\nparty: recipient", XFTP_D_ERR_FIELD, "descr: key twice refused");
    VAR("party: recipient\n", "", XFTP_D_ERR_FIELD, "descr: missing party refused");
    VAR("nonce: ", "nonce: AAAA", XFTP_D_ERR_FIELD, "descr: nonce of wrong length refused");
    VAR("party: recipient", "party: recipient\nfuture: 1", 0, "descr: unknown scalar ignored");
    VAR("party: recipient", "party: recipient\n" "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef: 1",
        0, "descr: run of 64 hex digits accepted (upstream hasLongNumber)");
    VAR("party: recipient", "party: recipient\n" "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef0: 1",
        XFTP_D_ERR_LIMIT, "descr: run of 65 hex digits refused");
    VAR("xftp://", "smp://", XFTP_D_ERR_SERVER, "descr: not an XFTP server refused");
    VAR("c.example:5443", "c.example:0", XFTP_D_ERR_SERVER, "descr: port 0 refused");
    VAR("c.example:5443", "c.example:70000", XFTP_D_ERR_SERVER, "descr: port over 65535 refused");
    VAR("c.example:5443", "[::1]:5443", XFTP_D_ERR_SERVER, "descr: IPv6 literal refused");
    VAR("c.example:5443", "c.example/p", XFTP_D_ERR_SERVER, "descr: path refused");
    VAR("  server: xftp", "  server: xftp://x@y\n  server: xftp", XFTP_D_ERR_SERVER, "descr: bad key hash refused");
    VAR("  - 1:", "  - 0:", XFTP_D_ERR_FIELD, "descr: chunk number 0 refused");
    VAR("  - 1:", "  - 1b:", XFTP_D_ERR_FIELD, "descr: chunk number with unit refused");
    VAR("MC4CAQAwBQYDK2VwBCIEI", "MC4CAQAwBQYDK2VuBCIEI", XFTP_D_ERR_FIELD, "descr: non-Ed25519 replica key refused");
    VAR("replicas:\n", "replicas: []\n", XFTP_D_ERR_SYNTAX, "descr: replicas flow refused");
    VAR("- chunks:\n", "-  chunks:\n", XFTP_D_ERR_SYNTAX, "descr: odd indentation refused");

    /* a conflicting digest on the second replica */
    mk_descr(t, sizeof(t), 3, true);
    {
        char line[400];
        snprintf(line, sizeof(line), "  - 1:%s:%s\n", b64(RID[20], 24), pkcs8());
        char nl[500];
        snprintf(nl, sizeof(nl), "  - 1:%s:%s:%s\n", b64(RID[20], 24), pkcs8(), b64(CD[2], 32));
        repl(t, line, nl);
        CHECK(parse_str(t) == XFTP_D_ERR_CHUNKS, "descr: replicas with different digests refused");
    }

    /* 16 replicas per chunk, then 17 */
    for (int reps = 16; reps <= 17; reps++) {
        char *p = u;
        p += sprintf(p, "chunkSize: 64kb\ndigest: %s\nkey: %s\nnonce: %s\nparty: recipient\nreplicas:\n",
                     b64(DIG, 64), b64(KEY, 32), b64(NONCE, 24));
        for (int i = 0; i < reps; i++) {
            p += sprintf(p, "- chunks:\n  - 1:%s:%s%s%s\n  server: xftp://%s@s%d.example\n", b64(RID[i], 24), pkcs8(),
                         i == 0 ? ":" : "", i == 0 ? b64(CD[0], 32) : "", b64(KH1, 32), i);
        }
        p += sprintf(p, "size: 64kb\n");
        r = parse_str(u);
        if (reps == 16) CHECK(r == 0, "descr: 16 replicas of a chunk");
        else CHECK(r == XFTP_D_ERR_LIMIT, "descr: 17 replicas of a chunk refused");
    }
    /* 65 servers */
    {
        char *p = u;
        p += sprintf(p, "chunkSize: 64kb\ndigest: %s\nkey: %s\nnonce: %s\nparty: recipient\nreplicas:\n",
                     b64(DIG, 64), b64(KEY, 32), b64(NONCE, 24));
        for (int i = 0; i < 65; i++)
            p += sprintf(p, "- chunks:\n  - %d:%s:%s:%s\n  server: xftp://%s@s%d.example\n", i + 1, b64(RID[i % 40], 24),
                         pkcs8(), b64(CD[0], 32), b64(KH1, 32), i);
        p += sprintf(p, "size: %dkb\n", 65 * 64);
        CHECK(parse_str(u) == XFTP_D_ERR_LIMIT, "descr: 65 servers refused");
    }
    /* 1281 chunks */
    {
        char *p = u;
        p += sprintf(p, "chunkSize: 64kb\ndigest: %s\nkey: %s\nnonce: %s\nparty: recipient\nreplicas:\n- chunks:\n",
                     b64(DIG, 64), b64(KEY, 32), b64(NONCE, 24));
        for (int i = 0; i < 1281; i++)
            p += sprintf(p, "  - %d:%s:%s:%s\n", i + 1, b64(RID[i % 40], 24), pkcs8(), b64(CD[0], 32));
        p += sprintf(p, "  server: xftp://%s@s.example\nsize: %dkb\n", b64(KH1, 32), 1281 * 64);
        CHECK(parse_str(u) == XFTP_D_ERR_FIELD || parse_str(u) == XFTP_D_ERR_LIMIT, "descr: 1281 chunks refused");
    }
    /* over 1 MB */
    {
        memset(u, ' ', (1u << 20) + 1);
        memcpy(u, "a: b\n", 5);
        u[(1u << 20) + 1] = 0;
        xftp_descr_t dd;
        CHECK(xftp_descr_parse(u, (1u << 20) + 1, &dd) == XFTP_D_ERR_LIMIT, "descr: over 1 MB refused");
    }
    /* cut at every byte: never accepted short of the end (except at a
     * line end after the last field), never a crash */
    n = mk_descr(t, sizeof(t), 2, true);
    int accepted = 0;
    for (size_t i = 0; i < n; i++) {
        xftp_descr_t dd;
        if (xftp_descr_parse(t, i, &dd) == 0) { accepted++; xftp_descr_free(&dd); }
    }
    CHECK(accepted <= 1, "descr: cut at every byte refused");
    /* random byte changes: no crash, no leak */
    for (int it = 0; it < 3000; it++) {
        n = mk_descr(t, sizeof(t), 2, it & 1);
        uint32_t k = 1 + randombytes_uniform(4);
        for (uint32_t j = 0; j < k; j++) t[randombytes_uniform((uint32_t)n)] = (char)randombytes_uniform(256);
        xftp_descr_t dd;
        if (xftp_descr_parse(t, n, &dd) == 0) xftp_descr_free(&dd);
    }
    CHECK(s_blocks == blocks0, "descr: 3000 mutated descriptions, every block freed");

    uint64_t v;
    CHECK(xftp_size_parse("64kb", 4, ~0ull, &v) && v == 65536 && xftp_size_parse("3500", 4, ~0ull, &v) && v == 3500 &&
          !xftp_size_parse("4mb", 3, 1u << 20, &v) && !xftp_size_parse("1tb", 3, ~0ull, &v) &&
          !xftp_size_parse("kb", 2, ~0ull, &v) && !xftp_size_parse("9999999999999", 13, ~0ull, &v),
          "descr: sizes");
#undef VAR
}

/* =====================================================================
 * Chat events and received files
 * =================================================================== */
#define MAXEV 8
static chat_event_t s_ev[MAXEV];
static char s_evbuf[MAXEV][6][1 << 16];
static int s_nev;
static void on_ev(const chat_event_t *ev, void *ctx)
{
    (void)ctx;
    if (s_nev >= MAXEV) return;
    chat_event_t *e = &s_ev[s_nev];
    *e = *ev;
    /* keep the strings past the callback */
    const char *src[6] = { ev->msg_id, ev->ref_id, ev->descr_text, ev->image, ev->content_type, ev->name };
    for (int i = 0; i < 6; i++) {
        if (!src[i]) continue;
        snprintf(s_evbuf[s_nev][i], sizeof(s_evbuf[s_nev][i]), "%s", src[i]);
    }
    e->msg_id = ev->msg_id ? s_evbuf[s_nev][0] : NULL;
    e->ref_id = ev->ref_id ? s_evbuf[s_nev][1] : NULL;
    e->descr_text = ev->descr_text ? s_evbuf[s_nev][2] : NULL;
    e->image = ev->image ? s_evbuf[s_nev][3] : NULL;
    e->content_type = ev->content_type ? s_evbuf[s_nev][4] : NULL;
    e->name = ev->name ? s_evbuf[s_nev][5] : NULL;
    e->text = "";
    e->event = "";
    s_nev++;
}
static int decode(const char *json)
{
    s_nev = 0;
    return smp_chat_decode((const uint8_t *)json, strlen(json), on_ev, NULL);
}

/* JSON string of t (escapes newlines) */
static void jesc(char *o, const char *t)
{
    for (; *t; t++) {
        if (*t == '\n') { *o++ = '\\'; *o++ = 'n'; }
        else if (*t == '"') { *o++ = '\\'; *o++ = '"'; }
        else *o++ = *t;
    }
    *o = 0;
}

static chat_event_t ev_file(const char *id, const char *type, const char *image)
{
    chat_event_t e;
    memset(&e, 0, sizeof(e));
    e.type = CHAT_EV_FILE;
    e.event = "x.msg.new";
    e.msg_id = id;
    e.text = "";
    e.name = "photo.jpg";
    e.size = 1000;
    e.content_type = type;
    e.image = image;
    e.duration = -1;
    e.has_descr = true;
    e.descr_text = "";
    e.descr_part_no = 0;
    e.descr_complete = false;
    return e;
}
static chat_event_t ev_part(const char *ref, const char *text, int no, bool complete)
{
    chat_event_t e;
    memset(&e, 0, sizeof(e));
    e.type = CHAT_EV_FILE_DESCR;
    e.event = "x.msg.file.descr";
    e.ref_id = ref;
    e.text = "";
    e.name = "";
    e.descr_text = text;
    e.descr_part_no = no;
    e.descr_complete = complete;
    return e;
}

static void test_chat_rx(void)
{
    long blocks0 = s_blocks;
    static char t[1 << 16], j[1 << 18], esc[1 << 17];
    size_t n = mk_descr(t, sizeof(t), 2, false);
    (void)n;
    /* the bodies as simplex-chat 7.1.5 sends them */
    uint8_t img[50];
    for (int i = 0; i < 50; i++) img[i] = (uint8_t)(0xd8 + i);
    char uri[200];
    {
        char b[100];
        sodium_bin2base64(b, sizeof(b), img, sizeof(img), sodium_base64_VARIANT_ORIGINAL);
        snprintf(uri, sizeof(uri), "data:image/jpg;base64,%s", b);
    }
    snprintf(j, sizeof(j),
             "{\"v\":\"1-14\",\"msgId\":\"bXNnMDAwMDAwMDAx\",\"event\":\"x.msg.new\",\"params\":{\"content\":"
             "{\"type\":\"image\",\"text\":\"\",\"image\":\"%s\"},\"file\":{\"fileName\":\"IMG_1.jpg\","
             "\"fileSize\":%u,\"fileDigest\":null,\"fileDescr\":{\"fileDescrText\":\"\",\"fileDescrPartNo\":0,"
             "\"fileDescrComplete\":false}}}}", uri, 120000u);
    int rc = decode(j);
    CHECK(rc >= 0 && s_nev == 1 && s_ev[0].type == CHAT_EV_FILE && s_ev[0].has_descr &&
          strcmp(s_ev[0].content_type, "image") == 0 && s_ev[0].image && strcmp(s_ev[0].image, uri) == 0 &&
          s_ev[0].descr_part_no == 0 && !s_ev[0].descr_complete && s_ev[0].size == 120000,
          "chat: x.msg.new image with fileDescr part 0 and preview");
    int h = xftp_rx_on_chat_event(3, &s_ev[0]);
    sg_xftp_rx_info_t info;
    size_t pl = 0;
    const uint8_t *pv = sg_xftp_rx_preview(h, &pl);
    CHECK(h >= 0 && sg_xftp_rx_info(h, &info) == 0 && info.state == SG_XFTP_RX_WAITING && info.kind == SG_XFTP_KIND_IMAGE &&
          info.has_preview && !info.preview_png && pv && pl == 50 && memcmp(pv, img, 50) == 0 && info.size == 120000 &&
          strcmp(info.name, "IMG_1.jpg") == 0 && sg_xftp_rx_find(3, "bXNnMDAwMDAwMDAx") == h &&
          sg_xftp_rx_find(4, "bXNnMDAwMDAwMDAx") < 0, "rx: picture offered with its preview");
    CHECK(xftp_rx_on_chat_event(3, &s_ev[0]) < 0, "rx: a repeated offer ignored");

    /* the description in three parts */
    size_t tl = strlen(t), a = tl / 3, b = 2 * tl / 3;
    char part[3][1 << 15];
    memcpy(part[0], t, a); part[0][a] = 0;
    memcpy(part[1], t + a, b - a); part[1][b - a] = 0;
    strcpy(part[2], t + b);
    bool ok = true;
    for (int i = 0; i < 3; i++) {
        jesc(esc, part[i]);
        snprintf(j, sizeof(j),
                 "{\"v\":\"1-14\",\"event\":\"x.msg.file.descr\",\"params\":{\"msgId\":\"bXNnMDAwMDAwMDAx\","
                 "\"fileDescr\":{\"fileDescrText\":\"%s\",\"fileDescrPartNo\":%d,\"fileDescrComplete\":%s}}}",
                 esc, i + 1, i == 2 ? "true" : "false");
        ok &= decode(j) >= 0 && s_nev == 1 && s_ev[0].type == CHAT_EV_FILE_DESCR &&
              strcmp(s_ev[0].ref_id, "bXNnMDAwMDAwMDAx") == 0 && s_ev[0].descr_part_no == i + 1 &&
              s_ev[0].descr_complete == (i == 2) && strcmp(s_ev[0].descr_text, part[i]) == 0;
        ok &= xftp_rx_on_chat_event(3, &s_ev[0]) == h;
        ok &= smp_chat_wants_receipt(s_ev[0].type) == false;
    }
    const xftp_descr_t *dd = xftp_rx_descr(h);
    CHECK(ok && sg_xftp_rx_info(h, &info) == 0 && info.state == SG_XFTP_RX_READY && dd && dd->nchunks == 2,
          "chat + rx: x.msg.file.descr parts 1..3 assembled and parsed");
    /* the sender cancels */
    snprintf(j, sizeof(j), "{\"v\":\"1-14\",\"event\":\"x.file.cancel\",\"params\":{\"msgId\":\"bXNnMDAwMDAwMDAx\"}}");
    CHECK(decode(j) >= 0 && s_nev == 1 && s_ev[0].type == CHAT_EV_FILE_CANCEL && strcmp(s_ev[0].ref_id, "bXNnMDAwMDAwMDAx") == 0,
          "chat: x.file.cancel");
    xftp_rx_on_chat_event(3, &s_ev[0]);
    CHECK(sg_xftp_rx_info(h, &info) == 0 && info.state == SG_XFTP_RX_CANCELLED && xftp_rx_descr(h) == NULL,
          "rx: cancelled by the sender, description wiped");
    sg_xftp_rx_forget(h);
    CHECK(sg_xftp_rx_info(h, &info) != 0, "rx: forgotten");

    /* part rules */
    chat_event_t e = ev_file("aWQx", "file", NULL);
    h = xftp_rx_on_chat_event(1, &e);
    chat_event_t p = ev_part("aWQx", "x", 2, false);
    xftp_rx_on_chat_event(1, &p);
    CHECK(sg_xftp_rx_info(h, &info) == 0 && info.state == SG_XFTP_RX_FAILED && info.error == SG_XFTP_ERR_DESCR,
          "rx: a part out of order fails the file");
    e = ev_file("aWQy", "file", NULL);
    h = xftp_rx_on_chat_event(1, &e);
    p = ev_part("aWQy", t, 1, true);
    xftp_rx_on_chat_event(1, &p);
    p = ev_part("aWQy", "more", 2, false);
    xftp_rx_on_chat_event(1, &p);
    CHECK(sg_xftp_rx_info(h, &info) == 0 && info.state == SG_XFTP_RX_READY, "rx: a part after the complete one ignored");
    e = ev_file("aWQz", "file", NULL);
    h = xftp_rx_on_chat_event(1, &e);
    for (int i = 1; i <= 1024; i++) {
        p = ev_part("aWQz", "", i, false);
        xftp_rx_on_chat_event(1, &p);
    }
    bool still = sg_xftp_rx_info(h, &info) == 0 && info.state == SG_XFTP_RX_WAITING;
    p = ev_part("aWQz", "", 1025, false);
    xftp_rx_on_chat_event(1, &p);
    CHECK(still && sg_xftp_rx_info(h, &info) == 0 && info.state == SG_XFTP_RX_FAILED, "rx: part 1025 refused");
    e = ev_file("aWQ0", "file", NULL);
    h = xftp_rx_on_chat_event(1, &e);
    {
        static char big[600001];
        memset(big, 'a', 600000);
        p = ev_part("aWQ0", big, 1, false);
        xftp_rx_on_chat_event(1, &p);
        bool w = sg_xftp_rx_info(h, &info) == 0 && info.state == SG_XFTP_RX_WAITING;
        p = ev_part("aWQ0", big, 2, false);
        xftp_rx_on_chat_event(1, &p);
        CHECK(w && sg_xftp_rx_info(h, &info) == 0 && info.state == SG_XFTP_RX_FAILED, "rx: over 1 M characters refused");
    }
    e = ev_file("aWQ1", "file", NULL);
    h = xftp_rx_on_chat_event(1, &e);
    p = ev_part("aWQ1", "redirect:\n  size: 1mb\n", 1, true);
    xftp_rx_on_chat_event(1, &p);
    CHECK(sg_xftp_rx_info(h, &info) == 0 && info.state == SG_XFTP_RX_FAILED, "rx: an invalid description fails the file");
    e = ev_file("bad id!", "file", NULL);
    CHECK(xftp_rx_on_chat_event(1, &e) < 0, "rx: a malformed message id refused");
    e = ev_file("aWQ2", "file", NULL);
    e.has_descr = false;
    CHECK(xftp_rx_on_chat_event(1, &e) < 0, "rx: a file without description (SMP file) ignored");
    e = ev_file("aWQ3", "image", "data:image/gif;base64,R0lG");
    h = xftp_rx_on_chat_event(1, &e);
    CHECK(h >= 0 && sg_xftp_rx_info(h, &info) == 0 && !info.has_preview, "rx: preview other than jpg or png not kept");
    e = ev_file("aWQ4", "image", "data:image/png;base64,iVBORw0KGgo=");
    e.name = "../../etc/\x01name";
    h = xftp_rx_on_chat_event(1, &e);
    CHECK(h >= 0 && sg_xftp_rx_info(h, &info) == 0 && info.has_preview && info.preview_png &&
          strcmp(info.name, ".._.._etc__name") == 0, "rx: png preview, name cleaned");
    /* the table holds 16: the oldest goes */
    int first = sg_xftp_rx_find(1, "aWQx");
    for (int i = 0; i < 16; i++) {
        char id[16];
        snprintf(id, sizeof(id), "ZmlsZ%02d", i);
        e = ev_file(id, "file", NULL);
        xftp_rx_on_chat_event(2, &e);
    }
    CHECK(first >= 0 && sg_xftp_rx_find(1, "aWQx") < 0 && sg_xftp_rx_find(2, "ZmlsZ15") >= 0, "rx: 17th file evicts the oldest");
    xftp_rx_clear();
    /* after a lock: a kept description and preview back into the table */
    h = sg_xftp_rx_restore(3, "bXNnMDAwMDAwMDAx", SG_XFTP_KIND_IMAGE, 120000, -1, "IMG_1.jpg", t, strlen(t), img,
                           sizeof(img));
    dd = xftp_rx_descr(h);
    pv = sg_xftp_rx_preview(h, &pl);
    CHECK(h >= 0 && sg_xftp_rx_info(h, &info) == 0 && info.state == SG_XFTP_RX_READY && dd && dd->nchunks == 2 &&
              info.has_preview && pv && pl == 50 && memcmp(pv, img, 50) == 0 && info.size == 120000 &&
              strcmp(info.name, "IMG_1.jpg") == 0 && sg_xftp_rx_find(3, "bXNnMDAwMDAwMDAx") == h,
          "rx: restored after a lock, ready to load");
    CHECK(sg_xftp_rx_restore(3, "bXNnMDAwMDAwMDAx", SG_XFTP_KIND_IMAGE, 1, -1, "x", t, strlen(t), NULL, 0) == h,
          "rx: restored twice, kept once");
    int hb = sg_xftp_rx_restore(3, "YmFk", SG_XFTP_KIND_FILE, 1, -1, "x", "not a description", 17, NULL, 0);
    CHECK(hb >= 0 && sg_xftp_rx_info(hb, &info) == 0 && info.state == SG_XFTP_RX_FAILED &&
              info.error == SG_XFTP_ERR_DESCR && sg_xftp_rx_restore(3, "a b", SG_XFTP_KIND_FILE, 1, -1, "x", t,
                                                                      strlen(t), NULL, 0) < 0,
          "rx: a bad kept description fails, a bad id is refused");
    xftp_rx_clear();
    CHECK(s_blocks == blocks0, "rx: every block freed");
}

/* =====================================================================
 * Server policy
 * =================================================================== */
static uint8_t s_store[8192];
static size_t s_store_len;
static int s_saves;
static bool st_load(uint8_t *b, size_t cap, size_t *len)
{
    if (s_store_len > cap) return false;
    memcpy(b, s_store, s_store_len);
    *len = s_store_len;
    return true;
}
static bool st_save(const uint8_t *b, size_t len)
{
    memcpy(s_store, b, len);
    s_store_len = len;
    s_saves++;
    return true;
}
static const xftp_policy_store_t STORE = { st_load, st_save };

static void test_policy(void)
{
    xftp_policy_set_store(&STORE);
    xftp_policy_set_own("");
    xftp_policy_set_operators(0);
    const char *x1 = "xftp://da1aH3nOT-9G8lV7bWamhxpDYdJ1xmW7j3JpGaDR5Ug=@xftp1.simplex.im,blisztokwh6alt5oem45f2eksm2xdowxszmhjesntcyolmhutoon7sid.onion";
    const char *x1_only = "xftp://da1aH3nOT-9G8lV7bWamhxpDYdJ1xmW7j3JpGaDR5Ug=@xftp1.simplex.im";
    const char *x1_spoof = "xftp://da1aH3nOT-9G8lV7bWamhxpDYdJ1xmW7j3JpGaDR5Ug=@evil.example";
    const char *x1_port = "xftp://da1aH3nOT-9G8lV7bWamhxpDYdJ1xmW7j3JpGaDR5Ug=@xftp1.simplex.im:5443";
    const char *flux = "xftp://92Sctlc09vHl_nAqF2min88zKyjdYJ9mgxRCJns5K2U=@xftp1.simplexonflux.com";
    const char *other = "xftp://AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=@files.example:443";
    CHECK(!sg_xftp_allowed(x1, false) && sg_xftp_allowed(x1, true), "policy: no operator in use: preset needs approval, Tor not");
    xftp_policy_set_operators(XFTP_OP_SIMPLEX);
    CHECK(sg_xftp_allowed(x1, false) && sg_xftp_allowed(x1_only, false) && !sg_xftp_allowed(flux, false),
          "policy: SimpleX presets known when the profile uses SimpleX relays");
    CHECK(!sg_xftp_allowed(x1_spoof, false) && !sg_xftp_allowed(x1_port, false),
          "policy: preset key hash on another host or port not known");
    xftp_policy_set_operators(XFTP_OP_SIMPLEX | XFTP_OP_FLUX);
    CHECK(sg_xftp_allowed(flux, false), "policy: Flux presets known when used");
    xftp_policy_set_own("xftp://AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=@files.example,other.example");
    CHECK(sg_xftp_allowed(other, false), "policy: own server known");
    xftp_policy_set_own("");
    CHECK(!sg_xftp_allowed(other, false), "policy: unknown server needs approval");
    CHECK(sg_xftp_approve(other) == 0 && sg_xftp_allowed(other, false) && s_store_len == 2 + 32 + 8 + 1 + 13,
          "policy: approval stored with its day and first host");
    sg_xftp_trusted_t tl[4];
    CHECK(sg_xftp_trusted_list(tl, 4) == 1 && strcmp(tl[0].host, "files.example") == 0 && tl[0].since > 1700000000,
          "policy: listed as trusted (host, since)");
    xftp_policy_wipe();
    CHECK(sg_xftp_allowed(other, false), "policy: approval read back from the profile");
    s_store_len = 0;
    xftp_policy_wipe();
    CHECK(!sg_xftp_allowed(other, false), "policy: another profile (empty store) does not have it");
    int saves = s_saves;
    CHECK(sg_xftp_approve(x1) == 0 && s_saves == saves, "policy: approving a known server stores nothing");
    for (int i = 0; i < 65; i++) {
        char a[200];
        snprintf(a, sizeof(a), "xftp://AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=@h%d.example", i);
        sg_xftp_approve(a);
    }
    CHECK(sg_xftp_trusted_list(NULL, 0) == 64 && !sg_xftp_allowed("xftp://AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=@h0.example", false) &&
          sg_xftp_allowed("xftp://AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=@h64.example", false),
          "policy: at most 64 approvals, the oldest goes");
    CHECK(!sg_xftp_allowed("not an address", true) && sg_xftp_approve("xftp://@") < 0, "policy: bad addresses refused");
    /* remove: newest first, the next file asks again, kept removed */
    sg_xftp_trusted_t big[64];
    sg_xftp_trusted_list(big, 64);
    const char *h64 = "xftp://AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=@h64.example";
    CHECK(strcmp(big[0].host, "h64.example") == 0 && sg_xftp_trusted_remove(0) == 0 && !sg_xftp_allowed(h64, false) &&
              sg_xftp_trusted_list(NULL, 0) == 63,
          "policy: the newest removed, it asks again");
    xftp_policy_wipe();
    sg_xftp_trusted_list(big, 64);
    CHECK(!sg_xftp_allowed(h64, false) && sg_xftp_trusted_list(NULL, 0) == 63 && strcmp(big[0].host, "h63.example") == 0,
          "policy: removal read back from the profile");
    CHECK(sg_xftp_trusted_remove(62) == 0 && sg_xftp_trusted_list(big, 64) == 62 &&
              strcmp(big[61].host, "h2.example") == 0 && sg_xftp_trusted_remove(62) < 0,
          "policy: the oldest removed; an index past the end refused");
    /* the record of 18a: identities only */
    uint8_t id[32];
    xftp_server_t sv;
    xftp_server_parse(other, strlen(other), &sv);
    xftp_policy_identity(&sv, id);
    memcpy(s_store, id, 32);
    s_store_len = 32;
    xftp_policy_wipe();
    CHECK(sg_xftp_allowed(other, false) && sg_xftp_trusted_list(tl, 4) == 1 && tl[0].host[0] == 0,
          "policy: an approval of 18a still counts (no host, no day)");
    /* damaged record: nothing trusted */
    sg_xftp_approve(h64);
    s_store_len -= 3;
    xftp_policy_wipe();
    CHECK(!sg_xftp_allowed(other, false) && !sg_xftp_allowed(h64, false) && sg_xftp_trusted_list(NULL, 0) == 0,
          "policy: a cut record trusts nothing");
    xftp_policy_wipe();
    xftp_policy_set_store(NULL);
    xftp_policy_set_operators(-1);
    xftp_policy_set_own(NULL);
}

/* =====================================================================
 * Phone 18f: the sender's side (chunk sizes, sizes, FNEW, SIDS)
 * =================================================================== */
static void test_upload_units(void)
{
    static const struct { uint64_t payload; int n; uint32_t first, last; uint64_t total; } CS[] = {
        { 34, 1, 64u << 10, 64u << 10, 64u << 10 },
        { 100033, 2, 64u << 10, 64u << 10, 128u << 10 },
        { 196608, 3, 64u << 10, 64u << 10, 192u << 10 },          /* exactly 3/4 of 256 KB: small chunks */
        { 196609, 1, 256u << 10, 256u << 10, 256u << 10 },
        { 1000033, 1, 1u << 20, 1u << 20, 1u << 20 },
        { 786432, 3, 256u << 10, 256u << 10, 768u << 10 },
        { 5242916, 3, 4u << 20, 1u << 20, 6u << 20 },
        { 20983898, 6, 4u << 20, 1u << 20, 21u << 20 },
        { 16u << 20, 4, 4u << 20, 4u << 20, 16u << 20 },
    };
    bool ok = true;
    for (size_t i = 0; i < sizeof(CS) / sizeof(CS[0]); i++) {
        uint32_t sz[64];
        int n = xftp_chunk_sizes(CS[i].payload, sz, 64);
        uint64_t t = 0;
        for (int k = 0; k < n && k < 64; k++) t += sz[k];
        bool c = n == CS[i].n && sz[0] == CS[i].first && sz[n - 1] == CS[i].last && t == CS[i].total;
        if (!c) printf("     chunk sizes of %llu: %d chunks, %llu bytes\n", (unsigned long long)CS[i].payload, n,
                       (unsigned long long)t);
        ok &= c;
    }
    CHECK(ok, "upload: chunk sizes as prepareChunkSizes");
    CHECK(xftp_chunk_sizes(1ull << 30, NULL, 0) == 256, "upload: 1 GB in 256 chunks of 4 MB");
    CHECK(xftp_chunk_sizes(6ull << 30, NULL, 0) == -1, "upload: more chunks than a description takes refused");
    char z[24];
    bool zs = true;
    xftp_size_str(64u << 10, z); zs &= !strcmp(z, "64kb");
    xftp_size_str(4u << 20, z); zs &= !strcmp(z, "4mb");
    xftp_size_str(1ull << 30, z); zs &= !strcmp(z, "1gb");
    xftp_size_str(21u << 20, z); zs &= !strcmp(z, "21mb");
    xftp_size_str(1025, z); zs &= !strcmp(z, "1025");
    xftp_size_str(1536u << 10, z); zs &= !strcmp(z, "1536kb");
    CHECK(zs, "upload: sizes as FileSize's strEncode");

    /* FNEW: shape, signature, keys, size, digest, v4's storage field */
    uint8_t sess[32], spk[32], ssk[64], rpk[32], rsk[64], dig[32];
    randombytes_buf(sess, sizeof(sess));
    randombytes_buf(dig, sizeof(dig));
    crypto_sign_ed25519_keypair(spk, ssk);
    crypto_sign_ed25519_keypair(rpk, rsk);
    static uint8_t blk[XFTP_BLOCK_SIZE];
    size_t ml;
    for (int v = 3; v <= 4; v++) {
        CHECK(xftp_fnew_block(sess, (uint16_t)v, ssk, spk, rpk, 4u << 20, dig, blk) == 0, "upload: FNEW block");
        const uint8_t *m = xftp_unpad(blk, XFTP_BLOCK_SIZE, &ml);
        size_t tl = ((size_t)m[1] << 8) | m[2];
        const uint8_t *t = m + 3;
        const uint8_t *sp = t + 65;
        size_t sl = tl - 65;
        size_t cmd = 1 + 32 + 1 + 1;            /* session, corrId, no entity */
        const uint8_t *c = sp + cmd;
        bool sig = t[0] == 64 && crypto_sign_ed25519_verify_detached(t + 1, sp, sl, spk) == 0;
        bool f = sp[cmd - 1] == 0 && !memcmp(c, "FNEW ", 5) && c[5] == 44 &&
                 !memcmp(c + 6, "\x30\x2a\x30\x05\x06\x03\x2b\x65\x70\x03\x21\x00", 12) &&
                 !memcmp(c + 18, spk, 32) && c[50] == 0 && c[51] == 0x40 && c[52] == 0 && c[53] == 0 && c[54] == 32 &&
                 !memcmp(c + 55, dig, 32) && c[87] == 1 && c[88] == 44 && !memcmp(c + 101, rpk, 32) && c[133] == '0';
        bool len = v >= 4 ? (sl == cmd + 135 && c[134] == '0') : sl == cmd + 134;
        CHECK(sig && f && len, v >= 4 ? "upload: FNEW v4 fields, storage time not asked"
                                      : "upload: FNEW v3 fields, no storage field");
    }
    uint8_t sid[24];
    randombytes_buf(sid, sizeof(sid));
    CHECK(xftp_fput_block(sess, sid, sizeof(sid), ssk, blk) == 0, "upload: FPUT block");
    {
        const uint8_t *m = xftp_unpad(blk, XFTP_BLOCK_SIZE, &ml);
        size_t tl = ((size_t)m[1] << 8) | m[2];
        const uint8_t *t = m + 3;
        bool sig = crypto_sign_ed25519_verify_detached(t + 1, t + 65, tl - 65, spk) == 0;
        CHECK(sig && t[65 + 34] == 24 && !memcmp(t + 65 + 35, sid, 24) && !memcmp(t + 65 + 59, "FPUT", 4) &&
              tl - 65 == 63, "upload: FPUT signed with the sender key, entity the sender id");
    }
    CHECK(xftp_fdel_block(sess, sid, sizeof(sid), ssk, blk) == 0, "upload: FDEL block");

    /* SIDS with and without the storage time */
    uint8_t cmd2[120];
    size_t cl = 0;
    memcpy(cmd2, "SIDS ", 5); cl = 5;
    cmd2[cl++] = 24; memset(cmd2 + cl, 0x11, 24); cl += 24;
    cmd2[cl++] = 1;
    cmd2[cl++] = 24; memset(cmd2 + cl, 0x22, 24); cl += 24;
    size_t base = cl;
    cmd2[cl++] = '1'; cmd2[cl++] = 'T';
    for (int i = 0; i < 8; i++) cmd2[cl++] = (uint8_t)((1797000000ull >> (56 - 8 * i)) & 0xff);
    xftp_resp_t r;
    resp_block(blk, sess, NULL, 0, cmd2, cl);
    CHECK(xftp_parse_response(blk, XFTP_BLOCK_SIZE, sess, &r) == 0 && r.type == XFTP_RESP_SIDS &&
          r.snd_id_len == 24 && r.snd_id[0] == 0x11 && r.rcp_id_len == 24 && r.rcp_id[23] == 0x22 &&
          r.expires == 1797000000, "upload: SIDS with the expiry (v4)");
    resp_block(blk, sess, NULL, 0, cmd2, base);
    CHECK(xftp_parse_response(blk, XFTP_BLOCK_SIZE, sess, &r) == 0 && r.type == XFTP_RESP_SIDS && r.expires == 0,
          "upload: SIDS without (v3)");
    cmd2[base] = '1';
    resp_block(blk, sess, NULL, 0, cmd2, base + 1);
    CHECK(xftp_parse_response(blk, XFTP_BLOCK_SIZE, sess, &r) == XFTP_E_MALFORMED, "upload: SIDS cut refused");
    cmd2[5 + 25] = 0;
    resp_block(blk, sess, NULL, 0, cmd2, base);
    CHECK(xftp_parse_response(blk, XFTP_BLOCK_SIZE, sess, &r) == XFTP_E_MALFORMED, "upload: SIDS without recipient refused");
    resp_block(blk, sess, NULL, 0, "ERR DIGEST", 10);
    CHECK(xftp_parse_response(blk, XFTP_BLOCK_SIZE, sess, &r) == 0 && r.err == XFTP_E_SRV_DIGEST, "upload: ERR DIGEST");
    sodium_memzero(ssk, sizeof(ssk));
    sodium_memzero(rsk, sizeof(rsk));
}

int main(void)
{
    if (sodium_init() < 0) return 2;
    test_hpack();
    test_h2();
    test_proto();
    test_signed_key();
    test_descr();
    test_chat_rx();
    test_policy();
    test_upload_units();
    CHECK(s_blocks == 0, "every XFTP block freed");
    printf("%s\n", g_fail ? "FAIL" : "PASS");
    return g_fail ? 1 : 0;
}
