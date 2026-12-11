/**
 * SimpleGo - smp_sub_batch.h
 * Phone 19b: several transmissions in one SMP transport block, and SUB of
 * many queues at once on one relay connection.
 *
 * A transport block carries [contentLen:2][count:1] followed by count
 * transmissions, each [length:2][transmission] (simplexmq batched
 * transmissions; every SMP version the core speaks has them). The SUBs of
 * all queues go out in as few blocks as they fit, all are in flight at
 * once, and each answer is matched to its queue by its correlation id as
 * it arrives, in any order. No I/O here: the caller's ops write and read
 * blocks, so the host tests run it against a stand-in relay.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SMP_SUB_BATCH_H
#define SMP_SUB_BATCH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "smp_cmd.h"            /* SMP_CORR_ID_LEN */

#define SMP_BATCH_BLOCK     16384   /* SMP_BLOCK_SIZE */
#define SMP_BATCH_MAX_TX    255     /* the count is one byte */

/* ---- several transmissions in one block ---- */

typedef struct {
    uint8_t *block;     /* SMP_BATCH_BLOCK bytes */
    int used;           /* content bytes so far (count byte included) */
    int count;
    uint16_t version;   /* the connection's SMP version (wire form) */
} smp_batch_t;

/** Start an empty block in block (SMP_BATCH_BLOCK bytes). */
void smp_batch_begin(smp_batch_t *b, uint8_t *block, uint16_t version);

/**
 * Add a transmission in the form smp_cmd_transmission builds (the wire
 * form of the version is made here). 0: added; 1: the block is full (send
 * it, begin a new one, add again); -1: malformed or larger than a block.
 */
int smp_batch_add(smp_batch_t *b, const uint8_t *trans, size_t trans_len);

/** Write the content length and the padding; returns the count. */
int smp_batch_end(smp_batch_t *b);

/* ---- the transmissions of a received block ---- */

typedef struct {
    const uint8_t *c;   /* content: block + 2 */
    int len;
    int left;           /* transmissions not yet returned */
    int off;
} smp_batch_iter_t;

/** content_len as smp_read_block returned it. The count, or -1. */
int smp_batch_iter_init(smp_batch_iter_t *it, const uint8_t *content, int content_len);

/** 1: the next transmission at *t_off (in content), *t_len bytes;
 *  0: no more; -1: a length runs past the content (stop there). */
int smp_batch_iter_next(smp_batch_iter_t *it, int *t_off, int *t_len);

/** The fields of a received transmission (a relay's authorization is
 *  empty). 0, or -1 if a field runs past t_len. */
typedef struct {
    const uint8_t *corr;
    int corr_len;
    const uint8_t *ent;
    int ent_len;
    const uint8_t *cmd;
    int cmd_len;
} smp_trans_view_t;
int smp_trans_view(const uint8_t *t, int t_len, smp_trans_view_t *v);

/* ---- SUB of many queues ---- */

enum {
    SMP_SUB_WAIT = 0,   /* to send */
    SMP_SUB_SENT,       /* in flight */
    SMP_SUB_OK,         /* subscribed (OK, SOK, or MSG as the answer) */
    SMP_SUB_REFUSED,    /* answered with ERR (the App Task gets the frame) */
    SMP_SUB_MISSING,    /* no answer: retried later on its own */
};

typedef struct {
    uint8_t corr[SMP_CORR_ID_LEN];  /* set by ops->build */
    int16_t idx;                    /* the caller's: contact slot */
    uint8_t kind;                   /* the caller's: which queue */
    uint8_t state;
} smp_sub_item_t;

typedef struct {
    void *ctx;
    uint16_t version;
    /** The signed SUB transmission of it (smp_cmd_transmission form),
     *  with a fresh correlation id written to it->corr. Length or -1. */
    int (*build)(void *ctx, smp_sub_item_t *it, uint8_t *out, size_t cap);
    /** Write a block made by smp_batch_end. 0 or an error. */
    int (*write)(void *ctx, uint8_t *block);
    /** Read a block: its content length, -2 nothing within timeout_ms,
     *  another negative value for a connection error. */
    int (*read)(void *ctx, uint8_t *block, int timeout_ms);
    /** A transmission that is not an answer to a SUB here, or one the App
     *  Task handles (MSG, ERR). content = block + 2. It may rewrite the 5
     *  bytes before t_off (only transmissions already handled lie there). */
    void (*forward)(void *ctx, uint8_t *content, int t_off, int t_len);
    /** Answers so far of total (may be NULL). */
    void (*progress)(void *ctx, int done, int total);
    uint32_t (*now_ms)(void *ctx);
} smp_sub_ops_t;

typedef struct {
    int total;          /* items */
    int sent;           /* SUBs written */
    int ok, refused, missing;
    int blocks_out;     /* blocks written */
    int frames_in;      /* blocks read */
    int max_per_block;  /* most SUBs in one block */
    bool conn_error;
} smp_sub_stats_t;

/* Nothing more came for this long while answers are due: the rest are missing */
#define SMP_SUB_QUIET_MS    5000
/* and the whole wait ends after this long at the latest */
#define SMP_SUB_MAX_MS      60000

/**
 * SUB every item in state WAIT (items already OK count as done): in as few
 * blocks as they fit, all in flight, then read until each is answered or
 * nothing came for SMP_SUB_QUIET_MS. block (SMP_BATCH_BLOCK bytes) is used
 * for writing and reading. Returns 0, or -1 after a connection error (the
 * unanswered items are MISSING).
 */
int smp_sub_run(const smp_sub_ops_t *ops, smp_sub_item_t *items, int n,
                uint8_t *block, smp_sub_stats_t *st);

#endif /* SMP_SUB_BATCH_H */
