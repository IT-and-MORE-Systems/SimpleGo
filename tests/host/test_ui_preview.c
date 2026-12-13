/**
 * SimpleGo - test_ui_preview.c
 * Phone 19j: the plain text of a formatted message (the P4's chat list
 * preview and viewer caption): no markup, never a secret, also in a
 * file's record and in text cut at the buffer's end.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include <stdio.h>
#include <string.h>

#include "ui_preview.h"
#include "simplego_core.h"

static int s_ok, s_bad;

static void check(int cond, const char *what, int line)
{
    if (cond) {
        s_ok++;
        return;
    }
    s_bad++;
    printf("FAILED line %d: %s\n", line, what);
}
#define CHECK(c) check((c), #c, __LINE__)

static bool filter(uint8_t flags, const char *text, char *out, size_t cap)
{
    return ui_preview_filter(flags, text, strlen(text), out, cap);
}

int main(void)
{
    char out[SG_CHAT_PREVIEW_MAX], words[2 * SG_CHAT_PREVIEW_MAX];

    /* a plain message is the core's to show */
    CHECK(!filter(0, "hello 1 < 2", out, sizeof(out)));

    CHECK(filter(0, "**PIN** is #1234#\nbye", out, sizeof(out)));
    CHECK(!strcmp(out, "PIN is \x1a bye"));
    ui_preview_words(out, "Geheim", words, sizeof(words));
    CHECK(!strcmp(words, "PIN is Geheim bye"));

    /* a secret past the preview's cut: its mark, never its text */
    char far[160];
    memset(far, 'a', 90);
    strcpy(far + 90, " #topsecret# end");
    CHECK(filter(0, far, out, sizeof(out)));
    CHECK(!strstr(out, "top") && strlen(out) < sizeof(out));

    /* the words put in never pass the buffer */
    char small[8];
    ui_preview_words("ab\x1a\x1a\x1a", "Secret", small, sizeof(small));
    CHECK(strlen(small) < sizeof(small) && !strncmp(small, "ab", 2));

    /* a file's record: the caption plain, the other fields as they were */
    CHECK(filter(HISTORY_FLAG_INFO_REC, "F\x1f""a.jpg\x1f""123\x1f""*see* #x#\x1f""image", out, sizeof(out)));
    CHECK(!strcmp(out, "F\x1f""a.jpg\x1f""123\x1f""see \x1a\x1f""image"));
    CHECK(!filter(HISTORY_FLAG_INFO_REC, "F\x1f""a.jpg\x1f""123\x1f""plain\x1f""image", out, sizeof(out)));
    CHECK(!filter(HISTORY_FLAG_INFO_REC, "F\x1f""a.jpg\x1f""123", out, sizeof(out)));

    /* a long name and caption: cut inside the buffer, no secret */
    char rec[300];
    snprintf(rec, sizeof(rec), "F\x1f%070d.jpg\x1f""123\x1f""#hidden# %060d\x1f""image", 0, 0);
    CHECK(filter(HISTORY_FLAG_INFO_REC, rec, out, sizeof(out)));
    CHECK(strlen(out) < sizeof(out) && !strstr(out, "hidden"));
    snprintf(rec, sizeof(rec), "F\x1f%0120d.jpg\x1f""123\x1f""#hidden#\x1f""image", 0);
    CHECK(filter(HISTORY_FLAG_INFO_REC, rec, out, sizeof(out)));
    CHECK(strlen(out) < sizeof(out) && !strstr(out, "hidden"));

    /* every small buffer holds */
    for (size_t cap = 1; cap <= 24; cap++) {
        char tiny[32];
        memset(tiny, 'Z', sizeof(tiny));
        filter(HISTORY_FLAG_INFO_REC, "F\x1f""n\x1f""1\x1f""**c** #s#\x1f""image", tiny, cap);
        CHECK(memchr(tiny, '\0', cap) && tiny[cap] == 'Z');
    }

    /* a caption cut off with a secret open: the secret goes */
    char cut[16] = "note #secretab";         /* at the cap */
    ui_md_caption_cut(cut, sizeof(cut));
    CHECK(!strstr(cut, "secret") && !strncmp(cut, "note ", 5));
    char whole[64] = "a # sign";
    ui_md_caption_cut(whole, sizeof(whole));
    CHECK(!strcmp(whole, "a # sign"));
    char pair[16] = "x #s# and more";
    ui_md_caption_cut(pair, sizeof(pair));
    CHECK(!strcmp(pair, "x #s# and more"));

    printf("test_ui_preview: %d ok, %d failed\n", s_ok, s_bad);
    return s_bad ? 1 : 0;
}
