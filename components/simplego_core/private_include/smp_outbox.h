/**
 * SimpleGo - smp_outbox.h
 * Messages that wait for their contact's relay (Phone 18t)
 *
 * A chat message that could not be sent because the connection was not
 * there, before anything of it was encrypted (the ratchet did not move for
 * it), waits here as PENDING instead of failing. It is sent after the next
 * successful connection to the contact's relay, oldest first; the chat
 * shows it with the clock of a message being sent.
 *
 * Storage: the open profile's sealed records (smp_storage, like the rest of
 * the profile's secret state): an index per contact slot "obx_XX" (the
 * order) and one record per message "obm_XXYY" (Phone 23b: a reply or a
 * forwarded message as its own record kind with the quoted id and the
 * mark; a plain message as before). Written before the message
 * counts as queued, so a restart or a lock loses nothing; nothing of it
 * stays in RAM.
 *
 * At most OUTBOX_MAX messages per contact, and (Phone 27) at most
 * OUTBOX_BYTES_MAX bytes of waiting text over all contacts, so long texts
 * cannot fill the device's key store: the next one is refused at once (the
 * caller shows it as failed), never dropped or cut silently.
 *
 * App Task only.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SMP_OUTBOX_H
#define SMP_OUTBOX_H

#include <stdbool.h>
#include <stdint.h>
#include "simplego_core.h"      /* SG_TEXT_MAX */

#define OUTBOX_MAX       32     /* pending messages per contact */
#define OUTBOX_TEXT_MAX  (SG_TEXT_MAX + 1)  /* a whole text (NUL included), Phone 27 */
#define OUTBOX_BYTES_MAX 65536u /* waiting text, all contacts together (Phone 27) */
#define OUTBOX_ID_MAX    17     /* chat message id (16 characters + NUL) */
#define OUTBOX_QUOTE_MAX 32     /* Phone 23b: a quoted message's id + NUL (= HISTORY_MSG_ID_MAX) */

/* Phone 23b: what a message carries besides its text (stored with it) */
typedef struct {
    char quote_id[OUTBOX_QUOTE_MAX]; /* a reply: the quoted message's id, "" none */
    bool forwarded;                  /* marked forwarded */
} outbox_extra_t;

typedef struct {
    uint32_t ui_seq;                 /* the UI's number; valid only in this run (session) */
    uint32_t session;
    int64_t  timestamp;              /* when it was written, Unix seconds */
    char     msg_id[OUTBOX_ID_MAX];  /* the chat message id it will be sent with */
    outbox_extra_t extra;
    char     text[OUTBOX_TEXT_MAX];
} outbox_msg_t;

typedef enum {
    OUTBOX_OK = 0,
    OUTBOX_FULL = -1,                /* OUTBOX_MAX wait already, or OUTBOX_BYTES_MAX would be passed */
    OUTBOX_ERR = -2,                 /* not stored (storage, arguments) */
} outbox_result_t;

/** Read every slot's index (the counts) of the open profile. Call once the
 *  profile's records can be read, before the first other call. */
void outbox_load(void);

/** Pending messages of a slot (0 if none or not a slot). */
int outbox_count(int slot);

/** Bytes of waiting text, all slots (Phone 27). */
uint32_t outbox_bytes(void);

/** The next slot at or after from (wrapping) with a pending message, -1
 *  if none has one. */
int outbox_next_slot(int from);

/** Store m as the newest pending message of slot (session set by the
 *  outbox). OUTBOX_OK once it is written. */
outbox_result_t outbox_add(int slot, const outbox_msg_t *m);

/** The oldest pending message of slot into *out; false if none. *out's
 *  ui_seq is 0 if it was queued in an earlier run. */
bool outbox_peek(int slot, outbox_msg_t *out);

/** The oldest pending message of slot was sent: remove it. */
void outbox_pop(int slot);

/** The contact of slot was deleted: every pending message goes. */
void outbox_delete(int slot);

/** Forget the counts in RAM (the core stops; the records stay stored). */
void outbox_reset(void);

/* ---- What the core does with a typed message (App Task) ---- */

typedef enum {
    OUTBOX_SEND_OK = 0,
    OUTBOX_SEND_NO_CONNECTION,    /* nothing of it encrypted or written: it may wait */
    OUTBOX_SEND_FAILED,           /* refused, or failed after it was encrypted */
} outbox_send_t;

/* The core's side (smp_tasks.c; the host test has its own). x: what the
 * message carries besides its text (Phone 23b), never NULL. */
typedef struct {
    /* send text to slot's contact now; msg_id: the chat message id to use
     * (NULL: a new one) */
    outbox_send_t (*send)(int slot, const char *text, const char *msg_id, const outbox_extra_t *x);
    /* sent: the UI's mark (seq 0: unknown), receipts, the history
     * (waited_id: the id of its PENDING record, NULL: none yet) */
    void (*sent)(int slot, uint32_t seq, const char *text, const char *waited_id, const outbox_extra_t *x);
    /* it waits: the UI keeps "sending", a PENDING record in the history */
    void (*pending)(int slot, uint32_t seq, const char *text, const char *msg_id, int64_t ts,
                    const outbox_extra_t *x);
    /* not sent: the UI's failed mark, the history (waited_id as for sent);
     * full: refused because OUTBOX_MAX wait already or the waiting text
     * would pass OUTBOX_BYTES_MAX */
    void (*failed)(int slot, uint32_t seq, const char *text, const char *waited_id, bool full,
                   const outbox_extra_t *x);
    bool (*new_msg_id)(char out[OUTBOX_ID_MAX]);
    int64_t (*now_ms)(void);      /* monotonic */
    int64_t (*unix_time)(void);
    bool (*contact_active)(int slot);
} outbox_ops_t;

void outbox_set_ops(const outbox_ops_t *ops);

/** A message typed for slot: sent at once, or (no relay connection,
 *  offline, or older messages of slot still wait) stored as pending, or,
 *  beyond OUTBOX_MAX, refused at once. */
void outbox_submit(int slot, uint32_t seq, const char *text, bool offline);

/** Phone 23b: the same for a reply or a forwarded message (x NULL: as
 *  outbox_submit); what x says waits with the message. */
void outbox_submit_ex(int slot, uint32_t seq, const char *text, const outbox_extra_t *x, bool offline);

/** A message typed for slot while the core stops: stored as pending
 *  without a try. */
void outbox_store(int slot, uint32_t seq, const char *text);

/** Phone 23b: the same with what the message carries (x NULL: none) */
void outbox_store_ex(int slot, uint32_t seq, const char *text, const outbox_extra_t *x);

/** Once per App Task turn: the oldest waiting message of the next contact,
 *  if its pause is over (5 s doubling to 60 s after a relay that was not
 *  reachable). Nothing while offline. */
void outbox_flush(bool offline);

/** A new relay connection: waiting messages are tried at once. */
void outbox_connected(void);

#define OUTBOX_RETRY_FIRST_MS   5000u
#define OUTBOX_RETRY_MAX_MS    60000u

#endif /* SMP_OUTBOX_H */
