/**
 * SimpleGo - smp_timed.c
 * Phone 18s: disappearing messages deleted on the device (smp_timed.h).
 *
 * The record "tmd_idx" (sealed with the open profile, smp_storage):
 *   version (1) | count (u16 BE) | last seen (i64 BE) |
 *   per entry: slot (1) | ttl (u32 BE) | delete_at (i64 BE) |
 *              id length (1) | id (bytes)
 * "last seen" is the latest wall-clock time the list was written at: after
 * a power cut, before the clock is set again, what was due by then goes.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "smp_timed.h"
#include "smp_history.h"
#include "smp_storage.h"
#include "simplego_core.h"
#if CONFIG_SIMPLEGO_FILES
#include "sg_files.h"
#endif
#ifdef ESP_PLATFORM
#include "smp_tasks.h"
#else
bool smp_tasks_stopping(void);      /* the host tests have their own */
#endif

#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "sodium.h"

static const char *TAG = "SMP_TIMED";

#define TIMED_KEY      "tmd_idx"
#define TIMED_VERSION  1
#define TIMED_HDR      11
#define TIMED_ENT_MAX  (1 + 4 + 8 + 1 + HISTORY_MSG_ID_MAX)
/* the last-seen time is written again at most this often (s) */
#define TIMED_SEEN_EVERY  600

typedef struct {
    uint8_t slot;
    int32_t ttl;
    int64_t delete_at;
    char id[HISTORY_MSG_ID_MAX];
} timed_ent_t;

static timed_ent_t *s_ent;      /* PSRAM, TIMED_MAX entries */
static int s_n;
static bool s_loaded;
static int64_t s_seen;          /* last seen wall-clock time */
static int64_t s_seen_saved;

static void put_be(uint8_t *p, uint64_t v, int n)
{
    for (int i = n - 1; i >= 0; i--) {
        p[i] = (uint8_t)(v & 0xFF);
        v >>= 8;
    }
}

static uint64_t get_be(const uint8_t *p, int n)
{
    uint64_t v = 0;
    for (int i = 0; i < n; i++) v = (v << 8) | p[i];
    return v;
}

static bool load(void)
{
    if (s_loaded) return s_ent != NULL;
    if (!s_ent) s_ent = heap_caps_calloc(TIMED_MAX, sizeof(timed_ent_t), MALLOC_CAP_SPIRAM);
    if (!s_ent) return false;
    s_loaded = true;
    s_n = 0;
    size_t cap = TIMED_HDR + (size_t)TIMED_MAX * TIMED_ENT_MAX, len = 0;
    uint8_t *b = heap_caps_malloc(cap, MALLOC_CAP_SPIRAM);
    if (!b) return true;
    if (smp_storage_load_blob(TIMED_KEY, b, cap, &len) == ESP_OK && len >= TIMED_HDR && b[0] == TIMED_VERSION) {
        int count = (int)get_be(b + 1, 2);
        s_seen = s_seen_saved = (int64_t)get_be(b + 3, 8);
        size_t p = TIMED_HDR;
        for (int i = 0; i < count && s_n < TIMED_MAX; i++) {
            if (p + 14 > len) break;
            timed_ent_t *e = &s_ent[s_n];
            e->slot = b[p];
            e->ttl = (int32_t)get_be(b + p + 1, 4);
            e->delete_at = (int64_t)get_be(b + p + 5, 8);
            uint8_t il = b[p + 13];
            p += 14;
            if (il == 0 || il >= HISTORY_MSG_ID_MAX || p + il > len) break;
            memcpy(e->id, b + p, il);
            e->id[il] = '\0';
            p += il;
            s_n++;
        }
        ESP_LOGI(TAG, "%d message(s) with a timer", s_n);
    }
    sodium_memzero(b, cap);
    heap_caps_free(b);
    return true;
}

static void save(void)
{
    if (!s_ent) return;
    if (s_n == 0) {
        smp_storage_delete(TIMED_KEY);
        s_seen_saved = s_seen;
        return;
    }
    size_t cap = TIMED_HDR + (size_t)s_n * TIMED_ENT_MAX;
    uint8_t *b = heap_caps_malloc(cap, MALLOC_CAP_SPIRAM);
    if (!b) return;
    b[0] = TIMED_VERSION;
    put_be(b + 1, (uint64_t)s_n, 2);
    put_be(b + 3, (uint64_t)s_seen, 8);
    size_t p = TIMED_HDR;
    for (int i = 0; i < s_n; i++) {
        const timed_ent_t *e = &s_ent[i];
        size_t il = strnlen(e->id, HISTORY_MSG_ID_MAX - 1);
        b[p] = e->slot;
        put_be(b + p + 1, (uint32_t)e->ttl, 4);
        put_be(b + p + 5, (uint64_t)e->delete_at, 8);
        b[p + 13] = (uint8_t)il;
        memcpy(b + p + 14, e->id, il);
        p += 14 + il;
    }
    if (smp_storage_save_blob(TIMED_KEY, b, p) != ESP_OK) ESP_LOGW(TAG, "the list was not stored");
    else s_seen_saved = s_seen;
    sodium_memzero(b, cap);
    heap_caps_free(b);
}

static int find(int slot, const char *id)
{
    for (int i = 0; i < s_n; i++) {
        if (s_ent[i].slot == (uint8_t)slot && strcmp(s_ent[i].id, id) == 0) return i;
    }
    return -1;
}

static void drop(int i)
{
    s_n--;
    memmove(&s_ent[i], &s_ent[i + 1], (size_t)(s_n - i) * sizeof(timed_ent_t));
    memset(&s_ent[s_n], 0, sizeof(timed_ent_t));
}

static void seen(int64_t now)
{
    if (now > s_seen) s_seen = now;
}

bool timed_note(int slot, const char *msg_id, int32_t ttl, int64_t delete_at)
{
    if (slot < 0 || slot >= HISTORY_MAX_SLOTS || !msg_id || !msg_id[0] || ttl <= 0 ||
        strlen(msg_id) >= HISTORY_MSG_ID_MAX || !load())
        return false;
    int i = find(slot, msg_id);
    if (i < 0) {
        if (s_n >= TIMED_MAX) {
            ESP_LOGW(TAG, "the list is full (%d): a message of contact [%d] keeps its timer in the history only",
                     TIMED_MAX, slot);
            return false;
        }
        i = s_n++;
    }
    timed_ent_t *e = &s_ent[i];
    e->slot = (uint8_t)slot;
    e->ttl = ttl;
    e->delete_at = delete_at;
    snprintf(e->id, sizeof(e->id), "%s", msg_id);
    save();
    ESP_LOGI(TAG, "a message of contact [%d] with a timer of %ld s (%s)", slot, (long)ttl,
             delete_at ? "started" : "starts when read");
    return true;
}

typedef struct {
    int64_t at;
} start_ctx_t;

static bool apply_start(history_message_t *m, void *ctx)
{
    const start_ctx_t *s = ctx;
    if (m->ttl <= 0 || m->delete_at != 0 || (m->flags & HISTORY_FLAG_REMOVED)) return false;
    m->delete_at = s->at;
    return true;
}

void timed_read(int slot, int64_t now)
{
    if (now <= 0 || !load()) return;
    seen(now);
    bool changed = false;
    for (int i = 0; i < s_n; i++) {
        timed_ent_t *e = &s_ent[i];
        if (e->slot != (uint8_t)slot || e->delete_at != 0) continue;
        e->delete_at = now + e->ttl;
        start_ctx_t sc = { e->delete_at };
        smp_history_update_by_id(e->slot, e->id, apply_start, &sc);
        changed = true;
        ESP_LOGI(TAG, "contact [%d]: a timer of %ld s started (read)", slot, (long)e->ttl);
    }
    if (changed) save();
}

static bool apply_gone(history_message_t *m, void *ctx)
{
    (void)ctx;
    if (m->flags & HISTORY_FLAG_REMOVED) return false;
    sodium_memzero(m->text, sizeof(m->text));
    m->text_len = 0;
    sodium_memzero(m->reactions, sizeof(m->reactions));
    m->flags = (uint8_t)(m->flags | HISTORY_FLAG_REMOVED);
    return true;
}

int timed_run(int64_t now, timed_gone_fn gone)
{
    if (!load() || s_n == 0) {
        if (now > 0) seen(now);
        return 0;
    }
    int64_t until = now > 0 ? now : s_seen;
    if (now > 0) seen(now);
    int k = 0;
    for (int i = 0; i < s_n;) {
        timed_ent_t *e = &s_ent[i];
        if (e->delete_at == 0 || e->delete_at > until) {
            i++;
            continue;
        }
        /* Phone 34: a lock on its way; the entry stays, the message goes
         * after the next unlock */
        if (smp_tasks_stopping()) break;
        int slot = e->slot;
        char id[HISTORY_MSG_ID_MAX];
        memcpy(id, e->id, sizeof(id));
        esp_err_t err = smp_history_update_by_id((uint8_t)slot, id, apply_gone, NULL);
#if CONFIG_SIMPLEGO_FILES
        if (sg_files_ready() && sg_files_chat_expire(slot, id) == SG_FILES_ERR_CANCELLED) {
            sodium_memzero(id, sizeof(id));
            break;
        }
#endif
        ESP_LOGI(TAG, "contact [%d]: a disappearing message went (%lld s after its time)%s", slot,
                 (long long)(until - e->delete_at), err == ESP_OK || err == ESP_ERR_NOT_FOUND ? "" : ", history busy");
        if (err != ESP_OK && err != ESP_ERR_NOT_FOUND) {
            /* the card was busy: again on the next turn */
            i++;
            sodium_memzero(id, sizeof(id));
            continue;
        }
        drop(i);
        k++;
        if (gone) gone(slot, id);
        sodium_memzero(id, sizeof(id));
    }
    if (k || (now > 0 && now - s_seen_saved >= TIMED_SEEN_EVERY)) save();
    return k;
}

int64_t timed_next(void)
{
    if (!load()) return 0;
    int64_t t = 0;
    for (int i = 0; i < s_n; i++) {
        int64_t d = s_ent[i].delete_at;
        if (d && (!t || d < t)) t = d;
    }
    return t;
}

void timed_slot_gone(int slot)
{
    if (!load()) return;
    bool changed = false;
    for (int i = 0; i < s_n;) {
        if (s_ent[i].slot == (uint8_t)slot) {
            drop(i);
            changed = true;
        } else {
            i++;
        }
    }
    if (changed) save();
}

#ifdef SMP_TIMED_TEST_HOOKS
/* host tests: the RAM state goes, as with a restart or the P4's lock */
void timed_test_reset(void)
{
    free(s_ent);
    s_ent = NULL;
    s_n = 0;
    s_loaded = false;
    s_seen = s_seen_saved = 0;
}
#endif

int timed_count(int *started)
{
    int st = 0;
    if (load()) {
        for (int i = 0; i < s_n; i++) st += s_ent[i].delete_at != 0;
    }
    if (started) *started = st;
    return s_ent ? s_n : 0;
}
