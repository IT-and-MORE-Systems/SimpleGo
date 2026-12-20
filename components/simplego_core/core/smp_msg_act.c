/**
 * SimpleGo - smp_msg_act.c
 * Phone 23b: replies, forwards, edits, deletions for everyone and
 * reactions of the device (see smp_msg_act.h and simplego_core.h).
 *
 * Nothing of a message's text is logged.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "smp_msg_act.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "freertos/FreeRTOS.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "sodium.h"

#include "smp_chat.h"
#include "smp_chat_rx.h"
#include "smp_contacts.h"
#include "smp_history.h"
#include "smp_tasks.h"
#include "smp_types.h"

static const char *TAG = "MSG_ACT";

#define QUOTE_SEND_MAX  2048    /* the quoted text sent with a reply, cut at a character */
#define BODY_CAP        (SG_CHAT_BODY_MAX + 1)   /* Phone 27: a body and its NUL */
#define ACT_MAX         4

/* ============================================================
 * Rules (simplego_core.h)
 * ============================================================ */

static bool own_sent(const history_message_t *m)
{
    /* the contact has it: sent, not waiting or failed */
    return m->direction == HISTORY_DIR_SENT && m->msg_id[0] &&
           (m->delivery_status == HISTORY_STATUS_SENT || m->delivery_status == HISTORY_STATUS_DELIVERED);
}

static bool plain(const history_message_t *m)
{
    return !(m->flags & (HISTORY_FLAG_DELETED | HISTORY_FLAG_INFO | HISTORY_FLAG_REMOVED));
}

static bool in_window(int64_t ts, int64_t now)
{
    int64_t d = now - ts;
    /* a few minutes of clock skew in the other direction are no reason
     * to refuse */
    return ts > 0 && d > -300 && d < SG_MSG_EDIT_WINDOW_S;
}

bool sg_msg_can_delete_for_all(const history_message_t *m, int64_t now)
{
    return m && own_sent(m) && plain(m) && in_window(m->timestamp, now);
}

bool sg_msg_can_edit(const history_message_t *m, int64_t now)
{
    /* simplex-chat: a forwarded message is not editable */
    return sg_msg_can_delete_for_all(m, now) && !(m->flags & HISTORY_FLAG_FORWARDED);
}

/* Phone 24b: a file's line (an info record 'F', sent or received) is a chat
 * message of its own in SimpleX (x.msg.new with the file): it takes
 * reactions as a text does, by its shared message id */
static bool file_rec(const history_message_t *m)
{
    return (m->flags & HISTORY_FLAG_INFO) && (m->flags & HISTORY_FLAG_INFO_REC) && m->text[0] == 'F' &&
           !(m->flags & (HISTORY_FLAG_DELETED | HISTORY_FLAG_REMOVED));
}

bool sg_msg_can_react(const history_message_t *m)
{
    if (!m || !m->msg_id[0] || !(plain(m) || file_rec(m))) return false;
    return m->direction == HISTORY_DIR_SENT ? own_sent(m) : true;
}

/* ============================================================
 * Text cut for the history and the quote
 * ============================================================ */

/* UTF-8 into dst (cap with the NUL): control characters become spaces, a
 * cut never splits a character */
static void cut_text(char *dst, size_t cap, const char *src, bool keep_nl)
{
    size_t o = 0;
    const unsigned char *s = (const unsigned char *)(src ? src : "");
    while (*s) {
        size_t n = *s >= 0xF0 ? 4 : *s >= 0xE0 ? 3 : *s >= 0xC0 ? 2 : 1;
        if (o + n >= cap) break;
        bool whole = true;
        for (size_t i = 0; i < n; i++)
            if (!s[i]) whole = false;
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
}

/* ============================================================
 * The quoted message, from the history
 * ============================================================ */

typedef struct {
    bool found;
    uint8_t dir;
    int64_t ts;
    char *text;             /* cap bytes, the caller's */
    size_t cap;
} quote_t;

static bool quote_take(history_message_t *m, void *ctx)
{
    quote_t *q = ctx;
    /* only a text message can be quoted (a deleted one has none) */
    if (plain(m)) {
        q->found = true;
        q->dir = m->direction;
        q->ts = m->timestamp;
        cut_text(q->text, q->cap, m->text, true);
    }
    return false;           /* read only: the record stays as it is */
}

static bool quote_read(int slot, const char *id, quote_t *q)
{
    q->found = false;
    if (!id || !id[0] || !q->text || !q->cap) return false;
    q->text[0] = '\0';
    esp_err_t err = smp_history_update_by_id((uint8_t)slot, id, quote_take, q);
    return err == ESP_OK && q->found;
}

/* ============================================================
 * Replies and forwards (the outbox's send and history)
 * ============================================================ */

static bool extra_any(const outbox_extra_t *x)
{
    return x && (x->quote_id[0] || x->forwarded);
}

peer_send_result_t msg_act_send_text(int slot, const char *text, const char *msg_id, const outbox_extra_t *x)
{
    contact_t *c = &contacts_db.contacts[slot];
    /* Phone 27: every text goes as a whole body built here, within
     * SG_CHAT_BODY_MAX, so nothing of it is cut on the way; one that does
     * not fit is refused before the message counter or the ratchet moves */
    if (smp_chat_json_escaped_len(text) > SG_TEXT_MAX) {
        ESP_LOGE(TAG, "a text over the limit was not sent");
        return PEER_SEND_FAILED;
    }
    char id[OUTBOX_ID_MAX];
    if (msg_id && strlen(msg_id) == OUTBOX_ID_MAX - 1) {
        memcpy(id, msg_id, OUTBOX_ID_MAX);
    } else if (!chat_rx_new_msg_id(id)) {
        ESP_LOGE(TAG, "no random bytes: message to contact [%d] not sent", slot);
        return PEER_SEND_FAILED;
    }
    quote_t q = { .cap = QUOTE_SEND_MAX };
    chat_quote_t cq = { 0 };
    bool has_q = false;
    if (extra_any(x) && x->quote_id[0]) {
        q.text = heap_caps_malloc(q.cap, MALLOC_CAP_SPIRAM);
        if (q.text && quote_read(slot, x->quote_id, &q)) {
            cq.msg_id = x->quote_id;
            cq.sent = q.dir == HISTORY_DIR_SENT;
            cq.sent_at = q.ts;
            cq.text = q.text;
            has_q = true;
        } else {
            ESP_LOGW(TAG, "reply to contact [%d]: the quoted message is gone, sent without it", slot);
        }
    }
    bool fwd = extra_any(x) && x->forwarded && !has_q;
    char *body = heap_caps_malloc(BODY_CAP, MALLOC_CAP_SPIRAM);
    int n = body ? smp_chat_text_msg_json(body, BODY_CAP, id, text, has_q ? &cq : NULL, fwd) : -1;
    if (n < 0 && body && has_q) {
        /* the quoted copy shortens to the room the new text leaves (the
         * text alone always fits: SG_TEXT_MAX leaves room for the envelope) */
        int bare = smp_chat_text_msg_json(body, BODY_CAP, id, text, NULL, false);
        size_t qlen = strlen(q.text);
        size_t qcost = smp_chat_json_escaped_len(q.text);
        /* the quote's own envelope: msgRef with the id and time, content */
        size_t env = 160 + smp_chat_json_escaped_len(x->quote_id);
        size_t room = bare > 0 && (size_t)bare + env < SG_CHAT_BODY_MAX ? SG_CHAT_BODY_MAX - (size_t)bare - env : 0;
        if (qcost > room) q.text[smp_chat_fit_escaped(q.text, qlen, room)] = '\0';
        n = smp_chat_text_msg_json(body, BODY_CAP, id, text, &cq, false);
        if (n > 0) ESP_LOGI(TAG, "reply to contact [%d]: the quoted text was shortened to fit", slot);
    }
    peer_send_result_t r = n > 0 ? peer_send_chat_json_as(c, body, (size_t)n, id) : PEER_SEND_FAILED;
    if (n <= 0) ESP_LOGE(TAG, "message to contact [%d] not built", slot);
    else if (extra_any(x))
        ESP_LOGI(TAG, "%s to contact [%d]: %s", has_q ? "reply" : "forward", slot,
                 r == PEER_SEND_OK ? "sent" : r == PEER_SEND_NO_CONNECTION ? "no connection" : "failed");
    if (body) {
        sodium_memzero(body, BODY_CAP);
        heap_caps_free(body);
    }
    if (q.text) {
        sodium_memzero(q.text, q.cap);
        heap_caps_free(q.text);
    }
    return r;
}

void msg_act_history_fields(int slot, const outbox_extra_t *x, history_message_t *m)
{
    if (!extra_any(x) || !m) return;
    if (x->forwarded) m->flags |= HISTORY_FLAG_FORWARDED;
    if (!x->quote_id[0]) return;
    quote_t q = { .text = m->quote_text, .cap = sizeof(m->quote_text) };
    if (quote_read(slot, x->quote_id, &q)) {
        snprintf(m->quote_id, sizeof(m->quote_id), "%s", x->quote_id);
        m->quote_dir = q.dir;
        cut_text(m->quote_text, sizeof(m->quote_text), m->quote_text, false);   /* one line */
    } else {
        sodium_memzero(m->quote_text, sizeof(m->quote_text));
    }
}

/* ============================================================
 * Edits, deletions, reactions: the queue (any task -> App Task)
 * ============================================================ */

enum { ACT_EDIT = 1, ACT_DELETE, ACT_REACT };

typedef struct {
    uint8_t kind;
    bool add;
    char reaction;          /* CHAT_REACT_* */
    int16_t slot;
    uint32_t ui_seq;
    char id[HISTORY_MSG_ID_MAX];
    char *text;             /* an edit: PSRAM copy (Phone 27), freed with the entry */
} act_t;

static void act_free(act_t *a)
{
    if (a->text) {
        sodium_memzero(a->text, strlen(a->text));
        heap_caps_free(a->text);
    }
    sodium_memzero(a, sizeof(*a));
}

static act_t *s_q;          /* ACT_MAX, PSRAM, made by the first request */
static int s_n;
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;

static bool act_queue(const act_t *a)
{
    if (!s_q) {
        act_t *q = heap_caps_calloc(ACT_MAX, sizeof(act_t), MALLOC_CAP_SPIRAM);
        if (!q) return false;
        portENTER_CRITICAL(&s_lock);
        if (!s_q) { s_q = q; q = NULL; }
        portEXIT_CRITICAL(&s_lock);
        if (q) heap_caps_free(q);
    }
    bool ok = false;
    portENTER_CRITICAL(&s_lock);
    if (s_n < ACT_MAX) {
        s_q[s_n++] = *a;
        ok = true;
    }
    portEXIT_CRITICAL(&s_lock);
    if (ok) smp_app_wake();
    return ok;
}

static bool act_args(int slot, const char *msg_id)
{
    return slot >= 0 && slot < SG_MAX_CONTACTS && msg_id && msg_id[0] && strlen(msg_id) < HISTORY_MSG_ID_MAX;
}

static bool act_new(uint8_t kind, int slot, const char *msg_id, uint32_t ui_seq, act_t *a)
{
    if (!act_args(slot, msg_id)) return false;
    memset(a, 0, sizeof(*a));
    a->kind = kind;
    a->slot = (int16_t)slot;
    a->ui_seq = ui_seq;
    memcpy(a->id, msg_id, strlen(msg_id) + 1);
    return true;
}

bool sg_msg_edit(int slot, const char *msg_id, const char *text, uint32_t ui_seq)
{
    act_t a;
    if (!text || !text[0] || smp_chat_json_escaped_len(text) > SG_TEXT_MAX ||
        !act_new(ACT_EDIT, slot, msg_id, ui_seq, &a))
        return false;
    size_t len = strlen(text);
    a.text = heap_caps_malloc(len + 1, MALLOC_CAP_SPIRAM);
    if (!a.text) return false;
    memcpy(a.text, text, len + 1);
    bool ok = act_queue(&a);
    if (!ok) act_free(&a);
    else sodium_memzero(&a, sizeof(a));     /* the queue owns the copy */
    return ok;
}

bool sg_msg_delete_for_all(int slot, const char *msg_id, uint32_t ui_seq)
{
    act_t a;
    return act_new(ACT_DELETE, slot, msg_id, ui_seq, &a) && act_queue(&a);
}

bool sg_msg_react(int slot, const char *msg_id, const char *emoji, bool add, uint32_t ui_seq)
{
    char code = smp_chat_reaction_code(emoji);
    act_t a;
    if (code == CHAT_REACT_OTHER || !act_new(ACT_REACT, slot, msg_id, ui_seq, &a)) return false;
    a.reaction = code;
    a.add = add;
    return act_queue(&a);
}

void msg_act_drop(void)
{
    char *texts[ACT_MAX] = { 0 };
    portENTER_CRITICAL(&s_lock);
    for (int i = 0; s_q && i < s_n; i++) texts[i] = s_q[i].text;
    if (s_q) sodium_memzero(s_q, ACT_MAX * sizeof(act_t));
    s_n = 0;
    portEXIT_CRITICAL(&s_lock);
    for (int i = 0; i < ACT_MAX; i++) {
        if (!texts[i]) continue;
        sodium_memzero(texts[i], strlen(texts[i]));
        heap_caps_free(texts[i]);
    }
}

/* ============================================================
 * The App Task's side
 * ============================================================ */

typedef struct {
    history_message_t *m;
    bool found;
} take_t;

static bool take_copy(history_message_t *m, void *ctx)
{
    take_t *t = ctx;
    memcpy(t->m, m, sizeof(*m));
    t->found = true;
    return false;
}

static bool apply_change(history_message_t *m, void *ctx)
{
    const act_t *a = ctx;
    if (m->direction != HISTORY_DIR_SENT && a->kind != ACT_REACT) return false;
    switch (a->kind) {
    case ACT_EDIT: {
        size_t len = a->text ? strnlen(a->text, sizeof(m->text) - 1) : 0;
        sodium_memzero(m->text, sizeof(m->text));
        memcpy(m->text, a->text, len);
        m->text_len = (uint16_t)len;
        m->flags |= HISTORY_FLAG_EDITED;
        return true;
    }
    case ACT_DELETE:
        sodium_memzero(m->text, sizeof(m->text));
        m->text_len = 0;
        m->reactions[0] = '\0';
        m->own_reactions[0] = '\0';
        sodium_memzero(m->quote_text, sizeof(m->quote_text));
        m->quote_id[0] = '\0';
        m->flags = (uint8_t)((m->flags & HISTORY_FLAG_FORWARDED) | HISTORY_FLAG_DELETED);
        return true;
    case ACT_REACT: {
        char *at = strchr(m->own_reactions, a->reaction);
        size_t n = strlen(m->own_reactions);
        if (a->add) {
            if (at || n + 1 >= sizeof(m->own_reactions)) return false;
            m->own_reactions[n] = a->reaction;
            m->own_reactions[n + 1] = '\0';
        } else {
            if (!at) return false;
            memmove(at, at + 1, strlen(at + 1) + 1);
        }
        return true;
    }
    default:
        return false;
    }
}

static const char *kind_name(uint8_t k)
{
    return k == ACT_EDIT ? "edit" : k == ACT_DELETE ? "deletion for everyone" : "reaction";
}

/* one action: true once the contact's relay took it and it is stored */
static bool act_run(act_t *a, bool offline)
{
    int slot = a->slot;
    if (!contacts_db.contacts || !contacts_db.contacts[slot].active) return false;
    if (offline) {
        ESP_LOGW(TAG, "%s for contact [%d]: offline, not sent", kind_name(a->kind), slot);
        return false;
    }
    history_message_t *m = heap_caps_calloc(1, sizeof(*m), MALLOC_CAP_SPIRAM);
    char *body = heap_caps_malloc(BODY_CAP, MALLOC_CAP_SPIRAM);
    bool ok = false;
    take_t t = { .m = m };
    if (!m || !body) goto out;
    if (smp_history_update_by_id((uint8_t)slot, a->id, take_copy, &t) != ESP_OK || !t.found) {
        ESP_LOGW(TAG, "%s for contact [%d]: the message is not stored", kind_name(a->kind), slot);
        goto out;
    }
    int64_t now = (int64_t)time(NULL);
    if (a->kind == ACT_EDIT && !sg_msg_can_edit(m, now)) {
        ESP_LOGW(TAG, "edit for contact [%d] refused: not an own sent text in its 24 hours", slot);
        goto out;
    }
    if (a->kind == ACT_DELETE && !sg_msg_can_delete_for_all(m, now)) {
        ESP_LOGW(TAG, "deletion for contact [%d] refused: not an own sent message in its 24 hours", slot);
        goto out;
    }
    if (a->kind == ACT_REACT) {
        bool has = strchr(m->own_reactions, a->reaction) != NULL;
        if (!sg_msg_can_react(m)) {
            ESP_LOGW(TAG, "reaction for contact [%d] refused: the message takes none", slot);
            goto out;
        }
        if (has == a->add) {
            ok = true;      /* as asked already */
            goto out;
        }
        if (a->add && strlen(m->own_reactions) >= SG_MSG_REACT_MAX) {
            ESP_LOGW(TAG, "reaction for contact [%d] refused: %d already", slot, SG_MSG_REACT_MAX);
            goto out;
        }
    }
    char id[OUTBOX_ID_MAX];
    if (!chat_rx_new_msg_id(id)) goto out;
    int n = a->kind == ACT_EDIT     ? smp_chat_update_json(body, BODY_CAP, id, a->id, a->text)
          : a->kind == ACT_DELETE   ? smp_chat_delete_json(body, BODY_CAP, id, a->id)
                                    : smp_chat_react_json(body, BODY_CAP, id, a->id, a->reaction, a->add);
    if (n <= 0) goto out;
    peer_send_result_t r = peer_send_chat_json_as(&contacts_db.contacts[slot], body, (size_t)n, id);
    if (r != PEER_SEND_OK) {
        ESP_LOGW(TAG, "%s for contact [%d]: %s", kind_name(a->kind), slot,
                 r == PEER_SEND_NO_CONNECTION ? "no connection, not sent" : "not sent");
        goto out;
    }
    esp_err_t err = smp_history_update_by_id((uint8_t)slot, a->id, apply_change, a);
    ESP_LOGI(TAG, "%s for contact [%d] sent%s", kind_name(a->kind), slot,
             err == ESP_OK ? " and stored" : ", not stored");
    ok = true;
out:
    if (body) {
        sodium_memzero(body, BODY_CAP);
        heap_caps_free(body);
    }
    if (m) {
        sodium_memzero(m, sizeof(*m));
        heap_caps_free(m);
    }
    return ok;
}

void msg_act_process(bool offline)
{
    for (;;) {
        act_t a;
        bool got = false;
        portENTER_CRITICAL(&s_lock);
        if (s_q && s_n > 0) {
            a = s_q[0];
            s_n--;
            memmove(&s_q[0], &s_q[1], (size_t)s_n * sizeof(act_t));
            memset(&s_q[s_n], 0, sizeof(act_t));
            got = true;
        }
        portEXIT_CRITICAL(&s_lock);
        if (!got) return;
        bool ok = act_run(&a, offline);
        int slot = a.slot;
        uint32_t seq = a.ui_seq;
        act_free(&a);
        if (seq) smp_notify_ui_delivery_status(seq, ok ? MSG_STATUS_SENT : MSG_STATUS_FAILED, slot);
        /* the open chat shows what is stored now */
        if (smp_get_active_contact() == slot && !smp_history_show_new(slot)) smp_request_load_history(slot);
    }
}
