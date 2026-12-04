/**
 * SimpleGo - smp_contact_hs.h
 * Handshake state per contact, kept in NVS so a connection that was
 * interrupted by a reset or power loss continues after the reboot.
 *
 * One record per contact under "hs_%02x" (48 bytes): version, state,
 * flags and, once the peer's confirmation arrived, the peer's public
 * sender key that KEY needs. A contact without a record was connected
 * before this record existed and counts as done.
 *
 * Threads: get/flags/begin/add_flags/forget only touch RAM and may be
 * called from any task. Everything that writes NVS (set, set_conf_received,
 * flush, init) must run on a task with an internal-RAM stack (App Task).
 *
 * Copyright (c) 2025-2026 Sascha Dämgen, IT and More Systems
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
    CONTACT_HS_CONF_RECEIVED,      /* peer confirmed with its key: KEY + HELLO due */
    CONTACT_HS_DONE,               /* connected */
} contact_hs_state_t;

/* Flags */
#define CONTACT_HS_RQ_SND_SECURE  0x01  /* our reply queue is sender-securable (mode M) */
#define CONTACT_HS_FAST_SENT      0x02  /* we secured the peer's queue with SKEY */

#define CONTACT_HS_PEER_KEY_LEN   44    /* Ed25519 SPKI */

/** Allocate the table and read the records of all active contacts. */
bool contact_hs_init(void);

contact_hs_state_t contact_hs_get(int idx);
uint8_t contact_hs_flags(int idx);
const char *contact_hs_name(contact_hs_state_t st);

/** New contact: WAIT_INVITATION with the given flags (RAM, written by flush). */
void contact_hs_begin(int idx, uint8_t flags);

/** Set flags in RAM; written by the next flush or set. */
void contact_hs_add_flags(int idx, uint8_t flags);

/** Set state (and add flags) and write the record now. */
bool contact_hs_set(int idx, contact_hs_state_t st, uint8_t add_flags);

/** CONF_RECEIVED with the peer's sender key, written now. */
bool contact_hs_set_conf_received(int idx, const uint8_t peer_key[CONTACT_HS_PEER_KEY_LEN]);

/** The stored peer sender key (only in CONF_RECEIVED). */
bool contact_hs_peer_key(int idx, uint8_t peer_key[CONTACT_HS_PEER_KEY_LEN]);

/** Write every record changed in RAM only (call before saving contacts). */
void contact_hs_flush(void);

/** Slot freed: RAM back to NONE (the NVS key is deleted with the contact). */
void contact_hs_forget(int idx);

/** First contact at or after start in state st, or -1. */
int contact_hs_find(contact_hs_state_t st, int start);

#endif /* SMP_CONTACT_HS_H */
