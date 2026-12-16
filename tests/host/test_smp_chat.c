/*
 * Host test for components/simplego_core/protocol/smp_chat.c: chat message bodies as the
 * newest apps send them (JSON, JSON batch, compressed batch) and the
 * events the device handles.
 *
 * SPDX-License-Identifier: AGPL-3.0
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "smp_chat.h"
#include "zstd.h"

static int g_fail = 0;

#define CHECK(cond, name) do { \
    if (cond) { printf("ok   %s\n", name); } \
    else { printf("FAIL %s\n", name); g_fail++; } \
} while (0)

/* Events of the last decode, copied */
#define MAXEV 300
typedef struct {
    chat_ev_type_t type;
    char event[32];
    char msg_id[40];
    char ref_id[40];
    char text[256];
    char name[64];
    unsigned long long size;
    char reaction;
    int add;
    char call_id[40];
    int ttl;
    /* Phone 18f: the file's parts */
    char ctype[16];
    int has_descr, part_no, complete, duration, has_image;
    char descr[200];
    /* Phone 23b: a reply's quote, the forwarded mark */
    int has_quote, quote_sent, forwarded;
    char quote_id[40], quote_text[128];
} ev_t;
static ev_t g_ev[MAXEV];
static int g_n;

static void cpy(char *dst, size_t cap, const char *src)
{
    if (!src) { dst[0] = '\0'; return; }
    snprintf(dst, cap, "%s", src);
}

static void cb(const chat_event_t *e, void *ctx)
{
    (void)ctx;
    if (g_n >= MAXEV) { g_n++; return; }
    ev_t *v = &g_ev[g_n++];
    memset(v, 0, sizeof(*v));
    v->type = e->type;
    cpy(v->event, sizeof(v->event), e->event);
    cpy(v->msg_id, sizeof(v->msg_id), e->msg_id ? e->msg_id : "(null)");
    cpy(v->ref_id, sizeof(v->ref_id), e->ref_id ? e->ref_id : "(null)");
    cpy(v->text, sizeof(v->text), e->text);
    cpy(v->name, sizeof(v->name), e->name);
    v->size = (unsigned long long)e->size;
    v->reaction = e->reaction;
    v->add = e->add;
    cpy(v->call_id, sizeof(v->call_id), e->call_id ? e->call_id : "(null)");
    v->ttl = e->ttl;
    cpy(v->ctype, sizeof(v->ctype), e->content_type);
    v->has_descr = e->has_descr;
    v->part_no = e->descr_part_no;
    v->complete = e->descr_complete;
    v->duration = e->duration;
    v->has_image = e->image != NULL;
    cpy(v->descr, sizeof(v->descr), e->descr_text);
    v->has_quote = e->quote_id != NULL;
    cpy(v->quote_id, sizeof(v->quote_id), e->quote_id);
    v->quote_sent = e->quote_sent;
    cpy(v->quote_text, sizeof(v->quote_text), e->quote_text);
    v->forwarded = e->forwarded;
}

static int dec(const void *b, size_t n)
{
    g_n = 0;
    return smp_chat_decode((const uint8_t *)b, n, cb, NULL);
}

static int dec_s(const char *s) { return dec(s, strlen(s)); }

/* 'X' body builder */
typedef struct { uint8_t b[200000]; size_t n; uint8_t count; } xb_t;
static void xb_init(xb_t *x) { x->b[0] = 'X'; x->b[1] = 0; x->n = 2; x->count = 0; }
static void xb_pass(xb_t *x, const char *s)
{
    size_t l = strlen(s);
    x->b[x->n++] = '0';
    x->b[x->n++] = (uint8_t)l;
    memcpy(&x->b[x->n], s, l);
    x->n += l;
    x->b[1] = ++x->count;
}
static void xb_zstd(xb_t *x, const void *s, size_t l, int with_size)
{
    size_t cap = ZSTD_compressBound(l);
    uint8_t *c = malloc(cap);
    ZSTD_CCtx *cc = ZSTD_createCCtx();
    ZSTD_CCtx_setParameter(cc, ZSTD_c_compressionLevel, 3);
    ZSTD_CCtx_setParameter(cc, ZSTD_c_contentSizeFlag, with_size);
    size_t cl;
    if (with_size) {
        cl = ZSTD_compress2(cc, c, cap, s, l);
    } else {
        /* Streaming without a pledged size: no content size in the frame */
        ZSTD_inBuffer in = { s, l, 0 };
        ZSTD_outBuffer out = { c, cap, 0 };
        ZSTD_compressStream2(cc, &out, &in, ZSTD_e_end);
        cl = out.pos;
    }
    ZSTD_freeCCtx(cc);
    x->b[x->n++] = '1';
    x->b[x->n++] = (uint8_t)(cl >> 8);
    x->b[x->n++] = (uint8_t)cl;
    memcpy(&x->b[x->n], c, cl);
    x->n += cl;
    x->b[1] = ++x->count;
    free(c);
}

static xb_t g_x;
static char g_big[80000];

int main(void)
{
    int r;

    /* 1. One JSON message, escapes and UTF-8 */
    r = dec_s("{\"v\":\"1-22\",\"msgId\":\"AAECAwQFBgcICQoL\",\"event\":\"x.msg.new\","
              "\"params\":{\"content\":{\"type\":\"text\",\"text\":\"Hi \\\"you\\\"\\n\\u00e4\"}}}");
    CHECK(r == 1 && g_ev[0].type == CHAT_EV_TEXT &&
          strcmp(g_ev[0].msg_id, "AAECAwQFBgcICQoL") == 0 &&
          strcmp(g_ev[0].text, "Hi \"you\"\n\xC3\xA4") == 0, "text message, escapes, msgId");
    CHECK(smp_chat_wants_receipt(g_ev[0].type), "text wants a receipt");

    /* 2. JSON batch: new, update, delete */
    r = dec_s("[{\"v\":\"1-22\",\"msgId\":\"m1\",\"event\":\"x.msg.new\",\"params\":{\"content\":{\"type\":\"text\",\"text\":\"a\"}}},"
              "{\"v\":\"1-22\",\"msgId\":\"m2\",\"event\":\"x.msg.update\",\"params\":{\"msgId\":\"m1\",\"content\":{\"type\":\"text\",\"text\":\"b\"}}},"
              "{\"v\":\"1-22\",\"msgId\":\"m3\",\"event\":\"x.msg.del\",\"params\":{\"msgId\":\"m1\"}}]");
    CHECK(r == 3 && g_ev[0].type == CHAT_EV_TEXT && g_ev[1].type == CHAT_EV_UPDATE &&
          strcmp(g_ev[1].ref_id, "m1") == 0 && strcmp(g_ev[1].text, "b") == 0 &&
          g_ev[2].type == CHAT_EV_DELETE && strcmp(g_ev[2].ref_id, "m1") == 0,
          "JSON batch: new, update, delete");
    CHECK(!smp_chat_wants_receipt(CHAT_EV_UPDATE) && !smp_chat_wants_receipt(CHAT_EV_DELETE) &&
          !smp_chat_wants_receipt(CHAT_EV_REACT) && !smp_chat_wants_receipt(CHAT_EV_PROFILE),
          "update, delete, react, profile want no receipt");

    /* 3. Compressed batch, passthrough item: reaction added and removed */
    xb_init(&g_x);
    xb_pass(&g_x, "{\"v\":\"1-22\",\"event\":\"x.msg.react\",\"params\":{\"msgId\":\"m1\","
                  "\"reaction\":{\"type\":\"emoji\",\"emoji\":\"\xF0\x9F\x91\x8D\"},\"add\":true}}");
    xb_pass(&g_x, "{\"v\":\"1-22\",\"event\":\"x.msg.react\",\"params\":{\"msgId\":\"m1\","
                  "\"reaction\":{\"type\":\"emoji\",\"emoji\":\"\xF0\x9F\x91\x8D\"},\"add\":false}}");
    r = dec(g_x.b, g_x.n);
    CHECK(r == 2 && g_ev[0].type == CHAT_EV_REACT && g_ev[0].reaction == CHAT_REACT_THUMBS_UP &&
          g_ev[0].add == 1 && g_ev[1].add == 0 && strcmp(g_ev[1].ref_id, "m1") == 0,
          "X passthrough: reaction add and remove");

    /* 4. Compressed batch, zstd item: large profile (picture) */
    {
        int n = snprintf(g_big, sizeof(g_big),
                         "{\"v\":\"1-22\",\"event\":\"x.info\",\"params\":{\"profile\":"
                         "{\"displayName\":\"Alice\",\"fullName\":\"\",\"image\":\"data:image/jpg;base64,");
        for (int i = 0; i < 12000; i++) g_big[n++] = "ABCDEFGHabcdefgh0123+/"[(i * 7) % 22];
        n += snprintf(&g_big[n], sizeof(g_big) - n, "\"}}}");
        xb_init(&g_x);
        xb_zstd(&g_x, g_big, (size_t)n, 1);
        r = dec(g_x.b, g_x.n);
        CHECK(r == 1 && g_ev[0].type == CHAT_EV_PROFILE && strcmp(g_ev[0].name, "Alice") == 0,
              "X zstd: large x.info gives the display name");
    }

    /* 5. Mixed compressed batch: passthrough plus zstd JSON array */
    {
        char arr[4000];
        int n = snprintf(arr, sizeof(arr), "[");
        for (int i = 0; i < 20; i++) {
            n += snprintf(&arr[n], sizeof(arr) - n,
                          "%s{\"v\":\"1-22\",\"msgId\":\"id%02d\",\"event\":\"x.msg.new\","
                          "\"params\":{\"content\":{\"type\":\"text\",\"text\":\"message number %d\"}}}",
                          i ? "," : "", i, i);
        }
        n += snprintf(&arr[n], sizeof(arr) - n, "]");
        xb_init(&g_x);
        xb_pass(&g_x, "{\"v\":\"1-22\",\"event\":\"x.info.probe\",\"params\":{\"probe\":\"abc\"}}");
        xb_zstd(&g_x, arr, (size_t)n, 1);
        r = dec(g_x.b, g_x.n);
        CHECK(r == 21 && g_ev[0].type == CHAT_EV_IGNORED && g_ev[20].type == CHAT_EV_TEXT &&
              strcmp(g_ev[20].text, "message number 19") == 0 && strcmp(g_ev[20].msg_id, "id19") == 0,
              "X mixed: probe ignored, zstd array of 20 messages");
    }

    /* 6. File (picture) */
    r = dec_s("{\"v\":\"1-22\",\"msgId\":\"f1\",\"event\":\"x.msg.new\",\"params\":{\"content\":"
              "{\"type\":\"image\",\"text\":\"look\",\"image\":\"data:image/jpg;base64,AAAA\"},"
              "\"file\":{\"fileName\":\"IMG_1.jpg\",\"fileSize\":123456,\"fileDigest\":\"x\"}}}");
    CHECK(r == 1 && g_ev[0].type == CHAT_EV_FILE && strcmp(g_ev[0].name, "IMG_1.jpg") == 0 &&
          g_ev[0].size == 123456ULL && strcmp(g_ev[0].text, "look") == 0 &&
          strcmp(g_ev[0].msg_id, "f1") == 0 && g_ev[0].ttl == 0, "file: name, size, caption");
    /* Phone 18f: the device's own file message and description, read back */
    {
        static char out[4096];
        chat_file_msg_t fm = { .msg_id = "abc", .type = "image", .text = NULL,
                               .preview = "data:image/png;base64,AAAA", .duration = -1,
                               .name = "IMG_20261214_093507.jpg", .size = 30876 };
        int n = smp_chat_file_msg_json(out, sizeof(out), &fm);
        r = n > 0 ? dec(out, (size_t)n) : -1;
        CHECK(r == 1 && g_ev[0].type == CHAT_EV_FILE && strcmp(g_ev[0].name, "IMG_20261214_093507.jpg") == 0 &&
              g_ev[0].size == 30876ULL && strcmp(g_ev[0].ctype, "image") == 0 && g_ev[0].has_image &&
              g_ev[0].has_descr && g_ev[0].part_no == 0 && !g_ev[0].complete && strcmp(g_ev[0].msg_id, "abc") == 0,
              "own file: x.msg.new with an empty part 0 of its description");
        chat_file_msg_t vm = { .msg_id = "v1", .type = "video", .preview = "data:image/png;base64,AA",
                               .duration = 12, .name = "VID_1.mov", .size = 5 };
        n = smp_chat_file_msg_json(out, sizeof(out), &vm);
        r = n > 0 ? dec(out, (size_t)n) : -1;
        CHECK(r == 1 && g_ev[0].type == CHAT_EV_FILE && g_ev[0].duration == 12 && strcmp(g_ev[0].ctype, "video") == 0,
              "own file: a video with its duration");
        chat_file_msg_t qm = { .msg_id = "q\"1", .type = "file", .duration = -1, .name = "a \"b\".txt", .size = 1 };
        n = smp_chat_file_msg_json(out, sizeof(out), &qm);
        r = n > 0 ? dec(out, (size_t)n) : -1;
        CHECK(r == 1 && strcmp(g_ev[0].name, "a \"b\".txt") == 0 && strcmp(g_ev[0].msg_id, "q\"1") == 0,
              "own file: names escaped");
        const char *yaml = "chunkSize: 64kb\ndigest: AA==\nparty: recipient\n";
        n = smp_chat_file_descr_json(out, sizeof(out), "m2", "abc", yaml, strlen(yaml), 1, true);
        r = n > 0 ? dec(out, (size_t)n) : -1;
        CHECK(r == 1 && g_ev[0].type == CHAT_EV_FILE_DESCR && strcmp(g_ev[0].ref_id, "abc") == 0 &&
              g_ev[0].part_no == 1 && g_ev[0].complete && strcmp(g_ev[0].descr, yaml) == 0,
              "own file: a description part, its text with line breaks");
        n = smp_chat_file_descr_json(out, sizeof(out), "m3", "abc", yaml, 10, 2, false);
        r = n > 0 ? dec(out, (size_t)n) : -1;
        CHECK(r == 1 && g_ev[0].part_no == 2 && !g_ev[0].complete && strlen(g_ev[0].descr) == 10,
              "own file: a cut part, not the last");
        CHECK(smp_chat_file_msg_json(out, 60, &fm) == -1 && out[0] == '\0', "own file: too small a buffer refused");
        CHECK(smp_chat_file_descr_json(out, sizeof(out), "m", "abc", "a\0b", 3, 1, true) == -1,
              "own file: a part with a NUL refused");
    }
    /* a disappearing message's file (Phone 18 addendum 4) */
    r = dec_s("{\"v\":\"1-22\",\"msgId\":\"f2\",\"event\":\"x.msg.new\",\"params\":{\"content\":"
              "{\"type\":\"file\",\"text\":\"\"},\"ttl\":300,"
              "\"file\":{\"fileName\":\"a.pdf\",\"fileSize\":10,\"fileDigest\":\"x\"}}}");
    CHECK(r == 1 && g_ev[0].type == CHAT_EV_FILE && g_ev[0].ttl == 300, "file: a disappearing message's ttl");
    /* Phone 18s: a disappearing text message carries its ttl too */
    r = dec_s("{\"v\":\"1-22\",\"msgId\":\"t9\",\"event\":\"x.msg.new\",\"params\":{\"content\":"
              "{\"type\":\"text\",\"text\":\"gone soon\"},\"ttl\":30}}");
    CHECK(r == 1 && g_ev[0].type == CHAT_EV_TEXT && g_ev[0].ttl == 30, "text: a disappearing message's ttl");
    r = dec_s("{\"v\":\"1-22\",\"msgId\":\"t8\",\"event\":\"x.msg.new\",\"params\":{\"content\":"
              "{\"type\":\"text\",\"text\":\"x\"},\"ttl\":-5}}");
    CHECK(r == 1 && g_ev[0].type == CHAT_EV_TEXT && g_ev[0].ttl == 0, "text: a negative ttl is none");

    /* 7. Call invitation, then call signalling ignored */
    r = dec_s("{\"v\":\"1-22\",\"msgId\":\"c1\",\"event\":\"x.call.inv\",\"params\":{\"callId\":\"Y2FsbA==\","
              "\"invitation\":{\"callType\":{\"media\":\"audio\",\"capabilities\":{\"encryption\":true}}}}}");
    CHECK(r == 1 && g_ev[0].type == CHAT_EV_CALL && strcmp(g_ev[0].call_id, "Y2FsbA==") == 0 &&
          smp_chat_wants_receipt(CHAT_EV_CALL), "call invitation with call id");
    r = dec_s("{\"v\":\"1-22\",\"event\":\"x.call.end\",\"params\":{\"callId\":\"Y2FsbA==\"}}");
    CHECK(r == 1 && g_ev[0].type == CHAT_EV_IGNORED, "call end ignored");

    /* 8. Group invitation */
    r = dec_s("{\"v\":\"1-22\",\"msgId\":\"g1\",\"event\":\"x.grp.inv\",\"params\":{\"groupInvitation\":"
              "{\"fromMember\":{\"memberId\":\"AQ==\",\"memberRole\":\"admin\"},"
              "\"groupProfile\":{\"displayName\":\"Team\",\"fullName\":\"\"}}}}");
    CHECK(r == 1 && g_ev[0].type == CHAT_EV_GROUP_INV && strcmp(g_ev[0].name, "Team") == 0,
          "group invitation with group name");

    /* 9. Ignored and contact deleted */
    r = dec_s("{\"v\":\"1-22\",\"event\":\"x.some.future\",\"params\":{}}");
    CHECK(r == 1 && g_ev[0].type == CHAT_EV_IGNORED, "unknown event ignored");
    r = dec_s("{\"v\":\"1-22\",\"event\":\"x.info.probe.check\",\"params\":{\"probeHash\":\"aa\"}}");
    CHECK(r == 1 && g_ev[0].type == CHAT_EV_IGNORED, "probe check ignored");
    r = dec_s("{\"v\":\"1-22\",\"event\":\"x.direct.del\",\"params\":{}}");
    CHECK(r == 1 && g_ev[0].type == CHAT_EV_CONTACT_DEL, "contact deleted");
    r = dec_s("{\"v\":\"1-22\",\"event\":\"x.msg.update\",\"params\":{\"content\":{\"type\":\"text\",\"text\":\"b\"}}}");
    CHECK(r == 1 && g_ev[0].type == CHAT_EV_IGNORED, "update without msgId ignored");
    r = dec("=\x01\x00\x02{}", 6);
    CHECK(r == 1 && g_ev[0].type == CHAT_EV_IGNORED, "binary batch (groups) ignored");

    /* 10. Reaction codes and marks */
    CHECK(smp_chat_reaction_code("\xE2\x9D\xA4\xEF\xB8\x8F") == CHAT_REACT_HEART &&
          smp_chat_reaction_code("\xE2\x9D\xA4") == CHAT_REACT_HEART &&
          strcmp(smp_chat_reaction_mark(CHAT_REACT_HEART), "<3") == 0, "heart with and without VS16");
    CHECK(smp_chat_reaction_code("\xF0\x9F\x8D\x95") == CHAT_REACT_OTHER &&
          strcmp(smp_chat_reaction_mark(CHAT_REACT_OTHER), "*") == 0 &&
          smp_chat_reaction_code(NULL) == CHAT_REACT_OTHER, "unknown emoji");

    /* 11. Malformed and over the limits */
    CHECK(dec("", 0) == -1, "empty body refused");
    CHECK(dec_s("{\"v\":\"1\",\"event\":") == -1, "truncated JSON refused");
    CHECK(dec_s("hello") == -1, "unknown prefix refused");
    CHECK(dec("X\x02" "0\x02{}", 6) == -1, "X count larger than items refused");
    CHECK(dec("X\x01" "0\x05{}", 5) == -1, "X item longer than body refused");
    CHECK(dec("X\x01" "2\x02{}", 6) == -1, "X unknown item tag refused");
    CHECK(dec("X\x00", 2) == -1, "X empty list refused");
    CHECK(dec("X\x01" "0\x02{}" "zz", 8) == -1, "X trailing bytes refused");
    {
        int n = snprintf(g_big, sizeof(g_big), "{\"v\":\"1\",\"event\":\"x.msg.new\",\"params\":{\"content\":{\"type\":\"text\",\"text\":\"");
        while (n < 2000) g_big[n++] = 'a';
        n += snprintf(&g_big[n], sizeof(g_big) - n, "\"}}}");
        xb_init(&g_x);
        xb_zstd(&g_x, g_big, (size_t)n, 0);
        CHECK(dec(g_x.b, g_x.n) == -1, "X zstd without content size refused");

        memset(g_big, 'a', 70000);
        g_big[0] = '{';
        xb_init(&g_x);
        xb_zstd(&g_x, g_big, 70000, 1);
        CHECK(dec(g_x.b, g_x.n) == -1, "X zstd over 65536 refused");

        xb_init(&g_x);
        xb_zstd(&g_x, g_big, 40000, 1);
        xb_zstd(&g_x, g_big, 40000, 1);
        CHECK(dec(g_x.b, g_x.n) == -1, "X zstd sum over 65536 refused");

        /* zstd item whose frame is cut */
        xb_init(&g_x);
        xb_zstd(&g_x, g_big, 3000, 1);
        g_x.b[4] = (uint8_t)(g_x.b[4] - 1);   /* length one less */
        g_x.n -= 1;
        CHECK(dec(g_x.b, g_x.n) == -1, "X zstd cut frame refused");
    }
    {
        /* 255 messages accepted, 256 refused */
        static char arr[20000];
        int n = snprintf(arr, sizeof(arr), "[");
        for (int i = 0; i < 255; i++) n += snprintf(&arr[n], sizeof(arr) - n, "%s{}", i ? "," : "");
        snprintf(&arr[n], sizeof(arr) - n, "]");
        CHECK(dec_s(arr) == 255, "255 messages accepted");
        arr[n] = '\0';
        n += snprintf(&arr[n], sizeof(arr) - n, ",{}]");
        CHECK(dec_s(arr) == -1, "256 messages refused");
    }

    /* 12. The device's own profile in its connInfo: the name is escaped,
     * so a quote or backslash in it does not break the peer's x.info */
    {
        static char ci[320];
        int n = smp_chat_conn_info_json(ci, sizeof(ci), "Bob \"B\" \\ 1\n\x01");
        r = n > 0 ? dec((const uint8_t *)ci, (size_t)n) : -1;
        CHECK(r == 1 && g_ev[0].type == CHAT_EV_PROFILE &&
              strcmp(g_ev[0].name, "Bob \"B\" \\ 1\n\x01") == 0, "own name with quote round trip");
        CHECK(strstr(ci, "\\\"B\\\" \\\\ 1\\n\\u0001") != NULL, "own name escaped");
        n = smp_chat_conn_info_json(ci, sizeof(ci), "");
        CHECK(n > 0 && strstr(ci, "\"displayName\":\"\",\"fullName\":\"\"}}}") != NULL &&
              dec((const uint8_t *)ci, (size_t)n) == 1, "empty own name");
        char small[60];
        CHECK(smp_chat_conn_info_json(small, sizeof(small), "Alice") == -1 && small[0] == '\0',
              "connInfo too small refused");
        char e[8];
        CHECK(smp_chat_json_escape("ab\"", e, 4) == -1 && smp_chat_json_escape("ab", e, 3) == 2,
              "escape bounds");
    }

    /* 13. Phone 23b: replies, edits, deletions, reactions and forwards.
     * a) The lab CLI (simplex-chat 7.1.5) sent these bodies to the device
     *    (from its database, messages.msg_body, 2026-12-16): read as the
     *    device reads them. */
    r = dec_s("{\"v\":\"9-22\",\"msgId\":\"K3NpaWRQenNKazR0YWsxRA==\",\"event\":\"x.msg.new\",\"params\":"
              "{\"content\":{\"text\":\"p23b cli reply to phone\",\"type\":\"text\"},\"quote\":{\"content\":"
              "{\"text\":\"p23 del one\",\"type\":\"text\"},\"msgRef\":{\"msgId\":\"ilsCws5GfoWowc5n\","
              "\"sent\":false,\"sentAt\":\"2026-12-16T11:42:40Z\"}}}}");
    CHECK(r == 1 && g_ev[0].type == CHAT_EV_TEXT && strcmp(g_ev[0].text, "p23b cli reply to phone") == 0 &&
          g_ev[0].has_quote && strcmp(g_ev[0].quote_id, "ilsCws5GfoWowc5n") == 0 && !g_ev[0].quote_sent &&
          strcmp(g_ev[0].quote_text, "p23 del one") == 0 && !g_ev[0].forwarded,
          "CLI: reply quoting the device's message (sent false)");
    r = dec_s("{\"v\":\"9-22\",\"msgId\":\"UDhBN1A5VFpSbnBxUnNzSA==\",\"event\":\"x.msg.new\",\"params\":"
              "{\"content\":{\"text\":\"p23b cli reply to own\",\"type\":\"text\"},\"quote\":{\"content\":"
              "{\"text\":\"p23 shot message\",\"type\":\"text\"},\"msgRef\":{\"msgId\":\"RFNuN2tKVi81U2pSVE1jZw==\","
              "\"sent\":true,\"sentAt\":\"2026-12-16T11:52:10Z\"}}}}");
    CHECK(r == 1 && g_ev[0].has_quote && g_ev[0].quote_sent &&
          strcmp(g_ev[0].quote_id, "RFNuN2tKVi81U2pSVE1jZw==") == 0 &&
          strcmp(g_ev[0].quote_text, "p23 shot message") == 0, "CLI: reply quoting its own message (sent true)");
    r = dec_s("{\"v\":\"9-22\",\"msgId\":\"bWFTUTI5UHpuMVN2RkZncw==\",\"event\":\"x.msg.new\",\"params\":"
              "{\"content\":{\"text\":\"p23 shot message\",\"type\":\"text\"},\"forward\":true}}");
    CHECK(r == 1 && g_ev[0].type == CHAT_EV_TEXT && g_ev[0].forwarded && !g_ev[0].has_quote &&
          strcmp(g_ev[0].text, "p23 shot message") == 0, "CLI: forwarded message");
    r = dec_s("{\"v\":\"9-22\",\"msgId\":\"V3l5VS9GdUFxMHJLQ0c3eQ==\",\"event\":\"x.msg.update\",\"params\":"
              "{\"content\":{\"text\":\"p23 rx one, changed\",\"type\":\"text\"},\"msgId\":\"MUY2OUF5M1UrQWJ4TTFsaw==\"}}");
    CHECK(r == 1 && g_ev[0].type == CHAT_EV_UPDATE && strcmp(g_ev[0].ref_id, "MUY2OUF5M1UrQWJ4TTFsaw==") == 0 &&
          strcmp(g_ev[0].text, "p23 rx one, changed") == 0, "CLI: edit");
    r = dec_s("{\"v\":\"9-22\",\"msgId\":\"OHY0OVVQcWdWZFJjaUFhaQ==\",\"event\":\"x.msg.del\",\"params\":"
              "{\"msgId\":\"MUY2OUF5M1UrQWJ4TTFsaw==\"}}");
    CHECK(r == 1 && g_ev[0].type == CHAT_EV_DELETE && strcmp(g_ev[0].ref_id, "MUY2OUF5M1UrQWJ4TTFsaw==") == 0,
          "CLI: delete for everyone");
    r = dec_s("{\"v\":\"9-22\",\"msgId\":\"NUxYWUMzL3IzbVhUQ0toVQ==\",\"event\":\"x.msg.react\",\"params\":"
              "{\"add\":true,\"msgId\":\"ilsCws5GfoWowc5n\",\"reaction\":{\"emoji\":\"\xF0\x9F\x91\x8D\",\"type\":\"emoji\"}}}");
    CHECK(r == 1 && g_ev[0].type == CHAT_EV_REACT && g_ev[0].add && g_ev[0].reaction == CHAT_REACT_THUMBS_UP &&
          strcmp(g_ev[0].ref_id, "ilsCws5GfoWowc5n") == 0, "CLI: reaction");
    r = dec_s("{\"v\":\"9-22\",\"msgId\":\"x1\",\"event\":\"x.msg.new\",\"params\":{\"content\":{\"text\":\"a\","
              "\"type\":\"text\"},\"quote\":{\"content\":{\"text\":\"q\",\"type\":\"text\"},\"msgRef\":"
              "{\"sent\":true,\"sentAt\":\"2026-12-16T11:52:10Z\"}},\"forward\":false}}");
    CHECK(r == 1 && !g_ev[0].has_quote && !g_ev[0].forwarded, "a quote without an id, forward false: neither");

    /* b) What the device sends, byte for byte (the field order of the
     *    device's other bodies; the CLI reads any order), and read back */
    {
        static char j[1200];
        chat_quote_t q = { .msg_id = "RFNuN2tKVi81U2pSVE1jZw==", .sent = false, .sent_at = 1797421930,
                           .text = "p23 \"shot\"\nmessage" };
        int n = smp_chat_text_msg_json(j, sizeof(j), "AAECAwQFBgcICQoL", "a reply", &q, false);
        CHECK(n > 0 && strcmp(j, "{\"v\":\"1-16\",\"msgId\":\"AAECAwQFBgcICQoL\",\"event\":\"x.msg.new\",\"params\":"
              "{\"content\":{\"type\":\"text\",\"text\":\"a reply\"},\"quote\":{\"msgRef\":{\"msgId\":"
              "\"RFNuN2tKVi81U2pSVE1jZw==\",\"sentAt\":\"2026-12-16T11:52:10Z\",\"sent\":false},\"content\":"
              "{\"type\":\"text\",\"text\":\"p23 \\\"shot\\\"\\nmessage\"}}}}") == 0, "device: reply");
        r = n > 0 ? dec((const uint8_t *)j, (size_t)n) : -1;
        CHECK(r == 1 && g_ev[0].has_quote && !g_ev[0].quote_sent && strcmp(g_ev[0].quote_text, "p23 \"shot\"\nmessage") == 0 &&
              strcmp(g_ev[0].text, "a reply") == 0, "device: reply read back");
        q.sent = true;
        n = smp_chat_text_msg_json(j, sizeof(j), "AAECAwQFBgcICQoL", "x", &q, false);
        CHECK(n > 0 && strstr(j, "\"sent\":true}") != NULL, "device: reply to its own message");
        n = smp_chat_text_msg_json(j, sizeof(j), "AAECAwQFBgcICQoM", "fwd \xF0\x9F\x9A\x80", NULL, true);
        CHECK(n > 0 && strcmp(j, "{\"v\":\"1-16\",\"msgId\":\"AAECAwQFBgcICQoM\",\"event\":\"x.msg.new\",\"params\":"
              "{\"content\":{\"type\":\"text\",\"text\":\"fwd \xF0\x9F\x9A\x80\"},\"forward\":true}}") == 0,
              "device: forward");
        r = n > 0 ? dec((const uint8_t *)j, (size_t)n) : -1;
        CHECK(r == 1 && g_ev[0].forwarded && !g_ev[0].has_quote, "device: forward read back");
        n = smp_chat_text_msg_json(j, sizeof(j), "AAECAwQFBgcICQoN", "plain", NULL, false);
        CHECK(n > 0 && strcmp(j, "{\"v\":\"1-16\",\"msgId\":\"AAECAwQFBgcICQoN\",\"event\":\"x.msg.new\",\"params\":"
              "{\"content\":{\"type\":\"text\",\"text\":\"plain\"}}}") == 0, "device: plain text as the handshake writes it");
        CHECK(smp_chat_text_msg_json(j, sizeof(j), "id", "x", &q, true) == -1 && j[0] == '\0',
              "device: a reply cannot be a forward");
        n = smp_chat_update_json(j, sizeof(j), "AAECAwQFBgcICQoO", "ilsCws5GfoWowc5n", "new \"text\"");
        CHECK(n > 0 && strcmp(j, "{\"v\":\"1-16\",\"msgId\":\"AAECAwQFBgcICQoO\",\"event\":\"x.msg.update\",\"params\":"
              "{\"msgId\":\"ilsCws5GfoWowc5n\",\"content\":{\"type\":\"text\",\"text\":\"new \\\"text\\\"\"}}}") == 0,
              "device: edit");
        r = n > 0 ? dec((const uint8_t *)j, (size_t)n) : -1;
        CHECK(r == 1 && g_ev[0].type == CHAT_EV_UPDATE && strcmp(g_ev[0].text, "new \"text\"") == 0, "device: edit read back");
        n = smp_chat_delete_json(j, sizeof(j), "AAECAwQFBgcICQoP", "ilsCws5GfoWowc5n");
        CHECK(n > 0 && strcmp(j, "{\"v\":\"1-16\",\"msgId\":\"AAECAwQFBgcICQoP\",\"event\":\"x.msg.del\",\"params\":"
              "{\"msgId\":\"ilsCws5GfoWowc5n\"}}") == 0, "device: delete for everyone");
        static const char codes[] = { CHAT_REACT_THUMBS_UP, CHAT_REACT_THUMBS_DOWN, CHAT_REACT_SMILE, CHAT_REACT_LAUGH,
                                      CHAT_REACT_CRY, CHAT_REACT_HEART, CHAT_REACT_ROCKET, CHAT_REACT_CHECK };
        int ok = 0;
        for (int i = 0; i < 8; i++) {
            for (int add = 0; add < 2; add++) {
                n = smp_chat_react_json(j, sizeof(j), "AAECAwQFBgcICQoQ", "MUY2OUF5M1UrQWJ4TTFsaw==", codes[i], add);
                r = n > 0 ? dec((const uint8_t *)j, (size_t)n) : -1;
                if (r == 1 && g_ev[0].type == CHAT_EV_REACT && g_ev[0].reaction == codes[i] && g_ev[0].add == add &&
                    strcmp(g_ev[0].ref_id, "MUY2OUF5M1UrQWJ4TTFsaw==") == 0) ok++;
            }
        }
        CHECK(ok == 16, "device: the 8 reactions added and removed, read back");
        n = smp_chat_react_json(j, sizeof(j), "AAECAwQFBgcICQoQ", "ilsCws5GfoWowc5n", CHAT_REACT_THUMBS_UP, true);
        CHECK(n > 0 && strcmp(j, "{\"v\":\"1-16\",\"msgId\":\"AAECAwQFBgcICQoQ\",\"event\":\"x.msg.react\",\"params\":"
              "{\"msgId\":\"ilsCws5GfoWowc5n\",\"reaction\":{\"type\":\"emoji\",\"emoji\":\"\xF0\x9F\x91\x8D\"},"
              "\"add\":true}}") == 0, "device: reaction");
        CHECK(smp_chat_react_json(j, sizeof(j), "a", "b", CHAT_REACT_OTHER, true) == -1 && j[0] == '\0',
              "device: no reaction outside the set");
        CHECK(smp_chat_update_json(j, 60, "AAECAwQFBgcICQoO", "ilsCws5GfoWowc5n", "a long text") == -1 && j[0] == '\0',
              "device: edit too long for the buffer refused");
        CHECK(smp_chat_delete_json(j, sizeof(j), "a", "") == -1 && smp_chat_update_json(j, sizeof(j), NULL, "b", "c") == -1,
              "device: missing ids refused");
        char t[21];
        smp_chat_utc_time(0, t);
        int okt = strcmp(t, "1970-01-01T00:00:00Z") == 0;
        smp_chat_utc_time(951782400, t);                /* a leap day */
        okt &= strcmp(t, "2000-02-29T00:00:00Z") == 0;
        smp_chat_utc_time(1797421930, t);
        okt &= strcmp(t, "2026-12-16T11:52:10Z") == 0;
        smp_chat_utc_time(4102444799LL, t);
        okt &= strcmp(t, "2099-12-31T23:59:59Z") == 0;
        CHECK(okt, "UTC time as simplex-chat writes it");
    }

    printf("%s (%d failed)\n", g_fail ? "FAIL" : "PASS", g_fail);
    return g_fail ? 1 : 0;
}
