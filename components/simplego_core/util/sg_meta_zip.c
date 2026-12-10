/**
 * SimpleGo - sg_meta_zip.c
 * Phone 18 addendum 4: the details of Office (OOXML) and OpenDocument
 * files, which are ZIP archives of XML parts:
 *   - the document's properties (docProps/core.xml, app.xml, custom.xml;
 *     OpenDocument's meta.xml): author, last modified by, company, manager,
 *     dates, the program; replaced by empty properties when cleaned;
 *   - the authors (and dates) of comments and tracked changes in the
 *     content parts: their values emptied, the text untouched;
 *   - the archive's own dates, extra fields and comments: set to
 *     1980-01-01 and left out.
 * Every other part is copied as it is, compressed as it was. A part that
 * changes is written stored (uncompressed).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "sg_meta_int.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ENTRIES_MAX 2048

typedef struct {
    char name[256];
    uint16_t flags, method;
    uint32_t crc, csize, usize;
    uint32_t local;             /* the local header's offset */
    uint64_t data;              /* where its data starts */
} entry_t;

typedef struct {
    entry_t *e;
    int n;
} zip_t;

/* ---- CRC-32 (the ZIP polynomial) ---- */

static uint32_t crc32_of(const uint8_t *d, size_t n)
{
    static uint32_t tab[256];
    static int built;
    if (!built) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            tab[i] = c;
        }
        built = 1;
    }
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) c = tab[(c ^ d[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

/* ---- the directory ---- */

static int zip_open(const sg_meta_src_t *s, zip_t *z)
{
    memset(z, 0, sizeof(*z));
    size_t tail = s->size < 65557 ? (size_t)s->size : 65557;
    if (tail < 22) return SG_META_ERR_FORMAT;
    uint8_t *b = malloc(tail);
    if (!b) return SG_META_ERR_NOMEM;
    int rc = m_read(s, s->size - tail, b, tail);
    long at = -1;
    for (long i = (long)tail - 22; !rc && i >= 0; i--) {
        if (m_le32(b + i) == 0x06054b50) {
            at = i;
            break;
        }
    }
    uint32_t count = 0, cd = 0, cds = 0;
    if (!rc && at >= 0) {
        count = m_le16(b + at + 10);
        cds = m_le32(b + at + 12);
        cd = m_le32(b + at + 16);
    }
    free(b);
    if (rc) return rc;
    if (at < 0) return SG_META_ERR_FORMAT;
    if (count == 0xFFFF || cd == 0xFFFFFFFFu) return SG_META_ERR_UNSUPPORTED;      /* ZIP64 */
    if (count > ENTRIES_MAX || (uint64_t)cd + cds > s->size || cds > META_PART_MAX) return SG_META_ERR_FORMAT;
    uint8_t *d = malloc(cds ? cds : 1);
    z->e = calloc(count ? count : 1, sizeof(entry_t));
    if (!d || !z->e) {
        free(d);
        free(z->e);
        z->e = NULL;
        return SG_META_ERR_NOMEM;
    }
    rc = m_read(s, cd, d, cds);
    size_t p = 0;
    for (uint32_t i = 0; !rc && i < count; i++) {
        if (p + 46 > cds || m_le32(d + p) != 0x02014b50) {
            rc = SG_META_ERR_FORMAT;
            break;
        }
        entry_t *e = &z->e[z->n];
        e->flags = m_le16(d + p + 8);
        e->method = m_le16(d + p + 10);
        e->crc = m_le32(d + p + 16);
        e->csize = m_le32(d + p + 20);
        e->usize = m_le32(d + p + 24);
        uint16_t nl = m_le16(d + p + 28), xl = m_le16(d + p + 30), cl = m_le16(d + p + 32);
        e->local = m_le32(d + p + 42);
        if (p + 46 + nl > cds || nl >= sizeof(e->name)) {
            rc = SG_META_ERR_FORMAT;
            break;
        }
        memcpy(e->name, d + p + 46, nl);
        e->name[nl] = '\0';
        if (e->flags & 1) rc = SG_META_ERR_UNSUPPORTED;        /* encrypted */
        if (e->csize == 0xFFFFFFFFu || e->usize == 0xFFFFFFFFu || e->local == 0xFFFFFFFFu) rc = SG_META_ERR_UNSUPPORTED;
        uint8_t lh[30];
        if (!rc && (m_read(s, e->local, lh, 30) || m_le32(lh) != 0x04034b50)) rc = SG_META_ERR_FORMAT;
        if (!rc) {
            e->data = (uint64_t)e->local + 30 + m_le16(lh + 26) + m_le16(lh + 28);
            if (e->data + e->csize > s->size) rc = SG_META_ERR_FORMAT;
        }
        z->n++;
        p += 46 + nl + xl + cl;
    }
    free(d);
    if (rc) {
        free(z->e);
        z->e = NULL;
    }
    return rc;
}

/* a part, uncompressed, into memory (+1: a terminating NUL) */
static int part(const sg_meta_src_t *s, const entry_t *e, uint8_t **out, size_t *len)
{
    *out = NULL;
    *len = 0;
    if (e->usize > META_PART_MAX || e->csize > META_PART_MAX) return SG_META_ERR_TOO_LARGE;
    if (e->method != 0 && e->method != 8) return SG_META_ERR_UNSUPPORTED;
    uint8_t *c = malloc(e->csize ? e->csize : 1);
    uint8_t *u = malloc((size_t)e->usize + 1);
    if (!c || !u) {
        free(c);
        free(u);
        return SG_META_ERR_NOMEM;
    }
    int rc = m_read(s, e->data, c, e->csize);
    size_t n = 0;
    if (!rc) {
        if (e->method == 0) {
            if (e->csize != e->usize) rc = SG_META_ERR_FORMAT;
            else memcpy(u, c, e->csize), n = e->csize;
        } else if (sg_inflate(c, e->csize, u, e->usize, &n) != 0 || n != e->usize) {
            rc = SG_META_ERR_FORMAT;
        }
    }
    if (!rc && crc32_of(u, n) != e->crc) rc = SG_META_ERR_FORMAT;
    free(c);
    if (rc) {
        free(u);
        return rc;
    }
    u[n] = '\0';
    *out = u;
    *len = n;
    return 0;
}

/* ---- which parts ---- */

enum { P_KEEP, P_PROPS, P_AUTHORS };

static bool ends(const char *s, const char *e)
{
    size_t a = strlen(s), b = strlen(e);
    return a >= b && !strcmp(s + a - b, e);
}

static int part_kind(sg_ftype_t t, const char *n)
{
    if (t == SG_FT_ODF) {
        if (!strcmp(n, "meta.xml")) return P_PROPS;
        if (!strcmp(n, "content.xml") || !strcmp(n, "styles.xml")) return P_AUTHORS;
        return P_KEEP;
    }
    if (!strcmp(n, "docProps/core.xml") || !strcmp(n, "docProps/app.xml") || !strcmp(n, "docProps/custom.xml"))
        return P_PROPS;
    if (!ends(n, ".xml")) return P_KEEP;
    if (!strncmp(n, "word/", 5)) {
        if (!strcmp(n, "word/document.xml") || !strcmp(n, "word/comments.xml") || !strcmp(n, "word/footnotes.xml") ||
            !strcmp(n, "word/endnotes.xml") || !strcmp(n, "word/people.xml") || !strncmp(n, "word/header", 11) ||
            !strncmp(n, "word/footer", 11) || !strcmp(n, "word/commentsExtensible.xml"))
            return P_AUTHORS;
        return P_KEEP;
    }
    if (strstr(n, "comment") || strstr(n, "person") || strstr(n, "author") || strstr(n, "revision") ||
        strstr(n, "threaded"))
        return P_AUTHORS;
    return P_KEEP;
}

/* ---- reading XML values (simple: attributes and elements by name) ---- */

/* the value of every attr="..." (attr with its prefix) */
static void each_attr(const char *x, const char *attr, sg_meta_t *m, sg_meta_field_t f)
{
    char pat[48];
    snprintf(pat, sizeof(pat), " %s=\"", attr);
    for (const char *p = strstr(x, pat); p; p = strstr(p + 1, pat)) {
        const char *v = p + strlen(pat), *e = strchr(v, '"');
        if (e && e > v) m_addn(m, f, v, (size_t)(e - v));
    }
}

/* the text of every <el ...>text</el> */
static void each_elem(const char *x, const char *el, sg_meta_t *m, sg_meta_field_t f)
{
    char open[48], close[48];
    snprintf(open, sizeof(open), "<%s", el);
    snprintf(close, sizeof(close), "</%s>", el);
    size_t ol = strlen(open);
    for (const char *p = strstr(x, open); p; p = strstr(p + 1, open)) {
        char c = p[ol];
        if (c != '>' && c != ' ' && c != '/') continue;
        const char *gt = strchr(p, '>');
        if (!gt || gt[-1] == '/') continue;
        const char *e = strstr(gt + 1, close);
        if (e && e > gt + 1) m_addn(m, f, gt + 1, (size_t)(e - gt - 1));
    }
}

static void read_props(sg_ftype_t t, const char *name, const char *x, sg_meta_t *m)
{
    if (t == SG_FT_ODF) {
        each_elem(x, "meta:initial-creator", m, SG_MF_AUTHOR);
        each_elem(x, "dc:creator", m, SG_MF_LAST_BY);
        each_elem(x, "meta:creation-date", m, SG_MF_CREATED);
        each_elem(x, "dc:date", m, SG_MF_MODIFIED);
        each_elem(x, "meta:generator", m, SG_MF_SOFTWARE);
        each_elem(x, "dc:title", m, SG_MF_TITLE);
        each_elem(x, "dc:subject", m, SG_MF_SUBJECT);
        each_elem(x, "meta:keyword", m, SG_MF_KEYWORDS);
        each_elem(x, "dc:description", m, SG_MF_COMMENT);
        each_attr(x, "meta:name", m, SG_MF_TEXT);
        if (strstr(x, "<meta:print")) m_add(m, SG_MF_TEXT, "");
        return;
    }
    if (strstr(name, "core.xml")) {
        each_elem(x, "dc:creator", m, SG_MF_AUTHOR);
        each_elem(x, "cp:lastModifiedBy", m, SG_MF_LAST_BY);
        each_elem(x, "dcterms:created", m, SG_MF_CREATED);
        each_elem(x, "dcterms:modified", m, SG_MF_MODIFIED);
        each_elem(x, "cp:lastPrinted", m, SG_MF_TEXT);
        each_elem(x, "dc:title", m, SG_MF_TITLE);
        each_elem(x, "dc:subject", m, SG_MF_SUBJECT);
        each_elem(x, "cp:keywords", m, SG_MF_KEYWORDS);
        each_elem(x, "dc:description", m, SG_MF_COMMENT);
        each_elem(x, "cp:category", m, SG_MF_TEXT);
    } else if (strstr(name, "app.xml")) {
        each_elem(x, "Company", m, SG_MF_COMPANY);
        each_elem(x, "Manager", m, SG_MF_MANAGER);
        each_elem(x, "Application", m, SG_MF_SOFTWARE);
        each_elem(x, "Template", m, SG_MF_TEXT);
    } else {
        each_attr(x, "name", m, SG_MF_TEXT);           /* custom properties: their names */
    }
}

static void read_authors(sg_ftype_t t, const char *x, sg_meta_t *m)
{
    if (t == SG_FT_ODF) {
        each_elem(x, "dc:creator", m, SG_MF_REVIEWER);
        return;
    }
    each_attr(x, "w:author", m, SG_MF_REVIEWER);
    each_attr(x, "w15:author", m, SG_MF_REVIEWER);
    each_elem(x, "author", m, SG_MF_REVIEWER);
    each_attr(x, "displayName", m, SG_MF_REVIEWER);
    if (strstr(x, "<p:cmAuthor") || strstr(x, "<p188:author")) each_attr(x, "name", m, SG_MF_REVIEWER);
    each_attr(x, "userName", m, SG_MF_REVIEWER);
}

/* ---- cleaning XML parts ---- */

typedef struct {
    char *b;
    size_t n, cap;
} sbuf_t;

static int sb_put(sbuf_t *s, const char *d, size_t n)
{
    if (s->n + n + 1 > s->cap) {
        size_t cap = (s->n + n + 1) * 2;
        char *b = realloc(s->b, cap);
        if (!b) return SG_META_ERR_NOMEM;
        s->b = b;
        s->cap = cap;
    }
    memcpy(s->b + s->n, d, n);
    s->n += n;
    s->b[s->n] = '\0';
    return 0;
}

/* x with the values of the attributes and elements named emptied, the
 * attributes in drop left out (dates), the elements in fix given value */
static int scrub(const char *x, size_t n, const char *const *attrs, const char *const *drop, const char *const *elems,
                 const char *fixval, sbuf_t *out)
{
    size_t p = 0;
    int rc = 0;
    while (!rc && p < n) {
        bool done = false;
        if (x[p] == ' ') {
            for (int k = 0; !done && attrs && attrs[k]; k++) {
                size_t al = strlen(attrs[k]);
                if (p + 1 + al + 2 <= n && !memcmp(x + p + 1, attrs[k], al) && x[p + 1 + al] == '=' && x[p + 2 + al] == '"') {
                    const char *e = memchr(x + p + 3 + al, '"', n - p - 3 - al);
                    if (!e) break;
                    rc = sb_put(out, x + p, 3 + al);
                    if (!rc) rc = sb_put(out, "\"", 1);
                    p = (size_t)(e - x) + 1;
                    done = true;
                }
            }
            for (int k = 0; !done && drop && drop[k]; k++) {
                size_t al = strlen(drop[k]);
                if (p + 1 + al + 2 <= n && !memcmp(x + p + 1, drop[k], al) && x[p + 1 + al] == '=' && x[p + 2 + al] == '"') {
                    const char *e = memchr(x + p + 3 + al, '"', n - p - 3 - al);
                    if (!e) break;
                    p = (size_t)(e - x) + 1;
                    done = true;
                }
            }
        } else if (x[p] == '<' && elems) {
            for (int k = 0; !done && elems[k]; k++) {
                size_t el = strlen(elems[k]);
                if (p + 1 + el < n && !memcmp(x + p + 1, elems[k], el) && (x[p + 1 + el] == '>' || x[p + 1 + el] == ' ')) {
                    const char *gt = memchr(x + p, '>', n - p);
                    if (!gt || gt[-1] == '/') break;
                    char close[48];
                    snprintf(close, sizeof(close), "</%s>", elems[k]);
                    const char *e = strstr(gt + 1, close);
                    if (!e) break;
                    rc = sb_put(out, x + p, (size_t)(gt - x) + 1 - p);
                    if (!rc && fixval && !strcmp(elems[k], "dc:date")) rc = sb_put(out, fixval, strlen(fixval));
                    p = (size_t)(e - x);
                    done = true;
                }
            }
        }
        if (!done) {
            /* up to the next place to look at */
            size_t q = p + 1;
            while (q < n && x[q] != ' ' && x[q] != '<') q++;
            rc = sb_put(out, x + p, q - p);
            p = q;
        }
    }
    return rc;
}

static int scrub_authors(sg_ftype_t t, const char *x, size_t n, sbuf_t *out)
{
    if (t == SG_FT_ODF) {
        static const char *const el[] = { "dc:creator", "dc:date", NULL };
        return scrub(x, n, NULL, NULL, el, "1970-01-01T00:00:00", out);
    }
    static const char *const at[] = { "w:author", "w:initials", "w15:author", "w15:userId", "displayName", "userId",
                                      "providerId", "userName", "initials", NULL };
    static const char *const dr[] = { "w:date", "dateTime", "dt", NULL };
    static const char *const el[] = { "author", NULL };
    /* PowerPoint's comment authors keep their ids, their names go */
    static const char *const at_ppt[] = { "name", "initials", "userId", "providerId", NULL };
    if (strstr(x, "<p:cmAuthorLst") || strstr(x, "<p188:authorLst")) return scrub(x, n, at_ppt, dr, NULL, NULL, out);
    return scrub(x, n, at, dr, el, NULL, out);
}

/* empty properties in place of the originals */
static const char *props_empty(sg_ftype_t t, const char *name, const char *orig, char *buf, size_t cap)
{
    if (t == SG_FT_ODF) {
        char ver[8] = "1.2";
        const char *v = strstr(orig, "office:version=\"");
        if (v) {
            v += 16;
            size_t k = 0;
            while (v[k] && v[k] != '"' && k < sizeof(ver) - 1) {
                ver[k] = v[k];
                k++;
            }
            ver[k] = '\0';
        }
        snprintf(buf, cap,
                 "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<office:document-meta "
                 "xmlns:office=\"urn:oasis:names:tc:opendocument:xmlns:office:1.0\" office:version=\"%s\">"
                 "<office:meta/></office:document-meta>",
                 ver);
        return buf;
    }
    if (strstr(name, "core.xml"))
        return "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\r\n<cp:coreProperties "
               "xmlns:cp=\"http://schemas.openxmlformats.org/package/2006/metadata/core-properties\" "
               "xmlns:dc=\"http://purl.org/dc/elements/1.1/\" xmlns:dcterms=\"http://purl.org/dc/terms/\" "
               "xmlns:dcmitype=\"http://purl.org/dc/dcmitype/\" "
               "xmlns:xsi=\"http://www.w3.org/2001/XMLSchema-instance\"></cp:coreProperties>";
    if (strstr(name, "app.xml"))
        return "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\r\n<Properties "
               "xmlns=\"http://schemas.openxmlformats.org/officeDocument/2006/extended-properties\" "
               "xmlns:vt=\"http://schemas.openxmlformats.org/officeDocument/2006/docPropsVTypes\"></Properties>";
    return "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\r\n<Properties "
           "xmlns=\"http://schemas.openxmlformats.org/officeDocument/2006/custom-properties\" "
           "xmlns:vt=\"http://schemas.openxmlformats.org/officeDocument/2006/docPropsVTypes\"></Properties>";
}

/* ---- the API parts ---- */

int m_zip_read(sg_ftype_t t, const sg_meta_src_t *s, sg_meta_t *m)
{
    zip_t z;
    int rc = zip_open(s, &z);
    for (int i = 0; !rc && i < z.n; i++) {
        int k = part_kind(t, z.e[i].name);
        if (k == P_KEEP) continue;
        uint8_t *x = NULL;
        size_t n = 0;
        rc = part(s, &z.e[i], &x, &n);
        if (rc) break;
        if (k == P_PROPS) read_props(t, z.e[i].name, (const char *)x, m);
        else read_authors(t, (const char *)x, m);
        sodium_memzero(x, n);
        free(x);
    }
    free(z.e);
    return rc;
}

/* a part's new contents, or NULL when it stays as it is */
static int new_part(sg_ftype_t t, const sg_meta_src_t *s, const entry_t *e, sbuf_t *out, bool *changed)
{
    *changed = false;
    int k = part_kind(t, e->name);
    if (k == P_KEEP) return 0;
    uint8_t *x = NULL;
    size_t n = 0;
    int rc = part(s, e, &x, &n);
    if (rc) return rc;
    if (k == P_PROPS) {
        char buf[512];
        const char *v = props_empty(t, e->name, (const char *)x, buf, sizeof(buf));
        rc = sb_put(out, v, strlen(v));
    } else {
        rc = scrub_authors(t, (const char *)x, n, out);
    }
    sodium_memzero(x, n);
    free(x);
    *changed = !rc;
    return rc;
}

static void le16w(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void le32w(uint8_t *p, uint32_t v)
{
    le16w(p, v & 0xFFFF);
    le16w(p + 2, v >> 16);
}

typedef struct {
    const sg_meta_out_t *o;
    uint64_t at;
} wr_t;

static int wput(wr_t *w, const void *d, size_t n)
{
    int rc = m_put(w->o, d, n);
    w->at += n;
    return rc;
}

int m_zip_clean(sg_ftype_t t, const sg_meta_src_t *s, const sg_meta_out_t *o)
{
    zip_t z;
    int rc = zip_open(s, &z);
    if (rc) return rc;
    /* each entry: where its new local header went, and its new sizes */
    uint32_t *at = calloc((size_t)z.n + 1, sizeof(uint32_t));
    entry_t *ne = calloc((size_t)z.n + 1, sizeof(entry_t));
    if (!at || !ne) rc = SG_META_ERR_NOMEM;
    wr_t w = { .o = o };
    /* the entries in the order of their data (OpenDocument: mimetype first) */
    for (int i = 0; !rc && i < z.n; i++) {
        entry_t *e = &z.e[i];
        sbuf_t nb = { 0 };
        bool changed = false;
        rc = new_part(t, s, e, &nb, &changed);
        if (rc) break;
        ne[i] = *e;
        if (changed) {
            ne[i].method = 0;
            ne[i].crc = crc32_of((const uint8_t *)nb.b, nb.n);
            ne[i].csize = ne[i].usize = (uint32_t)nb.n;
        }
        ne[i].flags &= (uint16_t)~0x08;     /* sizes in the header, no descriptor */
        if (w.at > 0xFFFFFFF0u) rc = SG_META_ERR_UNSUPPORTED;
        at[i] = (uint32_t)w.at;
        uint8_t h[30];
        size_t nl = strlen(e->name);
        le32w(h, 0x04034b50);
        le16w(h + 4, 20);
        le16w(h + 6, ne[i].flags);
        le16w(h + 8, ne[i].method);
        le16w(h + 10, 0);           /* 00:00 */
        le16w(h + 12, 0x21);        /* 1980-01-01 */
        le32w(h + 14, ne[i].crc);
        le32w(h + 18, ne[i].csize);
        le32w(h + 22, ne[i].usize);
        le16w(h + 26, (uint32_t)nl);
        le16w(h + 28, 0);           /* no extra fields (they hold dates) */
        if (!rc) rc = wput(&w, h, 30);
        if (!rc) rc = wput(&w, e->name, nl);
        if (!rc) {
            if (changed) {
                rc = wput(&w, nb.b, nb.n);
            } else {
                rc = m_copy(s, e->data, e->csize, o);
                w.at += e->csize;
            }
        }
        if (nb.b) {
            sodium_memzero(nb.b, nb.cap);
            free(nb.b);
        }
    }
    uint64_t cd = w.at;
    for (int i = 0; !rc && i < z.n; i++) {
        uint8_t h[46];
        size_t nl = strlen(z.e[i].name);
        memset(h, 0, sizeof(h));
        le32w(h, 0x02014b50);
        le16w(h + 4, 20);
        le16w(h + 6, 20);
        le16w(h + 8, ne[i].flags);
        le16w(h + 10, ne[i].method);
        le16w(h + 14, 0x21);
        le32w(h + 16, ne[i].crc);
        le32w(h + 20, ne[i].csize);
        le32w(h + 24, ne[i].usize);
        le16w(h + 28, (uint32_t)nl);
        le32w(h + 42, at[i]);
        rc = wput(&w, h, 46);
        if (!rc) rc = wput(&w, z.e[i].name, nl);
    }
    if (!rc) {
        uint8_t h[22];
        memset(h, 0, sizeof(h));
        le32w(h, 0x06054b50);
        le16w(h + 8, (uint32_t)z.n);
        le16w(h + 10, (uint32_t)z.n);
        le32w(h + 12, (uint32_t)(w.at - cd));
        le32w(h + 16, (uint32_t)cd);
        rc = wput(&w, h, 22);         /* no archive comment */
    }
    free(at);
    free(ne);
    free(z.e);
    return rc;
}

/* the content: every part's name and data as it is, except the
 * properties (left out) and the parts with authors (their text with the
 * authors and dates scrubbed, so the original and the clean copy agree) */
int m_zip_hash(sg_ftype_t t, const sg_meta_src_t *s, crypto_hash_sha256_state *h)
{
    zip_t z;
    int rc = zip_open(s, &z);
    for (int i = 0; !rc && i < z.n; i++) {
        const entry_t *e = &z.e[i];
        int k = part_kind(t, e->name);
        if (k == P_PROPS) continue;
        crypto_hash_sha256_update(h, (const uint8_t *)e->name, strlen(e->name) + 1);
        if (k == P_KEEP) {
            uint8_t v[4];
            le32w(v, e->crc);
            crypto_hash_sha256_update(h, v, 4);
            rc = m_hash(h, s, e->data, e->csize);
            continue;
        }
        uint8_t *x = NULL;
        size_t n = 0;
        rc = part(s, e, &x, &n);
        if (rc) break;
        sbuf_t nb = { 0 };
        rc = scrub_authors(t, (const char *)x, n, &nb);
        if (!rc && nb.b) crypto_hash_sha256_update(h, (const uint8_t *)nb.b, nb.n);
        sodium_memzero(x, n);
        free(x);
        if (nb.b) {
            sodium_memzero(nb.b, nb.cap);
            free(nb.b);
        }
    }
    free(z.e);
    return rc;
}
