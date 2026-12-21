/**
 * SimpleGo - sg_info.c
 * Info records (simplego_core.h, "INFO RECORDS"): read and written here,
 * for the chat (smp_chat_rx.c), the files the device sends (sg_outfile.c)
 * and the host tests. Phone 24d: moved out of smp_chat_rx.c, a sent
 * file's send record added.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "simplego_core.h"
#include "sg_info_int.h"
#include "sg_name.h"

#include <stdio.h>
#include <string.h>

#define INFO_SEP SG_INFO_SEP

size_t sg_info_param(char *dst, size_t o, size_t cap, const char *src, bool keep_nl)
{
    if (o + 1 >= cap) return o;
    dst[o++] = INFO_SEP;
    const unsigned char *s = (const unsigned char *)(src ? src : "");
    while (*s) {
        size_t n = 1;
        if (*s >= 0xF0) n = 4;
        else if (*s >= 0xE0) n = 3;
        else if (*s >= 0xC0) n = 2;
        if (o + n >= cap) break;
        bool whole = true;
        for (size_t i = 0; i < n; i++) {
            if (!s[i]) whole = false;
        }
        if (!whole) break;
        if (n == 1 && *s < 0x20 && !(keep_nl && *s == '\n')) {
            dst[o++] = ' ';
        } else {
            memcpy(&dst[o], s, n);
            o += n;
        }
        s += n;
    }
    dst[o] = '\0';
    return o;
}

static const struct {
    char tag;
    sg_info_type_t type;
} s_info_tags[] = {
    { 'F', SG_INFO_FILE },
    { 'C', SG_INFO_CALL },
    { 'G', SG_INFO_GROUP_INV },
    { 'R', SG_INFO_RENEGOTIATED },
    { 'N', SG_INFO_RENEG_FAILED },
};

/* field i (0 = the first parameter) of a record: start and length */
static bool info_field(const char *text, size_t len, int i, const char **f, size_t *flen)
{
    size_t p = 1;
    for (int k = 0; k <= i; k++) {
        if (p >= len || text[p] != INFO_SEP) return false;
        p++;
        size_t e = p;
        while (e < len && text[e] != INFO_SEP && text[e]) e++;
        if (k == i) {
            *f = &text[p];
            *flen = e - p;
            return true;
        }
        p = e;
    }
    return false;
}

/* a field into dst (cap with NUL), cut at a UTF-8 character */
static void info_copy(char *dst, size_t cap, const char *f, size_t n)
{
    if (n > cap - 1) {
        n = cap - 1;
        while (n > 0 && ((unsigned char)f[n] & 0xC0) == 0x80) n--;
    }
    memcpy(dst, f, n);
    dst[n] = '\0';
}

/* Phone 24d: a sent file's send record (fields 5 to 7), all three or none */
static void sent_record(const char *text, size_t len, sg_info_t *out)
{
    const char *f;
    size_t n;
    if (!info_field(text, len, 5, &f, &n) || n != 1) return;
    char plan = f[0];
    if (plan != SG_INFO_SENT_ORIGINAL && plan != SG_INFO_SENT_CLEANED && plan != SG_INFO_SENT_RENAMED &&
        plan != SG_INFO_SENT_AS_IS)
        return;
    if (!info_field(text, len, 6, &f, &n) || n != 1 || f[0] < '0' || f[0] > '4') return;
    uint8_t mark = (uint8_t)(f[0] - '0');
    if (!info_field(text, len, 7, &f, &n) || n < 1 || n > 3) return;
    unsigned c = 0;
    for (size_t i = 0; i < n; i++) {
        if (f[i] < '0' || f[i] > '9') return;
        c = c * 10 + (unsigned)(f[i] - '0');
    }
    if (c > 255) return;
    out->sent_plan = plan;
    out->sent_mark = mark;
    out->sent_categories = (uint8_t)c;
}

bool sg_info_parse(const char *text, size_t len, sg_info_t *out)
{
    if (!text || !out || len == 0) return false;
    len = strnlen(text, len);
    if (len == 0 || (len > 1 && text[1] != INFO_SEP)) return false;
    memset(out, 0, sizeof(*out));
    out->duration = -1;
    for (size_t i = 0; i < sizeof(s_info_tags) / sizeof(s_info_tags[0]); i++) {
        if (s_info_tags[i].tag == text[0]) out->type = s_info_tags[i].type;
    }
    const char *f;
    size_t n;
    switch (out->type) {
    case SG_INFO_FILE:
        if (info_field(text, len, 0, &f, &n)) sg_name_fitn(out->name, sizeof(out->name), f, n, false);
        if (info_field(text, len, 1, &f, &n)) {
            for (size_t i = 0; i < n && f[i] >= '0' && f[i] <= '9'; i++) out->size = out->size * 10 + (uint64_t)(f[i] - '0');
        }
        if (info_field(text, len, 2, &f, &n)) info_copy(out->caption, sizeof(out->caption), f, n);
        if (info_field(text, len, 3, &f, &n)) {
            if (n == 5 && memcmp(f, "image", 5) == 0) out->kind = SG_INFO_KIND_PICTURE;
            else if (n == 5 && memcmp(f, "voice", 5) == 0) out->kind = SG_INFO_KIND_VOICE;
            else if (n == 5 && memcmp(f, "video", 5) == 0) out->kind = SG_INFO_KIND_VIDEO;
        }
        if (info_field(text, len, 4, &f, &n) && n > 0 && n < 10) {
            int32_t d = 0;
            size_t i = 0;
            for (; i < n && f[i] >= '0' && f[i] <= '9'; i++) d = d * 10 + (f[i] - '0');
            if (i == n) out->duration = d;
        }
        sent_record(text, len, out);
        break;
    case SG_INFO_GROUP_INV:
        if (info_field(text, len, 0, &f, &n)) info_copy(out->name, sizeof(out->name), f, n);
        break;
    default:
        break;
    }
    return true;
}

void sg_info_format_en(const sg_info_t *info, char *out, size_t cap)
{
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!info) return;
    switch (info->type) {
    case SG_INFO_FILE: {
        /* Phone 18: shown and kept on SimpleGo Phone; elsewhere one line */
        static const char *const what[] = { "File", "Picture", "Voice message", "Video" };
        unsigned k = (unsigned)info->kind < 4 ? (unsigned)info->kind : 0;
        int n = snprintf(out, cap, "%s, on SimpleGo Phone only", what[k]);
        if (info->caption[0] && n > 0 && (size_t)n < cap - 2) snprintf(&out[n], cap - (size_t)n, "\n%s", info->caption);
        break;
    }
    case SG_INFO_CALL:
        snprintf(out, cap, "Call not supported on this device");
        break;
    case SG_INFO_GROUP_INV:
        snprintf(out, cap, "Group invitation from %s. Groups are not supported on this device yet.", info->name);
        break;
    case SG_INFO_RENEGOTIATED:
        snprintf(out, cap, "Encryption renegotiated");
        break;
    case SG_INFO_RENEG_FAILED:
        snprintf(out, cap, "Encryption not renegotiated: no connection. Ask your contact to try again.");
        break;
    default:
        snprintf(out, cap, "Notice of a newer firmware");
        break;
    }
}

size_t sg_info_file_record(char *out, size_t cap, const sg_info_file_t *f)
{
    if (!out || cap == 0) return 0;
    out[0] = '\0';
    if (!f || cap < 16) return 0;
    char name[SG_INFO_NAME_MAX], size[24], dur[12] = "";
    sg_name_fit(name, sizeof(name), f->name && f->name[0] ? f->name : "file", true);
    snprintf(size, sizeof(size), "%llu", (unsigned long long)f->size);
    const char *kind = f->kind && f->kind[0] ? f->kind : "file";
    if (f->duration >= 0 && (strcmp(kind, "voice") == 0 || strcmp(kind, "video") == 0))
        snprintf(dur, sizeof(dur), "%ld", (long)f->duration);
    /* the caption stays third; kind and duration after it (older firmware
     * reads the first three), the send record last (before Phone 24d: the
     * first five) */
    out[0] = 'F';
    size_t n = sg_info_param(out, 1, cap, name, false);
    n = sg_info_param(out, n, cap, size, false);
    n = sg_info_param(out, n, cap, f->caption ? f->caption : "", true);
    n = sg_info_param(out, n, cap, kind, false);
    n = sg_info_param(out, n, cap, dur, false);
    if (f->sent_plan != SG_INFO_SENT_NONE) {
        char plan[2] = { f->sent_plan, '\0' };
        char mark[2] = { (char)('0' + (f->sent_mark <= 4 ? f->sent_mark : 0)), '\0' };
        char cats[4];
        snprintf(cats, sizeof(cats), "%u", (unsigned)f->sent_categories);
        n = sg_info_param(out, n, cap, plan, false);
        n = sg_info_param(out, n, cap, mark, false);
        n = sg_info_param(out, n, cap, cats, false);
    }
    return n;
}
