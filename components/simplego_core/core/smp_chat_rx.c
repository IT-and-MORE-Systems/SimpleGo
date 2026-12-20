/**
 * SimpleGo - smp_chat_rx.c
 * The device's side of the chat messages a contact sends (see
 * smp_chat_rx.h). The decoding itself is in smp_chat.c.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "smp_chat_rx.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "sodium.h"

#include "smp_chat.h"
#include "xftp_rx.h"
#include "smp_contact_hs.h"
#include "smp_contacts.h"
#include "sg_entropy.h"
#include "smp_history.h"
#include "smp_peer.h"
#include "smp_tasks.h"
#include "smp_types.h"
#include "smp_timed.h"      // Phone 18s: disappearing messages
#include "sg_app_payload_int.h" // Phone 27: App payloads

static const char *TAG = "CHAT_RX";

static void *psram_alloc(size_t n)
{
    return heap_caps_malloc(n, MALLOC_CAP_SPIRAM);
}

static void psram_free(void *p)
{
    heap_caps_free(p);
}

void chat_rx_init(void)
{
    /* A large profile parses into many small nodes: keep them out of the
     * internal heap */
    smp_chat_set_allocator(psram_alloc, psram_free);
}

bool chat_rx_new_msg_id(char out[17])
{
    uint8_t id[12];
    if (sg_entropy_fill(id, sizeof(id)) != SG_ENTROPY_OK) {
        out[0] = '\0';
        return false;
    }
    sodium_bin2base64(out, 17, id, sizeof(id), sodium_base64_VARIANT_URLSAFE_NO_PADDING);
    return true;
}

/* ============================================================
 * Helpers
 * ============================================================ */

/* Copy UTF-8 text into dst (cap bytes with NUL): control characters
 * become spaces, a cut never splits a character. */
static void copy_clean(char *dst, size_t cap, const char *src)
{
    size_t o = 0;
    const unsigned char *s = (const unsigned char *)(src ? src : "");
    while (*s) {
        size_t n = 1;
        if (*s >= 0xF0) n = 4;
        else if (*s >= 0xE0) n = 3;
        else if (*s >= 0xC0) n = 2;
        if (o + n >= cap) break;
        for (size_t i = 0; i < n; i++) {
            if (!s[i]) { dst[o] = '\0'; return; }
        }
        if (n == 1 && *s < 0x20) {
            dst[o++] = ' ';
        } else {
            memcpy(&dst[o], s, n);
            o += n;
        }
        s += n;
    }
    dst[o] = '\0';
}

/* ============================================================
 * Info records (simplego_core.h, "INFO RECORDS")
 * ============================================================ */

#define INFO_SEP '\x1f'

/* A parameter into a record: UTF-8 kept whole, the separator and other
 * control characters (but a newline if keep_nl) become spaces. Returns
 * the new length. */
static size_t info_param(char *dst, size_t o, size_t cap, const char *src, bool keep_nl)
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
        if (info_field(text, len, 0, &f, &n)) info_copy(out->name, sizeof(out->name), f, n);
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

/* A message or a device line: into the chat and the SD history. ev: the
 * chat event of a message (Phone 23b: its quote and forwarded mark), NULL
 * for a device line */
static void store_received(int idx, const char *text, const char *msg_id, uint8_t flags, int32_t ttl,
                           const chat_event_t *ev)
{
    history_message_t *m = heap_caps_calloc(1, sizeof(*m), MALLOC_CAP_SPIRAM);
    if (!m) {
        ESP_LOGE(TAG, "No memory for a message of contact [%d]", idx);
        return;
    }
    m->direction = HISTORY_DIR_RECEIVED;
    m->timestamp = time(NULL);
    m->flags = flags;
    size_t len = strlen(text);
    if (len > HISTORY_MAX_TEXT - 1) len = HISTORY_MAX_TEXT - 1;
    memcpy(m->text, text, len);
    m->text_len = (uint16_t)len;
    if (msg_id && strlen(msg_id) < HISTORY_MSG_ID_MAX) {
        strcpy(m->msg_id, msg_id);
    }
    /* Phone 18s: a disappearing message (with an id to find it again): its
     * timer starts when it is read */
    if (ttl > 0 && m->msg_id[0]) m->ttl = ttl;
    if (ev && ev->forwarded) m->flags |= HISTORY_FLAG_FORWARDED;
    if (ev && ev->quote_id && strlen(ev->quote_id) < HISTORY_MSG_ID_MAX) {
        /* the quote as the sender wrote it; "sent" is the sender's view */
        strcpy(m->quote_id, ev->quote_id);
        m->quote_dir = ev->quote_sent ? HISTORY_DIR_RECEIVED : HISTORY_DIR_SENT;
        copy_clean(m->quote_text, sizeof(m->quote_text), ev->quote_text);
    }
    if (flags & HISTORY_FLAG_INFO_REC) {
        /* the event carries words: the English line */
        sg_info_t *info = heap_caps_malloc(sizeof(*info), MALLOC_CAP_SPIRAM);
        char line[sizeof(((sg_event_t *)0)->text)];
        line[0] = '\0';
        if (info && sg_info_parse(m->text, m->text_len, info)) sg_info_format_en(info, line, sizeof(line));
        if (info) {
            sodium_memzero(info, sizeof(*info));
            heap_caps_free(info);
        }
        smp_notify_ui_message(line, false, 0, idx);
        sodium_memzero(line, sizeof(line));
    } else {
        smp_notify_ui_message(m->text, false, 0, idx);
    }
    smp_history_append((uint8_t)idx, m);
    if (m->ttl > 0) timed_note(idx, m->msg_id, m->ttl, 0);
    smp_history_show_new(idx);
    sodium_memzero(m, sizeof(*m));
    heap_caps_free(m);
}

/* ============================================================
 * Changes to stored messages
 * ============================================================ */

typedef struct {
    const char *text;
    char reaction;
    bool add;
} change_t;

static bool apply_update(history_message_t *m, void *ctx)
{
    const change_t *c = ctx;
    /* The peer edits only its own messages, not deleted ones and (as
     * simplex-chat) not forwarded ones */
    if (m->direction != HISTORY_DIR_RECEIVED || (m->flags & (HISTORY_FLAG_DELETED | HISTORY_FLAG_FORWARDED)))
        return false;
    size_t len = strlen(c->text);
    if (len > HISTORY_MAX_TEXT - 1) len = HISTORY_MAX_TEXT - 1;
    sodium_memzero(m->text, sizeof(m->text));
    memcpy(m->text, c->text, len);
    m->text_len = (uint16_t)len;
    m->flags |= HISTORY_FLAG_EDITED;
    return true;
}

static bool apply_delete(history_message_t *m, void *ctx)
{
    (void)ctx;
    if (m->direction != HISTORY_DIR_RECEIVED || (m->flags & HISTORY_FLAG_DELETED)) return false;
    sodium_memzero(m->text, sizeof(m->text));
    m->text_len = 0;
    m->reactions[0] = '\0';
    m->own_reactions[0] = '\0';
    sodium_memzero(m->quote_text, sizeof(m->quote_text));
    m->quote_id[0] = '\0';
    m->flags = (uint8_t)((m->flags & HISTORY_FLAG_INFO) | HISTORY_FLAG_DELETED);
    return true;
}

static bool apply_react(history_message_t *m, void *ctx)
{
    const change_t *c = ctx;
    if (m->flags & HISTORY_FLAG_DELETED) return false;
    char *at = strchr(m->reactions, c->reaction);
    size_t n = strlen(m->reactions);
    if (c->add) {
        if (at || n + 1 >= HISTORY_REACT_MAX) return false;
        m->reactions[n] = c->reaction;
        m->reactions[n + 1] = '\0';
    } else {
        if (!at) return false;
        memmove(at, at + 1, strlen(at + 1) + 1);
    }
    return true;
}

static void change_stored(int idx, const char *ref_id, history_update_fn fn,
                          change_t *c, const char *what)
{
    esp_err_t err = smp_history_update_by_id((uint8_t)idx, ref_id, fn, c);
    if (err == ESP_ERR_NOT_FOUND) {
        ESP_LOGW(TAG, "%s for a message contact [%d] has not stored, ignored", what, idx);
        return;
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "%s for contact [%d] not stored: %s", what, idx, esp_err_to_name(err));
        return;
    }
    ESP_LOGI(TAG, "%s applied for contact [%d]", what, idx);
    /* The open chat shows it: reload it from the history */
    if (smp_get_active_contact() == idx && !smp_history_show_new(idx)) {
        smp_request_load_history(idx);
    }
}

/* ============================================================
 * Profile
 * ============================================================ */

static void set_peer_name(int idx, const char *display_name, bool handshake)
{
    if (idx < 0 || idx >= MAX_CONTACTS || !contacts_db.contacts[idx].active) return;
    char name[sizeof(contacts_db.contacts[0].name)];
    copy_clean(name, sizeof(name), display_name);
    if (!name[0]) return;

    contact_t *c = &contacts_db.contacts[idx];
    bool changed = strcmp(c->name, name) != 0;
    if (changed) {
        memcpy(c->name, name, sizeof(c->name));
        save_contact_single(idx);
        ESP_LOGI(TAG, "Contact [%d] name updated from the peer's profile", idx);
    }
    if (handshake) {
        smp_notify_ui_status("Name received!");
        smp_notify_ui_contact(name);
        smp_notify_ui_connect_name(idx, name);
    } else if (changed && smp_get_active_contact() == idx) {
        smp_notify_ui_contact(name);
    }
    sodium_memzero(name, sizeof(name));
}

/* ============================================================
 * Calls
 * ============================================================ */

static bool call_id_ok(const char *id)
{
    if (!id || !id[0] || strlen(id) > 64) return false;
    for (const char *p = id; *p; p++) {
        char ch = *p;
        bool ok = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
                  (ch >= '0' && ch <= '9') || ch == '+' || ch == '/' ||
                  ch == '=' || ch == '-' || ch == '_';
        if (!ok) return false;
    }
    return true;
}

/* The device has no calls: end the call so the caller's app stops ringing */
static void decline_call(int idx, const char *call_id)
{
    if (!call_id_ok(call_id)) {
        ESP_LOGW(TAG, "Call from contact [%d] without a usable call id, not declined", idx);
        return;
    }
    char msg_id[17];
    if (!chat_rx_new_msg_id(msg_id)) {
        ESP_LOGE(TAG, "no random bytes: call decline aborted");
        return;
    }
    char json[160];
    int n = snprintf(json, sizeof(json),
                     "M{\"v\":\"1-16\",\"msgId\":\"%s\",\"event\":\"x.call.end\","
                     "\"params\":{\"callId\":\"%s\"}}", msg_id, call_id);
    if (n <= 0 || n >= (int)sizeof(json)) return;
    bool ok = peer_send_raw_agent_msg(&contacts_db.contacts[idx], (const uint8_t *)json, n,
                                      "x.call.end");
    ESP_LOGI(TAG, "Call from contact [%d] declined: %s", idx, ok ? "sent" : "send failed");
}

/* ============================================================
 * Events
 * ============================================================ */

typedef struct {
    int idx;
    bool receipt;
    bool handshake;   /* the confirmation's connInfo */
} rx_ctx_t;

static void on_event(const chat_event_t *ev, void *vctx)
{
    rx_ctx_t *rx = vctx;
    int idx = rx->idx;
    if (smp_chat_wants_receipt(ev->type)) rx->receipt = true;

    switch (ev->type) {
    case CHAT_EV_TEXT: {
        if (rx->handshake) break;
        unsigned n_bytes = (unsigned)strlen(ev->text);
        ESP_LOGI(TAG, "Message from contact [%d]: %u bytes (not logged)", idx, n_bytes);
        store_received(idx, ev->text, ev->msg_id, 0, ev->ttl, ev);
        break;
    }

    case CHAT_EV_FILE: {
        if (rx->handshake) break;
        char name[SG_INFO_NAME_MAX], size[24];
        char *line = heap_caps_malloc(HISTORY_MAX_TEXT, MALLOC_CAP_SPIRAM);
        if (!line) break;
        copy_clean(name, sizeof(name), ev->name[0] ? ev->name : "file");
        snprintf(size, sizeof(size), "%llu", (unsigned long long)ev->size);
        const char *ct = ev->content_type ? ev->content_type : "";
        const char *kind = strcmp(ct, "image") == 0 || strcmp(ct, "voice") == 0 || strcmp(ct, "video") == 0
                               ? ct : "file";
        char dur[12] = "";
        if (ev->duration >= 0 && strcmp(kind, "file") != 0 && strcmp(kind, "image") != 0)
            snprintf(dur, sizeof(dur), "%ld", (long)ev->duration);
        /* the caption stays with the record; kind and duration after it
         * (older firmware reads the first three) */
        line[0] = 'F';
        size_t n = info_param(line, 1, HISTORY_MAX_TEXT, name, false);
        n = info_param(line, n, HISTORY_MAX_TEXT, size, false);
        n = info_param(line, n, HISTORY_MAX_TEXT, ev->text, true);
        n = info_param(line, n, HISTORY_MAX_TEXT, kind, false);
        info_param(line, n, HISTORY_MAX_TEXT, dur, false);
        ESP_LOGI(TAG, "File offered by contact [%d]", idx);
        store_received(idx, line, ev->msg_id, HISTORY_FLAG_INFO | HISTORY_FLAG_INFO_REC, ev->ttl, ev);
        sodium_memzero(line, HISTORY_MAX_TEXT);
        heap_caps_free(line);
        /* an XFTP file: kept for a download (sg_xftp.h) */
        xftp_rx_on_chat_event(idx, ev);
        break;
    }

    case CHAT_EV_APP:
        /* Phone 27: to the App that registered the ID; never in the chat */
        if (!rx->handshake) app_payload_received(idx, ev->app_id, ev->app_data, ev->app_data_len);
        break;

    case CHAT_EV_FILE_DESCR:
    case CHAT_EV_FILE_CANCEL:
        if (!rx->handshake) xftp_rx_on_chat_event(idx, ev);
        break;

    case CHAT_EV_UPDATE: {
        change_t c = { .text = ev->text };
        change_stored(idx, ev->ref_id, apply_update, &c, "Edit");
        break;
    }

    case CHAT_EV_DELETE:
        change_stored(idx, ev->ref_id, apply_delete, NULL, "Deletion");
        break;

    case CHAT_EV_REACT: {
        change_t c = { .reaction = ev->reaction, .add = ev->add };
        change_stored(idx, ev->ref_id, apply_react, &c,
                      ev->add ? "Reaction" : "Reaction removal");
        break;
    }

    case CHAT_EV_PROFILE:
        set_peer_name(idx, ev->name, rx->handshake);
        break;

    case CHAT_EV_CALL:
        if (rx->handshake) break;
        ESP_LOGI(TAG, "Call from contact [%d]", idx);
        store_received(idx, "C", ev->msg_id, HISTORY_FLAG_INFO | HISTORY_FLAG_INFO_REC, 0, NULL);
        decline_call(idx, ev->call_id);
        break;

    case CHAT_EV_GROUP_INV: {
        if (rx->handshake) break;
        char line[2 + SG_INFO_NAME_MAX];
        line[0] = 'G';
        info_param(line, 1, sizeof(line), contacts_db.contacts[idx].name, false);
        ESP_LOGI(TAG, "Group invitation from contact [%d]", idx);
        store_received(idx, line, ev->msg_id, HISTORY_FLAG_INFO | HISTORY_FLAG_INFO_REC, 0, NULL);
        sodium_memzero(line, sizeof(line));
        break;
    }

    case CHAT_EV_CONTACT_DEL:
        /* The peer deleted the contact (it deletes its queues next) */
        smp_contact_problem(idx, CONTACT_HS_PEER_GONE, NULL);
        break;

    case CHAT_EV_IGNORED:
    default:
        ESP_LOGD(TAG, "Event %s from contact [%d] ignored", ev->event, idx);
        break;
    }
}

bool chat_rx_msg_body(int contact_idx, const uint8_t *body, size_t len)
{
    if (contact_idx < 0 || contact_idx >= MAX_CONTACTS) return false;
    rx_ctx_t rx = { .idx = contact_idx };
    int n = smp_chat_decode(body, len, on_event, &rx);
    if (n < 0) {
        ESP_LOGW(TAG, "Message body of contact [%d] not readable (%u bytes), ignored",
                 contact_idx, (unsigned)len);
    } else if (n > 1) {
        ESP_LOGI(TAG, "Batch of %d messages from contact [%d]", n, contact_idx);
    }
    return rx.receipt;
}

void chat_rx_conn_info(int contact_idx, const uint8_t *info, size_t len)
{
    if (contact_idx < 0 || contact_idx >= MAX_CONTACTS) return;
    rx_ctx_t rx = { .idx = contact_idx, .handshake = true };
    if (smp_chat_decode(info, len, on_event, &rx) < 0) {
        ESP_LOGW(TAG, "Profile of contact [%d] not readable (%u bytes)",
                 contact_idx, (unsigned)len);
    }
}

void chat_rx_info(int contact_idx, sg_info_type_t type)
{
    if (contact_idx < 0 || contact_idx >= MAX_CONTACTS) return;
    const char *rec = type == SG_INFO_RENEGOTIATED ? "R" : type == SG_INFO_RENEG_FAILED ? "N" : NULL;
    if (rec) store_received(contact_idx, rec, NULL, HISTORY_FLAG_INFO | HISTORY_FLAG_INFO_REC, 0, NULL);
}

/* ============================================================
 * Display
 * ============================================================ */

static void codes_to_emoji(char *r)
{
    char out[HISTORY_REACT_MAX];
    size_t o = 0;
    out[0] = '\0';
    for (const char *c = r; *c; c++) {
        const char *e = smp_chat_reaction_emoji(*c);
        if (!e) e = "?";
        size_t n = strlen(e) + (o ? 1 : 0);
        if (o + n >= sizeof(out)) break;
        o += (size_t)snprintf(&out[o], sizeof(out) - o, "%s%s", o ? " " : "", e);
    }
    memcpy(r, out, o + 1);
}

void chat_rx_reactions_emoji(history_message_t *m)
{
    codes_to_emoji(m->reactions);
    codes_to_emoji(m->own_reactions);       /* Phone 23b */
}

void chat_rx_display_text(history_message_t *m)
{
    if (m->flags & HISTORY_FLAG_DELETED) {
        static const char del[] = "Message deleted";
        sodium_memzero(m->text, sizeof(m->text));
        memcpy(m->text, del, sizeof(del));
        m->text_len = sizeof(del) - 1;
        return;
    }
    if (m->flags & HISTORY_FLAG_INFO_REC) {
        /* the record in words (English) */
        sg_info_t *info = heap_caps_malloc(sizeof(*info), MALLOC_CAP_SPIRAM);
        if (info && sg_info_parse(m->text, m->text_len, info)) {
            sg_info_format_en(info, m->text, HISTORY_DISPLAY_TEXT);
            m->text_len = (uint16_t)strlen(m->text);
        }
        if (info) {
            sodium_memzero(info, sizeof(*info));
            heap_caps_free(info);
        }
    }
    char suffix[80];
    size_t s = 0;
    suffix[0] = '\0';
    if (m->flags & HISTORY_FLAG_FORWARDED) {
        s += (size_t)snprintf(&suffix[s], sizeof(suffix) - s, " (forwarded)");
    }
    if (m->flags & HISTORY_FLAG_EDITED) {
        s += (size_t)snprintf(&suffix[s], sizeof(suffix) - s, " (edited)");
    }
    if (m->reactions[0]) {
        s += (size_t)snprintf(&suffix[s], sizeof(suffix) - s, "  [");
        for (const char *r = m->reactions; *r && s < sizeof(suffix) - 8; r++) {
            s += (size_t)snprintf(&suffix[s], sizeof(suffix) - s, "%s%s",
                                  r == m->reactions ? "" : " ", smp_chat_reaction_mark(*r));
        }
        s += (size_t)snprintf(&suffix[s], sizeof(suffix) - s, "]");
    }
    if (!s) return;

    /* The bubble shows HISTORY_DISPLAY_TEXT bytes: shorten the text so the
     * marks stay visible, at a character boundary */
    size_t keep = m->text_len;
    size_t room = HISTORY_DISPLAY_TEXT - 1 - s;
    if (keep > room) {
        keep = room - 3;
        while (keep > 0 && ((unsigned char)m->text[keep] & 0xC0) == 0x80) keep--;
        memcpy(&m->text[keep], "...", 3);
        keep += 3;
    }
    memcpy(&m->text[keep], suffix, s + 1);
    m->text_len = (uint16_t)(keep + s);
}
