/**
 * SimpleGo - xftp_hpack.c
 * HPACK header decoding (RFC 7541), see xftp_hpack.h
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "xftp_hpack.h"
#include "xftp_mem.h"

#include <stdbool.h>
#include <string.h>

/* ---------------------------------------------------------------------
 * Static table (RFC 7541 Appendix A)
 * ------------------------------------------------------------------- */

typedef struct { const char *n; const char *v; } hpack_static_t;

static const hpack_static_t STATIC_TABLE[61] = {
    {":authority", ""}, {":method", "GET"}, {":method", "POST"}, {":path", "/"},
    {":path", "/index.html"}, {":scheme", "http"}, {":scheme", "https"},
    {":status", "200"}, {":status", "204"}, {":status", "206"}, {":status", "304"},
    {":status", "400"}, {":status", "404"}, {":status", "500"}, {"accept-charset", ""},
    {"accept-encoding", "gzip, deflate"}, {"accept-language", ""}, {"accept-ranges", ""},
    {"accept", ""}, {"access-control-allow-origin", ""}, {"age", ""}, {"allow", ""},
    {"authorization", ""}, {"cache-control", ""}, {"content-disposition", ""},
    {"content-encoding", ""}, {"content-language", ""}, {"content-length", ""},
    {"content-location", ""}, {"content-range", ""}, {"content-type", ""}, {"cookie", ""},
    {"date", ""}, {"etag", ""}, {"expect", ""}, {"expires", ""}, {"from", ""}, {"host", ""},
    {"if-match", ""}, {"if-modified-since", ""}, {"if-none-match", ""}, {"if-range", ""},
    {"if-unmodified-since", ""}, {"last-modified", ""}, {"link", ""}, {"location", ""},
    {"max-forwards", ""}, {"proxy-authenticate", ""}, {"proxy-authorization", ""},
    {"range", ""}, {"referer", ""}, {"refresh", ""}, {"retry-after", ""}, {"server", ""},
    {"set-cookie", ""}, {"strict-transport-security", ""}, {"transfer-encoding", ""},
    {"user-agent", ""}, {"vary", ""}, {"via", ""}, {"www-authenticate", ""},
};

/* ---------------------------------------------------------------------
 * Huffman (RFC 7541 Appendix B). The code is canonical: codes of one
 * length are consecutive and ordered by symbol, so a count per length and
 * the symbols in (length, symbol) order describe it completely. Generated
 * from the RFC table and checked against all 257 codes.
 * ------------------------------------------------------------------- */

static const uint8_t HUFF_COUNT[31] = {0, 0, 0, 0, 0, 10, 26, 32, 6, 0, 5, 3, 2, 6, 2, 3, 0, 0, 0, 3, 8, 13, 26, 29, 12, 4, 15, 19, 29, 0, 4};
static const uint16_t HUFF_SYMS[257] = {
    48, 49, 50, 97, 99, 101, 105, 111, 115, 116, 32, 37, 45, 46, 47, 51,
    52, 53, 54, 55, 56, 57, 61, 65, 95, 98, 100, 102, 103, 104, 108, 109,
    110, 112, 114, 117, 58, 66, 67, 68, 69, 70, 71, 72, 73, 74, 75, 76,
    77, 78, 79, 80, 81, 82, 83, 84, 85, 86, 87, 89, 106, 107, 113, 118,
    119, 120, 121, 122, 38, 42, 44, 59, 88, 90, 33, 34, 40, 41, 63, 39,
    43, 124, 35, 62, 0, 36, 64, 91, 93, 126, 94, 125, 60, 96, 123, 92,
    195, 208, 128, 130, 131, 162, 184, 194, 224, 226, 153, 161, 167, 172, 176, 177,
    179, 209, 216, 217, 227, 229, 230, 129, 132, 133, 134, 136, 146, 154, 156, 160,
    163, 164, 169, 170, 173, 178, 181, 185, 186, 187, 189, 190, 196, 198, 228, 232,
    233, 1, 135, 137, 138, 139, 140, 141, 143, 147, 149, 150, 151, 152, 155, 157,
    158, 165, 166, 168, 174, 175, 180, 182, 183, 188, 191, 197, 231, 239, 9, 142,
    144, 145, 148, 159, 171, 206, 215, 225, 236, 237, 199, 207, 234, 235, 192, 193,
    200, 201, 202, 205, 210, 213, 218, 219, 238, 240, 242, 243, 255, 203, 204, 211,
    212, 214, 221, 222, 223, 241, 244, 245, 246, 247, 248, 250, 251, 252, 253, 254,
    2, 3, 4, 5, 6, 7, 8, 11, 12, 14, 15, 16, 17, 18, 19, 20,
    21, 23, 24, 25, 26, 27, 28, 29, 30, 31, 127, 220, 249, 10, 13, 22,
    256,
};

int hpack_huffman_decode(const uint8_t *in, size_t len, uint8_t *out, size_t cap)
{
    size_t n = 0;
    uint32_t code = 0;     /* bits of the current symbol so far */
    unsigned bits = 0;     /* their count */
    bool all_ones = true;  /* every bit of the current symbol is 1 */
    for (size_t i = 0; i < len; i++) {
        for (int b = 7; b >= 0; b--) {
            unsigned bit = (in[i] >> b) & 1u;
            code = (code << 1) | bit;
            bits++;
            if (!bit) all_ones = false;
            /* canonical decode: walk the lengths up to this one */
            uint32_t first = 0;
            unsigned index = 0;
            bool found = false;
            uint16_t sym = 0;
            for (unsigned l = 1; l <= bits; l++) {
                uint32_t c = code >> (bits - l);
                uint32_t cnt = HUFF_COUNT[l];
                if (l == bits && c - first < cnt) {
                    sym = HUFF_SYMS[index + (c - first)];
                    found = true;
                }
                index += cnt;
                first = (first + cnt) << 1;
            }
            if (found) {
                if (sym == 256) return HPACK_ERR;           /* EOS in a string */
                if (n >= cap) return HPACK_ERR;
                out[n++] = (uint8_t)sym;
                code = 0;
                bits = 0;
                all_ones = true;
            } else if (bits >= 30) {
                return HPACK_ERR;                           /* no code this long */
            }
        }
    }
    /* padding: at most 7 bits, all ones (the start of EOS) */
    if (bits > 7 || !all_ones) return HPACK_ERR;
    return (int)n;
}

/* ---------------------------------------------------------------------
 * Integers and strings
 * ------------------------------------------------------------------- */

#define HPACK_INT_MAX (1u << 24)

int hpack_int_decode(const uint8_t *in, size_t len, size_t *pos, unsigned prefix_bits,
                     uint32_t *out)
{
    if (*pos >= len || prefix_bits < 1 || prefix_bits > 8) return HPACK_ERR;
    uint32_t max_prefix = (1u << prefix_bits) - 1u;
    uint32_t v = in[(*pos)++] & max_prefix;
    if (v < max_prefix) {
        *out = v;
        return HPACK_OK;
    }
    unsigned shift = 0;
    for (;;) {
        if (*pos >= len || shift > 21) return HPACK_ERR;
        uint8_t b = in[(*pos)++];
        v += (uint32_t)(b & 0x7f) << shift;
        if (v > HPACK_INT_MAX) return HPACK_ERR;
        shift += 7;
        if (!(b & 0x80)) break;
    }
    *out = v;
    return HPACK_OK;
}

/* A string literal (5.2) into out; returns its length or HPACK_ERR. */
static int read_string(const uint8_t *in, size_t len, size_t *pos, uint8_t *out, size_t cap)
{
    if (*pos >= len) return HPACK_ERR;
    bool huff = (in[*pos] & 0x80) != 0;
    uint32_t slen;
    if (hpack_int_decode(in, len, pos, 7, &slen) != HPACK_OK) return HPACK_ERR;
    if (slen > len - *pos) return HPACK_ERR;
    const uint8_t *s = in + *pos;
    *pos += slen;
    if (huff) return hpack_huffman_decode(s, slen, out, cap);
    if (slen > cap) return HPACK_ERR;
    memcpy(out, s, slen);
    return (int)slen;
}

/* ---------------------------------------------------------------------
 * Dynamic table
 * ------------------------------------------------------------------- */

int hpack_dec_init(hpack_dec_t *d, size_t settings_max)
{
    if (!d || settings_max > 65536) return HPACK_ERR;
    memset(d, 0, sizeof(*d));
    d->settings_max = settings_max;
    d->max_size = settings_max;
    d->cap = settings_max;
    if (d->cap) {
        d->buf = xftp_alloc(d->cap);
        if (!d->buf) return HPACK_ERR_NOMEM;
    }
    return HPACK_OK;
}

void hpack_dec_free(hpack_dec_t *d)
{
    if (!d) return;
    xftp_free(d->buf, d->cap);
    memset(d, 0, sizeof(*d));
}

static size_t entry_bytes(const uint8_t *e)
{
    return 4u + (((size_t)e[0] << 8) | e[1]) + (((size_t)e[2] << 8) | e[3]);
}

/* Entry i (0 = newest) of the dynamic table. */
static const uint8_t *dyn_entry(const hpack_dec_t *d, unsigned i)
{
    if (i >= d->count) return NULL;
    const uint8_t *e = d->buf;
    while (i--) e += entry_bytes(e);
    return e;
}

static void evict_to(hpack_dec_t *d, size_t limit)
{
    while (d->size > limit && d->count > 0) {
        const uint8_t *last = dyn_entry(d, (unsigned)(d->count - 1));
        size_t eb = entry_bytes(last);
        d->size -= eb - 4u + 32u;
        d->used -= eb;
        xftp_wipe(d->buf + d->used, eb);
        d->count--;
    }
}

static void dyn_insert(hpack_dec_t *d, const uint8_t *n, size_t nl, const uint8_t *v, size_t vl)
{
    size_t esize = nl + vl + 32u;
    if (esize > d->max_size) {        /* RFC 7541 4.4: empties the table */
        evict_to(d, 0);
        return;
    }
    evict_to(d, d->max_size - esize);
    size_t eb = 4u + nl + vl;          /* <= esize, so it fits in cap */
    memmove(d->buf + eb, d->buf, d->used);
    d->buf[0] = (uint8_t)(nl >> 8);
    d->buf[1] = (uint8_t)nl;
    d->buf[2] = (uint8_t)(vl >> 8);
    d->buf[3] = (uint8_t)vl;
    memcpy(d->buf + 4, n, nl);
    memcpy(d->buf + 4 + nl, v, vl);
    d->used += eb;
    d->size += esize;
    d->count++;
}

/* Name (and value) of index idx (1-based, static then dynamic). */
static int lookup(const hpack_dec_t *d, uint32_t idx, const uint8_t **n, size_t *nl,
                  const uint8_t **v, size_t *vl)
{
    if (idx == 0) return HPACK_ERR;
    if (idx <= 61) {
        *n = (const uint8_t *)STATIC_TABLE[idx - 1].n;
        *nl = strlen(STATIC_TABLE[idx - 1].n);
        *v = (const uint8_t *)STATIC_TABLE[idx - 1].v;
        *vl = strlen(STATIC_TABLE[idx - 1].v);
        return HPACK_OK;
    }
    const uint8_t *e = dyn_entry(d, idx - 62);
    if (!e) return HPACK_ERR;
    *nl = ((size_t)e[0] << 8) | e[1];
    *vl = ((size_t)e[2] << 8) | e[3];
    *n = e + 4;
    *v = e + 4 + *nl;
    return HPACK_OK;
}

/* ---------------------------------------------------------------------
 * Header blocks
 * ------------------------------------------------------------------- */

int hpack_decode_block(hpack_dec_t *d, const uint8_t *in, size_t len,
                       uint8_t *scratch, size_t scratch_cap,
                       hpack_header_cb cb, void *ctx)
{
    if (!d || (!in && len) || !scratch || scratch_cap < 2) return HPACK_ERR;
    size_t pos = 0;
    bool field_seen = false;
    while (pos < len) {
        uint8_t b = in[pos];
        if (b & 0x80) {                                   /* 6.1 indexed */
            uint32_t idx;
            if (hpack_int_decode(in, len, &pos, 7, &idx) != HPACK_OK) return HPACK_ERR;
            const uint8_t *n, *v;
            size_t nl, vl;
            if (lookup(d, idx, &n, &nl, &v, &vl) != HPACK_OK) return HPACK_ERR;
            field_seen = true;
            if (cb && cb(n, nl, v, vl, ctx) != 0) return HPACK_ERR_CB;
            continue;
        }
        if ((b & 0xe0) == 0x20) {                         /* 6.3 size update */
            uint32_t sz;
            if (field_seen) return HPACK_ERR;
            if (hpack_int_decode(in, len, &pos, 5, &sz) != HPACK_OK) return HPACK_ERR;
            if (sz > d->settings_max) return HPACK_ERR;
            d->max_size = sz;
            evict_to(d, sz);
            continue;
        }
        /* literals: 01 incremental (6-bit index), 0000 without indexing,
         * 0001 never indexed (4-bit index) */
        bool incr = (b & 0xc0) == 0x40;
        unsigned prefix = incr ? 6u : 4u;
        uint32_t idx;
        if (hpack_int_decode(in, len, &pos, prefix, &idx) != HPACK_OK) return HPACK_ERR;
        size_t nl;
        if (idx) {
            const uint8_t *n, *v;
            size_t vl0;
            if (lookup(d, idx, &n, &nl, &v, &vl0) != HPACK_OK) return HPACK_ERR;
            if (nl > scratch_cap) return HPACK_ERR;
            memmove(scratch, n, nl);   /* copied before an insert may evict it */
        } else {
            int r = read_string(in, len, &pos, scratch, scratch_cap);
            if (r < 0) return HPACK_ERR;
            nl = (size_t)r;
        }
        int r = read_string(in, len, &pos, scratch + nl, scratch_cap - nl);
        if (r < 0) return HPACK_ERR;
        size_t vl = (size_t)r;
        field_seen = true;
        if (incr) dyn_insert(d, scratch, nl, scratch + nl, vl);
        if (cb && cb(scratch, nl, scratch + nl, vl, ctx) != 0) return HPACK_ERR_CB;
    }
    return HPACK_OK;
}
