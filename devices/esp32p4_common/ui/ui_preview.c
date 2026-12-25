/**
 * SimpleGo - ui_preview.c
 * Phone 19j: the plain text of a formatted message. The parsed text is
 * decrypted content: PSRAM only, zeroed before it is freed, never logged.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_preview.h"

#include <string.h>

#include "esp_heap_caps.h"

#include "sg_markdown.h"
#include "simplego_core.h"

/* s of n bytes added at o, cut at a UTF-8 character */
static size_t add(char *out, size_t o, size_t cap, const char *s, size_t n)
{
    if (o + n >= cap) {
        n = cap - 1 - o;
        while (n && ((uint8_t)s[n] & 0xC0) == 0x80) n--;
    }
    memcpy(out + o, s, n);
    out[o + n] = '\0';
    return o + n;
}

bool ui_md_plain(const char *text, size_t len, const char *secret, char *out, size_t cap)
{
    len = text ? strnlen(text, len < SG_MD_MAX_SRC ? len : SG_MD_MAX_SRC) : 0;
    if (!len || !cap) return false;
    size_t n = sg_md_arena_size(len);
    void *arena = heap_caps_malloc(n, MALLOC_CAP_SPIRAM);
    sg_md_doc_t doc;
    bool done = false;
    if (arena && sg_md_parse(text, len, arena, n, &doc)) {
        if (doc.formatted) {
            sg_md_plain(&doc, secret, out, cap);
            done = true;
        }
    } else if (memchr(text, '#', len)) {
        /* no memory: never a secret as it was written */
        add(out, 0, cap, "\xE2\x80\xA6", 3);
        done = true;
    }
    if (arena) {
        memset(arena, 0, n);
        heap_caps_free(arena);
    }
    return done;
}

void ui_md_caption_cut(char *caption, size_t cap)
{
    size_t n = strlen(caption);
    if (n + 4 < cap) return;                    /* whole */
    char *last = NULL;
    int marks = 0;
    for (char *p = caption; *p; p++) {
        if (*p == '#') {
            marks++;
            last = p;
        }
    }
    if (!(marks & 1)) return;
    memset(last, 0, strlen(last));
    if ((size_t)(last - caption) + 4 <= cap) memcpy(last, "\xE2\x80\xA6", 4);
}

void ui_preview_words(const char *preview, const char *word, char *out, size_t cap)
{
    if (!cap) return;
    size_t o = 0, w = strlen(word);
    while (*preview) {
        bool secret = *preview == UI_PREVIEW_SECRET[0];
        size_t n = 1;                   /* a whole UTF-8 character */
        while (((uint8_t)preview[n] & 0xC0) == 0x80) n++;
        const char *from = secret ? word : preview;
        size_t take = secret ? w : n;
        if (o + take >= cap) break;
        memcpy(out + o, from, take);
        o += take;
        preview += secret ? 1 : n;
    }
    out[o] = '\0';
}

/* a file's record ('F', name, size, caption, kind, duration, separated by
 * 0x1F) with its caption plain, the rest kept */
static bool record_filter(const char *text, size_t len, char *out, size_t cap)
{
    size_t c0 = 1;
    for (int seps = 0; c0 < len && seps < 3; c0++)
        if (text[c0] == '\x1f') seps++;
    if (c0 >= len) return false;                /* no caption */
    size_t c1 = c0;
    while (c1 < len && text[c1] != '\x1f') c1++;
    size_t fixed = c0 + (len - c1);             /* the other fields */
    size_t room = fixed + 1 < cap ? cap - fixed : 1;
    char *plain = heap_caps_malloc(room, MALLOC_CAP_SPIRAM);
    if (!plain) return false;
    bool done = ui_md_plain(text + c0, c1 - c0, UI_PREVIEW_SECRET, plain, room);
    if (done) {
        size_t o = add(out, 0, cap, text, c0);
        o = add(out, o, cap, plain, strlen(plain));
        add(out, o, cap, text + c1, len - c1);
    }
    memset(plain, 0, room);
    heap_caps_free(plain);
    return done;
}

bool ui_preview_filter(uint8_t flags, const char *text, size_t len, char *out, size_t cap)
{
    if ((flags & HISTORY_FLAG_INFO_REC) && len > 2 && text[0] == 'F' && text[1] == '\x1f')
        return record_filter(text, len, out, cap);
    return ui_md_plain(text, len, UI_PREVIEW_SECRET, out, cap);
}
