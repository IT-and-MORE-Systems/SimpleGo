/**
 * test_sub_batch.c - Phone 19b: batched SUB (protocol/smp_sub_batch.c)
 * against a stand-in relay on a virtual clock.
 *
 * The relay reads the client's blocks as simplexmq does (count, then each
 * transmission with its length; from v16 the service signature byte after
 * a non-empty authorization) and answers every SUB by its corrId, in
 * blocks of several answers, in the order a case asks for: in order,
 * reversed, shuffled, with one ERR AUTH, with a MSG as the answer, with an
 * unrelated MSG in between, with one answer missing, or with the
 * connection cut. Prints one line per case and PASS or FAIL.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "smp_sub_batch.h"

static int s_fail;
#define CHECK(c, ...) do { if (!(c)) { s_fail++; printf("  FAIL %s:%d: ", __FILE__, __LINE__); \
    printf(__VA_ARGS__); printf("\n"); } } while (0)

/* ---- the stand-in relay ---- */

#define MAXQ 300
#define MAXB 64             /* answer blocks (7 per block: 18 for 120) */

enum { ORD_IN = 0, ORD_REV, ORD_SHUF };

typedef struct {
    uint16_t version;
    int order;
    int per_block;          /* answers per answer block */
    int err_at;             /* this SUB (in arrival order) gets ERR AUTH, -1 none */
    int msg_at;             /* this one gets MSG as its answer, -1 none */
    int drop_at;            /* this one gets no answer, -1 none */
    int cut_after_blocks;   /* read error after this many answer blocks, -1 never */
    bool unrelated;         /* an unrelated MSG frame first */

    /* what came in */
    int blocks_in, subs_in, max_in_block;
    uint8_t corr[MAXQ][SMP_CORR_ID_LEN];
    uint8_t ent[MAXQ][24];
    int ent_len[MAXQ];
    bool bad_wire;

    /* answers waiting */
    uint8_t out[MAXB][SMP_BATCH_BLOCK];
    int out_n, out_head, blocks_read;

    uint32_t clock_ms;
    int forwarded, forwarded_msg, forwarded_err;
    int progress_calls, last_done, last_total;
    bool fwd_bad;
} relay_t;

static uint32_t rnd_state = 12345;
static uint32_t rnd(void) { rnd_state = rnd_state * 1103515245u + 12345u; return rnd_state >> 8; }

/* a client block: count, then [len:2][wire transmission] each */
static int relay_write(void *ctx, uint8_t *block)
{
    relay_t *r = ctx;
    int content_len = (block[0] << 8) | block[1];
    if (content_len < 1 || content_len > SMP_BATCH_BLOCK - 2) { r->bad_wire = true; return 0; }
    for (int i = 2 + content_len; i < SMP_BATCH_BLOCK; i++)
        if (block[i] != '#') { r->bad_wire = true; break; }
    smp_batch_iter_t it;
    int count = smp_batch_iter_init(&it, block + 2, content_len);
    if (count < 1) { r->bad_wire = true; return 0; }
    if (count > r->max_in_block) r->max_in_block = count;
    int off, len, got = 0;
    while (smp_batch_iter_next(&it, &off, &len) == 1) {
        const uint8_t *t = block + 2 + off;
        int p = 0;
        int auth = t[p++];
        p += auth;
        if (auth > 0 && r->version >= 16) {
            if (t[p] != '0') r->bad_wire = true;
            p++;
        }
        int cl = t[p++];
        if (cl != SMP_CORR_ID_LEN || r->subs_in >= MAXQ) { r->bad_wire = true; return 0; }
        memcpy(r->corr[r->subs_in], t + p, cl);
        p += cl;
        int el = t[p++];
        memcpy(r->ent[r->subs_in], t + p, el);
        r->ent_len[r->subs_in] = el;
        p += el;
        if (len - p != 3 || memcmp(t + p, "SUB", 3) != 0) r->bad_wire = true;
        r->subs_in++;
        got++;
    }
    if (got != count) r->bad_wire = true;
    r->blocks_in++;
    return 0;
}

/* an answer transmission: empty authorization, corrId, entityId, command */
static int answer(uint8_t *out, size_t cap, const uint8_t *corr, const uint8_t *ent, int el,
                  const char *cmd)
{
    uint8_t body[200];
    int p = 0;
    body[p++] = corr ? SMP_CORR_ID_LEN : 0;
    if (corr) { memcpy(body + p, corr, SMP_CORR_ID_LEN); p += SMP_CORR_ID_LEN; }
    body[p++] = (uint8_t)el;
    memcpy(body + p, ent, el);
    p += el;
    size_t cl = strlen(cmd);
    memcpy(body + p, cmd, cl);
    p += (int)cl;
    return smp_cmd_transmission(out, cap, NULL, 0, body, (size_t)p);
}

/* after all SUBs are in: the answer blocks in the case's order */
static void relay_answer(relay_t *r)
{
    int ord[MAXQ];
    for (int i = 0; i < r->subs_in; i++) ord[i] = i;
    if (r->order == ORD_REV) for (int i = 0; i < r->subs_in; i++) ord[i] = r->subs_in - 1 - i;
    if (r->order == ORD_SHUF) {
        for (int i = r->subs_in - 1; i > 0; i--) {
            int j = (int)(rnd() % (uint32_t)(i + 1));
            int t = ord[i]; ord[i] = ord[j]; ord[j] = t;
        }
    }
    smp_batch_t b;
    r->out_n = 0;
    bool open = false;
    uint8_t t[200];
    if (r->unrelated) {
        smp_batch_begin(&b, r->out[r->out_n], 0);
        uint8_t e[24] = { 9, 9, 9 };
        int tl = answer(t, sizeof(t), NULL, e, 24, "MSG unrelated");
        smp_batch_add(&b, t, (size_t)tl);
        smp_batch_end(&b);
        r->out_n++;
    }
    int in_block = 0;
    for (int k = 0; k < r->subs_in; k++) {
        int i = ord[k];
        if (i == r->drop_at) continue;
        const char *cmd = i == r->err_at ? "ERR AUTH" : i == r->msg_at ? "MSG first" : "OK";
        int tl = answer(t, sizeof(t), r->corr[i], r->ent[i], r->ent_len[i], cmd);
        if (!open || in_block == r->per_block) {
            if (open) { smp_batch_end(&b); r->out_n++; }
            smp_batch_begin(&b, r->out[r->out_n], 0);
            open = true;
            in_block = 0;
        }
        smp_batch_add(&b, t, (size_t)tl);
        in_block++;
    }
    if (open) { smp_batch_end(&b); r->out_n++; }
}

static int relay_read(void *ctx, uint8_t *block, int timeout_ms)
{
    relay_t *r = ctx;
    if (r->out_head == 0 && r->blocks_read == 0 && r->out_n == 0) relay_answer(r);
    if (r->cut_after_blocks >= 0 && r->blocks_read >= r->cut_after_blocks) return -1;
    if (r->out_head < r->out_n) {
        memcpy(block, r->out[r->out_head++], SMP_BATCH_BLOCK);
        r->blocks_read++;
        r->clock_ms += 40;
        return (block[0] << 8) | block[1];
    }
    r->clock_ms += (uint32_t)timeout_ms;
    return -2;
}

static void relay_forward(void *ctx, uint8_t *content, int t_off, int t_len)
{
    relay_t *r = ctx;
    /* the in-place frame the device makes: [len:2][1][tlen:2][t] */
    uint8_t *frame = content + t_off - 5;
    if (t_off < 3) { r->fwd_bad = true; return; }
    int flen = 3 + t_len;
    frame[0] = (uint8_t)(flen >> 8); frame[1] = (uint8_t)flen;
    frame[2] = 1;
    frame[3] = (uint8_t)(t_len >> 8); frame[4] = (uint8_t)t_len;
    smp_trans_view_t v;
    if (smp_trans_view(frame + 5, t_len, &v) != 0) { r->fwd_bad = true; return; }
    r->forwarded++;
    if (v.cmd_len >= 4 && memcmp(v.cmd, "MSG ", 4) == 0) r->forwarded_msg++;
    if (v.cmd_len >= 4 && memcmp(v.cmd, "ERR ", 4) == 0) r->forwarded_err++;
}

static void relay_progress(void *ctx, int done, int total)
{
    relay_t *r = ctx;
    if (done < r->last_done) r->fwd_bad = true;     /* never backwards */
    r->progress_calls++;
    r->last_done = done;
    r->last_total = total;
}

static uint32_t relay_now(void *ctx) { return ((relay_t *)ctx)->clock_ms; }

/* the client's SUB: a 64-byte signature stand-in, corrId, a 24-byte id */
static int client_build(void *ctx, smp_sub_item_t *it, uint8_t *out, size_t cap)
{
    (void)ctx;
    for (int i = 0; i < SMP_CORR_ID_LEN; i++) it->corr[i] = (uint8_t)rnd();
    uint8_t body[1 + 24 + 1 + 24 + 3];
    int p = 0;
    body[p++] = SMP_CORR_ID_LEN;
    memcpy(body + p, it->corr, SMP_CORR_ID_LEN);
    p += SMP_CORR_ID_LEN;
    body[p++] = 24;
    memset(body + p, 0, 24);
    body[p] = (uint8_t)it->idx;
    body[p + 1] = it->kind;
    p += 24;
    memcpy(body + p, "SUB", 3);
    p += 3;
    uint8_t sig[64];
    memset(sig, 0xA5, sizeof(sig));
    return smp_cmd_transmission(out, cap, sig, 64, body, (size_t)p);
}

static uint8_t s_block[SMP_BATCH_BLOCK];

static void relay_init(relay_t *r, uint16_t version)
{
    memset(r, 0, sizeof(*r));
    r->version = version;
    r->per_block = 30;
    r->err_at = r->msg_at = r->drop_at = -1;
    r->cut_after_blocks = -1;
}

static int run(relay_t *r, smp_sub_item_t *items, int n, smp_sub_stats_t *st)
{
    smp_sub_ops_t ops = {
        .ctx = r, .version = r->version, .build = client_build, .write = relay_write,
        .read = relay_read, .forward = relay_forward, .progress = relay_progress,
        .now_ms = relay_now,
    };
    return smp_sub_run(&ops, items, n, s_block, st);
}

static void items_init(smp_sub_item_t *items, int n)
{
    memset(items, 0, sizeof(*items) * (size_t)n);
    for (int i = 0; i < n; i++) {
        items[i].idx = (int16_t)(i / 2);
        items[i].kind = (uint8_t)(i % 2);
        items[i].state = SMP_SUB_WAIT;
    }
}

static int count(const smp_sub_item_t *items, int n, int s)
{
    int k = 0;
    for (int i = 0; i < n; i++) if (items[i].state == s) k++;
    return k;
}

/* ---- cases ---- */

static smp_sub_item_t s_items[MAXQ];
static relay_t s_r;

static void case_sizes(void)
{
    static const int sizes[] = { 1, 10, 50, 120, 256 };
    for (int v = 0; v < 2; v++) {
        uint16_t ver = v ? 16 : 15;
        for (size_t k = 0; k < sizeof(sizes) / sizeof(sizes[0]); k++) {
            int n = sizes[k];
            int f0 = s_fail;
            relay_init(&s_r, ver);
            items_init(s_items, n);
            smp_sub_stats_t st;
            int rc = run(&s_r, s_items, n, &st);
            /* a SUB is 121 bytes on the wire at v16 (120 at v15): 135 fit one block */
            int want_blocks = (n + 134) / 135;
            CHECK(rc == 0, "rc %d", rc);
            CHECK(!s_r.bad_wire, "wire form");
            CHECK(s_r.subs_in == n, "relay got %d of %d", s_r.subs_in, n);
            CHECK(st.blocks_out == want_blocks, "%d blocks, want %d", st.blocks_out, want_blocks);
            CHECK(s_r.blocks_in == want_blocks, "relay blocks %d", s_r.blocks_in);
            CHECK(st.ok == n && count(s_items, n, SMP_SUB_OK) == n, "ok %d", st.ok);
            CHECK(st.missing == 0 && st.refused == 0, "missing %d refused %d", st.missing, st.refused);
            CHECK(s_r.forwarded == 0, "forwarded %d", s_r.forwarded);
            CHECK(s_r.last_done == n && s_r.last_total == n, "progress %d of %d", s_r.last_done, s_r.last_total);
            /* every answer block read once, no quiet wait at the end */
            CHECK(st.frames_in == (n + 29) / 30, "frames in %d", st.frames_in);
            CHECK(s_r.clock_ms < 1000, "took %u ms of virtual time", (unsigned)s_r.clock_ms);
            printf("%s v%u %3d queues: %d block(s) out (at most %d SUBs in one), %d answer block(s) in\n",
                   s_fail == f0 ? "ok  " : "FAIL", ver, n, st.blocks_out, st.max_per_block, st.frames_in);
        }
    }
}

static void case_order(int order, const char *name)
{
    int f0 = s_fail;
    int n = 120;
    relay_init(&s_r, 16);
    s_r.order = order;
    s_r.per_block = 7;
    items_init(s_items, n);
    smp_sub_stats_t st;
    int rc = run(&s_r, s_items, n, &st);
    CHECK(rc == 0 && st.ok == n && st.missing == 0, "rc %d ok %d missing %d", rc, st.ok, st.missing);
    CHECK(s_r.forwarded == 0, "forwarded %d", s_r.forwarded);
    printf("%s answers %s, 7 per block: %d of %d subscribed\n", s_fail == f0 ? "ok  " : "FAIL",
           name, st.ok, n);
}

static void case_err(void)
{
    int f0 = s_fail;
    int n = 50;
    relay_init(&s_r, 16);
    s_r.order = ORD_SHUF;
    s_r.err_at = 17;
    s_r.msg_at = 31;
    s_r.unrelated = true;
    items_init(s_items, n);
    smp_sub_stats_t st;
    int rc = run(&s_r, s_items, n, &st);
    CHECK(rc == 0, "rc %d", rc);
    CHECK(s_items[17].state == SMP_SUB_REFUSED, "ERR queue state %d", s_items[17].state);
    CHECK(s_items[31].state == SMP_SUB_OK, "MSG queue state %d", s_items[31].state);
    CHECK(st.ok == n - 1 && st.refused == 1 && st.missing == 0, "ok %d refused %d", st.ok, st.refused);
    CHECK(s_r.forwarded_err == 1 && s_r.forwarded_msg == 2 && s_r.forwarded == 3,
          "forwarded %d (err %d, msg %d)", s_r.forwarded, s_r.forwarded_err, s_r.forwarded_msg);
    CHECK(!s_r.fwd_bad, "forwarded frame malformed");
    CHECK(s_r.clock_ms < 1000, "a refused queue held the others up: %u ms", (unsigned)s_r.clock_ms);
    printf("%s one ERR AUTH and one MSG answer among 50, an unrelated MSG first: %d ok, 1 refused, "
           "3 frames to the App Task\n", s_fail == f0 ? "ok  " : "FAIL", st.ok);
}

static void case_missing(void)
{
    int f0 = s_fail;
    int n = 120;
    relay_init(&s_r, 16);
    s_r.order = ORD_SHUF;
    s_r.drop_at = 64;
    items_init(s_items, n);
    smp_sub_stats_t st;
    int rc = run(&s_r, s_items, n, &st);
    CHECK(rc == 0, "rc %d", rc);
    CHECK(st.ok == n - 1 && st.missing == 1, "ok %d missing %d", st.ok, st.missing);
    CHECK(s_items[64].state == SMP_SUB_MISSING, "state %d", s_items[64].state);
    /* the others answered at once; the run waited SMP_SUB_QUIET_MS for the last */
    CHECK(s_r.clock_ms >= SMP_SUB_QUIET_MS && s_r.clock_ms < SMP_SUB_QUIET_MS + 1500,
          "waited %u ms", (unsigned)s_r.clock_ms);
    printf("%s one answer of 120 missing: %d subscribed, the missing one after %u ms\n",
           s_fail == f0 ? "ok  " : "FAIL", st.ok, (unsigned)s_r.clock_ms);

    /* the retry: only that queue, alone, with a new corrId */
    f0 = s_fail;
    uint8_t old_corr[SMP_CORR_ID_LEN];
    memcpy(old_corr, s_items[64].corr, sizeof(old_corr));
    smp_sub_item_t again = s_items[64];
    again.state = SMP_SUB_WAIT;
    relay_init(&s_r, 16);
    rc = run(&s_r, &again, 1, &st);
    CHECK(rc == 0 && again.state == SMP_SUB_OK, "retry rc %d state %d", rc, again.state);
    CHECK(s_r.subs_in == 1 && s_r.blocks_in == 1, "retry sent %d SUBs", s_r.subs_in);
    CHECK(memcmp(old_corr, again.corr, sizeof(old_corr)) != 0, "corrId reused");
    printf("%s the missing queue retried alone: subscribed (1 SUB, new corrId)\n",
           s_fail == f0 ? "ok  " : "FAIL");
}

static void case_cut(void)
{
    int f0 = s_fail;
    int n = 120;
    relay_init(&s_r, 16);
    s_r.per_block = 30;
    s_r.cut_after_blocks = 2;
    items_init(s_items, n);
    smp_sub_stats_t st;
    int rc = run(&s_r, s_items, n, &st);
    CHECK(rc == -1 && st.conn_error, "rc %d", rc);
    CHECK(st.ok == 60 && st.missing == 60, "ok %d missing %d", st.ok, st.missing);
    printf("%s connection cut after 2 answer blocks: %d subscribed, %d missing, error returned\n",
           s_fail == f0 ? "ok  " : "FAIL", st.ok, st.missing);
}

static void case_already(void)
{
    int f0 = s_fail;
    int n = 10;
    relay_init(&s_r, 16);
    items_init(s_items, n);
    s_items[3].state = SMP_SUB_OK;          /* a delivered message not yet ACKed */
    smp_sub_stats_t st;
    run(&s_r, s_items, n, &st);
    CHECK(s_r.subs_in == 9 && st.sent == 9 && st.ok == 10, "sent %d ok %d", s_r.subs_in, st.ok);
    printf("%s a queue with an un-ACKed message gets no SUB: 9 sent, 10 subscribed\n",
           s_fail == f0 ? "ok  " : "FAIL");
}

static void case_block_limits(void)
{
    int f0 = s_fail;
    /* 255 transmissions at most (the count is one byte) */
    smp_batch_t b;
    smp_batch_begin(&b, s_block, 16);
    uint8_t t[8] = { 0, 0, 0, 'P', 'I', 'N', 'G' };
    int added = 0, r = 0;
    while ((r = smp_batch_add(&b, t, 7)) == 0) added++;
    CHECK(added == 255 && r == 1, "added %d r %d", added, r);
    smp_batch_end(&b);
    smp_batch_iter_t it;
    CHECK(smp_batch_iter_init(&it, s_block + 2, (s_block[0] << 8) | s_block[1]) == 255, "count");
    int off, len, k = 0;
    while (smp_batch_iter_next(&it, &off, &len) == 1) k++;
    CHECK(k == 255, "iterated %d", k);
    /* a transmission larger than a block never fits */
    static uint8_t big[SMP_BATCH_BLOCK];
    memset(big, 0, sizeof(big));
    smp_batch_begin(&b, s_block, 16);
    CHECK(smp_batch_add(&b, big, sizeof(big) - 4) == -1, "huge accepted");
    /* lengths that run past the content stop the iterator */
    uint8_t bad[] = { 2, 0, 3, 0, 'O', 'K', 0, 50, 1 };
    smp_batch_iter_init(&it, bad, sizeof(bad));
    CHECK(smp_batch_iter_next(&it, &off, &len) == 1 && len == 3, "first");
    CHECK(smp_batch_iter_next(&it, &off, &len) == -1, "past the end not refused");
    smp_trans_view_t v;
    uint8_t cut[] = { 0, 24, 1, 2 };
    CHECK(smp_trans_view(cut, sizeof(cut), &v) == -1, "cut transmission accepted");
    printf("%s block limits: 255 transmissions, oversize refused, lengths past the end stop\n",
           s_fail == f0 ? "ok  " : "FAIL");
}

int main(void)
{
    case_sizes();
    case_order(ORD_IN, "in order");
    case_order(ORD_REV, "reversed");
    case_order(ORD_SHUF, "shuffled");
    case_err();
    case_missing();
    case_cut();
    case_already();
    case_block_limits();
    printf("%s\n", s_fail ? "FAIL" : "PASS");
    return s_fail ? 1 : 0;
}
