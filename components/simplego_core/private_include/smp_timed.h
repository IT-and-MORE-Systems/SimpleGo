/**
 * SimpleGo - smp_timed.h
 * Phone 18s: disappearing messages are deleted on the device.
 *
 * As simplex-chat does (Library/Internal.hs deleteTimedItem,
 * Library/Commands.hs APIChatRead, Messages.hs rcvCITimed_): a received
 * message with a ttl starts its timer when it is read (deleteAt = the
 * time of reading + ttl); a sent one when it is sent. At deleteAt it goes
 * from the chat and from the encrypted history (its text and reactions
 * wiped, the record kept as removed), and its file from the vault.
 *
 * The messages with a timer are listed in one sealed record of the open
 * profile ("tmd_idx"): slot, message id, ttl, deleteAt (0 while the timer
 * has not started). The history record carries ttl and deleteAt too
 * (smp_history.c, the 'T' extension). Nothing is kept in RAM beyond the
 * list; the P4's lock resets it with the core's statics.
 *
 * App Task only (and the boot path before it, sg_chat_summaries_load).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SMP_TIMED_H
#define SMP_TIMED_H

#include <stdbool.h>
#include <stdint.h>

#define TIMED_MAX  256      /* messages with a timer at once */

/** Called for each message whose time is up, after it went from the
 *  history and the vault. */
typedef void (*timed_gone_fn)(int slot, const char *msg_id);

/** A new message with a timer: ttl seconds, delete_at 0 for a received
 *  one (its timer starts when it is read). False if the list is full. */
bool timed_note(int slot, const char *msg_id, int32_t ttl, int64_t delete_at);

/** The chat of slot was read at now: the timers of its messages that had
 *  not started start (the history records get their deleteAt). */
void timed_read(int slot, int64_t now);

/** Delete every message whose time is up. now: the wall clock, or 0 if
 *  it is not set (then only what was due by the last time the device
 *  knew goes). Returns how many went. gone may be NULL. */
int timed_run(int64_t now, timed_gone_fn gone);

/** The earliest deleteAt of a started timer, 0 if none. */
int64_t timed_next(void);

/** The contact of slot was deleted: its entries go. */
void timed_slot_gone(int slot);

/** Messages in the list, and of them those with a started timer. */
int timed_count(int *started);

#endif /* SMP_TIMED_H */
