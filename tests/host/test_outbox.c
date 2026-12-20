/* Host test (Phone 18t): messages that wait for their contact's relay
 * (components/simplego_core/state/smp_outbox.c).
 *
 * The outbox runs as on the device: outbox_submit() for every typed
 * message, outbox_flush() once per App Task turn, outbox_connected() after
 * "Relay connected". Around it: the profile's records as an in-memory store
 * (smp_storage_*), a peer that receives what is sent and refuses to
 * connect while the transport is down, a virtual clock.
 *
 * Checks: a message sent while the transport refuses to connect is
 * PENDING, it is sent once the connection is back, the peer receives it
 * once, and 5 messages keep their order; a restart (the RAM state gone,
 * the store kept) while messages wait sends them after the reconnect; the
 * 33rd waiting message is refused at once and visibly, the first 32 arrive;
 * a message that fails after it was encrypted is not kept; a deleted
 * contact's messages go; nothing waits in RAM only.
 *
 * Build: see build.sh. Prints one line per case and PASS or FAIL. */
#include "smp_outbox.h"
#include "smp_storage.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail;

static void check(bool ok, const char *name) {
    printf("%-62s %s\n", name, ok ? "ok" : "FAILED");
    if (!ok) g_fail++;
}

/* ---- the profile's records, in memory ---- */

#define KV_MAX 512
static struct { char key[16]; uint8_t *v; size_t n; } kv[KV_MAX];
static int kv_writes;
static bool kv_fail_writes;

static int kv_find(const char *k) {
    for (int i = 0; i < KV_MAX; i++) if (kv[i].v && strcmp(kv[i].key, k) == 0) return i;
    return -1;
}

bool smp_storage_exists(const char *key) { return kv_find(key) >= 0; }

esp_err_t smp_storage_load_blob(const char *key, void *buf, size_t buf_len, size_t *out_len) {
    int i = kv_find(key);
    if (i < 0) return ESP_ERR_NOT_FOUND;
    if (kv[i].n > buf_len) return ESP_FAIL;
    memcpy(buf, kv[i].v, kv[i].n);
    if (out_len) *out_len = kv[i].n;
    return ESP_OK;
}

esp_err_t smp_storage_save_blob_sync(const char *key, const void *data, size_t len) {
    if (kv_fail_writes || len > SMP_STORAGE_MAX_BLOB_SIZE) return ESP_FAIL;
    int i = kv_find(key);
    if (i < 0) for (i = 0; i < KV_MAX && kv[i].v; i++) {}
    if (i >= KV_MAX) return ESP_FAIL;
    free(kv[i].v);
    kv[i].v = malloc(len);
    memcpy(kv[i].v, data, len);
    kv[i].n = len;
    snprintf(kv[i].key, sizeof(kv[i].key), "%s", key);
    kv_writes++;
    return ESP_OK;
}

esp_err_t smp_storage_delete(const char *key) {
    int i = kv_find(key);
    if (i < 0) return ESP_ERR_NOT_FOUND;
    free(kv[i].v);
    kv[i].v = NULL;
    return ESP_OK;
}

static int kv_count(void) {
    int n = 0;
    for (int i = 0; i < KV_MAX; i++) if (kv[i].v) n++;
    return n;
}

/* ---- the device around it ---- */

static int64_t g_now;               /* ms */
static bool g_link_up = true;       /* the contact's relay reachable */
static bool g_offline;              /* no main relay connection */
static bool g_fail_after_encrypt;   /* the next send fails after encryption */
static int g_active[SG_MAX_CONTACTS];

#define LOG_MAX 256
static struct { int slot; char text[64]; char id[OUTBOX_ID_MAX]; outbox_extra_t x; size_t len; uint32_t sum; } g_peer[LOG_MAX];

/* Phone 27: a long text is compared by its length and an FNV-1a sum */
static uint32_t fnv(const char *s) {
    uint32_t h = 2166136261u;
    for (; *s; s++) h = (h ^ (uint8_t)*s) * 16777619u;
    return h;
}
static int g_peer_n, g_tries;
static int g_sent_ev, g_pending_ev, g_failed_ev, g_full_ev, g_sent_waited;
static uint32_t g_last_sent_seq;
static int g_id_counter;

static outbox_extra_t g_pending_x, g_sent_x;

static outbox_send_t t_send(int slot, const char *text, const char *msg_id, const outbox_extra_t *x) {
    g_tries++;
    if (!g_link_up) return OUTBOX_SEND_NO_CONNECTION;
    if (g_fail_after_encrypt) { g_fail_after_encrypt = false; return OUTBOX_SEND_FAILED; }
    if (g_peer_n < LOG_MAX) {
        g_peer[g_peer_n].slot = slot;
        snprintf(g_peer[g_peer_n].text, sizeof(g_peer[0].text), "%s", text);
        snprintf(g_peer[g_peer_n].id, sizeof(g_peer[0].id), "%s", msg_id ? msg_id : "");
        g_peer[g_peer_n].x = *x;
        g_peer[g_peer_n].len = strlen(text);
        g_peer[g_peer_n].sum = fnv(text);
        g_peer_n++;
    }
    return OUTBOX_SEND_OK;
}
static void t_sent(int slot, uint32_t seq, const char *text, const char *waited_id, const outbox_extra_t *x) {
    (void)slot; (void)text;
    g_sent_x = *x;
    g_sent_ev++;
    g_last_sent_seq = seq;
    if (waited_id) g_sent_waited++;
}
static void t_pending(int slot, uint32_t seq, const char *text, const char *msg_id, int64_t ts,
                      const outbox_extra_t *x) {
    (void)slot; (void)seq; (void)text; (void)msg_id; (void)ts;
    g_pending_x = *x;
    g_pending_ev++;
}
static void t_failed(int slot, uint32_t seq, const char *text, const char *waited_id, bool full,
                     const outbox_extra_t *x) {
    (void)slot; (void)seq; (void)text; (void)waited_id; (void)x;
    g_failed_ev++;
    if (full) g_full_ev++;
}
static bool t_new_id(char out[OUTBOX_ID_MAX]) {
    snprintf(out, OUTBOX_ID_MAX, "id%014d", ++g_id_counter);
    return true;
}
static int64_t t_now(void) { return g_now; }
static int64_t t_unix(void) { return 1765000000 + g_now / 1000; }
static bool t_active(int slot) { return slot >= 0 && slot < SG_MAX_CONTACTS && g_active[slot]; }

static const outbox_ops_t OPS = {
    .send = t_send, .sent = t_sent, .pending = t_pending, .failed = t_failed,
    .new_msg_id = t_new_id, .now_ms = t_now, .unix_time = t_unix, .contact_active = t_active,
};

/* App Task turns (1 s each) */
static void turns(int n) {
    for (int i = 0; i < n; i++) {
        g_now += 1000;
        outbox_flush(g_offline);
    }
}

static void type(int slot, uint32_t seq, const char *text) {
    outbox_submit(slot, seq, text, g_offline);
}

static void reset_counts(void) {
    g_peer_n = g_tries = 0;
    g_sent_ev = g_pending_ev = g_failed_ev = g_full_ev = g_sent_waited = 0;
}

static int peer_count(int slot, const char *text) {
    int n = 0;
    for (int i = 0; i < g_peer_n; i++) if (g_peer[i].slot == slot && strcmp(g_peer[i].text, text) == 0) n++;
    return n;
}

int main(void) {
    outbox_set_ops(&OPS);
    outbox_load();
    g_active[3] = g_active[7] = 1;
    char t[32];

    /* 0. sent at once while the relay is there: nothing stored */
    reset_counts();
    int w0 = kv_writes;
    type(3, 1, "hello");
    check(g_peer_n == 1 && g_sent_ev == 1 && outbox_count(3) == 0 && kv_writes == w0,
          "relay reachable: sent at once, nothing stored");

    /* 1. the transport refuses to connect: PENDING, then sent once, in order */
    reset_counts();
    g_link_up = false;
    for (int i = 1; i <= 5; i++) {
        snprintf(t, sizeof(t), "m%d", i);
        type(3, 10 + (uint32_t)i, t);
    }
    check(outbox_count(3) == 5 && g_pending_ev == 5 && g_failed_ev == 0 && g_peer_n == 0,
          "no connection: 5 messages PENDING, none failed");
    check(g_tries == 1, "no connection: only the first was tried, the rest queued behind");
    turns(120);                              /* still down: retries with a pause */
    int tries_down = g_tries;
    check(outbox_count(3) == 5 && tries_down >= 3 && tries_down <= 8,
          "still down for 2 min: kept, retried with a pause (5..60 s)");
    g_link_up = true;
    outbox_connected();                      /* "Relay connected" */
    turns(6);
    bool order = g_peer_n == 5;
    for (int i = 0; order && i < 5; i++) {
        snprintf(t, sizeof(t), "m%d", i + 1);
        order = strcmp(g_peer[i].text, t) == 0 && peer_count(3, t) == 1 && g_peer[i].id[0];
    }
    check(order && outbox_count(3) == 0 && g_sent_waited == 5,
          "connection back: all 5 sent once, oldest first, with their ids");
    check(g_last_sent_seq == 15, "the UI's numbers are kept in the same run");

    /* 2. a new message while older ones wait goes behind them */
    reset_counts();
    g_link_up = false;
    type(3, 20, "a");
    g_link_up = true;                        /* back before the next try */
    type(3, 21, "b");                        /* must not overtake "a" */
    check(g_peer_n == 0 && outbox_count(3) == 2, "a message behind a waiting one waits too");
    outbox_connected();
    turns(3);
    check(g_peer_n == 2 && strcmp(g_peer[0].text, "a") == 0 && strcmp(g_peer[1].text, "b") == 0,
          "and is sent after it");

    /* 3. offline (no main relay): stored without a try */
    reset_counts();
    g_offline = true;
    type(3, 30, "x1");
    type(7, 31, "y1");
    turns(30);
    check(g_tries == 0 && outbox_count(3) == 1 && outbox_count(7) == 1,
          "offline: stored without a try, no flush");

    /* 4. a restart while messages wait: the RAM state goes, the store stays */
    outbox_reset();
    check(outbox_count(3) == 0, "restart: nothing in RAM");
    outbox_set_ops(&OPS);
    outbox_load();
    check(outbox_count(3) == 1 && outbox_count(7) == 1, "restart: both waiting messages found again");
    g_offline = false;
    g_link_up = true;
    outbox_connected();
    turns(4);
    check(peer_count(3, "x1") == 1 && peer_count(7, "y1") == 1 && outbox_count(3) == 0 &&
          outbox_count(7) == 0, "restart: sent after the reconnect, once each");
    check(g_last_sent_seq == 0, "restart: the old UI numbers are not reused");

    /* 5. 33 messages while the Wi-Fi is off: the 33rd is refused at once */
    reset_counts();
    g_offline = true;
    for (int i = 1; i <= 33; i++) {
        snprintf(t, sizeof(t), "n%02d", i);
        type(3, 100 + (uint32_t)i, t);
    }
    check(outbox_count(3) == 32 && g_pending_ev == 32 && g_failed_ev == 1 && g_full_ev == 1,
          "33 while offline: 32 wait, the 33rd is refused at once (visible)");
    g_offline = false;
    outbox_connected();
    turns(40);
    bool all = g_peer_n == 32;
    for (int i = 0; all && i < 32; i++) {
        snprintf(t, sizeof(t), "n%02d", i + 1);
        all = strcmp(g_peer[i].text, t) == 0;
    }
    check(all && peer_count(3, "n33") == 0 && outbox_count(3) == 0,
          "back online: the 32 arrive once, in order; the 33rd never");

    /* 6. failed after encryption: not kept (today's handling) */
    reset_counts();
    g_fail_after_encrypt = true;
    type(3, 200, "enc");
    check(g_failed_ev == 1 && outbox_count(3) == 0, "failed after encryption: failed, not kept");
    g_link_up = false;
    type(3, 201, "p1");
    g_link_up = true;
    g_fail_after_encrypt = true;
    outbox_connected();
    turns(2);
    check(g_failed_ev == 2 && outbox_count(3) == 0, "a waiting one that fails after encryption: failed, dropped");

    /* 7. the store refuses the write: refused at once, never silently */
    reset_counts();
    g_link_up = false;
    kv_fail_writes = true;
    type(3, 300, "nostore");
    kv_fail_writes = false;
    check(g_failed_ev == 1 && g_pending_ev == 0 && outbox_count(3) == 0,
          "not stored: refused at once, not shown as pending");

    /* 8. a contact deleted while its messages wait */
    reset_counts();
    g_link_up = false;
    type(7, 400, "gone1");
    type(7, 401, "gone2");
    outbox_delete(7);
    g_link_up = true;
    outbox_connected();
    turns(3);
    check(outbox_count(7) == 0 && g_peer_n == 0, "contact deleted: its waiting messages go");
    g_link_up = false;
    type(7, 402, "late");
    g_active[7] = 0;                         /* deleted without outbox_delete */
    g_link_up = true;
    outbox_connected();
    turns(3);
    check(outbox_count(7) == 0 && g_peer_n == 0, "a contact no longer active: dropped, not sent");

    /* 9. Phone 23b: a reply and a forwarded message wait with what they
     * carry, also over a restart; a plain one next to them stays plain */
    reset_counts();
    g_active[7] = 1;
    g_offline = true;
    outbox_extra_t rx = { .quote_id = "RFNuN2tKVi81U2pSVE1jZw==" }, fx = { .forwarded = true };
    outbox_submit_ex(3, 500, "a reply", &rx, g_offline);
    check(g_pending_ev == 1 && strcmp(g_pending_x.quote_id, rx.quote_id) == 0 && !g_pending_x.forwarded,
          "reply offline: pending with its quoted id");
    outbox_submit_ex(3, 501, "fwd", &fx, g_offline);
    check(g_pending_ev == 2 && g_pending_x.forwarded && !g_pending_x.quote_id[0],
          "forward offline: pending with its mark");
    type(3, 502, "plain");
    check(g_pending_ev == 3 && !g_pending_x.forwarded && !g_pending_x.quote_id[0], "plain one: nothing extra");
    outbox_reset();
    outbox_set_ops(&OPS);
    outbox_load();
    g_offline = false;
    g_link_up = true;
    outbox_connected();
    turns(4);
    check(g_peer_n == 3 && strcmp(g_peer[0].text, "a reply") == 0 &&
          strcmp(g_peer[0].x.quote_id, rx.quote_id) == 0 && !g_peer[0].x.forwarded &&
          strcmp(g_peer[1].text, "fwd") == 0 && g_peer[1].x.forwarded && !g_peer[1].x.quote_id[0] &&
          strcmp(g_peer[2].text, "plain") == 0 && !g_peer[2].x.forwarded && !g_peer[2].x.quote_id[0],
          "after a restart: reply, forward, plain sent in order with what they carry");
    check(!g_sent_x.forwarded && !g_sent_x.quote_id[0] && g_sent_waited == 3, "sent events carry it too");
    reset_counts();
    outbox_submit_ex(7, 503, "now", &fx, false);
    check(g_peer_n == 1 && g_peer[0].x.forwarded && g_sent_x.forwarded && outbox_count(7) == 0,
          "a forward sent at once: marked, nothing stored");

    /* 9. Phone 27: a long text waits whole; the waiting text of all
     * contacts is capped at OUTBOX_BYTES_MAX, past it refused visibly */
    reset_counts();
    g_offline = true;
    char *lt = malloc(SG_TEXT_MAX + 1);
    for (int i = 0; i < SG_TEXT_MAX; i++) lt[i] = (char)('A' + i % 26);
    lt[SG_TEXT_MAX] = '\0';
    type(3, 600, lt);
    check(outbox_count(3) == 1 && g_pending_ev == 1 && outbox_bytes() == SG_TEXT_MAX,
          "a text of SG_TEXT_MAX bytes waits whole");
    outbox_reset();
    outbox_set_ops(&OPS);
    outbox_load();
    check(outbox_bytes() == SG_TEXT_MAX, "restart: the waiting bytes are counted again");
    for (int k = 2; k <= 6; k++) type(3, 600 + (uint32_t)k, lt);
    check(outbox_count(3) == 5 && g_failed_ev == 1 && g_full_ev == 1 && outbox_bytes() == 5u * SG_TEXT_MAX,
          "the 6th long text would pass 64 KB of waiting text: refused at once, visibly");
    type(7, 610, "short");
    check(outbox_count(7) == 1 && outbox_bytes() == 5u * SG_TEXT_MAX + 5, "a short one still fits beside them");
    g_offline = false;
    g_link_up = true;
    outbox_connected();
    reset_counts();
    turns(10);
    int whole = 0;
    for (int i = 0; i < g_peer_n; i++)
        if (g_peer[i].slot == 3 && g_peer[i].len == SG_TEXT_MAX && g_peer[i].sum == fnv(lt)) whole++;
    check(whole == 5 && peer_count(7, "short") == 1 && outbox_bytes() == 0,
          "back online: the 5 long texts arrive whole (length and sum), the count is 0");
    {
        /* longer than a record holds: refused, never cut */
        char *over = malloc(OUTBOX_TEXT_MAX + 1);
        memset(over, 'o', OUTBOX_TEXT_MAX);
        over[OUTBOX_TEXT_MAX] = '\0';
        reset_counts();
        g_offline = true;
        type(3, 620, over);
        check(outbox_count(3) == 0 && g_failed_ev == 1 && g_pending_ev == 0 && outbox_bytes() == 0,
              "a text longer than a record: refused, nothing stored, nothing cut");
        g_offline = false;
        free(over);
    }
    free(lt);

    check(kv_count() == 0, "nothing left in the store once all went out");

    printf("%s (%d failed)\n", g_fail ? "FAIL" : "PASS", g_fail);
    return g_fail ? 1 : 0;
}
