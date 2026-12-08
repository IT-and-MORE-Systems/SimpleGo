/**
 * SimpleGo - xftp_hpack.h
 * HPACK header decoding (RFC 7541) for the XFTP HTTP/2 client
 *
 * The decoder keeps the dynamic table of one connection and handles every
 * representation: indexed fields, literals with and without indexing,
 * never-indexed literals, dynamic table size updates (only at the start of
 * a header block, never above the size this side announced) and Huffman
 * coded strings (padding at most 7 one-bits, no EOS symbol). The servers
 * measured in Phone 16 use neither Huffman nor the dynamic table; others
 * may. Any violation is a decoding error, which the HTTP/2 layer treats as
 * a connection error (COMPRESSION_ERROR).
 *
 * Pure C: no ESP-IDF, so the host tests run it as it is.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#ifndef XFTP_HPACK_H
#define XFTP_HPACK_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HPACK_OK            0
#define HPACK_ERR         (-1)   /* malformed block or limit exceeded */
#define HPACK_ERR_NOMEM   (-2)
#define HPACK_ERR_CB      (-3)   /* the header callback refused */

/* The table size this client announces and accepts (the protocol default). */
#define HPACK_TABLE_SIZE_DEFAULT 4096u

typedef struct {
    uint8_t *buf;          /* entries, newest first: u16 nlen, u16 vlen, name, value */
    size_t cap;            /* bytes of buf (= settings_max) */
    size_t used;           /* bytes of buf in use */
    size_t size;           /* table size as RFC 7541 4.1 counts it */
    size_t max_size;       /* current maximum (after size updates) */
    size_t settings_max;   /* the largest maximum the peer may set */
    uint16_t count;        /* entries in the table */
} hpack_dec_t;

/* One decoded header field; the buffers are valid during the call only.
 * Return 0 to go on, anything else to stop with HPACK_ERR_CB. */
typedef int (*hpack_header_cb)(const uint8_t *name, size_t nlen,
                               const uint8_t *value, size_t vlen, void *ctx);

/* settings_max: the SETTINGS_HEADER_TABLE_SIZE this side announced
 * (HPACK_TABLE_SIZE_DEFAULT unless it sent another). */
int  hpack_dec_init(hpack_dec_t *d, size_t settings_max);
void hpack_dec_free(hpack_dec_t *d);

/* Decode one complete header block (HEADERS plus CONTINUATION payloads,
 * joined). scratch holds one decoded name and value at a time; a field
 * that does not fit is an error. */
int hpack_decode_block(hpack_dec_t *d, const uint8_t *in, size_t len,
                       uint8_t *scratch, size_t scratch_cap,
                       hpack_header_cb cb, void *ctx);

/* The Huffman code of RFC 7541 Appendix B. Returns the decoded length, or
 * HPACK_ERR (bad padding, EOS in the string, or output larger than cap). */
int hpack_huffman_decode(const uint8_t *in, size_t len, uint8_t *out, size_t cap);

/* Read an integer with an n-bit prefix (RFC 7541 5.1) at *pos; values
 * above 2^24 are refused. Exposed for the tests. */
int hpack_int_decode(const uint8_t *in, size_t len, size_t *pos, unsigned prefix_bits,
                     uint32_t *out);

#ifdef __cplusplus
}
#endif

#endif /* XFTP_HPACK_H */
