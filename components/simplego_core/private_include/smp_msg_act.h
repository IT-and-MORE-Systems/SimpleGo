/**
 * SimpleGo - smp_msg_act.h
 * Phone 23b: what the user does with a message - a reply, a forward, an
 * edit, a deletion for everyone, a reaction (the public side is in
 * simplego_core.h, "MESSAGE ACTIONS").
 *
 * Replies and forwards are new messages: they go through the outbox
 * (smp_outbox.h) like a typed text and wait there without a connection.
 * Edits, deletions and reactions change a message the contact has: the
 * App Task sends them at once, and only a change the relay took is
 * stored; without a connection nothing changes and the UI is told.
 *
 * App Task only, but the request functions (simplego_core.h).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SMP_MSG_ACT_H
#define SMP_MSG_ACT_H

#include <stdbool.h>
#include <stdint.h>

#include "simplego_core.h"
#include "smp_outbox.h"
#include "smp_peer.h"

/** Send text with what x carries (a reply's quote, the forwarded mark) to
 *  slot's contact; msg_id: the chat message id to use (NULL: a new one).
 *  The quote is read from slot's history now: a quoted message that is
 *  gone or not a text is left out (the text goes without it). */
peer_send_result_t msg_act_send_text(int slot, const char *text, const char *msg_id, const outbox_extra_t *x);

/** Fill a history record's reply and forwarded fields for a message with
 *  what x carries (the quote as stored in slot's history now). */
void msg_act_history_fields(int slot, const outbox_extra_t *x, history_message_t *m);

/** App Task, once per turn: the queued edits, deletions and reactions
 *  (offline: each fails at once, nothing changes). */
void msg_act_process(bool offline);

/** The core stops: queued actions are dropped and wiped (nothing of them
 *  was sent or stored). */
void msg_act_drop(void);

#endif /* SMP_MSG_ACT_H */
