/**
 * SimpleGo - smp_contact_hs.h
 * Handshake state per contact, kept in NVS so a connection that was
 * interrupted by a reset or power loss continues after the reboot.
 *
 * One record per contact under "hsr_%02x" (48 bytes): version, state,
 * flags and 44 reserved bytes (once the peer key of the standard
 * handshake, which is not used any more). A contact without a valid
 * record comes from an old firmware and is not usable: it must be
 * deleted and added again.
 *
 * Threads: get/flags/begin/add_flags/forget only touch RAM and may be
 * called from any task. Everything that writes NVS (set, flush, init)
 * must run on a task with an internal-RAM stack (App Task).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#ifndef SMP_CONTACT_HS_H
#define SMP_CONTACT_HS_H

#include <stdint.h>
#include <stdbool.h>

typedef enum {
    CONTACT_HS_NONE = 0,           /* free slot */
    CONTACT_HS_WAIT_INVITATION,    /* address shown, nobody joined yet */
    CONTACT_HS_CONF_SENT,          /* our confirmation reached the peer's relay */
    CONTACT_HS_UNUSABLE,           /* from an old firmware (no record, or the
                                    * standard handshake waiting for KEY +
                                    * HELLO): must be deleted and added again */
    CONTACT_HS_DONE,               /* connected */
    CONTACT_HS_CONF_RECEIVED,      /* inviting party: the joining party's
                                    * confirmation is processed, ours did not
                                    * reach its relay yet (retried) */
} contact_hs_state_t;

/* Flags */
#define CONTACT_HS_RQ_SND_SECURE  0x01  /* our reply queue is sender-securable (mode M) */
#define CONTACT_HS_FAST_SENT      0x02  /* we secured the peer's queue with SKEY */
/* A queue of this contact is gone or blocked (set once, the user is told):
 * PEER_GONE stops sending, CQ_GONE / RQ_GONE stop subscribing that queue. */
#define CONTACT_HS_PEER_GONE      0x04  /* the peer's queue: SEND refused with ERR AUTH */
#define CONTACT_HS_BLOCKED        0x08  /* a queue of this contact blocked by the relay */
#define CONTACT_HS_CQ_GONE        0x10  /* our address queue deleted (DELD / ERR AUTH) */
#define CONTACT_HS_RQ_GONE        0x20  /* our reply queue deleted (DELD / ERR AUTH) */
/* Our reply queue is a one-time invitation we made (own short link or a
 * contact request to an address): a confirmation with e2e params arrives
 * there and the device answers as the inviting party (smp_invite.h). */
#define CONTACT_HS_INVITER        0x40
/* The contact got our reply queue's address with two hosts, the public one
 * and the onion host of our relay (Phone 34). A contact finds the queue a
 * switch replaces by its whole address: a contact from before, without this
 * flag, is given the one host it stored. Older firmware keeps the flag and
 * does not read it. */
#define CONTACT_HS_RQ_TWO_HOSTS   0x80


/** Allocate the table and read the records of all active contacts. */
bool contact_hs_init(void);

contact_hs_state_t contact_hs_get(int idx);
uint8_t contact_hs_flags(int idx);
const char *contact_hs_name(contact_hs_state_t st);

/** New contact: WAIT_INVITATION with the given flags (RAM, written by flush). */
void contact_hs_begin(int idx, uint8_t flags);

/** Set flags in RAM; written by the next flush or set. */
void contact_hs_add_flags(int idx, uint8_t flags);

/** Set or clear one flag in RAM; written by the next flush or set. */
void contact_hs_put_flag(int idx, uint8_t flag, bool on);

/** Set state (and add flags) and write the record now. */
bool contact_hs_set(int idx, contact_hs_state_t st, uint8_t add_flags);

/** Write every record changed in RAM only (call before saving contacts). */
void contact_hs_flush(void);

/** Slot freed: RAM back to NONE (the NVS key is deleted with the contact). */
void contact_hs_forget(int idx);

/** First contact at or after start in state st, or -1. */
int contact_hs_find(contact_hs_state_t st, int start);

#endif /* SMP_CONTACT_HS_H */
