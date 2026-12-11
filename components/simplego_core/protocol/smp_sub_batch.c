/**
 * SimpleGo - smp_sub_batch.c
 * Phone 19b: batched transmissions and SUB of many queues at once
 * (smp_sub_batch.h).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "smp_sub_batch.h"
#include <string.h>

/* ---- building a block ---- */

void smp_batch_begin(smp_batch_t *b, uint8_t *block, uint16_t version)
{
    b->block = block;
    b->used = 1;            /* the count byte */
    b->count = 0;
    b->version = version;
}

int smp_batch_add(smp_batch_t *b, const uint8_t *trans, size_t trans_len)
{
    if (!b || !b->block || !trans || trans_len == 0) return -1;
    if (b->count >= SMP_BATCH_MAX_TX) return 1;
    /* [length:2][wire transmission] after what is there */
    int at = 2 + b->used;
    int cap = SMP_BATCH_BLOCK - at - 2;
    if (cap > 0) {
        int wl = smp_cmd_wire_transmission(b->block + at + 2, (size_t)cap,
                                           trans, trans_len, b->version);
        if (wl > 0 && wl <= 0xFFFF) {
            b->block[at] = (uint8_t)(wl >> 8);
            b->block[at + 1] = (uint8_t)wl;
            b->used += 2 + wl;
            b->count++;
            return 0;
        }
    }
    /* does not fit after the others: it fits an empty block, or never */
    if (b->count > 0 && trans_len + 1 + 2 + 1 <= (size_t)SMP_BATCH_BLOCK - 2) return 1;
    return -1;
}

int smp_batch_end(smp_batch_t *b)
{
    b->block[0] = (uint8_t)(b->used >> 8);
    b->block[1] = (uint8_t)b->used;
    b->block[2] = (uint8_t)b->count;
    memset(b->block + 2 + b->used, '#', (size_t)(SMP_BATCH_BLOCK - 2 - b->used));
    return b->count;
}

/* ---- reading a block ---- */

int smp_batch_iter_init(smp_batch_iter_t *it, const uint8_t *content, int content_len)
{
    if (!it || !content || content_len < 1) return -1;
    it->c = content;
    it->len = content_len;
    it->left = content[0];
    it->off = 1;
    return it->left;
}

int smp_batch_iter_next(smp_batch_iter_t *it, int *t_off, int *t_len)
{
    if (it->left <= 0) return 0;
    if (it->off + 2 > it->len) return -1;
    int l = (it->c[it->off] << 8) | it->c[it->off + 1];
    if (l > it->len - it->off - 2) return -1;
    *t_off = it->off + 2;
    *t_len = l;
    it->off += 2 + l;
    it->left--;
    return 1;
}

int smp_trans_view(const uint8_t *t, int t_len, smp_trans_view_t *v)
{
    if (!t || !v) return -1;
    int p = 0;
    const uint8_t *f[3];
    int fl[3];
    for (int i = 0; i < 3; i++) {           /* authorization, corrId, entityId */
        if (p >= t_len) return -1;
        int l = t[p++];
        if (l > t_len - p) return -1;
        f[i] = t + p;
        fl[i] = l;
        p += l;
    }
    v->corr = f[1];
    v->corr_len = fl[1];
    v->ent = f[2];
    v->ent_len = fl[2];
    v->cmd = t + p;
    v->cmd_len = t_len - p;
    return 0;
}

/* ---- SUB of many queues ---- */

static int count_state(const smp_sub_item_t *items, int n, int s)
{
    int k = 0;
    for (int i = 0; i < n; i++) if (items[i].state == s) k++;
    return k;
}

static void mark_sent_missing(smp_sub_item_t *items, int n)
{
    for (int i = 0; i < n; i++)
        if (items[i].state == SMP_SUB_SENT) items[i].state = SMP_SUB_MISSING;
}

static int send_all(const smp_sub_ops_t *ops, smp_sub_item_t *items, int n,
                    uint8_t *block, smp_sub_stats_t *st)
{
    smp_batch_t b;
    smp_batch_begin(&b, block, ops->version);
    uint8_t t[320];
    for (int i = 0; i < n; i++) {
        if (items[i].state != SMP_SUB_WAIT) continue;
        int tl = ops->build(ops->ctx, &items[i], t, sizeof(t));
        if (tl <= 0) {
            items[i].state = SMP_SUB_MISSING;
            continue;
        }
        int r = smp_batch_add(&b, t, (size_t)tl);
        if (r == 1) {
            int c = smp_batch_end(&b);
            if (ops->write(ops->ctx, block) != 0) return -1;
            st->blocks_out++;
            if (c > st->max_per_block) st->max_per_block = c;
            smp_batch_begin(&b, block, ops->version);
            r = smp_batch_add(&b, t, (size_t)tl);
        }
        if (r != 0) {
            items[i].state = SMP_SUB_MISSING;
            continue;
        }
        items[i].state = SMP_SUB_SENT;
        st->sent++;
    }
    if (b.count > 0) {
        int c = smp_batch_end(&b);
        if (ops->write(ops->ctx, block) != 0) return -1;
        st->blocks_out++;
        if (c > st->max_per_block) st->max_per_block = c;
    }
    return 0;
}

static smp_sub_item_t *find_sent(smp_sub_item_t *items, int n, const smp_trans_view_t *v)
{
    if (v->corr_len != SMP_CORR_ID_LEN) return NULL;
    for (int i = 0; i < n; i++) {
        if (items[i].state == SMP_SUB_SENT &&
            memcmp(items[i].corr, v->corr, SMP_CORR_ID_LEN) == 0) return &items[i];
    }
    return NULL;
}

/* one received block: the answers it holds, the rest forwarded */
static void take_block(const smp_sub_ops_t *ops, smp_sub_item_t *items, int n,
                       uint8_t *block, int content_len)
{
    uint8_t *content = block + 2;
    smp_batch_iter_t it;
    if (smp_batch_iter_init(&it, content, content_len) < 0) return;
    int off, len;
    while (smp_batch_iter_next(&it, &off, &len) == 1) {
        smp_trans_view_t v;
        smp_sub_item_t *m = NULL;
        if (smp_trans_view(content + off, len, &v) == 0) m = find_sent(items, n, &v);
        if (!m) {
            ops->forward(ops->ctx, content, off, len);
            continue;
        }
        if (smp_cmd_is_ok(v.cmd, v.cmd_len)) {
            m->state = SMP_SUB_OK;
        } else if (smp_cmd_resp_kind(v.cmd, v.cmd_len) == SMP_RESP_MSG) {
            /* the queue's first message is the answer: subscribed */
            m->state = SMP_SUB_OK;
            ops->forward(ops->ctx, content, off, len);
        } else {
            m->state = SMP_SUB_REFUSED;
            ops->forward(ops->ctx, content, off, len);
        }
    }
}

int smp_sub_run(const smp_sub_ops_t *ops, smp_sub_item_t *items, int n,
                uint8_t *block, smp_sub_stats_t *st)
{
    memset(st, 0, sizeof(*st));
    st->total = n;
    int rc = 0;
    if (send_all(ops, items, n, block, st) != 0) {
        st->conn_error = true;
        mark_sent_missing(items, n);
        rc = -1;
    }

    int done = count_state(items, n, SMP_SUB_OK) + count_state(items, n, SMP_SUB_REFUSED);
    if (ops->progress) ops->progress(ops->ctx, done, n);

    uint32_t start = ops->now_ms(ops->ctx);
    uint32_t last = start;
    while (rc == 0 && count_state(items, n, SMP_SUB_SENT) > 0) {
        uint32_t now = ops->now_ms(ops->ctx);
        if (now - last >= SMP_SUB_QUIET_MS || now - start >= SMP_SUB_MAX_MS) break;
        int wait = (int)(SMP_SUB_QUIET_MS - (now - last));
        if (wait > 1000) wait = 1000;
        int len = ops->read(ops->ctx, block, wait);
        if (len == -2) continue;
        if (len < 0) {
            st->conn_error = true;
            rc = -1;
            break;
        }
        st->frames_in++;
        last = ops->now_ms(ops->ctx);
        take_block(ops, items, n, block, len);
        int d = count_state(items, n, SMP_SUB_OK) + count_state(items, n, SMP_SUB_REFUSED);
        if (d != done) {
            done = d;
            if (ops->progress) ops->progress(ops->ctx, done, n);
        }
    }
    mark_sent_missing(items, n);
    st->ok = count_state(items, n, SMP_SUB_OK);
    st->refused = count_state(items, n, SMP_SUB_REFUSED);
    st->missing = count_state(items, n, SMP_SUB_MISSING);
    return rc;
}
