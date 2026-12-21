/**
 * SimpleGo - test_sg_info.c
 * Phone 24d: a file's info record and its name.
 *   - records as older firmware wrote them (three and five fields) still
 *     load, with no send record ("not recorded"), never a wrong mark;
 *   - a sent file's send record (plan, mark of the copy that went, the
 *     details it lost or kept) is written and read back for every plan
 *     and mark; a damaged one reads as none;
 *   - a file's name: up to SG_INFO_NAME_MAX - 1 bytes kept whole (100
 *     characters, umlauts), a longer one loses its middle and keeps its
 *     extension, never splits a character, and the chat's record, the
 *     received file and the vault keep the same name (sg_name_fit is
 *     stable: fitting a fitted name changes nothing).
 * The test names are made up.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "simplego_core.h"
#include "sg_info_int.h"
#include "sg_name.h"
#include "sg_send.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int s_fail, s_ok;
#define CHECK(c, msg) do { if (c) { s_ok++; printf("ok   %s\n", msg); } \
                           else { s_fail++; printf("FAIL %s (line %d)\n", msg, __LINE__); } } while (0)

/* valid UTF-8, no control character */
static int utf8_ok(const char *s)
{
    const unsigned char *p = (const unsigned char *)s;
    while (*p) {
        int n = *p < 0x80 ? 1 : (*p & 0xE0) == 0xC0 ? 2 : (*p & 0xF0) == 0xE0 ? 3 : (*p & 0xF8) == 0xF0 ? 4 : 0;
        if (!n || *p < 0x20) return 0;
        for (int i = 1; i < n; i++)
            if ((p[i] & 0xC0) != 0x80) return 0;
        p += n;
    }
    return 1;
}

static int ends_with(const char *s, const char *e)
{
    size_t a = strlen(s), b = strlen(e);
    return a >= b && strcmp(s + a - b, e) == 0;
}

static void old_records(void)
{
    sg_info_t in;
    /* firmware before Phone 18 (name, size, caption) */
    const char r3[] = "F\x1fReport.pdf\x1f" "1500\x1f";
    CHECK(sg_info_parse(r3, sizeof(r3) - 1, &in) && in.type == SG_INFO_FILE && strcmp(in.name, "Report.pdf") == 0 &&
              in.size == 1500 && in.kind == SG_INFO_KIND_FILE && in.sent_plan == SG_INFO_SENT_NONE,
          "three fields: a file, no send record");
    /* Phone 18 to 27 (kind and duration), a sent picture */
    const char r5[] = "F\x1fIMG_20261211_001200.jpg\x1f" "48211\x1f\x1fimage\x1f";
    CHECK(sg_info_parse(r5, sizeof(r5) - 1, &in) && in.kind == SG_INFO_KIND_PICTURE && in.size == 48211 &&
              in.duration == -1 && in.sent_plan == SG_INFO_SENT_NONE && in.sent_mark == 0 &&
              in.sent_categories == 0,
          "five fields: no send record (shown as not recorded)");
    const char r5v[] = "F\x1fVID.mp4\x1f" "9000\x1f\x1fvideo\x1f" "12";
    CHECK(sg_info_parse(r5v, sizeof(r5v) - 1, &in) && in.kind == SG_INFO_KIND_VIDEO && in.duration == 12 &&
              in.sent_plan == SG_INFO_SENT_NONE,
          "five fields, a video with its duration");
    /* a chat summary's preview: cut inside the name */
    const char cut[] = "F\x1fQuartalsbericht_";
    CHECK(sg_info_parse(cut, sizeof(cut) - 1, &in) && strcmp(in.name, "Quartalsbericht_") == 0 && in.size == 0 &&
              in.sent_plan == SG_INFO_SENT_NONE,
          "a cut record: its name, nothing else");
}

static void send_records(void)
{
    static const char plans[] = { SG_INFO_SENT_ORIGINAL, SG_INFO_SENT_CLEANED, SG_INFO_SENT_RENAMED,
                                  SG_INFO_SENT_AS_IS };
    char rec[512], msg[128];
    sg_info_t in;
    int all = 1;
    for (int p = 0; p < 4; p++) {
        for (int mark = 0; mark <= 4; mark++) {
            uint8_t cats = (uint8_t)(p * 37 + mark * 11) | SG_SEND_CAT_LOCATION;
            sg_info_file_t f = { .name = "Angebot.docx", .size = 23456, .caption = "", .kind = "file",
                                 .duration = -1, .sent_plan = plans[p], .sent_mark = (uint8_t)mark,
                                 .sent_categories = cats };
            size_t n = sg_info_file_record(rec, sizeof(rec), &f);
            int ok = n > 0 && sg_info_parse(rec, n, &in) && in.type == SG_INFO_FILE &&
                     strcmp(in.name, "Angebot.docx") == 0 && in.size == 23456 && in.sent_plan == plans[p] &&
                     in.sent_mark == mark && in.sent_categories == cats;
            if (!ok) {
                snprintf(msg, sizeof(msg), "send record plan %c mark %d", plans[p], mark);
                CHECK(0, msg);
                all = 0;
            }
        }
    }
    CHECK(all, "send record: every plan and mark written and read back");
    /* the same record read by older firmware: the first five fields */
    sg_info_file_t f = { .name = "IMG_20261220_101500.jpg", .size = 52000, .kind = "image", .duration = -1,
                         .sent_plan = SG_INFO_SENT_CLEANED, .sent_mark = SG_MARK_CLEAN,
                         .sent_categories = SG_SEND_CAT_LOCATION | SG_SEND_CAT_CAMERA };
    size_t n = sg_info_file_record(rec, sizeof(rec), &f);
    CHECK(n > 0 && strcmp(rec, "F\x1fIMG_20261220_101500.jpg\x1f" "52000\x1f\x1fimage\x1f\x1f" "c\x1f" "1\x1f" "3") == 0,
          "send record: after the five fields an older firmware reads");
    /* no send record: the five fields only (a received file, a queued one) */
    f.sent_plan = SG_INFO_SENT_NONE;
    n = sg_info_file_record(rec, sizeof(rec), &f);
    CHECK(n > 0 && strcmp(rec, "F\x1fIMG_20261220_101500.jpg\x1f" "52000\x1f\x1fimage\x1f") == 0,
          "no send record: the record as before");
    /* a voice message keeps its duration; a picture never has one */
    sg_info_file_t v = { .name = "AUD.ogg", .size = 4000, .kind = "voice", .duration = 7 };
    n = sg_info_file_record(rec, sizeof(rec), &v);
    CHECK(sg_info_parse(rec, n, &in) && in.kind == SG_INFO_KIND_VOICE && in.duration == 7, "voice: duration");
    sg_info_file_t im = { .name = "a.jpg", .size = 4000, .kind = "image", .duration = 7 };
    n = sg_info_file_record(rec, sizeof(rec), &im);
    CHECK(sg_info_parse(rec, n, &in) && in.duration == -1, "picture: no duration written");
    /* damaged send records: none */
    static const char *const bad[] = {
        "F\x1fx.pdf\x1f" "1\x1f\x1f" "file\x1f\x1f" "c",                 /* plan only */
        "F\x1fx.pdf\x1f" "1\x1f\x1f" "file\x1f\x1f" "c\x1f" "1",         /* no categories */
        "F\x1fx.pdf\x1f" "1\x1f\x1f" "file\x1f\x1f" "x\x1f" "1\x1f" "0", /* unknown plan */
        "F\x1fx.pdf\x1f" "1\x1f\x1f" "file\x1f\x1f" "c\x1f" "7\x1f" "0", /* mark out of range */
        "F\x1fx.pdf\x1f" "1\x1f\x1f" "file\x1f\x1f" "c\x1f" "1\x1f" "256", /* categories too large */
        "F\x1fx.pdf\x1f" "1\x1f\x1f" "file\x1f\x1f" "cc\x1f" "1\x1f" "0", /* plan of two letters */
        "F\x1fx.pdf\x1f" "1\x1f\x1f" "file\x1f\x1f" "c\x1f" "1\x1f" "1a",
    };
    all = 1;
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        if (!sg_info_parse(bad[i], strlen(bad[i]), &in) || in.sent_plan != SG_INFO_SENT_NONE || in.sent_mark ||
            in.sent_categories) {
            snprintf(msg, sizeof(msg), "damaged send record %u read as one", (unsigned)i);
            CHECK(0, msg);
            all = 0;
        }
    }
    CHECK(all, "damaged send records read as none (not recorded)");
    /* the English line for a device without its own words is unchanged */
    char line[128];
    f.sent_plan = SG_INFO_SENT_CLEANED;
    n = sg_info_file_record(rec, sizeof(rec), &f);
    sg_info_parse(rec, n, &in);
    sg_info_format_en(&in, line, sizeof(line));
    CHECK(strcmp(line, "Picture, on SimpleGo Phone only") == 0, "English line unchanged");
}

static void names(void)
{
    char out[SG_INFO_NAME_MAX], again[SG_INFO_NAME_MAX], rec[1024], msg[160];
    sg_info_t in;
    /* 100 characters, whole */
    char n100[128];
    memset(n100, 'a', 96);
    memcpy(n100 + 96, ".pdf", 5);
    sg_name_fit(out, sizeof(out), n100, true);
    CHECK(strcmp(out, n100) == 0, "a name of 100 characters is kept whole");
    sg_info_file_t f = { .name = n100, .size = 1, .kind = "file", .duration = -1 };
    size_t n = sg_info_file_record(rec, sizeof(rec), &f);
    CHECK(sg_info_parse(rec, n, &in) && strcmp(in.name, n100) == 0, "a name of 100 characters: through the record");
    /* umlauts */
    const char *uml = "Pr\xC3\xA4sentation_\xC3\x9C" "berblick_Gr\xC3\xB6\xC3\x9F" "en\xC3\xA4nderung_Ma\xC3\x9Fnahmen.pptx";
    sg_name_fit(out, sizeof(out), uml, true);
    n = sg_info_file_record(rec, sizeof(rec), &(sg_info_file_t){ .name = uml, .size = 1, .kind = "file", .duration = -1 });
    CHECK(strcmp(out, uml) == 0 && sg_info_parse(rec, n, &in) && strcmp(in.name, uml) == 0, "a name with umlauts kept whole");
    /* 100 characters of umlauts: 196 bytes, more than fit: the middle goes */
    char um[512] = "";
    for (int i = 0; i < 24; i++) strcat(um, "\xC3\x84\xC3\xB6\xC3\xBC\xC3\x9F");   /* "Äöüß" */
    strcat(um, ".txt");
    size_t k = sg_name_fit(out, sizeof(out), um, true);
    snprintf(msg, sizeof(msg), "100 characters of umlauts (%u bytes): %u bytes kept, ends in .txt", (unsigned)strlen(um),
             (unsigned)k);
    CHECK(strlen(um) == 196 && k <= SG_INFO_NAME_MAX - 1 && utf8_ok(out) && ends_with(out, "\xC3\xBC\xC3\x9F.txt") &&
              strstr(out, "\xE2\x80\xA6"),
          msg);
    /* longer than the limit: the middle goes, the extension stays */
    char lng[400];
    snprintf(lng, sizeof(lng), "%s", "Quartalsbericht_Gesamtorganisation_");
    while (strlen(lng) < 300) strcat(lng, "Fassung_final_");
    strcat(lng, "2026.pdf");
    k = sg_name_fit(out, sizeof(out), lng, true);
    snprintf(msg, sizeof(msg), "a name of %u bytes: %u kept, \"…\", ends in 2026.pdf", (unsigned)strlen(lng), (unsigned)k);
    CHECK(k == strlen(out) && k <= SG_INFO_NAME_MAX - 1 && strstr(out, "\xE2\x80\xA6") && ends_with(out, "026.pdf") &&
              strncmp(out, "Quartalsbericht_Gesamtorganisation_", 35) == 0 && utf8_ok(out),
          msg);
    /* a long name of umlauts: never a split character, at every cap */
    char lu[600] = "";
    for (int i = 0; i < 60; i++) strcat(lu, "\xC3\xA4\xE2\x82\xAC\xF0\x9F\x98\x80");   /* ä € 😀 */
    strcat(lu, ".jpeg");
    int all = 1;
    for (size_t cap = 24; cap <= SG_INFO_NAME_MAX; cap++) {
        char o[SG_INFO_NAME_MAX];
        size_t m = sg_name_fit(o, cap, lu, true);
        if (m > cap - 1 || !utf8_ok(o) || !ends_with(o, ".jpeg") || !strstr(o, "\xE2\x80\xA6")) {
            snprintf(msg, sizeof(msg), "umlauts long, cap %u: %u bytes", (unsigned)cap, (unsigned)m);
            CHECK(0, msg);
            all = 0;
            break;
        }
    }
    CHECK(all, "a long name of multi-byte characters: whole characters, extension kept, at every size");
    /* stable: the vault keeps what the record shows */
    sg_name_fit(out, sizeof(out), lng, true);
    sg_name_fit(again, sizeof(again), out, false);
    CHECK(strcmp(out, again) == 0, "a fitted name fitted again is the same (vault and chat agree)");
    f.name = lng;
    n = sg_info_file_record(rec, sizeof(rec), &f);
    CHECK(sg_info_parse(rec, n, &in) && strcmp(in.name, out) == 0, "the record's name is the received file's");
    /* what a file name must not carry */
    sg_name_fit(out, sizeof(out), "a/b\\c\x01" "d\x1f" "e.txt", true);
    CHECK(strcmp(out, "a_b_c_d_e.txt") == 0, "slashes and control characters: '_'");
    sg_name_fit(out, sizeof(out), "Notiz\x09" "eins", false);
    CHECK(strcmp(out, "Notiz eins") == 0, "a device's name: control characters as spaces");
    /* no extension, an extension too long to be one, a name that starts with a dot */
    char noext[300];
    memset(noext, 'b', 250);
    noext[250] = '\0';
    noext[240] = 'Z';
    k = sg_name_fit(out, sizeof(out), noext, true);
    CHECK(k <= SG_INFO_NAME_MAX - 1 && strstr(out, "\xE2\x80\xA6") && ends_with(out, "bbb"), "no extension: the last characters");
    char dot[300] = ".";
    memset(dot + 1, 'c', 260);
    dot[261] = '\0';
    k = sg_name_fit(out, sizeof(out), dot, true);
    CHECK(k <= SG_INFO_NAME_MAX - 1 && out[0] == '.' && strstr(out, "\xE2\x80\xA6"), "a hidden file's long name");
    /* a cap too small for a middle */
    k = sg_name_fit(out, 10, lng, true);
    CHECK(k == 9 && strncmp(out, "Quartalsb", 9) == 0, "a tiny cap: the start");
    /* NULL and empty */
    CHECK(sg_name_fit(out, sizeof(out), NULL, true) == 0 && out[0] == '\0', "NULL: empty");
    f.name = "";
    n = sg_info_file_record(rec, sizeof(rec), &f);
    CHECK(sg_info_parse(rec, n, &in) && strcmp(in.name, "file") == 0, "an empty name: \"file\" (as before)");
}

int main(void)
{
    old_records();
    send_records();
    names();
    printf("\n%d ok, %d failed\n", s_ok, s_fail);
    return s_fail ? 1 : 0;
}
