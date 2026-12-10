/**
 * SimpleGo - test_sg_meta.c
 * Phone 18 addendum 4: a file's details read, cleaned and read again, per
 * type (sg_meta): samples built here with metadata (GPS, the EXIF
 * thumbnail, authors), the content's hash the same before and after, a
 * broken file not cleaned.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "sg_meta.h"
#include "sg_files.h"
#include "sodium.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int s_fail, s_ok;
#define CHECK(c, msg) do { if (c) { s_ok++; printf("ok   %s\n", msg); } \
                           else { s_fail++; printf("FAIL %s (line %d)\n", msg, __LINE__); } } while (0)

/* ---- building samples ---- */

typedef struct {
    uint8_t b[16384];
    size_t n;
} buf_t;

static void put(buf_t *b, const void *d, size_t n)
{
    memcpy(b->b + b->n, d, n);
    b->n += n;
}
static void puts_(buf_t *b, const char *s) { put(b, s, strlen(s)); }
static void u8(buf_t *b, unsigned v) { b->b[b->n++] = (uint8_t)v; }
static void be16(buf_t *b, unsigned v) { u8(b, v >> 8); u8(b, v); }
static void be32(buf_t *b, unsigned v) { be16(b, v >> 16); be16(b, v & 0xFFFF); }
static void le16(buf_t *b, unsigned v) { u8(b, v); u8(b, v >> 8); }
static void le32(buf_t *b, unsigned v) { le16(b, v & 0xFFFF); le16(b, v >> 16); }
static void set_be32(buf_t *b, size_t at, unsigned v)
{
    b->b[at] = (uint8_t)(v >> 24);
    b->b[at + 1] = (uint8_t)(v >> 16);
    b->b[at + 2] = (uint8_t)(v >> 8);
    b->b[at + 3] = (uint8_t)v;
}

/* EXIF (big-endian TIFF): IFD0 Make, Model, Orientation 6, Exif and GPS
 * pointers; the Exif IFD a date taken and a body serial; GPS 51°36'36" N,
 * 7°12' E; IFD1 a thumbnail */
static void exif(buf_t *b, bool header)
{
    size_t t0;
    if (header) put(b, "Exif\0\0", 6);
    t0 = b->n;
    puts_(b, "MM");
    be16(b, 42);
    be32(b, 8);
    /* IFD0 at 8: 5 entries */
    be16(b, 5);
    size_t data = 8 + 2 + 5 * 12 + 4;               /* after IFD0 */
    be16(b, 0x010F), be16(b, 2), be32(b, 4), puts_(b, "Cam"), u8(b, 0);
    be16(b, 0x0110), be16(b, 2), be32(b, 3), puts_(b, "X1"), u8(b, 0), u8(b, 0);
    be16(b, 0x0112), be16(b, 3), be32(b, 1), be16(b, 6), be16(b, 0);
    size_t exif_at = data, gps_at = data + 2 + 2 * 12 + 4 + 20 + 8, ifd1_at = gps_at + 2 + 4 * 12 + 4 + 48;
    be16(b, 0x8769), be16(b, 4), be32(b, 1), be32(b, (unsigned)exif_at);
    be16(b, 0x8825), be16(b, 4), be32(b, 1), be32(b, (unsigned)gps_at);
    be32(b, (unsigned)ifd1_at);                     /* next: IFD1 */
    /* Exif IFD: DateTimeOriginal (20 bytes after), BodySerialNumber (8) */
    be16(b, 2);
    size_t s1 = exif_at + 2 + 2 * 12 + 4;
    be16(b, 0x9003), be16(b, 2), be32(b, 20), be32(b, (unsigned)s1);
    be16(b, 0xA431), be16(b, 2), be32(b, 8), be32(b, (unsigned)(s1 + 20));
    be32(b, 0);
    puts_(b, "2026:12:08 18:42:00");
    u8(b, 0);
    puts_(b, "SN12345");
    u8(b, 0);
    /* GPS IFD: refs and the two positions (3 rationals each) */
    be16(b, 4);
    size_t r1 = gps_at + 2 + 4 * 12 + 4;
    be16(b, 1), be16(b, 2), be32(b, 2), puts_(b, "N"), u8(b, 0), be16(b, 0);
    be16(b, 2), be16(b, 5), be32(b, 3), be32(b, (unsigned)r1);
    be16(b, 3), be16(b, 2), be32(b, 2), puts_(b, "E"), u8(b, 0), be16(b, 0);
    be16(b, 4), be16(b, 5), be32(b, 3), be32(b, (unsigned)(r1 + 24));
    be32(b, 0);
    be32(b, 51), be32(b, 1), be32(b, 36), be32(b, 1), be32(b, 36), be32(b, 1);
    be32(b, 7), be32(b, 1), be32(b, 12), be32(b, 1), be32(b, 0), be32(b, 1);
    /* IFD1: the thumbnail's offset and length */
    be16(b, 2);
    be16(b, 0x0201), be16(b, 4), be32(b, 1), be32(b, 0);
    be16(b, 0x0202), be16(b, 4), be32(b, 1), be32(b, 0);
    be32(b, 0);
    (void)t0;
}

static void jpeg(buf_t *b, bool trailer)
{
    b->n = 0;
    u8(b, 0xFF), u8(b, 0xD8);
    u8(b, 0xFF), u8(b, 0xE0), be16(b, 16), puts_(b, "JFIF"), u8(b, 0), be16(b, 0x0101), u8(b, 0), be16(b, 1), be16(b, 1), u8(b, 0), u8(b, 0);
    size_t app1 = b->n;
    u8(b, 0xFF), u8(b, 0xE1), be16(b, 0);
    exif(b, true);
    b->b[app1 + 2] = (uint8_t)((b->n - app1 - 2) >> 8);
    b->b[app1 + 3] = (uint8_t)(b->n - app1 - 2);
    u8(b, 0xFF), u8(b, 0xE2), be16(b, 2 + 12 + 4), puts_(b, "ICC_PROFILE"), u8(b, 0), be32(b, 0x01020304);
    u8(b, 0xFF), u8(b, 0xFE), be16(b, 2 + 5), puts_(b, "hello");
    u8(b, 0xFF), u8(b, 0xED), be16(b, 2 + 14), puts_(b, "Photoshop 3.0"), u8(b, 0);
    u8(b, 0xFF), u8(b, 0xDB), be16(b, 2 + 3), u8(b, 0), u8(b, 1), u8(b, 2);         /* "DQT" */
    u8(b, 0xFF), u8(b, 0xC0), be16(b, 2 + 4), be32(b, 0x08000800);                  /* "SOF0" */
    u8(b, 0xFF), u8(b, 0xDA), be16(b, 2 + 2), u8(b, 1), u8(b, 0);                   /* SOS */
    static const uint8_t scan[] = { 0x12, 0x34, 0xFF, 0x00, 0x56, 0xFF, 0xD0, 0x78, 0x9A };
    put(b, scan, sizeof(scan));
    u8(b, 0xFF), u8(b, 0xD9);
    if (trailer) puts_(b, "MPF-second-picture");
}

/* ---- running a sample ---- */

typedef struct {
    uint8_t *b;
    size_t n, cap;
} out_t;

static int out_write(void *ctx, const uint8_t *d, size_t n)
{
    out_t *o = ctx;
    if (o->n + n > o->cap) {
        o->cap = (o->n + n) * 2;
        o->b = realloc(o->b, o->cap);
    }
    memcpy(o->b + o->n, d, n);
    o->n += n;
    return 0;
}

static bool has(const sg_meta_t *m, sg_meta_field_t f, const char *v)
{
    for (int i = 0; i < m->n; i++) {
        if (m->items[i].field == f && (!v || strcmp(m->items[i].value, v) == 0)) return true;
    }
    return false;
}

static int details(const sg_meta_t *m)
{
    int n = 0;
    for (int i = 0; i < m->n; i++) n += m->items[i].field != SG_MF_ORIENTATION;
    return n;
}

static bool contains(const uint8_t *h, size_t n, const char *s)
{
    size_t k = strlen(s);
    for (size_t i = 0; i + k <= n; i++) {
        if (!memcmp(h + i, s, k)) return true;
    }
    return false;
}

/* read, clean, read again; the content hash the same; out: the clean copy */
static void cycle(const char *what, sg_ftype_t t, const uint8_t *b, size_t n, int mark, out_t *out, sg_meta_t *before,
                  sg_meta_t *after)
{
    char msg[160];
    sg_meta_src_t src;
    sg_meta_mem_t mem;
    sg_meta_src_mem(&src, &mem, b, n);
    int rc = sg_meta_read(t, &src, before);
    snprintf(msg, sizeof(msg), "%s: read, %d detail(s), mark %d", what, details(before), before->mark);
    CHECK(rc == 0 && before->mark == mark && before->can_clean, msg);
    out->n = 0;
    sg_meta_out_t o = { out_write, out };
    rc = sg_meta_clean(t, &src, &o);
    snprintf(msg, sizeof(msg), "%s: cleaned (%lu -> %lu bytes)", what, (unsigned long)n, (unsigned long)out->n);
    CHECK(rc == 0 && out->n > 0, msg);
    sg_meta_src_t s2;
    sg_meta_mem_t m2;
    sg_meta_src_mem(&s2, &m2, out->b, out->n);
    rc = sg_meta_read(t, &s2, after);
    const char *dump = getenv("SG_META_DUMP");      /* a folder: the clean copies, to check them elsewhere */
    if (dump) {
        char path[300];
        snprintf(path, sizeof(path), "%s/clean_%s.bin", dump, what);
        FILE *f = fopen(path, "wb");
        if (f) {
            fwrite(out->b, 1, out->n, f);
            fclose(f);
        }
    }
    snprintf(msg, sizeof(msg), "%s: read again, nothing left (mark clean)", what);
    CHECK(rc == 0 && details(after) == 0 && after->mark == SG_MARK_CLEAN, msg);
    uint8_t h1[32], h2[32];
    int r1 = sg_meta_content_hash(t, &src, h1), r2 = sg_meta_content_hash(t, &s2, h2);
    snprintf(msg, sizeof(msg), "%s: the content's hash unchanged", what);
    CHECK(r1 == 0 && r2 == 0 && !memcmp(h1, h2, 32), msg);
}

/* ---- the samples ---- */

static uint32_t crc32_(const uint8_t *d, size_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) {
        c ^= d[i];
        for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
    }
    return c ^ 0xFFFFFFFFu;
}

typedef struct {
    const char *name;
    const uint8_t *data;
    size_t usize, csize;
    int method;
    uint32_t crc;
    uint32_t off;
} zent_t;

static void zip(buf_t *b, zent_t *e, int n)
{
    b->n = 0;
    for (int i = 0; i < n; i++) {
        e[i].off = (uint32_t)b->n;
        if (!e[i].crc) e[i].crc = crc32_(e[i].data, e[i].usize);
        le32(b, 0x04034b50), le16(b, 20), le16(b, 0), le16(b, (unsigned)e[i].method);
        le16(b, 0x6000), le16(b, 0x5b88);         /* a real date */
        le32(b, e[i].crc), le32(b, (unsigned)e[i].csize), le32(b, (unsigned)e[i].usize);
        le16(b, (unsigned)strlen(e[i].name)), le16(b, 9);
        puts_(b, e[i].name);
        le16(b, 0x5455), le16(b, 5), u8(b, 1), le32(b, 1765000000u);    /* extended timestamp */
        put(b, e[i].data, e[i].csize);
    }
    size_t cd = b->n;
    for (int i = 0; i < n; i++) {
        le32(b, 0x02014b50), le16(b, 20), le16(b, 20), le16(b, 0), le16(b, (unsigned)e[i].method);
        le16(b, 0x6000), le16(b, 0x5b88);
        le32(b, e[i].crc), le32(b, (unsigned)e[i].csize), le32(b, (unsigned)e[i].usize);
        le16(b, (unsigned)strlen(e[i].name)), le16(b, 0), le16(b, 0), le16(b, 0), le16(b, 0), le32(b, 0);
        le32(b, e[i].off);
        puts_(b, e[i].name);
    }
    size_t cds = b->n - cd;
    le32(b, 0x06054b50), le16(b, 0), le16(b, 0), le16(b, (unsigned)n), le16(b, (unsigned)n);
    le32(b, (unsigned)cds), le32(b, (unsigned)cd), le16(b, 7);
    puts_(b, "secret!");
}

static zent_t stored(const char *name, const char *data)
{
    return (zent_t){ name, (const uint8_t *)data, strlen(data), strlen(data), 0, 0, 0 };
}

static const uint8_t DOC_DEFLATED[] =
    "\x6d\x8e\xcd\x0a\x02\x21\x14\x85\x5f\x45\x5c\x37\x8d\x4a\xc4\x20\x2a\xb4\x08\x7a\x80\x20\x68\x67\x29\x4c\xe0\x1f"
    "\x8e\x83\xd3\xdb\xe7\xb5\x45\x9b\x36\xdf\x39\x5c\x2e\xe7\x1c\x51\xb9\x89\xcf\xd5\xdb\x50\xd0\xe6\x5d\x58\x78\x95"
    "\xb8\x62\x25\x2a\x7f\x44\xf3\x06\x4d\x80\x57\x58\x50\xa3\x91\x98\xe2\x66\xf4\x5a\xe6\x98\x25\x3e\x85\xa0\xd1\x79"
    "\xd3\x3e\x39\x0b\x77\xa3\x8b\x95\x98\x11\x76\x1c\x28\x1b\xc8\x74\xa5\x13\x3f\x30\x4e\xc8\xbd\x47\x66\x40\x51\x17"
    "\xed\x5c\x44\x37\xeb\xca\x0e\xcd\x7f\xfd\x5e\x8c\xf0\x08\xcc\x9d\xad\xbf\x6b\xea\xfc\x4e\x1b\x7f\xdb\xd5\x07";
static const char DOC_PLAIN[] =
    "<w:document xmlns:w=\"w\"><w:body><w:p><w:ins w:id=\"1\" w:author=\"Anna Example\" w:date=\"2026-12-08T18:42:00Z\">"
    "<w:r><w:t>Hallo Welt, hallo Welt, hallo Welt.</w:t></w:r></w:ins></w:p></w:body></w:document>";

int main(void)
{
    if (sodium_init() < 0) return 1;
    static buf_t b;
    out_t o = { 0 };
    static sg_meta_t m1, m2;

    /* ---- the inflater ---- */
    uint8_t inf[400];
    size_t il = 0;
    CHECK(sg_inflate(DOC_DEFLATED, sizeof(DOC_DEFLATED) - 1, inf, sizeof(inf), &il) == 0 && il == strlen(DOC_PLAIN) &&
              !memcmp(inf, DOC_PLAIN, il),
          "inflate: a dynamic Huffman stream as zlib wrote it");
    CHECK(sg_inflate(DOC_DEFLATED, 40, inf, sizeof(inf), &il) != 0, "inflate: cut off: an error");
    CHECK(sg_inflate(DOC_DEFLATED, sizeof(DOC_DEFLATED) - 1, inf, 50, &il) == -2, "inflate: too little room: an error");

    /* ---- JPEG ---- */
    jpeg(&b, true);
    cycle("JPEG", SG_FT_JPEG, b.b, b.n, SG_MARK_LOCATION, &o, &m1, &m2);
    CHECK(has(&m1, SG_MF_LOCATION, "51.61\xC2\xB0 N, 7.20\xC2\xB0 E") && has(&m1, SG_MF_MAKE, "Cam") &&
              has(&m1, SG_MF_MODEL, "X1") && has(&m1, SG_MF_TAKEN, "2026-12-08 18:42") && has(&m1, SG_MF_SERIAL, "SN12345") &&
              has(&m1, SG_MF_THUMBNAIL, NULL) && has(&m1, SG_MF_COMMENT, "hello") && has(&m1, SG_MF_IPTC, NULL),
          "JPEG: GPS, camera, date taken, serial, the EXIF thumbnail, a comment, IPTC");
    CHECK(m2.orientation == 6 && has(&m2, SG_MF_ORIENTATION, NULL) && contains(o.b, o.n, "ICC_PROFILE") &&
              !contains(o.b, o.n, "hello") && !contains(o.b, o.n, "Cam") && !contains(o.b, o.n, "MPF") &&
              !contains(o.b, o.n, "Photoshop"),
          "JPEG: the orientation kept as the only tag, the ICC profile kept, the rest and the trailer gone");
    jpeg(&b, false);
    b.n -= 4;           /* cut in the scan */
    {
        sg_meta_src_t s;
        sg_meta_mem_t mm;
        sg_meta_src_mem(&s, &mm, b.b, b.n);
        out_t o2 = { 0 };
        sg_meta_out_t w = { out_write, &o2 };
        CHECK(sg_meta_read(SG_FT_JPEG, &s, &m1) != 0 && m1.mark == SG_MARK_UNREADABLE && sg_meta_clean(SG_FT_JPEG, &s, &w) != 0,
              "JPEG: a broken file: unreadable (grey), not cleaned");
        free(o2.b);
    }

    /* ---- PNG ---- */
    b.n = 0;
    put(&b, "\x89PNG\r\n\x1a\n", 8);
    be32(&b, 13), puts_(&b, "IHDR"), be32(&b, 1), be32(&b, 1), u8(&b, 8), u8(&b, 2), u8(&b, 0), u8(&b, 0), u8(&b, 0), be32(&b, 0);
    be32(&b, 6 + 1 + 4), puts_(&b, "tEXtAuthor"), u8(&b, 0), puts_(&b, "Anna"), be32(&b, 0);
    be32(&b, 7), puts_(&b, "tIME"), be16(&b, 2026), u8(&b, 12), u8(&b, 8), u8(&b, 18), u8(&b, 42), u8(&b, 0), be32(&b, 0);
    size_t ex = b.n;
    be32(&b, 0), puts_(&b, "eXIf");
    size_t ex0 = b.n;
    exif(&b, false);
    set_be32(&b, ex, (unsigned)(b.n - ex0));
    be32(&b, 0);
    be32(&b, 4), puts_(&b, "iCCP"), be32(&b, 0x00010203), be32(&b, 0);
    be32(&b, 5), puts_(&b, "IDAT"), put(&b, "\x01\x02\x03\x04\x05", 5), be32(&b, 0);
    be32(&b, 0), puts_(&b, "IEND"), be32(&b, 0);
    cycle("PNG", SG_FT_PNG, b.b, b.n, SG_MARK_LOCATION, &o, &m1, &m2);
    CHECK(has(&m1, SG_MF_AUTHOR, "Author: Anna") && has(&m1, SG_MF_MODIFIED, "2026-12-08 18:42") &&
              has(&m1, SG_MF_MAKE, "Cam") && contains(o.b, o.n, "iCCP") && contains(o.b, o.n, "IDAT"),
          "PNG: text, time, eXIf read; the colour profile and the image data kept");

    /* ---- WebP ---- */
    b.n = 0;
    puts_(&b, "RIFF"), le32(&b, 0), puts_(&b, "WEBP");
    puts_(&b, "VP8X"), le32(&b, 10), u8(&b, 0x0C), u8(&b, 0), u8(&b, 0), u8(&b, 0), put(&b, "\0\0\0\0\0\0", 6);
    puts_(&b, "VP8 "), le32(&b, 4), put(&b, "\x9d\x01\x2a\x00", 4);
    size_t we = b.n;
    puts_(&b, "EXIF"), le32(&b, 0);
    size_t we0 = b.n;
    exif(&b, false);
    size_t wl = b.n - we0;
    b.b[we + 4] = (uint8_t)wl, b.b[we + 5] = (uint8_t)(wl >> 8);
    if (wl & 1) u8(&b, 0);
    puts_(&b, "XMP "), le32(&b, 8), puts_(&b, "<x:xmp/>");
    uint32_t rs = (uint32_t)(b.n - 8);
    b.b[4] = (uint8_t)rs, b.b[5] = (uint8_t)(rs >> 8);
    cycle("WebP", SG_FT_WEBP, b.b, b.n, SG_MARK_LOCATION, &o, &m1, &m2);
    CHECK(has(&m1, SG_MF_XMP, NULL) && o.b[20] == 0 && (o.b[4] | o.b[5] << 8) == (int)(o.n - 8),
          "WebP: XMP read; VP8X's EXIF and XMP flags and the RIFF size right");

    /* ---- GIF ---- */
    b.n = 0;
    puts_(&b, "GIF89a"), le16(&b, 1), le16(&b, 1), u8(&b, 0), u8(&b, 0), u8(&b, 0);
    u8(&b, 0x21), u8(&b, 0xFE), u8(&b, 5), puts_(&b, "Anna!"), u8(&b, 0);
    u8(&b, 0x21), u8(&b, 0xFF), u8(&b, 11), puts_(&b, "XMP DataXMP"), u8(&b, 3), puts_(&b, "<x>"), u8(&b, 0);
    u8(&b, 0x21), u8(&b, 0xF9), u8(&b, 4), put(&b, "\0\0\0\0", 4), u8(&b, 0);
    u8(&b, 0x2C), le16(&b, 0), le16(&b, 0), le16(&b, 1), le16(&b, 1), u8(&b, 0), u8(&b, 2), u8(&b, 2), put(&b, "\x4c\x01", 2), u8(&b, 0);
    u8(&b, 0x3B);
    cycle("GIF", SG_FT_GIF, b.b, b.n, SG_MARK_META, &o, &m1, &m2);
    CHECK(has(&m1, SG_MF_COMMENT, "Anna!") && has(&m1, SG_MF_XMP, NULL) && o.n == b.n - 9 - 19,
          "GIF: the comment and XMP read and gone, the rest kept");

    /* ---- MP4 ---- */
    b.n = 0;
    be32(&b, 16), puts_(&b, "ftypisom"), be32(&b, 0);
    size_t moov = b.n;
    be32(&b, 0), puts_(&b, "moov");
    be32(&b, 8 + 20), puts_(&b, "mvhd"), be32(&b, 0), be32(&b, 3848150000u), be32(&b, 3848150100u), be32(&b, 1000), be32(&b, 0);
    size_t trak = b.n;
    be32(&b, 0), puts_(&b, "trak");
    be32(&b, 8 + 20), puts_(&b, "tkhd"), be32(&b, 0), be32(&b, 3848150000u), be32(&b, 3848150000u), be32(&b, 1), be32(&b, 0);
    be32(&b, 8 + 8 + 20), puts_(&b, "mdia"), be32(&b, 8 + 20), puts_(&b, "mdhd"), be32(&b, 0), be32(&b, 3848150000u),
        be32(&b, 3848150000u), be32(&b, 1000), be32(&b, 0);
    set_be32(&b, trak, (unsigned)(b.n - trak));
    size_t udta = b.n;
    be32(&b, 0), puts_(&b, "udta");
    be32(&b, 8 + 4 + 18), put(&b, "\xA9xyz", 4), be16(&b, 18), be16(&b, 0x15C7), puts_(&b, "+51.6100+007.2000/");
    be32(&b, 8 + 4 + 5), put(&b, "\xA9mak", 4), be16(&b, 5), be16(&b, 0), puts_(&b, "Phone");
    set_be32(&b, udta, (unsigned)(b.n - udta));
    size_t meta = b.n;
    be32(&b, 0), puts_(&b, "meta");
    be32(&b, 8 + 25), puts_(&b, "hdlr"), be32(&b, 0), be32(&b, 0), puts_(&b, "mdta"), put(&b, "\0\0\0\0\0\0\0\0\0\0\0\0\0", 13);
    size_t keys = b.n;
    be32(&b, 0), puts_(&b, "keys"), be32(&b, 0), be32(&b, 1);
    be32(&b, 8 + 28), puts_(&b, "mdta"), puts_(&b, "com.apple.quicktime.software");
    set_be32(&b, keys, (unsigned)(b.n - keys));
    be32(&b, 8 + 8 + 16 + 4), puts_(&b, "ilst"), be32(&b, 8 + 16 + 4), be32(&b, 1), be32(&b, 16 + 4), puts_(&b, "data"),
        be32(&b, 1), be32(&b, 0), puts_(&b, "17.1");
    set_be32(&b, meta, (unsigned)(b.n - meta));
    set_be32(&b, moov, (unsigned)(b.n - moov));
    be32(&b, 8 + 6), puts_(&b, "mdat"), puts_(&b, "VIDEO!");
    cycle("MP4", SG_FT_MP4, b.b, b.n, SG_MARK_LOCATION, &o, &m1, &m2);
    CHECK(has(&m1, SG_MF_LOCATION, "51.61\xC2\xB0 N, 7.20\xC2\xB0 E") && has(&m1, SG_MF_MAKE, "Phone") &&
              has(&m1, SG_MF_SOFTWARE, "17.1") && has(&m1, SG_MF_CREATED, NULL) && o.n == b.n &&
              !memcmp(o.b + o.n - 6, "VIDEO!", 6) && !contains(o.b, o.n, "Phone") && !contains(o.b, o.n, "+51."),
          "MP4: location, make, software (QuickTime keys), dates; cleaned in place (same size, the media untouched)");

    /* ---- MP3 ---- */
    b.n = 0;
    puts_(&b, "ID3"), u8(&b, 3), u8(&b, 0), u8(&b, 0), be32(&b, 0);
    size_t id0 = b.n;
    puts_(&b, "TIT2"), be32(&b, 6), be16(&b, 0), u8(&b, 0), puts_(&b, "Lied!");
    puts_(&b, "TPE1"), be32(&b, 5), be16(&b, 0), u8(&b, 3), puts_(&b, "Anna");
    size_t idl = b.n - id0;
    b.b[9] = (uint8_t)idl;
    put(&b, "\xFF\xFB\x90\x64", 4), puts_(&b, "AUDIOFRAMES");
    puts_(&b, "TAG"), put(&b, "Old title                     ", 30);
    memset(b.b + b.n, 0, 128 - 33), b.n += 128 - 33;
    cycle("MP3", SG_FT_MP3, b.b, b.n, SG_MARK_META, &o, &m1, &m2);
    CHECK(has(&m1, SG_MF_TITLE, "Lied!") && has(&m1, SG_MF_AUTHOR, "Anna") && o.n == 4 + 11 &&
              !memcmp(o.b, "\xFF\xFB\x90\x64", 4),
          "MP3: ID3v2 and ID3v1 read and gone, the audio kept");

    /* ---- DOCX ---- */
    zent_t dx[4] = {
        stored("[Content_Types].xml", "<Types/>"),
        stored("docProps/core.xml",
               "<cp:coreProperties><dc:creator>Anna Example</dc:creator><cp:lastModifiedBy>Ben</cp:lastModifiedBy>"
               "<dcterms:created xsi:type=\"dcterms:W3CDTF\">2026-12-08T18:42:00Z</dcterms:created></cp:coreProperties>"),
        stored("docProps/app.xml", "<Properties><Company>ACME</Company><Application>Word</Application></Properties>"),
        { "word/document.xml", DOC_DEFLATED, strlen(DOC_PLAIN), sizeof(DOC_DEFLATED) - 1, 8, 0, 0 },
    };
    dx[3].crc = crc32_((const uint8_t *)DOC_PLAIN, strlen(DOC_PLAIN));
    zip(&b, dx, 4);
    cycle("DOCX", SG_FT_DOCX, b.b, b.n, SG_MARK_META, &o, &m1, &m2);
    CHECK(has(&m1, SG_MF_AUTHOR, "Anna Example") && has(&m1, SG_MF_LAST_BY, "Ben") && has(&m1, SG_MF_COMPANY, "ACME") &&
              has(&m1, SG_MF_SOFTWARE, "Word") && has(&m1, SG_MF_REVIEWER, "Anna Example") && has(&m1, SG_MF_CREATED, NULL),
          "DOCX: author, last modified by, company, program, a tracked change's author, dates");
    CHECK(contains(o.b, o.n, "Hallo Welt, hallo Welt, hallo Welt.") && !contains(o.b, o.n, "Anna") &&
              !contains(o.b, o.n, "ACME") && !contains(o.b, o.n, "2026-12-08") && !contains(o.b, o.n, "secret!"),
          "DOCX: the text kept, the names, dates and the archive comment gone");

    /* ---- OpenDocument ---- */
    zent_t od[3] = {
        stored("mimetype", "application/vnd.oasis.opendocument.text"),
        stored("meta.xml", "<office:document-meta office:version=\"1.3\"><office:meta><meta:initial-creator>Anna"
                           "</meta:initial-creator><meta:generator>LibreOffice</meta:generator></office:meta>"
                           "</office:document-meta>"),
        stored("content.xml", "<office:text><text:changed-region><office:change-info><dc:creator>Ben</dc:creator>"
                              "<dc:date>2026-12-08T18:42:00</dc:date></office:change-info></text:changed-region>"
                              "<text:p>Inhalt</text:p></office:text>"),
    };
    zip(&b, od, 3);
    cycle("ODT", SG_FT_ODF, b.b, b.n, SG_MARK_META, &o, &m1, &m2);
    CHECK(has(&m1, SG_MF_AUTHOR, "Anna") && has(&m1, SG_MF_SOFTWARE, "LibreOffice") && has(&m1, SG_MF_REVIEWER, "Ben") &&
              !memcmp(o.b + 30, "mimetype", 8) && contains(o.b, o.n, "office:version=\"1.3\"") &&
              contains(o.b, o.n, "<text:p>Inhalt</text:p>") && !contains(o.b, o.n, "Ben"),
          "ODT: creator, program, a change's author; mimetype first, the version and the text kept");

    /* ---- RTF ---- */
    const char *rtf = "{\\rtf1\\ansi{\\info{\\author Anna}{\\company ACME}{\\creatim\\yr2026\\mo12}}Text \\{ok\\}.}";
    cycle("RTF", SG_FT_RTF, (const uint8_t *)rtf, strlen(rtf), SG_MARK_META, &o, &m1, &m2);
    CHECK(has(&m1, SG_MF_AUTHOR, "Anna") && has(&m1, SG_MF_COMPANY, "ACME") && o.n < strlen(rtf) &&
              contains(o.b, o.n, "Text \\{ok\\}."),
          "RTF: the info group read and gone, the text kept");

    /* ---- PDF: read, not cleaned ---- */
    {
        const char *pdf = "%PDF-1.7\n1 0 obj << /Author (Anna Example) /Producer (Writer) >> endobj\ntrailer\n%%EOF";
        sg_meta_src_t s;
        sg_meta_mem_t mm;
        sg_meta_src_mem(&s, &mm, (const uint8_t *)pdf, strlen(pdf));
        out_t o2 = { 0 };
        sg_meta_out_t w = { out_write, &o2 };
        CHECK(sg_meta_read(SG_FT_PDF, &s, &m1) == 0 && m1.mark == SG_MARK_META && has(&m1, SG_MF_AUTHOR, "Anna Example") &&
                  !m1.can_clean && sg_meta_clean(SG_FT_PDF, &s, &w) == SG_META_ERR_UNSUPPORTED && o2.n == 0,
              "PDF: author and producer read; not cleaned (says so), nothing written");
        const char *pdf2 = "%PDF-1.7\n1 0 obj << /Type /ObjStm /N 3 >> stream\nxx\nendstream";
        sg_meta_src_mem(&s, &mm, (const uint8_t *)pdf2, strlen(pdf2));
        CHECK(sg_meta_read(SG_FT_PDF, &s, &m1) == 0 && m1.mark == SG_MARK_UNREADABLE,
              "PDF: details hidden in object streams: grey, never green");
        free(o2.b);
    }
    /* ---- plain text and unknown types ---- */
    {
        sg_meta_src_t s;
        sg_meta_mem_t mm;
        sg_meta_src_mem(&s, &mm, (const uint8_t *)"plain", 5);
        CHECK(sg_meta_read(SG_FT_TEXT, &s, &m1) == 0 && m1.mark == SG_MARK_CLEAN, "text: nothing hidden: green");
        CHECK(sg_meta_read(SG_FT_ZIP, &s, &m1) != 0 && m1.mark == SG_MARK_UNREADABLE, "an archive: grey");
        CHECK(sg_meta_read(SG_FT_OTHER, &s, &m1) != 0 && m1.mark == SG_MARK_UNREADABLE, "an unknown type: grey");
    }
    free(o.b);
    printf("\n%d ok, %d failed\n", s_ok, s_fail);
    return s_fail ? 1 : 0;
}
