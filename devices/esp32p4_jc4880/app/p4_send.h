/**
 * SimpleGo - p4_send.h
 * Phone 18f: sending files from the vault on the P4
 *
 * One task (stack in PSRAM) does what may not run on the UI's: it reads
 * the files the user picked (their details, the plan and the neutral name
 * of sg_send.h) for the send sheet and the warnings, and it uploads what
 * the core queued (sg_outfile.h), one file at a time. The preview a sent
 * picture's message carries is made here: 48 px, from the vault's file,
 * as a PNG (the bytes are only what the screen shows: no metadata).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef P4_SEND_H
#define P4_SEND_H

#include <stdbool.h>
#include <stdint.h>
#include "sg_send.h"

#define P4_SEND_PICK_MAX   10      /* files chosen at once */

typedef struct {
    uint32_t item;
    int rc;                 /* SG_FILES_OK, or the error */
    sg_send_info_t info;    /* the plan, the categories, the name it goes under */
} p4_prep_t;

/** After the core loaded (unlock): the task. */
void p4_send_start(void);
/** The lock, before the core goes: the upload stops (it starts again
 *  after the unlock), the task ends. False: it did not. */
bool p4_send_stop(void);
/** Something was queued: the task looks now. */
void p4_send_wake(void);

/** Read n vault items for the contact in slot (the rule of sg_send.h for
 *  it, the time of now); one request at a time. False: one runs. */
bool p4_send_prepare(int slot, const uint32_t *items, int n);
/** The request's results once it is done (true), out holds n. */
bool p4_send_prepared(p4_prep_t *out, int *n);

/** A PNG of w x h pixels in the screen's BGR888 order (stride bytes per
 *  row): stored blocks, no compression. malloc'ed; false: no memory. */
bool p4_send_png(const uint8_t *bgr, int w, int h, int stride, uint8_t **out, size_t *len);

#endif /* P4_SEND_H */
