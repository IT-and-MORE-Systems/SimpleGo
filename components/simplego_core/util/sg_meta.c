/**
 * SimpleGo - sg_meta.c
 * Phone 18 addendum 4: a file's identifying details (sg_meta.h): the
 * shared parts, EXIF and XMP, and the formats walked block by block:
 * JPEG, PNG, WebP, GIF, MP3 (ID3), RTF; PDF and HEIF are read only.
 *
 * Every walk serves three uses the same way: reading (the details into
 * sg_meta_t), cleaning (the kept parts to the sink, the details left
 * out) and the content's hash (the kept parts only), so a file and its
 * clean copy hash the same.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "sg_meta_int.h"
#include "sg_files.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ======================================================================
 * shared
 * ====================================================================*/

uint16_t m_be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
uint32_t m_be32(const uint8_t *p) { return (uint32_t)m_be16(p) << 16 | m_be16(p + 2); }
uint16_t m_le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
uint32_t m_le32(const uint8_t *p) { return m_le16(p) | (uint32_t)m_le16(p + 2) << 16; }

static int mem_read(void *ctx, uint64_t off, uint8_t *buf, size_t n)
{
    sg_meta_mem_t *m = ctx;
    if (off > m->n || n > m->n - off) return -1;
    memcpy(buf, m->b + off, n);
    return 0;
}

void sg_meta_src_mem(sg_meta_src_t *src, sg_meta_mem_t *m, const uint8_t *b, size_t n)
{
    m->b = b;
    m->n = n;
    src->size = n;
    src->read = mem_read;
    src->ctx = m;
}

int m_read(const sg_meta_src_t *s, uint64_t off, void *buf, size_t n)
{
    if (!n) return 0;
    if (off > s->size || n > s->size - off) return SG_META_ERR_FORMAT;
    return s->read(s->ctx, off, buf, n) == 0 ? 0 : SG_META_ERR_IO;
}

int m_byte(m_br_t *b, uint64_t off)
{
    if (off >= b->s->size) return -1;
    if (off < b->base || off >= b->base + b->n) {
        uint64_t left = b->s->size - off;
        size_t n = left < sizeof(b->buf) ? (size_t)left : sizeof(b->buf);
        if (b->s->read(b->s->ctx, off, b->buf, n) != 0) return -1;
        b->base = off;
        b->n = n;
    }
    return b->buf[off - b->base];
}

/* a value as it may be shown: printable UTF-8, spaces folded, trimmed */
void m_addn(sg_meta_t *m, sg_meta_field_t f, const char *v, size_t n)
{
    char t[SG_META_VALUE_MAX];
    size_t k = 0;
    bool space = false;
    for (size_t i = 0; v && i < n && v[i] && k + 1 < sizeof(t); i++) {
        unsigned char c = (unsigned char)v[i];
        if (c < 0x20 || c == 0x7F) c = ' ';
        if (c == ' ') {
            if (k && !space) t[k++] = ' ';
            space = true;
            continue;
        }
        space = false;
        if (c >= 0x80) {
            /* a whole UTF-8 character, or none */
            size_t len = (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 0;
            bool ok = len && i + len <= n && k + len < sizeof(t);
            for (size_t j = 1; ok && j < len; j++) ok = ((unsigned char)v[i + j] & 0xC0) == 0x80;
            if (!ok) continue;
            memcpy(t + k, v + i, len);
            k += len;
            i += len - 1;
            continue;
        }
        t[k++] = (char)c;
    }
    while (k && t[k - 1] == ' ') k--;
    t[k] = '\0';
    /* the same detail twice shows once */
    for (int i = 0; i < m->n; i++) {
        if (m->items[i].field == f && strcmp(m->items[i].value, t) == 0) return;
    }
    if (m->n >= SG_META_ITEMS_MAX) {
        m->more = true;
        return;
    }
    m->items[m->n].field = (uint8_t)f;
    memcpy(m->items[m->n].value, t, k + 1);
    m->n++;
}

void m_add(sg_meta_t *m, sg_meta_field_t f, const char *v)
{
    m_addn(m, f, v ? v : "", v ? strlen(v) : 0);
}

void m_finish(sg_meta_t *m)
{
    if (!m->readable) {
        m->mark = SG_MARK_UNREADABLE;
        return;
    }
    bool any = false, loc = false;
    for (int i = 0; i < m->n; i++) {
        if (m->items[i].field == SG_MF_ORIENTATION) continue;      /* kept, not a detail */
        any = true;
        if (m->items[i].field == SG_MF_LOCATION) loc = true;
    }
    m->mark = loc ? SG_MARK_LOCATION : any || m->more ? SG_MARK_META : SG_MARK_CLEAN;
}

int m_put(const sg_meta_out_t *o, const void *d, size_t n)
{
    if (!n) return 0;
    return o->write(o->ctx, d, n) == 0 ? 0 : SG_META_ERR_IO;
}

/* the buffers are the heap's: the walks run on small task stacks (the
 * P4's worker has 8 KB) */
#define COPY_BUF 4096

int m_copy(const sg_meta_src_t *s, uint64_t off, uint64_t n, const sg_meta_out_t *o)
{
    if (!n) return 0;
    uint8_t *buf = malloc(COPY_BUF);
    if (!buf) return SG_META_ERR_NOMEM;
    int rc = 0;
    while (n && !rc) {
        size_t k = n < COPY_BUF ? (size_t)n : COPY_BUF;
        rc = m_read(s, off, buf, k);
        if (!rc) rc = m_put(o, buf, k);
        off += k;
        n -= k;
    }
    free(buf);
    return rc;
}

int m_hash(crypto_hash_sha256_state *h, const sg_meta_src_t *s, uint64_t off, uint64_t n)
{
    if (!n) return 0;
    uint8_t *buf = malloc(COPY_BUF);
    if (!buf) return SG_META_ERR_NOMEM;
    int rc = 0;
    while (n && !rc) {
        size_t k = n < COPY_BUF ? (size_t)n : COPY_BUF;
        rc = m_read(s, off, buf, k);
        if (!rc) crypto_hash_sha256_update(h, buf, k);
        off += k;
        n -= k;
    }
    free(buf);
    return rc;
}

/* ======================================================================
 * EXIF (TIFF) and XMP
 * ====================================================================*/

typedef struct {
    const uint8_t *b;
    size_t n;
    bool le;
} tiff_t;

static uint16_t t16(const tiff_t *t, size_t o) { return o + 2 <= t->n ? (t->le ? m_le16(t->b + o) : m_be16(t->b + o)) : 0; }
static uint32_t t32(const tiff_t *t, size_t o) { return o + 4 <= t->n ? (t->le ? m_le32(t->b + o) : m_be32(t->b + o)) : 0; }

/* an entry's value bytes (inline when they fit 4 bytes) */
static const uint8_t *t_val(const tiff_t *t, size_t e, uint32_t *bytes)
{
    static const uint8_t size[13] = { 0, 1, 1, 2, 4, 8, 1, 1, 2, 4, 8, 4, 8 };
    uint16_t type = t16(t, e + 2);
    uint32_t count = t32(t, e + 4);
    uint32_t n = type < 13 ? size[type] * count : 0;
    if (type >= 13 || count > 0x100000) return NULL;
    size_t at = n <= 4 ? e + 8 : t32(t, e + 8);
    if (at > t->n || n > t->n - at) return NULL;
    *bytes = n;
    return t->b + at;
}

static double t_rat(const tiff_t *t, const uint8_t *p)
{
    uint32_t a = t->le ? m_le32(p) : m_be32(p), b = t->le ? m_le32(p + 4) : m_be32(p + 4);
    return b ? (double)a / b : 0;
}

static void t_text(const tiff_t *t, size_t e, sg_meta_t *m, sg_meta_field_t f)
{
    uint32_t n = 0;
    const uint8_t *v = t_val(t, e, &n);
    if (!v) return;
    while (n && (v[n - 1] == 0 || v[n - 1] == ' ')) n--;
    if (n) m_addn(m, f, (const char *)v, n);
}

/* "2026:12:08 18:42:00" -> "2026-12-08 18:42" */
static void t_date(const tiff_t *t, size_t e, sg_meta_t *m, sg_meta_field_t f)
{
    uint32_t n = 0;
    const uint8_t *v = t_val(t, e, &n);
    if (!v || n < 16) {
        t_text(t, e, m, f);
        return;
    }
    char d[20];
    memcpy(d, v, 16);
    d[16] = '\0';
    if (d[4] == ':') d[4] = '-';
    if (d[7] == ':') d[7] = '-';
    m_add(m, f, d);
}

static void ifd(const tiff_t *t, size_t at, int which, sg_meta_t *m, int depth);

static void gps(const tiff_t *t, size_t at, sg_meta_t *m)
{
    uint16_t n = t16(t, at);
    char lat_ref = 0, lon_ref = 0;
    double lat = -1, lon = -1;
    bool any = false;
    for (uint16_t i = 0; i < n && at + 2 + (i + 1) * 12u <= t->n; i++) {
        size_t e = at + 2 + i * 12u;
        uint16_t tag = t16(t, e);
        uint32_t bytes = 0;
        const uint8_t *v = t_val(t, e, &bytes);
        if (tag > 0 && tag != 0x0000) any = true;     /* GPSVersionID alone says nothing */
        if (!v) continue;
        if (tag == 1 && bytes >= 1) lat_ref = (char)v[0];
        else if (tag == 3 && bytes >= 1) lon_ref = (char)v[0];
        else if ((tag == 2 || tag == 4) && bytes >= 24 && t16(t, e + 2) == 5) {
            double d = t_rat(t, v) + t_rat(t, v + 8) / 60 + t_rat(t, v + 16) / 3600;
            if (tag == 2) lat = d;
            else lon = d;
        }
    }
    if (lat >= 0 && lon >= 0) {
        char s[48];
        snprintf(s, sizeof(s), "%.2f\xC2\xB0 %c, %.2f\xC2\xB0 %c", lat, lat_ref ? lat_ref : 'N', lon,
                 lon_ref ? lon_ref : 'E');
        m_add(m, SG_MF_LOCATION, s);
    } else if (any) {
        m_add(m, SG_MF_LOCATION, "");      /* GPS data without a whole position: still a location */
    }
}

/* which: 0 IFD0, 1 IFD1 (the thumbnail), 2 the Exif IFD */
static void ifd(const tiff_t *t, size_t at, int which, sg_meta_t *m, int depth)
{
    if (depth > 4 || at < 8 || at + 2 > t->n) return;
    uint16_t n = t16(t, at);
    for (uint16_t i = 0; i < n && at + 2 + (i + 1) * 12u <= t->n; i++) {
        size_t e = at + 2 + i * 12u;
        uint16_t tag = t16(t, e);
        switch (tag) {
        case 0x010F: t_text(t, e, m, SG_MF_MAKE); break;
        case 0x0110: t_text(t, e, m, SG_MF_MODEL); break;
        case 0x0131: t_text(t, e, m, SG_MF_SOFTWARE); break;
        case 0x0132: t_date(t, e, m, SG_MF_MODIFIED); break;
        case 0x013B: t_text(t, e, m, SG_MF_AUTHOR); break;
        case 0x013C: t_text(t, e, m, SG_MF_TEXT); break;           /* host computer */
        case 0x010E: t_text(t, e, m, SG_MF_COMMENT); break;        /* image description */
        case 0x8298: t_text(t, e, m, SG_MF_COPYRIGHT); break;
        case 0x0112:
            if (which == 0) {
                m->orientation = t16(t, e + 8);
                static const char *const o[9] = { "", "Upright", "Mirrored", "Turned 180\xC2\xB0", "Turned 180\xC2\xB0, mirrored",
                                                  "Turned, mirrored", "Turned 90\xC2\xB0", "Turned, mirrored",
                                                  "Turned 270\xC2\xB0" };
                if (m->orientation >= 1 && m->orientation <= 8) m_add(m, SG_MF_ORIENTATION, o[m->orientation]);
            }
            break;
        case 0x0201:
            if (which == 1) m_add(m, SG_MF_THUMBNAIL, "");
            break;
        case 0x8769: ifd(t, t32(t, e + 8), 2, m, depth + 1); break;
        case 0x8825: gps(t, t32(t, e + 8), m); break;
        case 0x9003: t_date(t, e, m, SG_MF_TAKEN); break;
        case 0x9004: t_date(t, e, m, SG_MF_CREATED); break;
        case 0x9286: {
            /* user comment: 8 bytes of character code first */
            uint32_t b = 0;
            const uint8_t *v = t_val(t, e, &b);
            if (v && b > 8) {
                bool blank = true;
                for (uint32_t k = 8; k < b && blank; k++) blank = v[k] == 0 || v[k] == ' ';
                if (!blank) m_addn(m, SG_MF_COMMENT, (const char *)v + 8, b - 8);
            }
            break;
        }
        case 0x927C: m_add(m, SG_MF_MAKERNOTE, ""); break;
        case 0xA430: t_text(t, e, m, SG_MF_AUTHOR); break;         /* camera owner */
        case 0xA431: t_text(t, e, m, SG_MF_SERIAL); break;
        case 0xA434: t_text(t, e, m, SG_MF_LENS); break;
        case 0xA435: t_text(t, e, m, SG_MF_LENS); break;           /* lens serial */
        default: break;
        }
    }
    if (which == 0) {
        size_t next = at + 2 + n * 12u;
        uint32_t ifd1 = t32(t, next);
        if (ifd1) ifd(t, ifd1, 1, m, depth + 1);
    }
}

void m_exif(const uint8_t *b, size_t n, sg_meta_t *m)
{
    if (n >= 6 && memcmp(b, "Exif\0\0", 6) == 0) {
        b += 6;
        n -= 6;
    }
    if (n < 8) return;
    tiff_t t = { .b = b, .n = n, .le = b[0] == 'I' };
    if (!(b[0] == 'I' && b[1] == 'I') && !(b[0] == 'M' && b[1] == 'M')) return;
    if (t16(&t, 2) != 42) return;
    ifd(&t, t32(&t, 4), 0, m, 0);
}

static const uint8_t *find(const uint8_t *h, size_t n, const char *needle)
{
    size_t k = strlen(needle);
    for (size_t i = 0; k && i + k <= n; i++) {
        if (h[i] == (uint8_t)needle[0] && memcmp(h + i, needle, k) == 0) return h + i;
    }
    return NULL;
}

void m_xmp(const uint8_t *x, size_t n, sg_meta_t *m)
{
    /* the position (exif:GPSLatitude="51,36.6N" or as an element) */
    const uint8_t *g = find(x, n, "GPSLatitude");
    if (g) {
        const uint8_t *v = g + 11;
        const uint8_t *end = x + n;
        while (v < end && (*v == '"' || *v == '=' || *v == '>' || *v == ' ')) v++;
        size_t k = 0;
        while (v + k < end && k < 24 && v[k] != '"' && v[k] != '<') k++;
        m_addn(m, SG_MF_LOCATION, (const char *)v, k);
    }
    m_add(m, SG_MF_XMP, "");
}

/* ======================================================================
 * JPEG: segment by segment; the scans' data as it comes
 * ====================================================================*/

enum { J_KEEP, J_META, J_SCAN, J_END, J_TRAIL };

typedef int (*j_cb)(void *ctx, int what, uint64_t off, uint64_t len, int marker);

/* the meta segments: every APP1 (EXIF, XMP), APP13 (IPTC), comments, the
 * APPn of makers and programs; kept: APP0 JFIF, APP2 ICC profile, APP14
 * Adobe (the colours), and everything not APPn */
static bool j_meta(const sg_meta_src_t *s, uint64_t off, uint32_t len, int marker)
{
    uint8_t id[12] = { 0 };
    m_read(s, off + 4, id, len >= 2 + 12 ? 12 : (len > 2 ? len - 2 : 0));
    if (marker == 0xE0) return memcmp(id, "JFIF\0", 5) != 0;           /* JFXX: a thumbnail */
    if (marker == 0xE2) return memcmp(id, "ICC_PROFILE\0", 12) != 0;    /* MPF: more pictures */
    if (marker == 0xEE) return memcmp(id, "Adobe", 5) != 0;
    if (marker == 0xFE) return true;
    return marker >= 0xE1 && marker <= 0xEF;
}

static int j_scan(const sg_meta_src_t *s, j_cb cb, void *ctx, m_br_t *bp);

static int j_walk(const sg_meta_src_t *s, j_cb cb, void *ctx)
{
    uint8_t h[4];
    if (m_read(s, 0, h, 2) || h[0] != 0xFF || h[1] != 0xD8) return SG_META_ERR_FORMAT;
    m_br_t *bp = calloc(1, sizeof(*bp));
    if (!bp) return SG_META_ERR_NOMEM;
    bp->s = s;
    int rc = j_scan(s, cb, ctx, bp);
    free(bp);
    return rc;
}

static int j_scan(const sg_meta_src_t *s, j_cb cb, void *ctx, m_br_t *bp)
{
    uint8_t h[4];
    int rc = cb(ctx, J_KEEP, 0, 2, 0xD8);
    uint64_t p = 2;
    while (!rc) {
        int a = m_byte(bp, p), b = m_byte(bp, p + 1);
        if (a != 0xFF || b < 0) return SG_META_ERR_FORMAT;
        if (b == 0xFF) {        /* fill */
            p++;
            continue;
        }
        if (b == 0xD9) {
            rc = cb(ctx, J_END, p, 2, b);
            if (!rc && p + 2 < s->size) rc = cb(ctx, J_TRAIL, p + 2, s->size - p - 2, 0);
            return rc;
        }
        if ((b >= 0xD0 && b <= 0xD7) || b == 0x01) {
            rc = cb(ctx, J_KEEP, p, 2, b);
            p += 2;
            continue;
        }
        if (m_read(s, p + 2, h, 2)) return SG_META_ERR_FORMAT;
        uint32_t len = m_be16(h);
        if (len < 2 || p + 2 + len > s->size) return SG_META_ERR_FORMAT;
        rc = cb(ctx, j_meta(s, p, len, b) ? J_META : J_KEEP, p, 2 + len, b);
        p += 2 + len;
        if (rc || b != 0xDA) continue;
        /* the scan's data up to the next marker that is not a restart or a
         * stuffed byte */
        uint64_t q = p;
        for (;;) {
            int c = m_byte(bp, q);
            if (c < 0) return SG_META_ERR_FORMAT;
            if (c == 0xFF) {
                int d = m_byte(bp, q + 1);
                if (d < 0) return SG_META_ERR_FORMAT;
                if (d != 0x00 && !(d >= 0xD0 && d <= 0xD7)) break;
                q += 2;
                continue;
            }
            q++;
        }
        rc = cb(ctx, J_SCAN, p, q - p, 0);
        p = q;
    }
    return rc;
}

typedef struct {
    const sg_meta_src_t *s;
    sg_meta_t *m;
    const sg_meta_out_t *o;
    crypto_hash_sha256_state *h;
    bool app_done;              /* the orientation's EXIF written */
} j_ctx_t;

static int j_read_cb(void *ctx, int what, uint64_t off, uint64_t len, int marker)
{
    j_ctx_t *c = ctx;
    if (what == J_TRAIL) {
        m_add(c->m, SG_MF_THUMBNAIL, "");      /* data after the picture: often more pictures */
        return 0;
    }
    if (what != J_META) return 0;
    if (marker == 0xFE) {
        uint8_t t[SG_META_VALUE_MAX];
        size_t k = len - 4 < sizeof(t) ? (size_t)(len - 4) : sizeof(t);
        if (!m_read(c->s, off + 4, t, k)) m_addn(c->m, SG_MF_COMMENT, (const char *)t, k);
        return 0;
    }
    if (marker == 0xED) {
        m_add(c->m, SG_MF_IPTC, "");
        return 0;
    }
    if (marker == 0xE1 && len <= 0x10000) {
        uint8_t *b = malloc((size_t)len);
        if (!b) return SG_META_ERR_NOMEM;
        int rc = m_read(c->s, off + 4, b, (size_t)len - 4);
        if (!rc) {
            if (len - 4 >= 6 && memcmp(b, "Exif\0\0", 6) == 0) m_exif(b, (size_t)len - 4, c->m);
            else if (find(b, (size_t)len - 4 < 64 ? (size_t)len - 4 : 64, "ns.adobe.com/x")) m_xmp(b, (size_t)len - 4, c->m);
            else m_add(c->m, SG_MF_TEXT, "");
        }
        sodium_memzero(b, (size_t)len);
        free(b);
        return rc;
    }
    if (marker == 0xE0 || marker == 0xE2) {
        m_add(c->m, SG_MF_THUMBNAIL, "");       /* JFXX, MPF */
        return 0;
    }
    m_add(c->m, marker >= 0xE3 && marker <= 0xEC ? SG_MF_MAKERNOTE : SG_MF_TEXT, "");
    return 0;
}

/* EXIF with the orientation only (big-endian, one IFD with one entry) */
static int j_orient_app(const sg_meta_out_t *o, int orientation)
{
    uint8_t a[2 + 2 + 6 + 8 + 2 + 12 + 4] = { 0xFF, 0xE1, 0, 34, 'E', 'x', 'i', 'f', 0, 0, 'M', 'M', 0, 42, 0, 0,
                                              0, 8, 0, 1, 0x01, 0x12, 0, 3, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0 };
    a[28] = 0;
    a[29] = (uint8_t)orientation;
    return m_put(o, a, sizeof(a));
}

static int j_clean_cb(void *ctx, int what, uint64_t off, uint64_t len, int marker)
{
    j_ctx_t *c = ctx;
    if (what == J_META || what == J_TRAIL) return 0;
    /* the orientation before the first segment that is not SOI or APP0 */
    if (!c->app_done && marker != 0xD8 && marker != 0xE0) {
        c->app_done = true;
        if (c->m->orientation > 1 && c->m->orientation <= 8) {
            int rc = j_orient_app(c->o, c->m->orientation);
            if (rc) return rc;
        }
    }
    return m_copy(c->s, off, len, c->o);
}

static int j_hash_cb(void *ctx, int what, uint64_t off, uint64_t len, int marker)
{
    (void)marker;
    j_ctx_t *c = ctx;
    if (what == J_META || what == J_TRAIL) return 0;
    return m_hash(c->h, c->s, off, len);
}

/* ======================================================================
 * PNG: chunk by chunk
 * ====================================================================*/

static bool png_meta(const uint8_t t[4])
{
    return !memcmp(t, "tEXt", 4) || !memcmp(t, "zTXt", 4) || !memcmp(t, "iTXt", 4) || !memcmp(t, "eXIf", 4) ||
           !memcmp(t, "tIME", 4);
}

typedef int (*chunk_cb)(void *ctx, const uint8_t type[4], uint64_t off, uint64_t len, bool meta);

static int png_walk(const sg_meta_src_t *s, chunk_cb cb, void *ctx)
{
    uint8_t h[8];
    if (m_read(s, 0, h, 8) || memcmp(h, "\x89PNG\r\n\x1a\n", 8)) return SG_META_ERR_FORMAT;
    int rc = cb(ctx, (const uint8_t *)"\x89PNG", 0, 8, false);
    uint64_t p = 8;
    while (!rc && p < s->size) {
        if (m_read(s, p, h, 8)) return SG_META_ERR_FORMAT;
        uint64_t len = m_be32(h);
        if (p + 12 + len > s->size) return SG_META_ERR_FORMAT;
        rc = cb(ctx, h + 4, p, 12 + len, png_meta(h + 4));
        p += 12 + len;
        if (!memcmp(h + 4, "IEND", 4)) break;
    }
    return rc;
}

typedef struct {
    const sg_meta_src_t *s;
    sg_meta_t *m;
    const sg_meta_out_t *o;
    crypto_hash_sha256_state *h;
    bool webp;
} c_ctx_t;

static int png_read_cb(void *ctx, const uint8_t type[4], uint64_t off, uint64_t len, bool meta)
{
    c_ctx_t *c = ctx;
    if (!meta) return 0;
    uint64_t dl = len - 12;
    if (!memcmp(type, "tIME", 4)) {
        uint8_t d[7];
        if (dl >= 7 && !m_read(c->s, off + 8, d, 7)) {
            char t[24];
            snprintf(t, sizeof(t), "%04u-%02u-%02u %02u:%02u", m_be16(d), d[2], d[3], d[4], d[5]);
            m_add(c->m, SG_MF_MODIFIED, t);
        }
        return 0;
    }
    if (dl > META_PART_MAX) return SG_META_ERR_TOO_LARGE;
    uint8_t *b = malloc(dl ? (size_t)dl : 1);
    if (!b) return SG_META_ERR_NOMEM;
    int rc = m_read(c->s, off + 8, b, (size_t)dl);
    if (!rc) {
        if (!memcmp(type, "eXIf", 4)) {
            m_exif(b, (size_t)dl, c->m);
        } else {
            size_t kl = strnlen((const char *)b, (size_t)dl);
            if (kl >= 17 && !memcmp(b, "XML:com.adobe.xmp", 17)) {
                m_xmp(b, (size_t)dl, c->m);
            } else {
                /* "Key: text" (zTXt's text is compressed: the key only) */
                char t[SG_META_VALUE_MAX];
                size_t tl = 0;
                if (!memcmp(type, "tEXt", 4) && kl + 1 < dl) tl = (size_t)dl - kl - 1;
                int n = snprintf(t, sizeof(t), "%.*s%s", (int)(kl < 40 ? kl : 40), (const char *)b, tl ? ": " : "");
                if (n > 0 && (size_t)n < sizeof(t)) {
                    size_t k = tl < sizeof(t) - (size_t)n - 1 ? tl : sizeof(t) - (size_t)n - 1;
                    memcpy(t + n, b + kl + 1, k);
                    t[n + k] = '\0';
                }
                sg_meta_field_t f = SG_MF_TEXT;
                if (kl == 6 && !memcmp(b, "Author", 6)) f = SG_MF_AUTHOR;
                else if (kl == 8 && !memcmp(b, "Software", 8)) f = SG_MF_SOFTWARE;
                else if (kl == 13 && !memcmp(b, "Creation Time", 13)) f = SG_MF_CREATED;
                else if (kl == 9 && !memcmp(b, "Copyright", 9)) f = SG_MF_COPYRIGHT;
                else if (kl == 5 && !memcmp(b, "Title", 5)) f = SG_MF_TITLE;
                else if (kl == 7 && !memcmp(b, "Comment", 7)) f = SG_MF_COMMENT;
                m_add(c->m, f, t);
            }
        }
    }
    sodium_memzero(b, (size_t)dl);
    free(b);
    return rc;
}

static int chunk_clean_cb(void *ctx, const uint8_t type[4], uint64_t off, uint64_t len, bool meta)
{
    (void)type;
    c_ctx_t *c = ctx;
    return meta ? 0 : m_copy(c->s, off, len, c->o);
}

static int chunk_hash_cb(void *ctx, const uint8_t type[4], uint64_t off, uint64_t len, bool meta)
{
    c_ctx_t *c = ctx;
    if (meta) return 0;
    if (c->webp && !memcmp(type, "VP8X", 4) && len >= 9) {
        /* its flags say whether EXIF and XMP follow: those two bits out */
        uint8_t h[9];
        if (m_read(c->s, off, h, 9)) return SG_META_ERR_IO;
        h[8] &= (uint8_t)~0x0C;
        crypto_hash_sha256_update(c->h, h, 9);
        return m_hash(c->h, c->s, off + 9, len - 9);
    }
    if (c->webp && !memcmp(type, "RIFF", 4)) {
        /* its size changes: only "WEBP" */
        crypto_hash_sha256_update(c->h, (const uint8_t *)"WEBP", 4);
        return 0;
    }
    return m_hash(c->h, c->s, off, len);
}

/* ======================================================================
 * WebP: RIFF chunks
 * ====================================================================*/

static int webp_walk(const sg_meta_src_t *s, chunk_cb cb, void *ctx)
{
    uint8_t h[12];
    if (m_read(s, 0, h, 12) || memcmp(h, "RIFF", 4) || memcmp(h + 8, "WEBP", 4)) return SG_META_ERR_FORMAT;
    uint64_t end = 8 + (uint64_t)m_le32(h + 4);
    if (end > s->size) end = s->size;
    int rc = cb(ctx, (const uint8_t *)"RIFF", 0, 12, false);
    uint64_t p = 12;
    while (!rc && p + 8 <= end) {
        if (m_read(s, p, h, 8)) return SG_META_ERR_FORMAT;
        uint64_t len = 8 + (uint64_t)m_le32(h + 4);
        len += len & 1;
        if (p + len > end) return SG_META_ERR_FORMAT;
        bool meta = !memcmp(h, "EXIF", 4) || !memcmp(h, "XMP ", 4);
        rc = cb(ctx, h, p, len, meta);
        p += len;
    }
    return rc;
}

static int webp_read_cb(void *ctx, const uint8_t type[4], uint64_t off, uint64_t len, bool meta)
{
    c_ctx_t *c = ctx;
    if (!meta) return 0;
    if (len - 8 > META_PART_MAX) return SG_META_ERR_TOO_LARGE;
    uint8_t *b = malloc((size_t)len);
    if (!b) return SG_META_ERR_NOMEM;
    int rc = m_read(c->s, off + 8, b, (size_t)len - 8);
    if (!rc) {
        if (!memcmp(type, "EXIF", 4)) m_exif(b, (size_t)len - 8, c->m);
        else m_xmp(b, (size_t)len - 8, c->m);
    }
    sodium_memzero(b, (size_t)len);
    free(b);
    return rc;
}

/* the clean WebP: its RIFF size and the VP8X flags as they are now */
typedef struct {
    c_ctx_t c;
    uint64_t kept;
} webp_clean_t;

static int webp_size_cb(void *ctx, const uint8_t type[4], uint64_t off, uint64_t len, bool meta)
{
    (void)type;
    (void)off;
    webp_clean_t *w = ctx;
    if (!meta) w->kept += len;
    return 0;
}

static int webp_clean_cb(void *ctx, const uint8_t type[4], uint64_t off, uint64_t len, bool meta)
{
    webp_clean_t *w = ctx;
    if (meta) return 0;
    if (!memcmp(type, "RIFF", 4)) {
        uint8_t h[12] = { 'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'E', 'B', 'P' };
        uint32_t n = (uint32_t)(w->kept - 8);
        h[4] = (uint8_t)n;
        h[5] = (uint8_t)(n >> 8);
        h[6] = (uint8_t)(n >> 16);
        h[7] = (uint8_t)(n >> 24);
        return m_put(w->c.o, h, 12);
    }
    if (!memcmp(type, "VP8X", 4) && len >= 9) {
        uint8_t h[9];
        if (m_read(w->c.s, off, h, 9)) return SG_META_ERR_IO;
        h[8] &= (uint8_t)~0x0C;
        int rc = m_put(w->c.o, h, 9);
        return rc ? rc : m_copy(w->c.s, off + 9, len - 9, w->c.o);
    }
    return m_copy(w->c.s, off, len, w->c.o);
}

/* ======================================================================
 * GIF: blocks; comments and the XMP application extension are details
 * ====================================================================*/

typedef int (*gif_cb)(void *ctx, uint64_t off, uint64_t len, int what);    /* 0 keep, 1 comment, 2 XMP */

static int gif_sub(m_br_t *br, uint64_t *p)
{
    for (;;) {
        int n = m_byte(br, *p);
        if (n < 0) return SG_META_ERR_FORMAT;
        *p += 1 + (uint64_t)n;
        if (n == 0) return 0;
    }
}

static int gif_walk(const sg_meta_src_t *s, gif_cb cb, void *ctx)
{
    uint8_t h[13];
    if (m_read(s, 0, h, 13) || memcmp(h, "GIF8", 4)) return SG_META_ERR_FORMAT;
    uint64_t p = 13;
    if (h[10] & 0x80) p += 3u << ((h[10] & 7) + 1);
    int rc = cb(ctx, 0, p, 0);
    m_br_t *br = calloc(1, sizeof(*br));
    if (!br) return SG_META_ERR_NOMEM;
    br->s = s;
    while (!rc) {
        int b = m_byte(br, p);
        if (b < 0) {
            rc = SG_META_ERR_FORMAT;
            break;
        }
        uint64_t q = p;
        int what = 0;
        if (b == 0x3B) {
            rc = cb(ctx, p, 1, 0);
            break;
        } else if (b == 0x21) {
            int label = m_byte(br, p + 1);
            q = p + 2;
            if (label == 0xFE) {
                what = 1;
            } else if (label == 0xFF) {
                uint8_t id[12];
                if (m_read(s, p + 2, id, 12)) {
                    rc = SG_META_ERR_FORMAT;
                    break;
                }
                if (id[0] == 11 && !memcmp(id + 1, "XMP DataXMP", 11)) what = 2;
            }
            if (gif_sub(br, &q)) {
                rc = SG_META_ERR_FORMAT;
                break;
            }
        } else if (b == 0x2C) {
            uint8_t d[10];
            if (m_read(s, p, d, 10)) {
                rc = SG_META_ERR_FORMAT;
                break;
            }
            q = p + 10;
            if (d[9] & 0x80) q += 3u << ((d[9] & 7) + 1);
            q++;            /* the LZW code size */
            if (gif_sub(br, &q)) {
                rc = SG_META_ERR_FORMAT;
                break;
            }
        } else {
            rc = SG_META_ERR_FORMAT;
            break;
        }
        rc = cb(ctx, p, q - p, what);
        p = q;
    }
    free(br);
    return rc;
}

static int gif_read_cb(void *ctx, uint64_t off, uint64_t len, int what)
{
    c_ctx_t *c = ctx;
    if (what == 2) {
        m_add(c->m, SG_MF_XMP, "");
    } else if (what == 1) {
        uint8_t t[SG_META_VALUE_MAX + 1];
        size_t k = len - 3 < SG_META_VALUE_MAX ? (size_t)(len - 3) : SG_META_VALUE_MAX;
        if (!m_read(c->s, off + 3, t, k)) m_addn(c->m, SG_MF_COMMENT, (const char *)t, k);
    }
    return 0;
}

static int gif_clean_cb(void *ctx, uint64_t off, uint64_t len, int what)
{
    c_ctx_t *c = ctx;
    return what ? 0 : m_copy(c->s, off, len, c->o);
}

static int gif_hash_cb(void *ctx, uint64_t off, uint64_t len, int what)
{
    c_ctx_t *c = ctx;
    return what ? 0 : m_hash(c->h, c->s, off, len);
}

/* ======================================================================
 * MP3: ID3v2 at the start, ID3v1 at the end
 * ====================================================================*/

static void mp3_span(const sg_meta_src_t *s, uint64_t *start, uint64_t *end, uint8_t *ver)
{
    uint8_t h[10];
    *start = 0;
    *end = s->size;
    *ver = 0;
    if (!m_read(s, 0, h, 10) && !memcmp(h, "ID3", 3)) {
        uint64_t n = (uint64_t)(h[6] & 0x7F) << 21 | (h[7] & 0x7F) << 14 | (h[8] & 0x7F) << 7 | (h[9] & 0x7F);
        *start = 10 + n + ((h[5] & 0x10) ? 10 : 0);
        if (*start > s->size) *start = s->size;
        *ver = h[3];
    }
    if (s->size >= *start + 128 && !m_read(s, s->size - 128, h, 3) && !memcmp(h, "TAG", 3)) *end = s->size - 128;
}

/* a text frame's text: its encoding byte, then Latin-1, UTF-16 or UTF-8 */
static void id3_text(sg_meta_t *m, sg_meta_field_t f, const uint8_t *v, size_t n)
{
    if (!n) return;
    uint8_t enc = v[0];
    v++;
    n--;
    char t[SG_META_VALUE_MAX];
    size_t k = 0;
    if (enc == 1 || enc == 2) {
        bool le = enc == 1 && n >= 2 && v[0] == 0xFF;
        size_t i = enc == 1 && n >= 2 && (v[0] == 0xFF || v[0] == 0xFE) ? 2 : 0;
        if (enc == 1 && n >= 2 && v[0] == 0xFE) le = false;
        for (; i + 1 < n && k + 4 < sizeof(t); i += 2) {
            unsigned c = le ? (unsigned)(v[i] | v[i + 1] << 8) : (unsigned)(v[i] << 8 | v[i + 1]);
            if (!c) break;
            if (c < 0x80) {
                t[k++] = (char)c;
            } else if (c < 0x800) {
                t[k++] = (char)(0xC0 | c >> 6);
                t[k++] = (char)(0x80 | (c & 0x3F));
            } else {
                t[k++] = (char)(0xE0 | c >> 12);
                t[k++] = (char)(0x80 | ((c >> 6) & 0x3F));
                t[k++] = (char)(0x80 | (c & 0x3F));
            }
        }
    } else if (enc == 0) {
        for (size_t i = 0; i < n && v[i] && k + 3 < sizeof(t); i++) {
            if (v[i] < 0x80) {
                t[k++] = (char)v[i];
            } else {
                t[k++] = (char)(0xC0 | v[i] >> 6);
                t[k++] = (char)(0x80 | (v[i] & 0x3F));
            }
        }
    } else {
        for (size_t i = 0; i < n && v[i] && k + 1 < sizeof(t); i++) t[k++] = (char)v[i];
    }
    m_addn(m, f, t, k);
}

static int mp3_read(const sg_meta_src_t *s, sg_meta_t *m)
{
    uint64_t start, end;
    uint8_t ver;
    mp3_span(s, &start, &end, &ver);
    if (start > 10) {
        if (start > META_PART_MAX) return SG_META_ERR_TOO_LARGE;
        uint8_t *b = malloc((size_t)start);
        if (!b) return SG_META_ERR_NOMEM;
        int rc = m_read(s, 0, b, (size_t)start);
        size_t p = 10, idl = ver == 2 ? 3 : 4, hl = ver == 2 ? 6 : 10;
        while (!rc && p + hl <= start && b[p]) {
            size_t n = ver == 2 ? (size_t)(b[p + 3] << 16 | b[p + 4] << 8 | b[p + 5])
                     : ver >= 4 ? (size_t)((b[p + 4] & 0x7F) << 21 | (b[p + 5] & 0x7F) << 14 | (b[p + 6] & 0x7F) << 7 | (b[p + 7] & 0x7F))
                     : m_be32(b + p + 4);
            if (p + hl + n > start) break;
            const char *id = (const char *)b + p;
            const uint8_t *v = b + p + hl;
            if (idl == 4) {
                if (!memcmp(id, "TIT2", 4)) id3_text(m, SG_MF_TITLE, v, n);
                else if (!memcmp(id, "TPE1", 4) || !memcmp(id, "TPE2", 4) || !memcmp(id, "TCOM", 4) || !memcmp(id, "TOLY", 4) ||
                         !memcmp(id, "TEXT", 4))
                    id3_text(m, SG_MF_AUTHOR, v, n);
                else if (!memcmp(id, "TYER", 4) || !memcmp(id, "TDRC", 4) || !memcmp(id, "TDAT", 4))
                    id3_text(m, SG_MF_CREATED, v, n);
                else if (!memcmp(id, "TSSE", 4) || !memcmp(id, "TENC", 4)) id3_text(m, SG_MF_SOFTWARE, v, n);
                else if (!memcmp(id, "TCOP", 4)) id3_text(m, SG_MF_COPYRIGHT, v, n);
                else if (!memcmp(id, "APIC", 4)) m_add(m, SG_MF_THUMBNAIL, "");
                else if (!memcmp(id, "COMM", 4)) m_add(m, SG_MF_COMMENT, "");
                else if (id[0] == 'T') id3_text(m, SG_MF_TEXT, v, n);
                else m_add(m, SG_MF_TEXT, "");
            } else {
                m_add(m, SG_MF_TEXT, "");
            }
            p += hl + n;
        }
        sodium_memzero(b, (size_t)start);
        free(b);
        if (rc) return rc;
        if (m->n == 0) m_add(m, SG_MF_TEXT, "");      /* a tag block is a detail, even empty */
    }
    if (end < s->size) {
        uint8_t v[128];
        if (!m_read(s, end, v, 128)) {
            m_addn(m, SG_MF_TITLE, (const char *)v + 3, 30);
            m_addn(m, SG_MF_AUTHOR, (const char *)v + 33, 30);
            m_addn(m, SG_MF_CREATED, (const char *)v + 93, 4);
            m_add(m, SG_MF_TEXT, "ID3v1");
        }
    }
    return 0;
}

/* ======================================================================
 * RTF: the {\info ...} group
 * ====================================================================*/

static int rtf_scan(const sg_meta_src_t *s, uint64_t *at, uint64_t *len, m_br_t *br);

static int rtf_info(const sg_meta_src_t *s, uint64_t *at, uint64_t *len)
{
    m_br_t *br = calloc(1, sizeof(*br));
    if (!br) return SG_META_ERR_NOMEM;
    br->s = s;
    int rc = rtf_scan(s, at, len, br);
    free(br);
    return rc;
}

static int rtf_scan(const sg_meta_src_t *s, uint64_t *at, uint64_t *len, m_br_t *br)
{
    *len = 0;
    for (uint64_t p = 0; p + 6 <= s->size; p++) {
        if (m_byte(br, p) != '{') continue;
        uint8_t t[6];
        if (m_read(s, p, t, 6)) return SG_META_ERR_IO;
        if (memcmp(t, "{\\info", 6) != 0) continue;
        int depth = 0;
        for (uint64_t q = p; q < s->size; q++) {
            int c = m_byte(br, q);
            if (c == '\\') {
                q++;
                continue;
            }
            if (c == '{') depth++;
            if (c == '}' && --depth == 0) {
                *at = p;
                *len = q + 1 - p;
                return 0;
            }
        }
        return SG_META_ERR_FORMAT;
    }
    return 0;
}

static int rtf_read(const sg_meta_src_t *s, sg_meta_t *m)
{
    uint64_t at = 0, len = 0;
    int rc = rtf_info(s, &at, &len);
    if (rc || !len) return rc;
    if (len > META_PART_MAX) return SG_META_ERR_TOO_LARGE;
    char *b = malloc((size_t)len + 1);
    if (!b) return SG_META_ERR_NOMEM;
    rc = m_read(s, at, b, (size_t)len);
    b[len] = '\0';
    static const struct {
        const char *k;
        sg_meta_field_t f;
    } keys[] = { { "{\\author ", SG_MF_AUTHOR }, { "{\\operator ", SG_MF_LAST_BY }, { "{\\company ", SG_MF_COMPANY },
                 { "{\\manager ", SG_MF_MANAGER }, { "{\\title ", SG_MF_TITLE }, { "{\\subject ", SG_MF_SUBJECT },
                 { "{\\keywords ", SG_MF_KEYWORDS }, { "{\\doccomm ", SG_MF_COMMENT } };
    for (size_t i = 0; !rc && i < sizeof(keys) / sizeof(keys[0]); i++) {
        const char *p = strstr(b, keys[i].k);
        if (!p) continue;
        p += strlen(keys[i].k);
        const char *e = strchr(p, '}');
        if (e) m_addn(m, keys[i].f, p, (size_t)(e - p));
    }
    if (strstr(b, "{\\creatim")) m_add(m, SG_MF_CREATED, "");
    if (strstr(b, "{\\revtim")) m_add(m, SG_MF_MODIFIED, "");
    if (!m->n) m_add(m, SG_MF_TEXT, "");        /* an info group is a detail */
    sodium_memzero(b, (size_t)len);
    free(b);
    return rc;
}

/* ======================================================================
 * PDF and HEIF: read, not cleaned
 * ====================================================================*/

/* a literal (...) or hex <...> string after a key, as text */
static void pdf_value(const uint8_t *b, size_t n, size_t p, sg_meta_t *m, sg_meta_field_t f)
{
    while (p < n && (b[p] == ' ' || b[p] == '\r' || b[p] == '\n')) p++;
    char t[SG_META_VALUE_MAX];
    size_t k = 0;
    if (p < n && b[p] == '(') {
        int depth = 1;
        bool utf16 = p + 2 < n && b[p + 1] == 0xFE && b[p + 2] == 0xFF;
        for (p += utf16 ? 3 : 1; p < n && depth && k + 1 < sizeof(t); p++) {
            uint8_t c = b[p];
            if (c == '\\' && p + 1 < n) c = b[++p];
            else if (c == '(') depth++;
            else if (c == ')' && --depth == 0) break;
            if (utf16 && c == 0) continue;
            t[k++] = (char)(c < 0x80 ? c : '?');
        }
    } else if (p < n && b[p] == '<') {
        for (p++; p + 1 < n && b[p] != '>' && k + 1 < sizeof(t); p += 2) {
            char hx[3] = { (char)b[p], (char)b[p + 1], 0 };
            unsigned c = (unsigned)strtoul(hx, NULL, 16);
            if (c && c < 0x80 && c != 0xFE && c != 0xFF) t[k++] = (char)c;
        }
    } else {
        return;
    }
    m_addn(m, f, t, k);
}

static int pdf_read(const sg_meta_src_t *s, sg_meta_t *m)
{
    static const struct {
        const char *k;
        sg_meta_field_t f;
    } keys[] = { { "/Author", SG_MF_AUTHOR }, { "/Creator", SG_MF_SOFTWARE }, { "/Producer", SG_MF_SOFTWARE },
                 { "/Title", SG_MF_TITLE }, { "/Subject", SG_MF_SUBJECT }, { "/Keywords", SG_MF_KEYWORDS },
                 { "/CreationDate", SG_MF_CREATED }, { "/ModDate", SG_MF_MODIFIED } };
    bool objstm = false;
    uint8_t *b = malloc(65536 + 256);
    if (!b) return SG_META_ERR_NOMEM;
    for (uint64_t off = 0; off < s->size; off += 65536) {
        size_t n = s->size - off < 65536 + 256 ? (size_t)(s->size - off) : 65536 + 256;
        if (m_read(s, off, b, n)) {
            free(b);
            return SG_META_ERR_IO;
        }
        size_t lim = n > 65536 ? 65536 : n;
        for (size_t i = 0; i < lim; i++) {
            if (b[i] == '/') {
                for (size_t k = 0; k < sizeof(keys) / sizeof(keys[0]); k++) {
                    size_t kl = strlen(keys[k].k);
                    if (i + kl < n && !memcmp(b + i, keys[k].k, kl) && (b[i + kl] == '(' || b[i + kl] == '<' ||
                                                                         b[i + kl] == ' '))
                        pdf_value(b, n, i + kl, m, keys[k].f);
                }
                if (i + 7 < n && !memcmp(b + i, "/ObjStm", 7)) objstm = true;
            } else if (b[i] == '<' && i + 10 < n && !memcmp(b + i, "<x:xmpmeta", 10)) {
                m_add(m, SG_MF_XMP, "");
            }
        }
    }
    sodium_memzero(b, 65536 + 256);
    free(b);
    /* details may sit in compressed object streams: nothing found there
     * is not "clean" */
    if (objstm && !m->n) m->readable = false;
    return 0;
}

static int heif_read(const sg_meta_src_t *s, sg_meta_t *m)
{
    uint8_t *b = malloc(65536 + 64);
    if (!b) return SG_META_ERR_NOMEM;
    int rc = 0;
    for (uint64_t off = 0; !rc && off < s->size; off += 65536) {
        size_t n = s->size - off < 65536 + 64 ? (size_t)(s->size - off) : 65536 + 64;
        if (m_read(s, off, b, n)) {
            rc = SG_META_ERR_IO;
            break;
        }
        for (size_t i = 0; i < (n > 65536 ? 65536 : n); i++) {
            if (b[i] == 'E' && i + 10 <= n && !memcmp(b + i, "Exif\0\0", 6) &&
                (!memcmp(b + i + 6, "MM\0*", 4) || !memcmp(b + i + 6, "II*\0", 4))) {
                /* the EXIF item (to 64 KB) */
                size_t len = 65536;
                if (off + i + len > s->size) len = (size_t)(s->size - off - i);
                uint8_t *e = malloc(len);
                if (e && !m_read(s, off + i, e, len)) m_exif(e, len, m);
                if (e) {
                    sodium_memzero(e, len);
                    free(e);
                }
            } else if (b[i] == '<' && i + 10 <= n && !memcmp(b + i, "<x:xmpmeta", 10)) {
                m_add(m, SG_MF_XMP, "");
            }
        }
    }
    sodium_memzero(b, 65536 + 64);
    free(b);
    return rc;
}

/* ======================================================================
 * the API
 * ====================================================================*/

bool sg_meta_cleanable(sg_ftype_t t)
{
    switch (t) {
    case SG_FT_JPEG:
    case SG_FT_PNG:
    case SG_FT_WEBP:
    case SG_FT_GIF:
    case SG_FT_MP4:
    case SG_FT_M4A:
    case SG_FT_MP3:
    case SG_FT_DOCX:
    case SG_FT_XLSX:
    case SG_FT_PPTX:
    case SG_FT_ODF:
    case SG_FT_RTF:
        return true;
    default:
        return false;
    }
}

int sg_meta_read(sg_ftype_t t, const sg_meta_src_t *src, sg_meta_t *m)
{
    if (!src || !m) return SG_META_ERR_ARG;
    memset(m, 0, sizeof(*m));
    m->readable = true;
    m->can_clean = sg_meta_cleanable(t);
    int rc;
    j_ctx_t j = { .s = src, .m = m };
    c_ctx_t c = { .s = src, .m = m };
    switch (t) {
    case SG_FT_JPEG: rc = j_walk(src, j_read_cb, &j); break;
    case SG_FT_PNG: rc = png_walk(src, png_read_cb, &c); break;
    case SG_FT_WEBP: rc = webp_walk(src, webp_read_cb, &c); break;
    case SG_FT_GIF: rc = gif_walk(src, gif_read_cb, &c); break;
    case SG_FT_MP3: rc = mp3_read(src, m); break;
    case SG_FT_RTF: rc = rtf_read(src, m); break;
    case SG_FT_PDF: rc = pdf_read(src, m); break;
    case SG_FT_HEIF: rc = heif_read(src, m); break;
    case SG_FT_MP4:
    case SG_FT_M4A: rc = m_mp4_read(src, m); break;
    case SG_FT_DOCX:
    case SG_FT_XLSX:
    case SG_FT_PPTX:
    case SG_FT_ODF: rc = m_zip_read(t, src, m); break;
    case SG_FT_TEXT: rc = 0; break;        /* plain text carries nothing hidden */
    default: rc = SG_META_ERR_UNSUPPORTED; break;
    }
    if (rc) {
        /* not read (an unknown type, a damaged file): never clean */
        m->readable = false;
        m->can_clean = false;
    }
    m_finish(m);
    return rc;
}

int sg_meta_clean(sg_ftype_t t, const sg_meta_src_t *src, const sg_meta_out_t *out)
{
    if (!src || !out) return SG_META_ERR_ARG;
    if (!sg_meta_cleanable(t)) return SG_META_ERR_UNSUPPORTED;
    switch (t) {
    case SG_FT_JPEG: {
        sg_meta_t *m = calloc(1, sizeof(*m));
        if (!m) return SG_META_ERR_NOMEM;
        j_ctx_t r = { .s = src, .m = m };
        int rc = j_walk(src, j_read_cb, &r);        /* the orientation to keep */
        j_ctx_t c = { .s = src, .m = m, .o = out };
        if (!rc) rc = j_walk(src, j_clean_cb, &c);
        sodium_memzero(m, sizeof(*m));
        free(m);
        return rc;
    }
    case SG_FT_PNG: {
        c_ctx_t c = { .s = src, .o = out };
        return png_walk(src, chunk_clean_cb, &c);
    }
    case SG_FT_WEBP: {
        webp_clean_t w = { .c = { .s = src, .o = out } };
        int rc = webp_walk(src, webp_size_cb, &w);
        return rc ? rc : webp_walk(src, webp_clean_cb, &w);
    }
    case SG_FT_GIF: {
        c_ctx_t c = { .s = src, .o = out };
        return gif_walk(src, gif_clean_cb, &c);
    }
    case SG_FT_MP3: {
        uint64_t start, end;
        uint8_t ver;
        mp3_span(src, &start, &end, &ver);
        return m_copy(src, start, end - start, out);
    }
    case SG_FT_RTF: {
        uint64_t at = 0, len = 0;
        int rc = rtf_info(src, &at, &len);
        if (rc) return rc;
        if (!len) return m_copy(src, 0, src->size, out);
        rc = m_copy(src, 0, at, out);
        return rc ? rc : m_copy(src, at + len, src->size - at - len, out);
    }
    case SG_FT_MP4:
    case SG_FT_M4A: return m_mp4_clean(src, out);
    default: return m_zip_clean(t, src, out);
    }
}

int sg_meta_content_hash(sg_ftype_t t, const sg_meta_src_t *src, uint8_t hash[32])
{
    if (!src || !hash) return SG_META_ERR_ARG;
    crypto_hash_sha256_state h;
    crypto_hash_sha256_init(&h);
    int rc;
    j_ctx_t j = { .s = src, .h = &h };
    c_ctx_t c = { .s = src, .h = &h };
    switch (t) {
    case SG_FT_JPEG: rc = j_walk(src, j_hash_cb, &j); break;
    case SG_FT_PNG: rc = png_walk(src, chunk_hash_cb, &c); break;
    case SG_FT_WEBP:
        c.webp = true;
        rc = webp_walk(src, chunk_hash_cb, &c);
        break;
    case SG_FT_GIF: rc = gif_walk(src, gif_hash_cb, &c); break;
    case SG_FT_MP3: {
        uint64_t start, end;
        uint8_t ver;
        mp3_span(src, &start, &end, &ver);
        rc = m_hash(&h, src, start, end - start);
        break;
    }
    case SG_FT_RTF: {
        uint64_t at = 0, len = 0;
        rc = rtf_info(src, &at, &len);
        if (!rc) rc = m_hash(&h, src, 0, len ? at : src->size);
        if (!rc && len) rc = m_hash(&h, src, at + len, src->size - at - len);
        break;
    }
    case SG_FT_MP4:
    case SG_FT_M4A: rc = m_mp4_hash(src, &h); break;
    case SG_FT_DOCX:
    case SG_FT_XLSX:
    case SG_FT_PPTX:
    case SG_FT_ODF: rc = m_zip_hash(t, src, &h); break;
    default: rc = m_hash(&h, src, 0, src->size); break;
    }
    crypto_hash_sha256_final(&h, hash);
    return rc;
}
