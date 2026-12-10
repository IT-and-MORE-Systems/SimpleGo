/**
 * SimpleGo - test_sg_ftype.c
 * Phone 18 addendum 4: a file's type and vault area from its first bytes
 * (sg_ftype), per row of the briefing's table, and names that lie.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "sg_ftype.h"
#include "sg_files.h"

#include <stdio.h>
#include <string.h>

static int s_fail, s_ok;
#define CHECK(c, msg) do { if (c) { s_ok++; printf("ok   %s\n", msg); } \
                           else { s_fail++; printf("FAIL %s (line %d)\n", msg, __LINE__); } } while (0)

static uint8_t s_b[4096];

static size_t put(size_t at, const void *d, size_t n)
{
    memcpy(s_b + at, d, n);
    return at + n;
}

static void le16(size_t at, unsigned v)
{
    s_b[at] = (uint8_t)v;
    s_b[at + 1] = (uint8_t)(v >> 8);
}

static void le32(size_t at, unsigned v)
{
    le16(at, v & 0xFFFF);
    le16(at + 2, v >> 16);
}

/* a ZIP local header with a stored entry */
static size_t zip_entry(size_t at, const char *name, const char *data)
{
    size_t nl = strlen(name), dl = strlen(data);
    memset(s_b + at, 0, 30);
    le32(at, 0x04034b50);
    le16(at + 4, 20);
    le32(at + 18, (unsigned)dl);
    le32(at + 22, (unsigned)dl);
    le16(at + 26, (unsigned)nl);
    at = put(at + 30, name, nl);
    return put(at, data, dl);
}

static size_t ftyp(const char *major, const char *compat)
{
    memset(s_b, 0, 32);
    s_b[3] = 24;
    memcpy(s_b + 4, "ftyp", 4);
    memcpy(s_b + 8, major, 4);
    memcpy(s_b + 16, compat, 4);
    memcpy(s_b + 20, "mp41", 4);
    return 32;
}

static void row(sg_ftype_t want, sg_area_t area, size_t n, const char *name, const char *what)
{
    sg_ftype_t t = sg_ftype_sniff(s_b, n, name);
    char msg[160];
    snprintf(msg, sizeof(msg), "type: %s -> %s, area %d", what, sg_ftype_label(want) ? sg_ftype_label(want) : "other",
             (int)area);
    CHECK(t == want && sg_ftype_area(t, SG_XFTP_KIND_FILE) == (int)area, msg);
}

int main(void)
{
    size_t n;
    /* Photos */
    memcpy(s_b, "\xFF\xD8\xFF\xE1\x00\x10", 6);
    row(SG_FT_JPEG, SG_AREA_PHOTOS, 64, "a.jpg", "JPEG FF D8 FF");
    row(SG_FT_JPEG, SG_AREA_PHOTOS, 64, "a.pdf", "a JPEG named .pdf");
    memcpy(s_b, "\x89PNG\r\n\x1a\n", 8);
    row(SG_FT_PNG, SG_AREA_PHOTOS, 64, "b.png", "PNG");
    memcpy(s_b, "GIF89a", 6);
    row(SG_FT_GIF, SG_AREA_PHOTOS, 64, "c.gif", "GIF8");
    memcpy(s_b, "RIFF\x10\0\0\0WEBPVP8 ", 16);
    row(SG_FT_WEBP, SG_AREA_PHOTOS, 64, "d.webp", "RIFF....WEBP");
    n = ftyp("heic", "mif1");
    row(SG_FT_HEIF, SG_AREA_PHOTOS, n, "e.heic", "ftyp heic");
    n = ftyp("mif1", "heic");
    row(SG_FT_HEIF, SG_AREA_PHOTOS, n, "f.bin", "ftyp mif1, unnamed");
    n = ftyp("avif", "mif1");
    row(SG_FT_HEIF, SG_AREA_PHOTOS, n, "g.avif", "ftyp avif");
    /* Videos */
    n = ftyp("isom", "iso2");
    row(SG_FT_MP4, SG_AREA_VIDEOS, n, "v.mp4", "ftyp isom");
    n = ftyp("qt  ", "qt  ");
    row(SG_FT_MP4, SG_AREA_VIDEOS, n, "v.mov", "ftyp qt (MOV)");
    n = ftyp("M4V ", "isom");
    row(SG_FT_MP4, SG_AREA_VIDEOS, n, "v.m4v", "ftyp M4V");
    n = ftyp("mp42", "isom");
    row(SG_FT_MP4, SG_AREA_VIDEOS, n, "v.jpg", "an MP4 named .jpg");
    memcpy(s_b, "\x1A\x45\xDF\xA3\x01", 5);
    row(SG_FT_MKV, SG_AREA_VIDEOS, 64, "w.webm", "WebM / Matroska");
    /* Documents */
    memcpy(s_b, "%PDF-1.7\n", 9);
    row(SG_FT_PDF, SG_AREA_DOCUMENTS, 64, "p.pdf", "PDF");
    row(SG_FT_PDF, SG_AREA_DOCUMENTS, 64, "p.jpg", "a PDF named .jpg");
    n = zip_entry(0, "[Content_Types].xml", "<Types/>");
    n = zip_entry(n, "_rels/.rels", "<Relationships/>");
    n = zip_entry(n, "word/document.xml", "<w:document/>");
    row(SG_FT_DOCX, SG_AREA_DOCUMENTS, n, "x.docx", "OOXML word/");
    row(SG_FT_DOCX, SG_AREA_DOCUMENTS, n, "x.zip", "a DOCX named .zip");
    n = zip_entry(0, "[Content_Types].xml", "<Types/>");
    n = zip_entry(n, "xl/workbook.xml", "<workbook/>");
    row(SG_FT_XLSX, SG_AREA_DOCUMENTS, n, "x.xlsx", "OOXML xl/");
    n = zip_entry(0, "[Content_Types].xml", "<Types/>");
    n = zip_entry(n, "ppt/presentation.xml", "<p/>");
    row(SG_FT_PPTX, SG_AREA_DOCUMENTS, n, "x.pptx", "OOXML ppt/");
    n = zip_entry(0, "mimetype", "application/vnd.oasis.opendocument.text");
    row(SG_FT_ODF, SG_AREA_DOCUMENTS, n, "o.odt", "OpenDocument mimetype");
    n = zip_entry(0, "mimetype", "application/epub+zip");
    row(SG_FT_EPUB, SG_AREA_DOCUMENTS, n, "b.epub", "EPUB mimetype");
    memcpy(s_b, "\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1", 8);
    row(SG_FT_OLE, SG_AREA_DOCUMENTS, 64, "old.doc", "old Office (OLE)");
    memcpy(s_b, "{\\rtf1\\ansi", 11);
    row(SG_FT_RTF, SG_AREA_DOCUMENTS, 64, "r.rtf", "RTF");
    const char *txt = "Name,Wert\nA,1\nGr\xC3\xBC\xC3\x9F" "e,2\n";
    memcpy(s_b, txt, strlen(txt));
    row(SG_FT_TEXT, SG_AREA_DOCUMENTS, strlen(txt), "t.csv", "UTF-8 text named .csv");
    row(SG_FT_TEXT, SG_AREA_DOCUMENTS, strlen(txt), "t.md", "UTF-8 text named .md");
    row(SG_FT_OTHER, SG_AREA_FILES, strlen(txt), "t.log", "text with another name: Files");
    memcpy(s_b, "ab\0cd", 5);
    row(SG_FT_OTHER, SG_AREA_FILES, 5, "nul.txt", "a NUL in a .txt: Files");
    memcpy(s_b, "a\xC3", 2);
    s_b[2] = 'x';
    row(SG_FT_OTHER, SG_AREA_FILES, 3, "bad.txt", "broken UTF-8 in a .txt: Files");
    /* Files */
    n = zip_entry(0, "readme.txt", "hello");
    row(SG_FT_ZIP, SG_AREA_FILES, n, "a.zip", "a plain ZIP");
    row(SG_FT_ZIP, SG_AREA_FILES, n, "a.docx", "a plain ZIP named .docx");
    /* Audio (addendum 5) */
    memcpy(s_b, "ID3\x04\0\0\0\0\0\0", 10);
    row(SG_FT_MP3, SG_AREA_AUDIO, 64, "s.mp3", "MP3 (ID3)");
    row(SG_FT_MP3, SG_AREA_AUDIO, 64, "song.bin", "MP3 named .bin");
    memset(s_b, 0, 64);
    memcpy(s_b, "\xFF\xFB\x90\x64", 4);
    row(SG_FT_MP3, SG_AREA_AUDIO, 64, "frame", "MP3 (a frame sync)");
    n = ftyp("M4A ", "isom");
    row(SG_FT_M4A, SG_AREA_AUDIO, n, "s.m4a", "M4A (ftyp M4A)");
    n = ftyp("M4B ", "isom");
    row(SG_FT_M4A, SG_AREA_AUDIO, n, "s.m4b", "M4B (an audio book)");
    /* mp42 with a sound track only, then with a video track too */
    n = ftyp("mp42", "isom");
    n = put(n, "\0\0\0\x21hdlr\0\0\0\0\0\0\0\0soun", 20);
    row(SG_FT_M4A, SG_AREA_AUDIO, n, "rec.mp4", "MP4 (mp42) with a sound track only");
    n = put(n, "\0\0\0\x21hdlr\0\0\0\0\0\0\0\0vide", 20);
    row(SG_FT_MP4, SG_AREA_VIDEOS, n, "clip.mp4", "MP4 with sound and video");
    memset(s_b, 0, 64);
    memcpy(s_b, "OggS\0\x02", 6);
    row(SG_FT_OGG, SG_AREA_AUDIO, 64, "v.opus", "Ogg (OggS)");
    memcpy(s_b, "fLaC\0\0\0\x22", 8);
    row(SG_FT_FLAC, SG_AREA_AUDIO, 64, "x.flac", "FLAC (fLaC)");
    memcpy(s_b, "RIFF\x24\0\0\0WAVEfmt ", 16);
    row(SG_FT_WAV, SG_AREA_AUDIO, 64, "r.wav", "WAV (RIFF....WAVE)");
    memset(s_b, 0, 64);
    memcpy(s_b, "\xFF\xF1\x50\x80", 4);
    row(SG_FT_AAC, SG_AREA_AUDIO, 64, "a.aac", "AAC (ADTS)");
    memcpy(s_b, "\xFF\xF9\x50\x80", 4);
    row(SG_FT_AAC, SG_AREA_AUDIO, 64, "a.bin", "AAC (ADTS, MPEG-2) named .bin");
    memset(s_b, 0, 64);
    memcpy(s_b, "MZ\x90\0", 4);
    row(SG_FT_OTHER, SG_AREA_FILES, 64, "p.exe", "a program: Files");
    /* the name only when the bytes say nothing */
    memset(s_b, 0x11, 64);
    row(SG_FT_JPEG, SG_AREA_PHOTOS, 64, "unknown.JPG", "unknown bytes named .JPG");
    row(SG_FT_OTHER, SG_AREA_FILES, 64, "noname", "unknown bytes, no extension");
    row(SG_FT_OTHER, SG_AREA_FILES, 0, NULL, "nothing at all");
    /* a voice message by the message's kind */
    memcpy(s_b, "\xFF\xD8\xFF", 3);
    CHECK(sg_ftype_area(sg_ftype_sniff(s_b, 64, "v.jpg"), SG_XFTP_KIND_VOICE) == SG_AREA_VOICE,
          "type: a voice message by the message, whatever its bytes");
    printf("\n%d ok, %d failed\n", s_ok, s_fail);
    return s_fail ? 1 : 0;
}
