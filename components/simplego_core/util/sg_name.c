/**
 * SimpleGo - sg_name.c
 * Phone 24d: a file's name as the core keeps it (sg_name.h)
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "sg_name.h"

#include <stdint.h>
#include <string.h>

#define ELL        "\xE2\x80\xA6"   /* U+2026 */
#define ELL_N      3
#define EXT_MAX    11               /* the dot and up to 10 bytes */
#define TAIL_CHARS 3                /* characters kept before the extension */

static bool cont(char c)
{
    return ((uint8_t)c & 0xC0) == 0x80;
}

static size_t put(char *out, size_t o, const char *s, size_t n, bool file)
{
    for (size_t i = 0; i < n; i++) {
        uint8_t c = (uint8_t)s[i];
        if (c < 0x20 || c == 0x7f) out[o + i] = file ? '_' : ' ';
        else if (file && (c == '/' || c == '\\')) out[o + i] = '_';
        else out[o + i] = (char)c;
    }
    return o + n;
}

size_t sg_name_fitn(char *out, size_t cap, const char *in, size_t n, bool file)
{
    if (!out || cap == 0) return 0;
    if (!in) {
        in = "";
        n = 0;
    }
    n = strnlen(in, n);
    if (n <= cap - 1) {
        put(out, 0, in, n, file);
        out[n] = '\0';
        return n;
    }
    if (cap < 24) {
        /* no room for a middle: the start */
        size_t k = cap - 1;
        while (k > 0 && cont(in[k])) k--;
        put(out, 0, in, k, file);
        out[k] = '\0';
        return k;
    }
    /* the tail: the extension and the characters before it */
    size_t ts = n;
    size_t dot = n;
    while (dot > 0 && in[dot - 1] != '.') dot--;
    if (dot > 1 && n - (dot - 1) <= EXT_MAX) ts = dot - 1;
    for (int k = 0; k < TAIL_CHARS && ts > 0; k++) {
        do ts--; while (ts > 0 && cont(in[ts]));
    }
    size_t room = cap - 1 - ELL_N;
    if (n - ts > room / 2) {
        /* never more than half of what fits */
        ts = n - room / 2;
        while (ts < n && cont(in[ts])) ts++;
    }
    size_t tail = n - ts;
    size_t he = room - tail;
    while (he > 0 && cont(in[he])) he--;
    size_t o = put(out, 0, in, he, file);
    memcpy(out + o, ELL, ELL_N);
    o += ELL_N;
    o = put(out, o, in + ts, tail, file);
    out[o] = '\0';
    return o;
}

size_t sg_name_fit(char *out, size_t cap, const char *in, bool file)
{
    return sg_name_fitn(out, cap, in, in ? strlen(in) : 0, file);
}
