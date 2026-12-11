/**
 * SimpleGo - sg_send.c
 * Phone 18s: the rule, the plan and the neutral name of a file that is
 * sent (sg_send.h). No storage here: the stream is in state/sg_files.c,
 * the stored values in state/sg_files.c (global) and
 * state/smp_contacts.c (per contact).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "sg_send.h"

#include <stdio.h>
#include <string.h>

bool sg_send_strip_effective(bool global, uint8_t override)
{
    if (override == SG_STRIP_ON) return true;
    if (override == SG_STRIP_OFF) return false;
    return global;
}

uint8_t sg_send_categories(const sg_meta_t *m)
{
    uint8_t c = 0;
    if (!m) return 0;
    for (int i = 0; i < m->n && i < SG_META_ITEMS_MAX; i++) {
        switch (m->items[i].field) {
        case SG_MF_LOCATION:
            c |= SG_SEND_CAT_LOCATION;
            break;
        case SG_MF_MAKE:
        case SG_MF_MODEL:
        case SG_MF_SERIAL:
        case SG_MF_LENS:
        case SG_MF_MAKERNOTE:
            c |= SG_SEND_CAT_CAMERA;
            break;
        case SG_MF_TAKEN:
        case SG_MF_CREATED:
        case SG_MF_MODIFIED:
            c |= SG_SEND_CAT_TIME;
            break;
        case SG_MF_AUTHOR:
        case SG_MF_LAST_BY:
        case SG_MF_COMPANY:
        case SG_MF_MANAGER:
        case SG_MF_REVIEWER:
        case SG_MF_COPYRIGHT:
            c |= SG_SEND_CAT_AUTHOR;
            break;
        case SG_MF_SOFTWARE:
            c |= SG_SEND_CAT_SOFTWARE;
            break;
        case SG_MF_ORIENTATION:
            break;              /* kept: the picture stays upright */
        default:
            c |= SG_SEND_CAT_OTHER;
            break;
        }
    }
    if (m->more) c |= SG_SEND_CAT_OTHER;
    return c;
}

/* types that carry no details at all */
static bool carries_none(sg_ftype_t t)
{
    return t == SG_FT_TEXT;
}

sg_send_plan_t sg_send_plan_of(bool strip, sg_ftype_t t, const sg_meta_t *m)
{
    if (!strip) return SG_SEND_ORIGINAL;
    if (carries_none(t)) return SG_SEND_RENAME;
    if (m && m->readable && m->can_clean && sg_meta_cleanable(t)) return SG_SEND_CLEAN;
    return SG_SEND_WARN;
}

const char *sg_send_prefix(sg_ftype_t t, sg_xftp_kind_t kind)
{
    switch (sg_ftype_area(t, kind)) {
    case SG_AREA_PHOTOS: return "IMG";
    case SG_AREA_VIDEOS: return "VID";
    case SG_AREA_AUDIO:
    case SG_AREA_VOICE: return "AUD";
    default: return "DOC";      /* Documents, Files, Notes */
    }
}

/* the original's extension, lower case, if it is 1 to 5 letters or
 * digits; "" otherwise */
static void orig_ext(const char *orig, char out[8])
{
    out[0] = '\0';
    if (!orig) return;
    const char *dot = strrchr(orig, '.');
    if (!dot || dot == orig) return;
    size_t n = strlen(dot + 1);
    if (n < 1 || n > 5) return;
    for (size_t i = 0; i < n; i++) {
        char c = dot[1 + i];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) {
            out[0] = '\0';
            return;
        }
        out[i] = c;
    }
    out[n] = '\0';
}

/* the original's extension if it is one of list (NULL-terminated), else
 * the first of the list */
static void one_of(const char *orig, const char *const *list, char out[8])
{
    char e[8];
    orig_ext(orig, e);
    for (int i = 0; list[i]; i++) {
        if (strcmp(e, list[i]) == 0) {
            snprintf(out, 8, "%s", list[i]);
            return;
        }
    }
    snprintf(out, 8, "%s", list[0]);
}

void sg_send_ext(sg_ftype_t t, const char *orig, char out[8])
{
    static const char *const mp4[] = { "mp4", "mov", "m4v", "3gp", NULL };
    static const char *const mkv[] = { "mkv", "webm", NULL };
    static const char *const heif[] = { "heic", "heif", "avif", NULL };
    static const char *const odf[] = { "odt", "ods", "odp", "odg", NULL };
    static const char *const ole[] = { "doc", "xls", "ppt", NULL };
    static const char *const text[] = { "txt", "md", "csv", NULL };
    static const char *const ogg[] = { "ogg", "opus", "oga", NULL };
    const char *fixed = NULL;
    switch (t) {
    case SG_FT_JPEG: fixed = "jpg"; break;
    case SG_FT_PNG: fixed = "png"; break;
    case SG_FT_GIF: fixed = "gif"; break;
    case SG_FT_WEBP: fixed = "webp"; break;
    case SG_FT_PDF: fixed = "pdf"; break;
    case SG_FT_DOCX: fixed = "docx"; break;
    case SG_FT_XLSX: fixed = "xlsx"; break;
    case SG_FT_PPTX: fixed = "pptx"; break;
    case SG_FT_EPUB: fixed = "epub"; break;
    case SG_FT_RTF: fixed = "rtf"; break;
    case SG_FT_MP3: fixed = "mp3"; break;
    case SG_FT_M4A: fixed = "m4a"; break;
    case SG_FT_ZIP: fixed = "zip"; break;
    case SG_FT_FLAC: fixed = "flac"; break;
    case SG_FT_WAV: fixed = "wav"; break;
    case SG_FT_AAC: fixed = "aac"; break;
    case SG_FT_MP4: one_of(orig, mp4, out); return;
    case SG_FT_MKV: one_of(orig, mkv, out); return;
    case SG_FT_HEIF: one_of(orig, heif, out); return;
    case SG_FT_ODF: one_of(orig, odf, out); return;
    case SG_FT_OLE: one_of(orig, ole, out); return;
    case SG_FT_TEXT: one_of(orig, text, out); return;
    case SG_FT_OGG: one_of(orig, ogg, out); return;
    default: orig_ext(orig, out); return;
    }
    snprintf(out, 8, "%s", fixed);
}

/* the civil date of a day count since 1970-01-01 (H. Hinnant's algorithm):
 * no time zone, no library */
static void civil(int64_t days, int *y, int *m, int *d)
{
    days += 719468;
    int64_t era = (days >= 0 ? days : days - 146096) / 146097;
    int64_t doe = days - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t yy = yoe + era * 400;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153;
    *d = (int)(doy - (153 * mp + 2) / 5 + 1);
    *m = (int)(mp < 10 ? mp + 3 : mp - 9);
    *y = (int)(yy + (*m <= 2));
}

int sg_send_name(char *out, size_t cap, sg_ftype_t t, sg_xftp_kind_t kind, const char *orig, int64_t utc,
                 int clash)
{
    if (!out || cap == 0) return -1;
    out[0] = '\0';
    int64_t days = utc >= 0 ? utc / 86400 : -((-utc + 86399) / 86400);
    int64_t sec = utc - days * 86400;
    int y, mo, d;
    civil(days, &y, &mo, &d);
    char ext[8];
    sg_send_ext(t, orig, ext);
    char n[16] = "";
    if (clash > 0) snprintf(n, sizeof(n), "_%d", clash);
    int k = snprintf(out, cap, "%s_%04d%02d%02d_%02d%02d%02d%s%s%s", sg_send_prefix(t, kind), y, mo, d,
                     (int)(sec / 3600), (int)(sec / 60 % 60), (int)(sec % 60), n, ext[0] ? "." : "", ext);
    if (k < 0 || (size_t)k >= cap) {
        out[0] = '\0';
        return -1;
    }
    return k;
}

static int64_t s_clash_sec = -1;
static int s_clash_n;

int sg_send_clash(int64_t utc)
{
    if (utc != s_clash_sec) {
        s_clash_sec = utc;
        s_clash_n = 0;
        return 0;
    }
    return ++s_clash_n;
}

void sg_send_clash_reset(void)
{
    s_clash_sec = -1;
    s_clash_n = 0;
}
