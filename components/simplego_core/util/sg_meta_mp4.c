/**
 * SimpleGo - sg_meta_mp4.c
 * Phone 18 addendum 4: the details of an ISO media file (MP4, MOV, M4V,
 * M4A): user data (udta: location ©xyz, make, model, software, ...), the
 * metadata boxes (meta: iTunes ilst, QuickTime keys), XMP (uuid) and the
 * creation and modification times of the movie, its tracks and media.
 *
 * Cleaning changes no offset: a metadata box becomes a "free" box of the
 * same size with zeros in it, the times become 0. The media data and the
 * sample tables stay where they are, byte for byte, so a file of any size
 * is cleaned as it streams past.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "sg_meta_int.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RANGES_MAX 96

enum { R_FREE, R_ZERO, R_SKIP };     /* a box made free, bytes zeroed, an existing free box */

typedef struct {
    uint64_t off, len;
    uint8_t kind;
    uint8_t hdr;                     /* R_FREE: the header's length (8 or 16) */
} range_t;

typedef struct {
    const sg_meta_src_t *s;
    sg_meta_t *m;                    /* reading: the details */
    range_t r[RANGES_MAX];
    int n;
    bool full;                       /* more ranges than fit: not cleaned */
    char keys[32][48];               /* a QuickTime meta's key names */
    int nkeys;
} mp4_t;

static const uint8_t XMP_UUID[16] = { 0xBE, 0x7A, 0xCF, 0xCB, 0x97, 0xA9, 0x42, 0xE8,
                                      0x9C, 0x71, 0x99, 0x94, 0x91, 0xE3, 0xAF, 0xAC };

static void range(mp4_t *c, uint64_t off, uint64_t len, int kind, int hdr)
{
    if (c->n >= RANGES_MAX) {
        c->full = true;
        return;
    }
    c->r[c->n++] = (range_t){ off, len, (uint8_t)kind, (uint8_t)hdr };
}

/* MP4 time (seconds since 1904) as a date */
static void mp4_date(sg_meta_t *m, sg_meta_field_t f, uint64_t t)
{
    if (!t || !m) return;
    int64_t u = (int64_t)t - 2082844800LL;     /* to 1970 */
    if (u < 0) return;
    int64_t days = u / 86400, rem = u % 86400;
    /* civil from days (Howard Hinnant) */
    int64_t z = days + 719468, era = z / 146097, doe = z - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365, y = yoe + era * 400;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    int d = (int)(doy - (153 * mp + 2) / 5 + 1), mo = (int)(mp < 10 ? mp + 3 : mp - 9);
    if (mo <= 2) y++;
    char s[24];
    snprintf(s, sizeof(s), "%04d-%02d-%02d %02d:%02d", (int)y, mo, d, (int)(rem / 3600), (int)(rem % 3600 / 60));
    m_add(m, f, s);
}

/* "+51.6100+007.2000+010.000/" -> "51.61° N, 7.20° E" */
static void iso6709(sg_meta_t *m, const char *v, size_t n)
{
    char t[40];
    size_t k = n < sizeof(t) - 1 ? n : sizeof(t) - 1;
    memcpy(t, v, k);
    t[k] = '\0';
    char *e = NULL;
    double lat = strtod(t, &e);
    double lon = e && (*e == '+' || *e == '-') ? strtod(e, NULL) : 0;
    if (e && e != t) {
        char s[48];
        snprintf(s, sizeof(s), "%.2f\xC2\xB0 %c, %.2f\xC2\xB0 %c", lat < 0 ? -lat : lat, lat < 0 ? 'S' : 'N',
                 lon < 0 ? -lon : lon, lon < 0 ? 'W' : 'E');
        m_add(m, SG_MF_LOCATION, s);
    } else {
        m_add(m, SG_MF_LOCATION, "");
    }
}

static sg_meta_field_t tag_field(const uint8_t t[4])
{
    if (!memcmp(t, "\xA9xyz", 4)) return SG_MF_LOCATION;
    if (!memcmp(t, "\xA9mak", 4)) return SG_MF_MAKE;
    if (!memcmp(t, "\xA9mod", 4)) return SG_MF_MODEL;
    if (!memcmp(t, "\xA9swr", 4) || !memcmp(t, "\xA9too", 4) || !memcmp(t, "\xA9" "enc", 4)) return SG_MF_SOFTWARE;
    if (!memcmp(t, "\xA9" "day", 4)) return SG_MF_CREATED;
    if (!memcmp(t, "\xA9nam", 4)) return SG_MF_TITLE;
    if (!memcmp(t, "\xA9" "ART", 4) || !memcmp(t, "aART", 4) || !memcmp(t, "\xA9wrt", 4) || !memcmp(t, "\xA9" "aut", 4))
        return SG_MF_AUTHOR;
    if (!memcmp(t, "\xA9" "cmt", 4) || !memcmp(t, "\xA9" "des", 4) || !memcmp(t, "desc", 4)) return SG_MF_COMMENT;
    if (!memcmp(t, "cprt", 4) || !memcmp(t, "\xA9" "cpy", 4)) return SG_MF_COPYRIGHT;
    if (!memcmp(t, "covr", 4)) return SG_MF_THUMBNAIL;
    return SG_MF_TEXT;
}

static sg_meta_field_t key_field(const char *k)
{
    const char *d = strrchr(k, '.');
    d = d ? d + 1 : k;
    if (strstr(k, "location")) return SG_MF_LOCATION;
    if (!strcmp(d, "make")) return SG_MF_MAKE;
    if (!strcmp(d, "model")) return SG_MF_MODEL;
    if (!strcmp(d, "software")) return SG_MF_SOFTWARE;
    if (!strcmp(d, "creationdate")) return SG_MF_CREATED;
    if (!strcmp(d, "author") || !strcmp(d, "artist")) return SG_MF_AUTHOR;
    return SG_MF_TEXT;
}

static void tag_value(sg_meta_t *m, sg_meta_field_t f, const uint8_t *v, size_t n, bool text)
{
    if (f == SG_MF_LOCATION) iso6709(m, (const char *)v, n);
    else if (f == SG_MF_THUMBNAIL || !text) m_add(m, f, "");
    else m_addn(m, f, (const char *)v, n);
}

/* the details of a udta or meta box in memory (b: its payload) */
static void parse_items(mp4_t *c, const uint8_t *b, size_t n, bool meta, int depth)
{
    if (depth > 6) return;
    size_t p = 0;
    if (meta && n >= 8 && m_be32(b) == 0) p = 4;          /* ISO: a full box */
    while (p + 8 <= n) {
        uint64_t sz = m_be32(b + p);
        const uint8_t *t = b + p + 4;
        size_t h = 8;
        if (sz == 1 && p + 16 <= n) {
            sz = (uint64_t)m_be32(b + p + 8) << 32 | m_be32(b + p + 12);
            h = 16;
        }
        if (sz == 0) sz = n - p;
        if (sz < h || p + sz > n) break;
        const uint8_t *v = b + p + h;
        size_t vl = (size_t)sz - h;
        if (!memcmp(t, "meta", 4)) {
            parse_items(c, v, vl, true, depth + 1);
        } else if (!memcmp(t, "keys", 4) && vl >= 8) {
            /* the key names of a QuickTime meta */
            uint32_t cnt = m_be32(v + 4);
            size_t q = 8;
            c->nkeys = 0;
            for (uint32_t i = 0; i < cnt && q + 8 <= vl && c->nkeys < 32; i++) {
                uint32_t ks = m_be32(v + q);
                if (ks < 8 || q + ks > vl) break;
                size_t kl = ks - 8 < 47 ? ks - 8 : 47;
                memcpy(c->keys[c->nkeys], v + q + 8, kl);
                c->keys[c->nkeys][kl] = '\0';
                c->nkeys++;
                q += ks;
            }
        } else if (!memcmp(t, "ilst", 4)) {
            /* each item: its name (a 4cc or a key's number) and a data box */
            size_t q = 0;
            while (q + 8 <= vl) {
                uint32_t is = m_be32(v + q);
                if (is < 8 || q + is > vl) break;
                const uint8_t *it = v + q + 4;
                sg_meta_field_t f = SG_MF_TEXT;
                uint32_t idx = m_be32(it);
                if (idx >= 1 && idx <= (uint32_t)c->nkeys && it[0] == 0) f = key_field(c->keys[idx - 1]);
                else f = tag_field(it);
                size_t d = q + 8;
                if (d + 16 <= q + is && !memcmp(v + d + 4, "data", 4)) {
                    uint32_t ds = m_be32(v + d);
                    uint32_t type = m_be32(v + d + 8) & 0xFFFFFF;
                    if (ds >= 16 && d + ds <= q + is)
                        tag_value(c->m, f, v + d + 16, ds - 16, type == 1 || type == 0);
                } else {
                    m_add(c->m, f, "");
                }
                q += is;
            }
        } else if (t[0] == 0xA9 && vl >= 4) {
            /* QuickTime user data text: length, language, text */
            size_t tl = m_be16(v);
            if (tl + 4 <= vl) tag_value(c->m, tag_field(t), v + 4, tl, true);
            else tag_value(c->m, tag_field(t), v, vl, true);
        } else if (memcmp(t, "hdlr", 4) && memcmp(t, "free", 4)) {
            m_add(c->m, tag_field(t), "");
        }
        p += (size_t)sz;
    }
}

static int detail_box(mp4_t *c, uint64_t off, uint64_t len, int hdr, bool meta)
{
    range(c, off, len, R_FREE, hdr);
    if (!c->m) return 0;
    if (len - hdr > META_PART_MAX) {
        m_add(c->m, SG_MF_TEXT, "");
        return 0;
    }
    uint8_t *b = malloc(len - hdr ? (size_t)(len - hdr) : 1);
    if (!b) return SG_META_ERR_NOMEM;
    int rc = m_read(c->s, off + hdr, b, (size_t)(len - hdr));
    if (!rc) {
        size_t before = c->m->n;
        parse_items(c, b, (size_t)(len - hdr), meta, 0);
        if (c->m->n == before) m_add(c->m, SG_MF_TEXT, "");      /* a box of details, unknown inside */
    }
    sodium_memzero(b, (size_t)(len - hdr));
    free(b);
    return rc;
}

/* mvhd, tkhd, mdhd: the creation and modification times */
static int times(mp4_t *c, uint64_t off, int hdr, bool movie)
{
    uint8_t v[20];
    if (m_read(c->s, off + hdr, v, 20)) return SG_META_ERR_FORMAT;
    int w = v[0] == 1 ? 8 : 4;
    range(c, off + hdr + 4, (uint64_t)w * 2, R_ZERO, 0);
    if (c->m && movie) {
        uint64_t ct = w == 8 ? (uint64_t)m_be32(v + 4) << 32 | m_be32(v + 8) : m_be32(v + 4);
        uint64_t mt = w == 8 ? (uint64_t)m_be32(v + 12) << 32 | m_be32(v + 16) : m_be32(v + 8);
        mp4_date(c->m, SG_MF_CREATED, ct);
        if (mt != ct) mp4_date(c->m, SG_MF_MODIFIED, mt);
    }
    return 0;
}

static int walk(mp4_t *c, uint64_t off, uint64_t end, int depth)
{
    if (depth > 8) return SG_META_ERR_FORMAT;
    while (off + 8 <= end) {
        uint8_t h[16];
        if (m_read(c->s, off, h, 8)) return SG_META_ERR_FORMAT;
        uint64_t sz = m_be32(h);
        int hdr = 8;
        if (sz == 1) {
            if (m_read(c->s, off + 8, h + 8, 8)) return SG_META_ERR_FORMAT;
            sz = (uint64_t)m_be32(h + 8) << 32 | m_be32(h + 12);
            hdr = 16;
        } else if (sz == 0) {
            sz = end - off;
        }
        if (sz < (uint64_t)hdr || off + sz > end) return SG_META_ERR_FORMAT;
        const uint8_t *t = h + 4;
        int rc = 0;
        if (!memcmp(t, "moov", 4) || !memcmp(t, "trak", 4) || !memcmp(t, "mdia", 4)) {
            rc = walk(c, off + hdr, off + sz, depth + 1);
        } else if (!memcmp(t, "udta", 4)) {
            rc = detail_box(c, off, sz, hdr, false);
        } else if (!memcmp(t, "meta", 4) && depth >= 0) {
            rc = detail_box(c, off, sz, hdr, true);
        } else if (!memcmp(t, "mvhd", 4) || !memcmp(t, "tkhd", 4) || !memcmp(t, "mdhd", 4)) {
            rc = times(c, off, hdr, !memcmp(t, "mvhd", 4));
        } else if (!memcmp(t, "uuid", 4) && sz >= (uint64_t)hdr + 16) {
            uint8_t u[16];
            if (m_read(c->s, off + hdr, u, 16)) return SG_META_ERR_FORMAT;
            if (!memcmp(u, XMP_UUID, 16)) {
                range(c, off, sz, R_FREE, hdr);
                if (c->m) m_add(c->m, SG_MF_XMP, "");
            }
        } else if (!memcmp(t, "free", 4) || !memcmp(t, "skip", 4)) {
            range(c, off, sz, R_SKIP, hdr);
        }
        if (rc) return rc;
        off += sz;
    }
    return 0;
}

static int scan(const sg_meta_src_t *s, sg_meta_t *m, mp4_t **out)
{
    mp4_t *c = calloc(1, sizeof(*c));
    if (!c) return SG_META_ERR_NOMEM;
    c->s = s;
    c->m = m;
    uint8_t h[8];
    int rc = m_read(s, 0, h, 8);
    if (!rc && memcmp(h + 4, "ftyp", 4) && memcmp(h + 4, "moov", 4) && memcmp(h + 4, "mdat", 4) &&
        memcmp(h + 4, "wide", 4) && memcmp(h + 4, "free", 4))
        rc = SG_META_ERR_FORMAT;
    if (!rc) rc = walk(c, 0, s->size, 0);
    if (rc) {
        free(c);
        return rc;
    }
    *out = c;
    return 0;
}

int m_mp4_read(const sg_meta_src_t *s, sg_meta_t *m)
{
    mp4_t *c = NULL;
    int rc = scan(s, m, &c);
    free(c);
    return rc;
}

int m_mp4_clean(const sg_meta_src_t *s, const sg_meta_out_t *o)
{
    mp4_t *c = NULL;
    int rc = scan(s, NULL, &c);
    if (rc) return rc;
    if (c->full) {
        free(c);
        return SG_META_ERR_UNSUPPORTED;
    }
    uint64_t p = 0;
    static const uint8_t zero[512];
    for (int i = 0; !rc && i < c->n; i++) {
        const range_t *r = &c->r[i];
        if (r->kind == R_SKIP) continue;
        rc = m_copy(s, p, r->off - p, o);
        if (rc) break;
        uint64_t z = r->len;
        if (r->kind == R_FREE) {
            /* the same header, its type "free", zeros inside */
            uint8_t h[16];
            rc = m_read(s, r->off, h, r->hdr);
            if (rc) break;
            memcpy(h + 4, "free", 4);
            rc = m_put(o, h, r->hdr);
            z -= r->hdr;
        }
        while (!rc && z) {
            size_t k = z < sizeof(zero) ? (size_t)z : sizeof(zero);
            rc = m_put(o, zero, k);
            z -= k;
        }
        p = r->off + r->len;
    }
    if (!rc) rc = m_copy(s, p, s->size - p, o);
    free(c);
    return rc;
}

int m_mp4_hash(const sg_meta_src_t *s, crypto_hash_sha256_state *h)
{
    mp4_t *c = NULL;
    int rc = scan(s, NULL, &c);
    if (rc) return rc;
    uint64_t p = 0;
    for (int i = 0; !rc && i < c->n; i++) {
        rc = m_hash(h, s, p, c->r[i].off - p);
        p = c->r[i].off + c->r[i].len;
    }
    if (!rc) rc = m_hash(h, s, p, s->size - p);
    free(c);
    return rc;
}
