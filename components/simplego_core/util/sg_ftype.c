/**
 * SimpleGo - sg_ftype.c
 * Phone 18 addendum 4: a file's type from its first bytes (sg_ftype.h).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "sg_ftype.h"
#include "sg_files.h"

#include <string.h>
#include <ctype.h>

static uint32_t le16(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8;
}

static uint32_t le32(const uint8_t *p)
{
    return le16(p) | le16(p + 2) << 16;
}

static uint32_t be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static bool brand_in(const uint8_t *b, const char *const *list)
{
    for (; *list; list++) {
        if (memcmp(b, *list, 4) == 0) return true;
    }
    return false;
}

/* the handler types of the tracks of a movie box that lies in the first
 * bytes: true when there are tracks and all are sound ("soun"). A movie
 * box beyond the start (written at the end) is not seen: a video then. */
static bool sound_only(const uint8_t *h, size_t n)
{
    int sound = 0, other = 0;
    /* hdlr boxes: size, "hdlr", version/flags, pre_defined, handler_type */
    for (size_t i = 4; i + 16 <= n; i++) {
        if (h[i] != 'h' || memcmp(h + i, "hdlr", 4)) continue;
        const uint8_t *t = h + i + 12;
        if (!memcmp(t, "soun", 4)) sound++;
        else if (!memcmp(t, "vide", 4) || !memcmp(t, "pict", 4)) other++;
        i += 15;
    }
    return sound > 0 && other == 0;
}

/* an ISO base media file (ftyp at 4): HEIF, an audio M4A, or a video */
static sg_ftype_t ftyp(const uint8_t *h, size_t n)
{
    static const char *const heif[] = { "heic", "heix", "heim", "heis", "hevc", "hevx", "mif1", "msf1",
                                        "avif", "avis", "mif2", NULL };
    static const char *const audio[] = { "M4A ", "M4B ", "M4P ", NULL };
    static const char *const video[] = { "isom", "iso2", "iso3", "iso4", "iso5", "iso6", "iso8", "iso9", "mp41",
                                         "mp42", "qt  ", "M4V ", "M4VH", "M4VP", "avc1", "3gp4", "3gp5", "3gp6",
                                         "3gp7", "3g2a", "3g2b", "dash", "f4v ", "mmp4", "MSNV", "XAVC", NULL };
    uint32_t size = be32(h);
    if (size < 16 || size > n) size = (uint32_t)(n < 64 ? n : 64);
    size &= ~3u;
    /* the major brand first, then the compatible ones */
    const uint8_t *major = h + 8;
    if (brand_in(major, heif)) return SG_FT_HEIF;
    if (brand_in(major, audio)) return SG_FT_M4A;
    if (brand_in(major, video)) {
        /* a video file may list a HEIF brand too: the major decides; an
         * MP4 with sound tracks only (addendum 5) is audio */
        return sound_only(h, n) ? SG_FT_M4A : SG_FT_MP4;
    }
    for (uint32_t o = 16; o + 4 <= size; o += 4) {
        if (brand_in(h + o, heif)) return SG_FT_HEIF;
    }
    for (uint32_t o = 16; o + 4 <= size; o += 4) {
        if (brand_in(h + o, audio)) return SG_FT_M4A;
        if (brand_in(h + o, video)) return sound_only(h, n) ? SG_FT_M4A : SG_FT_MP4;
    }
    return SG_FT_OTHER;
}

/* a ZIP: OpenDocument and EPUB by their first entry "mimetype", Office
 * by [Content_Types].xml and its parts' folder, else an archive */
static sg_ftype_t zip(const uint8_t *h, size_t n)
{
    if (n >= 30 + 8 && le16(h + 26) == 8 && memcmp(h + 30, "mimetype", 8) == 0 && le16(h + 8) == 0) {
        size_t at = 30 + 8 + le16(h + 28), len = le32(h + 18);
        if (at + len <= n) {
            if (len >= 35 && memcmp(h + at, "application/vnd.oasis.opendocument.", 35) == 0) return SG_FT_ODF;
            if (len >= 20 && memcmp(h + at, "application/epub+zip", 20) == 0) return SG_FT_EPUB;
        }
    }
    bool types = false;
    sg_ftype_t office = SG_FT_ZIP;
    size_t o = 0;
    /* the local headers one after the other, as far as the start reaches */
    for (int k = 0; k < 256 && o + 30 <= n && le32(h + o) == 0x04034b50; k++) {
        uint32_t flags = le16(h + o + 6), csize = le32(h + o + 18);
        uint32_t nl = le16(h + o + 26), xl = le16(h + o + 28);
        if (o + 30 + nl > n) break;
        const char *name = (const char *)h + o + 30;
        if (nl == 19 && memcmp(name, "[Content_Types].xml", 19) == 0) types = true;
        if (office == SG_FT_ZIP) {
            if (nl > 5 && memcmp(name, "word/", 5) == 0) office = SG_FT_DOCX;
            else if (nl > 3 && memcmp(name, "xl/", 3) == 0) office = SG_FT_XLSX;
            else if (nl > 4 && memcmp(name, "ppt/", 4) == 0) office = SG_FT_PPTX;
        }
        if (types && office != SG_FT_ZIP) return office;
        if (flags & 0x08) break;       /* the size follows the data: no further headers to find */
        o += 30 + nl + xl + csize;
    }
    return types && office != SG_FT_ZIP ? office : SG_FT_ZIP;
}

/* valid UTF-8 without a NUL (the start may cut the last character) */
static bool utf8_text(const uint8_t *h, size_t n)
{
    size_t i = 0;
    while (i < n) {
        uint8_t c = h[i];
        if (c == 0) return false;
        size_t k = c < 0x80 ? 0 : (c & 0xE0) == 0xC0 ? 1 : (c & 0xF0) == 0xE0 ? 2 : (c & 0xF8) == 0xF0 ? 3 : 9;
        if (k == 9 || (k == 1 && c < 0xC2)) return false;
        if (i + k >= n && k) return true;      /* cut at the end */
        for (size_t j = 1; j <= k; j++) {
            if ((h[i + j] & 0xC0) != 0x80) return false;
        }
        i += k + 1;
    }
    return true;
}

static const char *ext_of(const char *name, char *out, size_t cap)
{
    out[0] = '\0';
    const char *dot = name ? strrchr(name, '.') : NULL;
    if (!dot || !dot[1] || strlen(dot + 1) >= cap) return out;
    size_t i = 0;
    for (const char *s = dot + 1; *s; s++) out[i++] = (char)tolower((unsigned char)*s);
    out[i] = '\0';
    return out;
}

static sg_ftype_t by_name(const char *ext)
{
    static const struct {
        const char *e;
        sg_ftype_t t;
    } map[] = {
        { "jpg", SG_FT_JPEG }, { "jpeg", SG_FT_JPEG }, { "png", SG_FT_PNG }, { "gif", SG_FT_GIF },
        { "webp", SG_FT_WEBP }, { "heic", SG_FT_HEIF }, { "heif", SG_FT_HEIF }, { "avif", SG_FT_HEIF },
        { "mp4", SG_FT_MP4 }, { "mov", SG_FT_MP4 }, { "m4v", SG_FT_MP4 }, { "3gp", SG_FT_MP4 },
        { "mkv", SG_FT_MKV }, { "webm", SG_FT_MKV }, { "pdf", SG_FT_PDF }, { "docx", SG_FT_DOCX },
        { "xlsx", SG_FT_XLSX }, { "pptx", SG_FT_PPTX }, { "odt", SG_FT_ODF }, { "ods", SG_FT_ODF },
        { "odp", SG_FT_ODF }, { "epub", SG_FT_EPUB }, { "doc", SG_FT_OLE }, { "xls", SG_FT_OLE },
        { "ppt", SG_FT_OLE }, { "rtf", SG_FT_RTF }, { "txt", SG_FT_TEXT }, { "md", SG_FT_TEXT },
        { "csv", SG_FT_TEXT }, { "mp3", SG_FT_MP3 }, { "m4a", SG_FT_M4A }, { "zip", SG_FT_ZIP },
        { "ogg", SG_FT_OGG }, { "opus", SG_FT_OGG }, { "oga", SG_FT_OGG }, { "flac", SG_FT_FLAC },
        { "wav", SG_FT_WAV }, { "aac", SG_FT_AAC }, { "m4b", SG_FT_M4A },
    };
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
        if (strcmp(ext, map[i].e) == 0) return map[i].t;
    }
    return SG_FT_OTHER;
}

sg_ftype_t sg_ftype_sniff(const uint8_t *h, size_t n, const char *name)
{
    char ext[8];
    ext_of(name, ext, sizeof(ext));
    if (!h) n = 0;
    if (n > SG_FTYPE_HEAD) n = SG_FTYPE_HEAD;
    if (n >= 3 && h[0] == 0xFF && h[1] == 0xD8 && h[2] == 0xFF) return SG_FT_JPEG;
    if (n >= 8 && memcmp(h, "\x89PNG\r\n\x1a\n", 8) == 0) return SG_FT_PNG;
    if (n >= 6 && (memcmp(h, "GIF87a", 6) == 0 || memcmp(h, "GIF89a", 6) == 0)) return SG_FT_GIF;
    if (n >= 12 && memcmp(h, "RIFF", 4) == 0 && memcmp(h + 8, "WEBP", 4) == 0) return SG_FT_WEBP;
    if (n >= 16 && memcmp(h + 4, "ftyp", 4) == 0) {
        sg_ftype_t t = ftyp(h, n);
        if (t != SG_FT_OTHER) return t;
    }
    if (n >= 4 && h[0] == 0x1A && h[1] == 0x45 && h[2] == 0xDF && h[3] == 0xA3) return SG_FT_MKV;
    /* a PDF may have bytes before its header (up to 1 KB) */
    for (size_t i = 0; n >= 5 && i + 5 <= n && i < 1024; i++) {
        if (memcmp(h + i, "%PDF-", 5) == 0) return SG_FT_PDF;
    }
    if (n >= 4 && le32(h) == 0x04034b50) {
        sg_ftype_t t = zip(h, n);
        if (t == SG_FT_ZIP) {
            /* an Office file whose parts lie beyond the start: its name */
            sg_ftype_t e = by_name(ext);
            if (e == SG_FT_DOCX || e == SG_FT_XLSX || e == SG_FT_PPTX || e == SG_FT_ODF || e == SG_FT_EPUB) {
                bool types = false;
                for (size_t i = 0; i + 19 <= n && i < 4096 && !types; i++)
                    types = memcmp(h + i, e == SG_FT_ODF || e == SG_FT_EPUB ? "mimetype" : "[Content_Types].xml",
                                   e == SG_FT_ODF || e == SG_FT_EPUB ? 8 : 19) == 0;
                if (types) return e;
            }
        }
        return t;
    }
    if (n >= 8 && memcmp(h, "\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1", 8) == 0) return SG_FT_OLE;
    if (n >= 5 && memcmp(h, "{\\rtf", 5) == 0) return SG_FT_RTF;
    if (n >= 3 && memcmp(h, "ID3", 3) == 0) return SG_FT_MP3;
    /* addendum 5: Ogg, FLAC, WAV, AAC in ADTS */
    if (n >= 4 && memcmp(h, "OggS", 4) == 0) return SG_FT_OGG;
    if (n >= 4 && memcmp(h, "fLaC", 4) == 0) return SG_FT_FLAC;
    if (n >= 12 && memcmp(h, "RIFF", 4) == 0 && memcmp(h + 8, "WAVE", 4) == 0) return SG_FT_WAV;
    if (n >= 2 && h[0] == 0xFF && (h[1] & 0xF6) == 0xF0) return SG_FT_AAC;    /* sync, layer 0 */
    if (n >= 2 && h[0] == 0xFF && (h[1] & 0xE0) == 0xE0 && (h[1] & 0x18) != 0x08 && (h[1] & 0x06) != 0)
        return SG_FT_MP3;      /* an MPEG audio frame: a valid version and layer */
    /* text: by its bytes and its name together */
    if (n && (strcmp(ext, "txt") == 0 || strcmp(ext, "md") == 0 || strcmp(ext, "csv") == 0) && utf8_text(h, n))
        return SG_FT_TEXT;
    if (n) {
        /* the bytes say nothing: the name decides */
        sg_ftype_t e = by_name(ext);
        return e == SG_FT_TEXT ? SG_FT_OTHER : e;    /* named text but not valid text: Files */
    }
    return by_name(ext);
}

int sg_ftype_area(sg_ftype_t t, sg_xftp_kind_t kind)
{
    if (kind == SG_XFTP_KIND_VOICE) return SG_AREA_VOICE;
    switch (t) {
    case SG_FT_JPEG:
    case SG_FT_PNG:
    case SG_FT_GIF:
    case SG_FT_WEBP:
    case SG_FT_HEIF:
        return SG_AREA_PHOTOS;
    case SG_FT_MP4:
    case SG_FT_MKV:
        return SG_AREA_VIDEOS;
    case SG_FT_MP3:
    case SG_FT_M4A:
    case SG_FT_OGG:
    case SG_FT_FLAC:
    case SG_FT_WAV:
    case SG_FT_AAC:
        return SG_AREA_AUDIO;
    case SG_FT_PDF:
    case SG_FT_DOCX:
    case SG_FT_XLSX:
    case SG_FT_PPTX:
    case SG_FT_ODF:
    case SG_FT_EPUB:
    case SG_FT_OLE:
    case SG_FT_RTF:
    case SG_FT_TEXT:
        return SG_AREA_DOCUMENTS;
    default:
        return SG_AREA_FILES;
    }
}

const char *sg_ftype_label(sg_ftype_t t)
{
    static const char *const L[SG_FT_COUNT] = {
        [SG_FT_JPEG] = "JPEG", [SG_FT_PNG] = "PNG", [SG_FT_GIF] = "GIF", [SG_FT_WEBP] = "WebP",
        [SG_FT_HEIF] = "HEIC", [SG_FT_MP4] = "MP4", [SG_FT_MKV] = "MKV", [SG_FT_PDF] = "PDF",
        [SG_FT_DOCX] = "DOCX", [SG_FT_XLSX] = "XLSX", [SG_FT_PPTX] = "PPTX", [SG_FT_ODF] = "ODF",
        [SG_FT_EPUB] = "EPUB", [SG_FT_OLE] = "DOC", [SG_FT_RTF] = "RTF", [SG_FT_TEXT] = "TXT",
        [SG_FT_MP3] = "MP3", [SG_FT_M4A] = "M4A", [SG_FT_ZIP] = "ZIP", [SG_FT_OGG] = "OGG",
        [SG_FT_FLAC] = "FLAC", [SG_FT_WAV] = "WAV", [SG_FT_AAC] = "AAC",
    };
    return t < SG_FT_COUNT ? L[t] : NULL;
}
