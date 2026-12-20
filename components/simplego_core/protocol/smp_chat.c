/**
 * SimpleGo - smp_chat.c
 * Decoder for chat message bodies (see smp_chat.h). Pure code: cJSON and
 * zstd only, so the host tests run it as it is.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "smp_chat.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "zstd.h"

/* calls, not pointers to malloc and free: a build that routes the core's
 * heap calls elsewhere (sg_mem_redirect.h) routes these too */
static void *heap_alloc(size_t n) { return malloc(n); }
static void heap_free(void *p) { free(p); }

static void *(*s_alloc)(size_t) = heap_alloc;
static void (*s_free)(void *) = heap_free;

void smp_chat_set_allocator(void *(*alloc_fn)(size_t), void (*free_fn)(void *))
{
    s_alloc = alloc_fn ? alloc_fn : heap_alloc;
    s_free = free_fn ? free_fn : heap_free;
    cJSON_Hooks hooks = { .malloc_fn = s_alloc, .free_fn = s_free };
    cJSON_InitHooks(&hooks);
}

/* Chat text is private: buffers are wiped before they are freed */
static void wipe(void *p, size_t n)
{
    volatile uint8_t *v = (volatile uint8_t *)p;
    while (n--) *v++ = 0;
}

/* ============================================================
 * Reactions
 * ============================================================ */

static const struct {
    const char *utf8;
    char code;
    const char *mark;
} s_reactions[] = {
    { "\xF0\x9F\x91\x8D", CHAT_REACT_THUMBS_UP,   "+1" },
    { "\xF0\x9F\x91\x8E", CHAT_REACT_THUMBS_DOWN, "-1" },
    { "\xF0\x9F\x98\x80", CHAT_REACT_SMILE,       ":)" },
    { "\xF0\x9F\x98\x82", CHAT_REACT_LAUGH,       ":D" },
    { "\xF0\x9F\x98\xA2", CHAT_REACT_CRY,         ":(" },
    { "\xE2\x9D\xA4",     CHAT_REACT_HEART,       "<3" },
    { "\xF0\x9F\x9A\x80", CHAT_REACT_ROCKET,      "^" },
    { "\xE2\x9C\x85",     CHAT_REACT_CHECK,       "ok" },
};

char smp_chat_reaction_code(const char *emoji)
{
    if (!emoji) return CHAT_REACT_OTHER;
    for (size_t i = 0; i < sizeof(s_reactions) / sizeof(s_reactions[0]); i++) {
        size_t n = strlen(s_reactions[i].utf8);
        /* The heart may carry the emoji variation selector after it */
        if (strncmp(emoji, s_reactions[i].utf8, n) == 0 &&
            (emoji[n] == '\0' || strcmp(&emoji[n], "\xEF\xB8\x8F") == 0)) {
            return s_reactions[i].code;
        }
    }
    return CHAT_REACT_OTHER;
}

const char *smp_chat_reaction_mark(char code)
{
    for (size_t i = 0; i < sizeof(s_reactions) / sizeof(s_reactions[0]); i++) {
        if (s_reactions[i].code == code) return s_reactions[i].mark;
    }
    return "*";
}

const char *smp_chat_reaction_emoji(char code)
{
    for (size_t i = 0; i < sizeof(s_reactions) / sizeof(s_reactions[0]); i++) {
        if (s_reactions[i].code == code) return s_reactions[i].utf8;
    }
    return NULL;
}

bool smp_chat_wants_receipt(chat_ev_type_t type)
{
    /* x.msg.new, x.grp.inv and x.call.inv, as in the apps */
    return type == CHAT_EV_TEXT || type == CHAT_EV_FILE || type == CHAT_EV_APP ||
           type == CHAT_EV_GROUP_INV || type == CHAT_EV_CALL;
}

/* ============================================================
 * JSON the device writes
 * ============================================================ */

int smp_chat_json_escape(const char *s, char *out, size_t cap)
{
    static const char hex[] = "0123456789abcdef";
    if (!out || cap == 0) return -1;
    size_t n = 0;
    for (const unsigned char *c = (const unsigned char *)(s ? s : ""); *c; c++) {
        char esc[6];
        size_t k;
        if (*c == '"' || *c == '\\') {
            esc[0] = '\\'; esc[1] = (char)*c; k = 2;
        } else if (*c == '\n') {
            esc[0] = '\\'; esc[1] = 'n'; k = 2;
        } else if (*c < 0x20) {
            esc[0] = '\\'; esc[1] = 'u'; esc[2] = '0'; esc[3] = '0';
            esc[4] = hex[*c >> 4]; esc[5] = hex[*c & 0x0F]; k = 6;
        } else {
            esc[0] = (char)*c; k = 1;
        }
        if (k >= cap - n) { out[0] = '\0'; return -1; }
        memcpy(out + n, esc, k);
        n += k;
    }
    out[n] = '\0';
    return (int)n;
}

/* Phone 27: what a byte costs escaped (as smp_chat_json_escape writes it) */
static size_t esc_cost(unsigned char c)
{
    if (c == '"' || c == '\\' || c == '\n') return 2;
    return c < 0x20 ? 6 : 1;
}

size_t smp_chat_json_escaped_len(const char *s)
{
    size_t n = 0;
    for (const unsigned char *c = (const unsigned char *)(s ? s : ""); *c; c++) n += esc_cost(*c);
    return n;
}

size_t smp_chat_fit_escaped(const char *s, size_t max, size_t budget)
{
    size_t n = 0, cost = 0;
    if (!s) return 0;
    while (n < max && s[n]) {
        size_t k = esc_cost((unsigned char)s[n]);
        if (cost + k > budget) break;
        cost += k;
        n++;
    }
    /* back to a character's start (a continuation byte is 10xxxxxx) */
    while (n && s[n] && ((unsigned char)s[n] & 0xC0) == 0x80) n--;
    return n;
}

/* ---- Phone 18f: a file's chat messages ---- */

typedef struct {
    char *b;
    size_t n, cap;
    bool bad;
} jbuf_t;

static void jb_raw(jbuf_t *j, const char *t)
{
    size_t k = strlen(t);
    if (j->bad || k >= j->cap - j->n) { j->bad = true; return; }
    memcpy(j->b + j->n, t, k + 1);
    j->n += k;
}

static void jb_str(jbuf_t *j, const char *t)
{
    if (j->bad) return;
    jb_raw(j, "\"");
    if (j->bad) return;
    int e = smp_chat_json_escape(t, j->b + j->n, j->cap - j->n);
    if (e < 0) { j->bad = true; return; }
    j->n += (size_t)e;
    jb_raw(j, "\"");
}

static void jb_num(jbuf_t *j, uint64_t v)
{
    char t[24];
    snprintf(t, sizeof(t), "%llu", (unsigned long long)v);
    jb_raw(j, t);
}

static int jb_end(jbuf_t *j)
{
    if (j->bad) { if (j->cap) j->b[0] = '\0'; return -1; }
    return (int)j->n;
}

/* ---- Phone 27: App payloads ---- */

static const char s_b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

bool smp_chat_app_id_ok(const char *id)
{
    if (!id || !id[0]) return false;
    size_t n = 0;
    for (const char *c = id; *c; c++, n++) {
        if (n >= CHAT_APP_ID_MAX) return false;
        bool ok = (*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9') || *c == '.' || *c == '_' || *c == '-';
        if (!ok) return false;
    }
    return true;
}

int smp_chat_b64_encode(const uint8_t *data, size_t len, char *out, size_t cap)
{
    size_t need = (len + 2) / 3 * 4;
    if (!out || cap <= need || (!data && len)) {
        if (out && cap) out[0] = '\0';
        return -1;
    }
    size_t o = 0;
    for (size_t i = 0; i < len; i += 3) {
        uint32_t v = (uint32_t)data[i] << 16;
        if (i + 1 < len) v |= (uint32_t)data[i + 1] << 8;
        if (i + 2 < len) v |= data[i + 2];
        out[o++] = s_b64[(v >> 18) & 63];
        out[o++] = s_b64[(v >> 12) & 63];
        out[o++] = i + 1 < len ? s_b64[(v >> 6) & 63] : '=';
        out[o++] = i + 2 < len ? s_b64[v & 63] : '=';
    }
    out[o] = '\0';
    return (int)o;
}

static int b64_val(char c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+' || c == '-') return 62;
    if (c == '/' || c == '_') return 63;
    return -1;
}

int smp_chat_b64_decode(const char *s, size_t n, uint8_t *out, size_t cap)
{
    if (!s) return -1;
    /* padding: at most two '=' at the end, and only to a multiple of 4 */
    size_t pad = 0;
    while (n > 0 && s[n - 1] == '=' && pad < 2) { n--; pad++; }
    if (pad && (n + pad) % 4 != 0) return -1;
    if (n % 4 == 1) return -1;
    size_t bytes = n / 4 * 3 + (n % 4 == 3 ? 2 : n % 4 == 2 ? 1 : 0);
    if (bytes > cap || (!out && bytes)) return -1;
    uint32_t acc = 0;
    int bits = 0;
    size_t o = 0;
    for (size_t i = 0; i < n; i++) {
        int v = b64_val(s[i]);
        if (v < 0) return -1;
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out[o++] = (uint8_t)(acc >> bits);
        }
    }
    /* the bits left over must be zero (one encoding per payload) */
    if (bits && (acc & ((1u << bits) - 1u))) return -1;
    return (int)o;
}

#define APP_HEAD_1 "{\"v\":\"1-16\",\"msgId\":"
#define APP_HEAD_2 ",\"event\":\"x.msg.new\",\"params\":{\"content\":{\"type\":\"" CHAT_APP_CTYPE "\",\"app\":\""
#define APP_HEAD_3 "\",\"data\":\""
#define APP_TAIL   "\",\"text\":\"" CHAT_APP_FALLBACK "\"}}}"

size_t smp_chat_app_msg_len(size_t id_len, size_t len)
{
    return sizeof(APP_HEAD_1) - 1 + 18 + sizeof(APP_HEAD_2) - 1 + id_len + sizeof(APP_HEAD_3) - 1 +
           (len + 2) / 3 * 4 + sizeof(APP_TAIL) - 1;
}

int smp_chat_app_msg_json(char *out, size_t cap, const char *msg_id, const char *app_id,
                          const uint8_t *data, size_t len)
{
    if (!out || !cap) return -1;
    out[0] = '\0';
    if (!msg_id || !msg_id[0] || !smp_chat_app_id_ok(app_id) || (!data && len))
        return -1;
    jbuf_t j = { out, 0, cap, false };
    jb_raw(&j, APP_HEAD_1);
    jb_str(&j, msg_id);
    jb_raw(&j, APP_HEAD_2);
    jb_raw(&j, app_id);         /* [a-z0-9._-] */
    jb_raw(&j, APP_HEAD_3);
    if (!j.bad) {
        int e = smp_chat_b64_encode(data, len, j.b + j.n, j.cap - j.n);
        if (e < 0) j.bad = true;
        else j.n += (size_t)e;
    }
    jb_raw(&j, APP_TAIL);
    return jb_end(&j);
}

int smp_chat_file_msg_json(char *out, size_t cap, const chat_file_msg_t *m)
{
    if (!out || !cap || !m || !m->msg_id || !m->type || !m->name) return -1;
    jbuf_t j = { out, 0, cap, false };
    out[0] = '\0';
    jb_raw(&j, "{\"v\":\"1-16\",\"msgId\":");
    jb_str(&j, m->msg_id);
    jb_raw(&j, ",\"event\":\"x.msg.new\",\"params\":{\"content\":{\"type\":");
    jb_str(&j, m->type);
    jb_raw(&j, ",\"text\":");
    jb_str(&j, m->text ? m->text : "");
    if (m->preview) {
        jb_raw(&j, ",\"image\":");
        jb_str(&j, m->preview);
    }
    if (m->duration >= 0) {
        jb_raw(&j, ",\"duration\":");
        jb_num(&j, (uint64_t)m->duration);
    }
    jb_raw(&j, "},\"file\":{\"fileName\":");
    jb_str(&j, m->name);
    jb_raw(&j, ",\"fileSize\":");
    jb_num(&j, m->size);
    /* the description follows in x.msg.file.descr parts (part 0 is this) */
    jb_raw(&j, ",\"fileDescr\":{\"fileDescrText\":\"\",\"fileDescrPartNo\":0,\"fileDescrComplete\":false}}}}");
    return jb_end(&j);
}

int smp_chat_file_descr_json(char *out, size_t cap, const char *msg_id, const char *file_msg_id,
                             const char *part, size_t part_len, int part_no, bool complete)
{
    if (!out || !cap || !msg_id || !file_msg_id || (!part && part_len) || part_no < 1) return -1;
    jbuf_t j = { out, 0, cap, false };
    out[0] = '\0';
    jb_raw(&j, "{\"v\":\"1-16\",\"msgId\":");
    jb_str(&j, msg_id);
    jb_raw(&j, ",\"event\":\"x.msg.file.descr\",\"params\":{\"msgId\":");
    jb_str(&j, file_msg_id);
    jb_raw(&j, ",\"fileDescr\":{\"fileDescrText\":\"");
    /* the part, escaped piecewise (it is not NUL-terminated) */
    char t[257];
    for (size_t off = 0; off < part_len && !j.bad;) {
        size_t k = part_len - off < 256 ? part_len - off : 256;
        memcpy(t, part + off, k);
        t[k] = '\0';
        if (strlen(t) != k) { j.bad = true; break; }     /* a NUL inside */
        int e = smp_chat_json_escape(t, j.b + j.n, j.cap - j.n);
        if (e < 0) { j.bad = true; break; }
        j.n += (size_t)e;
        off += k;
    }
    jb_raw(&j, "\",\"fileDescrPartNo\":");
    jb_num(&j, (uint64_t)part_no);
    jb_raw(&j, complete ? ",\"fileDescrComplete\":true}}}" : ",\"fileDescrComplete\":false}}}");
    return jb_end(&j);
}

/* ---- Phone 23b: replies, edits, deletions, reactions, forwards ---- */

void smp_chat_utc_time(int64_t t, char out[21])
{
    /* days since 1970-01-01 to the civil date (H. Hinnant's algorithm) */
    int64_t days = t / 86400, sec = t % 86400;
    if (sec < 0) { sec += 86400; days--; }
    int64_t z = days + 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    int64_t doe = z - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t y = yoe + era * 400;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153;
    int64_t d = doy - (153 * mp + 2) / 5 + 1;
    int64_t m = mp < 10 ? mp + 3 : mp - 9;
    if (m <= 2) y++;
    if (y < 0 || y > 9999) { y = 1970; m = 1; d = 1; sec = 0; }
    /* Phone 27: written into room the compiler can prove (an App project's
     * -Og build stops at -Wformat-truncation otherwise); the values are
     * in range, so the 20 characters are the same */
    char b[64];
    snprintf(b, sizeof(b), "%04d-%02d-%02dT%02d:%02d:%02dZ", (int)y, (int)m, (int)d, (int)(sec / 3600),
             (int)(sec / 60 % 60), (int)(sec % 60));
    memcpy(out, b, 20);
    out[20] = '\0';
}

static void jb_head(jbuf_t *j, const char *msg_id, const char *event)
{
    jb_raw(j, "{\"v\":\"1-16\",\"msgId\":");
    jb_str(j, msg_id);
    jb_raw(j, ",\"event\":\"");
    jb_raw(j, event);
    jb_raw(j, "\",\"params\":{");
}

static void jb_text_content(jbuf_t *j, const char *text)
{
    jb_raw(j, "{\"type\":\"text\",\"text\":");
    jb_str(j, text ? text : "");
    jb_raw(j, "}");
}

int smp_chat_text_msg_json(char *out, size_t cap, const char *msg_id, const char *text,
                           const chat_quote_t *quote, bool forward)
{
    if (!out || !cap) return -1;
    out[0] = '\0';
    if (!msg_id || !msg_id[0] || !text || (quote && (!quote->msg_id || !quote->msg_id[0])) || (quote && forward))
        return -1;
    jbuf_t j = { out, 0, cap, false };
    jb_head(&j, msg_id, "x.msg.new");
    jb_raw(&j, "\"content\":");
    jb_text_content(&j, text);
    if (quote) {
        char at[21];
        smp_chat_utc_time(quote->sent_at, at);
        jb_raw(&j, ",\"quote\":{\"msgRef\":{\"msgId\":");
        jb_str(&j, quote->msg_id);
        jb_raw(&j, ",\"sentAt\":\"");
        jb_raw(&j, at);
        jb_raw(&j, quote->sent ? "\",\"sent\":true},\"content\":" : "\",\"sent\":false},\"content\":");
        jb_text_content(&j, quote->text);
        jb_raw(&j, "}");
    }
    if (forward) jb_raw(&j, ",\"forward\":true");
    jb_raw(&j, "}}");
    return jb_end(&j);
}

int smp_chat_update_json(char *out, size_t cap, const char *msg_id, const char *ref_id, const char *text)
{
    if (!out || !cap) return -1;
    out[0] = '\0';
    if (!msg_id || !msg_id[0] || !ref_id || !ref_id[0] || !text) return -1;
    jbuf_t j = { out, 0, cap, false };
    jb_head(&j, msg_id, "x.msg.update");
    jb_raw(&j, "\"msgId\":");
    jb_str(&j, ref_id);
    jb_raw(&j, ",\"content\":");
    jb_text_content(&j, text);
    jb_raw(&j, "}}");
    return jb_end(&j);
}

int smp_chat_delete_json(char *out, size_t cap, const char *msg_id, const char *ref_id)
{
    if (!out || !cap) return -1;
    out[0] = '\0';
    if (!msg_id || !msg_id[0] || !ref_id || !ref_id[0]) return -1;
    jbuf_t j = { out, 0, cap, false };
    jb_head(&j, msg_id, "x.msg.del");
    jb_raw(&j, "\"msgId\":");
    jb_str(&j, ref_id);
    jb_raw(&j, "}}");
    return jb_end(&j);
}

int smp_chat_react_json(char *out, size_t cap, const char *msg_id, const char *ref_id, char reaction, bool add)
{
    if (!out || !cap) return -1;
    out[0] = '\0';
    const char *emoji = smp_chat_reaction_emoji(reaction);
    if (!msg_id || !msg_id[0] || !ref_id || !ref_id[0] || !emoji) return -1;
    jbuf_t j = { out, 0, cap, false };
    jb_head(&j, msg_id, "x.msg.react");
    jb_raw(&j, "\"msgId\":");
    jb_str(&j, ref_id);
    jb_raw(&j, ",\"reaction\":{\"type\":\"emoji\",\"emoji\":");
    jb_str(&j, emoji);
    jb_raw(&j, add ? "},\"add\":true}}" : "},\"add\":false}}");
    return jb_end(&j);
}

int smp_chat_conn_info_json(char *out, size_t cap, const char *display_name)
{
    static const char pre[] = "{\"v\":\"1-16\",\"event\":\"x.info\",\"params\":"
                              "{\"profile\":{\"displayName\":\"";
    static const char post[] = "\",\"fullName\":\"\"}}}";
    if (!out) return -1;
    if (cap < sizeof(pre) + sizeof(post)) { if (cap) out[0] = '\0'; return -1; }
    memcpy(out, pre, sizeof(pre) - 1);
    size_t n = sizeof(pre) - 1;
    int e = smp_chat_json_escape(display_name, out + n, cap - n - (sizeof(post) - 1));
    if (e < 0) { out[0] = '\0'; return -1; }
    n += (size_t)e;
    memcpy(out + n, post, sizeof(post));
    return (int)(n + sizeof(post) - 1);
}

/* ============================================================
 * One JSON chat message
 * ============================================================ */

static const char *jstr(const cJSON *obj, const char *key)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
    return cJSON_IsString(v) && v->valuestring ? v->valuestring : NULL;
}

static const cJSON *jobj(const cJSON *obj, const char *key)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
    return cJSON_IsObject(v) ? v : NULL;
}

/* ============================================================
 * Short link user data
 * ============================================================ */

int smp_chat_link_user_data_json(char *out, size_t cap, const char *display_name)
{
    static const char pre[] = "{\"profile\":{\"displayName\":\"";
    static const char post[] = "\",\"fullName\":\"\"},\"business\":false}";
    if (!out) return -1;
    if (cap < sizeof(pre) + sizeof(post)) { if (cap) out[0] = '\0'; return -1; }
    memcpy(out, pre, sizeof(pre) - 1);
    size_t n = sizeof(pre) - 1;
    int e = smp_chat_json_escape(display_name, out + n, cap - n - (sizeof(post) - 1));
    if (e < 0) { out[0] = '\0'; return -1; }
    n += (size_t)e;
    memcpy(out + n, post, sizeof(post));
    return (int)(n + sizeof(post) - 1);
}

/* Copy at most cap - 1 bytes of s, cut at a UTF-8 character boundary, and
 * replace control characters with spaces. */
static void copy_name(const char *s, char *out, size_t cap)
{
    size_t n = strlen(s);
    if (n > cap - 1) {
        n = cap - 1;
        while (n > 0 && ((uint8_t)s[n] & 0xC0) == 0x80) n--;
    }
    for (size_t i = 0; i < n; i++)
        out[i] = ((uint8_t)s[i] < 0x20 || s[i] == 0x7F) ? ' ' : s[i];
    out[n] = '\0';
}

int smp_chat_link_profile_name(const uint8_t *data, size_t len, char *out, size_t cap)
{
    if (!out || cap == 0) return -1;
    out[0] = '\0';
    if (!data || len == 0) return -1;
    uint8_t *buf = NULL;
    size_t buf_len = 0;
    const char *json = (const char *)data;
    size_t json_len = len;
    if (data[0] == 'X') {
        unsigned long long fsz = ZSTD_getFrameContentSize(data + 1, len - 1);
        if (fsz == ZSTD_CONTENTSIZE_UNKNOWN || fsz == ZSTD_CONTENTSIZE_ERROR ||
            fsz == 0 || fsz > CHAT_MAX_DECOMPRESSED)
            return -1;
        buf_len = (size_t)fsz;
        buf = s_alloc(buf_len);
        if (!buf) return -1;
        size_t got = ZSTD_decompress(buf, buf_len, data + 1, len - 1);
        if (ZSTD_isError(got) || got != buf_len) {
            wipe(buf, buf_len);
            s_free(buf);
            return -1;
        }
        json = (const char *)buf;
        json_len = buf_len;
    }
    int ret = -1;
    cJSON *root = cJSON_ParseWithLength(json, json_len);
    if (root) {
        const cJSON *prof = cJSON_GetObjectItemCaseSensitive(root, "profile");
        const cJSON *dn = cJSON_IsObject(prof) ? cJSON_GetObjectItemCaseSensitive(prof, "displayName") : NULL;
        if (cJSON_IsString(dn) && dn->valuestring && dn->valuestring[0]) {
            copy_name(dn->valuestring, out, cap);
            ret = (int)strlen(out);
        }
        cJSON_Delete(root);
    }
    if (buf) {
        wipe(buf, buf_len);
        s_free(buf);
    }
    return ret;
}

/* fileDescr {fileDescrText, fileDescrPartNo, fileDescrComplete} */
static void file_descr(const cJSON *fd, chat_event_t *ev)
{
    const char *t = jstr(fd, "fileDescrText");
    const cJSON *no = cJSON_GetObjectItemCaseSensitive(fd, "fileDescrPartNo");
    const cJSON *done = cJSON_GetObjectItemCaseSensitive(fd, "fileDescrComplete");
    ev->descr_text = t ? t : "";
    ev->descr_part_no = cJSON_IsNumber(no) && no->valuedouble >= 0 && no->valuedouble <= 1000000 &&
                        no->valuedouble == (double)(int32_t)no->valuedouble
                      ? (int32_t)no->valuedouble : -1;
    ev->descr_complete = cJSON_IsTrue(done);
}

static void emit_json(const cJSON *msg, chat_event_cb cb, void *ctx)
{
    chat_event_t ev = {
        .type = CHAT_EV_IGNORED,
        .event = "",
        .text = "",
        .name = "",
        .reaction = CHAT_REACT_OTHER,
        .content_type = "",
        .duration = -1,
        .descr_text = "",
        .descr_part_no = -1,
        .quote_text = "",
    };
    if (!cJSON_IsObject(msg)) {
        cb(&ev, ctx);
        return;
    }
    const char *event = jstr(msg, "event");
    const cJSON *params = jobj(msg, "params");
    ev.event = event ? event : "";
    ev.msg_id = jstr(msg, "msgId");

    if (!event || !params) {
        cb(&ev, ctx);
        return;
    }

    if (strcmp(event, "x.msg.new") == 0) {
        const cJSON *content = jobj(params, "content");
        const char *text = content ? jstr(content, "text") : NULL;
        const cJSON *file = jobj(params, "file");
        ev.text = text ? text : "";
        /* a disappearing message (ExtMsgContent's ttl, seconds): text and
         * files (Phone 18s) */
        const cJSON *ttl = cJSON_GetObjectItemCaseSensitive(params, "ttl");
        if (cJSON_IsNumber(ttl) && ttl->valuedouble > 0 && ttl->valuedouble < 2147483647.0)
            ev.ttl = (int32_t)ttl->valuedouble;
        /* Phone 23b: a reply's quote (a direct chat's msgRef has an id;
         * one without is kept as no quote) and the forwarded mark */
        const cJSON *quote = jobj(params, "quote");
        const cJSON *ref = quote ? jobj(quote, "msgRef") : NULL;
        const char *qid = ref ? jstr(ref, "msgId") : NULL;
        if (qid && qid[0]) {
            const cJSON *qc = jobj(quote, "content");
            const char *qt = qc ? jstr(qc, "text") : NULL;
            ev.quote_id = qid;
            ev.quote_sent = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(ref, "sent"));
            ev.quote_text = qt ? qt : "";
        }
        ev.forwarded = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(params, "forward"));
        const char *ct = content ? jstr(content, "type") : NULL;
        if (!file && ct && strcmp(ct, CHAT_APP_CTYPE) == 0) {
            /* Phone 27: an App's payload, never shown as text */
            const char *app = jstr(content, "app");
            const char *data = jstr(content, "data");
            ev.text = "";
            if (smp_chat_app_id_ok(app) && data) {
                ev.type = CHAT_EV_APP;
                ev.app_id = app;
                ev.app_data = data;
                ev.app_data_len = strlen(data);
            }
        } else if (file) {
            const char *fname = jstr(file, "fileName");
            const cJSON *fsize = cJSON_GetObjectItemCaseSensitive(file, "fileSize");
            ev.type = CHAT_EV_FILE;
            ev.name = fname ? fname : "";
            ev.size = cJSON_IsNumber(fsize) && fsize->valuedouble > 0 &&
                      fsize->valuedouble < 18446744073709551616.0
                    ? (uint64_t)fsize->valuedouble : 0;
            const char *ctype = content ? jstr(content, "type") : NULL;
            ev.content_type = ctype ? ctype : "";
            ev.image = content ? jstr(content, "image") : NULL;
            const cJSON *dur = content ? cJSON_GetObjectItemCaseSensitive(content, "duration") : NULL;
            if (cJSON_IsNumber(dur) && dur->valuedouble >= 0 && dur->valuedouble <= 86400)
                ev.duration = (int32_t)dur->valuedouble;
            const cJSON *fd = jobj(file, "fileDescr");
            if (fd) {
                ev.has_descr = true;
                file_descr(fd, &ev);
            }
        } else {
            ev.type = CHAT_EV_TEXT;
        }
    } else if (strcmp(event, "x.msg.file.descr") == 0) {
        const cJSON *fd = jobj(params, "fileDescr");
        ev.ref_id = jstr(params, "msgId");
        if (ev.ref_id && fd) {
            ev.type = CHAT_EV_FILE_DESCR;
            ev.has_descr = true;
            file_descr(fd, &ev);
        }
    } else if (strcmp(event, "x.file.cancel") == 0) {
        ev.ref_id = jstr(params, "msgId");
        if (ev.ref_id) ev.type = CHAT_EV_FILE_CANCEL;
    } else if (strcmp(event, "x.file") == 0) {
        const cJSON *file = jobj(params, "file");
        if (file) {
            const char *fname = jstr(file, "fileName");
            const cJSON *fsize = cJSON_GetObjectItemCaseSensitive(file, "fileSize");
            ev.type = CHAT_EV_FILE;
            ev.name = fname ? fname : "";
            ev.size = cJSON_IsNumber(fsize) && fsize->valuedouble > 0
                    ? (uint64_t)fsize->valuedouble : 0;
        }
    } else if (strcmp(event, "x.msg.update") == 0) {
        const cJSON *content = jobj(params, "content");
        const char *text = content ? jstr(content, "text") : NULL;
        ev.ref_id = jstr(params, "msgId");
        if (ev.ref_id && text) {
            ev.type = CHAT_EV_UPDATE;
            ev.text = text;
        }
    } else if (strcmp(event, "x.msg.del") == 0) {
        ev.ref_id = jstr(params, "msgId");
        if (ev.ref_id) ev.type = CHAT_EV_DELETE;
    } else if (strcmp(event, "x.msg.react") == 0) {
        const cJSON *reaction = jobj(params, "reaction");
        const cJSON *add = cJSON_GetObjectItemCaseSensitive(params, "add");
        ev.ref_id = jstr(params, "msgId");
        if (ev.ref_id && reaction && cJSON_IsBool(add)) {
            const char *rtype = jstr(reaction, "type");
            ev.type = CHAT_EV_REACT;
            ev.add = cJSON_IsTrue(add);
            ev.reaction = rtype && strcmp(rtype, "emoji") == 0
                        ? smp_chat_reaction_code(jstr(reaction, "emoji"))
                        : CHAT_REACT_OTHER;
        }
    } else if (strcmp(event, "x.info") == 0) {
        const cJSON *profile = jobj(params, "profile");
        const char *name = profile ? jstr(profile, "displayName") : NULL;
        if (name && name[0]) {
            ev.type = CHAT_EV_PROFILE;
            ev.name = name;
        }
    } else if (strcmp(event, "x.call.inv") == 0) {
        ev.type = CHAT_EV_CALL;
        ev.call_id = jstr(params, "callId");
    } else if (strcmp(event, "x.grp.inv") == 0) {
        const cJSON *inv = jobj(params, "groupInvitation");
        const cJSON *gp = inv ? jobj(inv, "groupProfile") : NULL;
        const char *name = gp ? jstr(gp, "displayName") : NULL;
        ev.type = CHAT_EV_GROUP_INV;
        ev.name = name ? name : "";
    } else if (strcmp(event, "x.direct.del") == 0) {
        ev.type = CHAT_EV_CONTACT_DEL;
    }
    /* Everything else: x.info.probe*, x.ok, x.call.offer/answer/extra/end,
     * other x.file.*, other x.grp.*, unknown: ignored */
    cb(&ev, ctx);
}

/* ============================================================
 * Bodies
 * ============================================================ */

typedef struct {
    chat_event_cb cb;
    void *ctx;
    int count;
} decode_t;

static int decode_json(const char *s, size_t n, decode_t *d)
{
    cJSON *root = cJSON_ParseWithLength(s, n);
    if (!root) return -1;
    int rc = 0;
    if (cJSON_IsArray(root)) {
        int items = cJSON_GetArraySize(root);
        if (d->count + items > CHAT_MAX_BATCH) {
            rc = -1;
        } else {
            const cJSON *it;
            cJSON_ArrayForEach(it, root) {
                d->count++;
                emit_json(it, d->cb, d->ctx);
            }
        }
    } else if (cJSON_IsObject(root)) {
        if (d->count + 1 > CHAT_MAX_BATCH) {
            rc = -1;
        } else {
            d->count++;
            emit_json(root, d->cb, d->ctx);
        }
    } else {
        rc = -1;
    }
    cJSON_Delete(root);
    return rc;
}

/* An uncompressed body: '{', '[' or a group or file element */
static int decode_plain(const uint8_t *s, size_t n, decode_t *d)
{
    if (n == 0) return -1;
    switch (s[0]) {
        case '{':
        case '[':
            return decode_json((const char *)s, n, d);
        case '=':   /* binary batch (groups) */
        case '/':   /* signed element (groups) */
        case '>':   /* forwarded element (groups) */
        case 'F':   /* file chunk (inline file transfer) */
            if (d->count + 1 > CHAT_MAX_BATCH) return -1;
            d->count++;
            {
                chat_event_t ev = {
                    .type = CHAT_EV_IGNORED, .event = "", .text = "", .name = "",
                    .reaction = CHAT_REACT_OTHER, .quote_text = "",
                };
                d->cb(&ev, d->ctx);
            }
            return 0;
        default:
            return -1;
    }
}

static int decode_compressed(const uint8_t *s, size_t n, decode_t *d)
{
    if (n < 1) return -1;
    uint8_t items = s[0];
    if (items == 0) return -1;

    /* Pass 1: bounds and decompressed sizes */
    size_t p = 1, total = 0;
    for (uint8_t i = 0; i < items; i++) {
        if (p + 1 > n) return -1;
        uint8_t tag = s[p++];
        size_t len, sz;
        if (tag == '0') {
            if (p + 1 > n) return -1;
            len = s[p++];
            sz = len;
        } else if (tag == '1') {
            if (p + 2 > n) return -1;
            len = ((size_t)s[p] << 8) | s[p + 1];
            p += 2;
            if (p + len > n) return -1;
            unsigned long long fsz = ZSTD_getFrameContentSize(&s[p], len);
            if (fsz == ZSTD_CONTENTSIZE_UNKNOWN || fsz == ZSTD_CONTENTSIZE_ERROR ||
                fsz > CHAT_MAX_DECOMPRESSED) {
                return -1;
            }
            sz = (size_t)fsz;
        } else {
            return -1;
        }
        if (p + len > n) return -1;
        p += len;
        total += sz;
        if (total > CHAT_MAX_DECOMPRESSED) return -1;
    }
    if (p != n) return -1;

    /* Pass 2: decompress and decode each item */
    p = 1;
    for (uint8_t i = 0; i < items; i++) {
        uint8_t tag = s[p++];
        int rc;
        if (tag == '0') {
            size_t len = s[p++];
            rc = decode_plain(&s[p], len, d);
            p += len;
        } else {
            size_t len = ((size_t)s[p] << 8) | s[p + 1];
            p += 2;
            size_t sz = (size_t)ZSTD_getFrameContentSize(&s[p], len);
            uint8_t *buf = s_alloc(sz ? sz : 1);
            if (!buf) return -1;
            size_t got = ZSTD_decompress(buf, sz, &s[p], len);
            if (ZSTD_isError(got) || got != sz) {
                rc = -1;
            } else {
                rc = decode_plain(buf, got, d);
            }
            wipe(buf, sz);
            s_free(buf);
            p += len;
        }
        if (rc < 0) return -1;
    }
    return 0;
}

int smp_chat_decode(const uint8_t *body, size_t len, chat_event_cb cb, void *ctx)
{
    if (!body || len == 0 || !cb) return -1;
    decode_t d = { .cb = cb, .ctx = ctx, .count = 0 };
    int rc = body[0] == 'X' ? decode_compressed(body + 1, len - 1, &d)
                            : decode_plain(body, len, &d);
    return rc < 0 ? -1 : d.count;
}
