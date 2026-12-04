/**
 * SimpleGo - smp_invite.h
 * One-time invitations the device makes (it is the inviting party) and
 * short links it joins.
 *
 * Inviting party: our reply queue is offered as a one-time invitation, in
 * the device's own short link (NEW with link data) or in the contact
 * request the device sends to an address. The joining party secures it
 * and confirms with its e2e params and its own queue (AgentConnInfoReply
 * 'D'); the device answers on that queue with its profile and both sides
 * are connected. The X448 key pairs of the invitation are kept until then
 * in NVS "inv_XX".
 *
 * Joining a short link (sl_parse, smp_short_link.h):
 *   'i' one-time invitation: LKEY secures the queue with a new sender key
 *       and returns the link data; after the user confirms, the device
 *       sends its confirmation (no SKEY: LKEY did it) and the inviting
 *       party answers on our reply queue.
 *   'a' contact address: LGET returns the link data; after the user
 *       confirms, the device sends a contact request (AgentInvitation with
 *       a full invitation URI of our reply queue); the contact appears
 *       once the owner accepts, as an inviting-party handshake.
 *
 * Threads: the fetch and the join run on the App Task (peer connection,
 * NVS). invite_keys_stage() may be called from the Network Task.
 *
 * Copyright (c) 2025-2026 Sascha Dämgen, IT and More Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#ifndef SMP_INVITE_H
#define SMP_INVITE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "smp_types.h"
#include "smp_x448.h"

/** At boot, before the tasks use invitations: the state below lives in
 *  PSRAM. Without it no invitation keys are kept and no link is joined. */
bool invite_init(void);

/* ---- the inviting party's keys ---- */

/** Keep the X448 key pairs of a new invitation in RAM (any task); the App
 *  Task writes them with invite_keys_flush(). */
void invite_keys_stage(int slot, const e2e_params_t *keys);

/** App Task: write staged keys to NVS. */
void invite_keys_flush(void);

/** App Task: write the keys of slot to NVS now. */
bool invite_keys_save(int slot, const e2e_params_t *keys);

/** The keys of slot (staged or from NVS). */
bool invite_keys_load(int slot, e2e_params_t *keys);

/** App Task: the invitation is answered or the contact deleted. */
void invite_keys_delete(int slot);

/**
 * Inviting party, App Task: the joining party's AgentConnInfoReply ('D',
 * ratchet-decrypted) on our reply queue. Takes its queue and profile,
 * connects to its relay and sends our confirmation. Returns true when ours
 * reached the relay (the contact is connected).
 */
bool invite_on_conn_info_reply(contact_t *contact, int idx, uint16_t agent_version,
                               const uint8_t *body, size_t body_len);

/** App Task: send our confirmation again for a contact whose answer did
 *  not reach the relay (state CONF_RECEIVED). True when it did now. */
bool invite_retry_confirmation(int idx);

/* ---- joining a short link ---- */

typedef enum {
    INVITE_JOIN_IDLE = 0,
    INVITE_JOIN_PREVIEW,       /* link data fetched: waiting for the user */
    INVITE_JOIN_CREATING,      /* the Network Task creates our queues */
} invite_join_stage_t;

/**
 * App Task: parse a link, fetch and verify its link data. On success the
 * stage is INVITE_JOIN_PREVIEW and name/type tell what it is. On failure
 * err (cap bytes) is a short message for the user. Returns true on success.
 */
bool invite_link_fetch(const char *text, size_t len, char *name, size_t name_cap,
                       char *type, char *err, size_t err_cap);

invite_join_stage_t invite_join_stage(void);

/** The user confirmed: the next step needs a new contact (Network Task). */
void invite_join_set_creating(void);

/** The user cancelled, or the join ended: forget the link data and keys. */
void invite_join_forget(void);

/**
 * App Task: the contact for the join was created in slot (contact and
 * reply queue saved). 'i': send our confirmation; 'a': send the contact
 * request. err as above. Returns true when it reached the relay.
 */
bool invite_join_continue(int slot, char *err, size_t err_cap);

/** The type ('i' or 'a') of the pending join, 0 if none. */
char invite_join_type(void);

/** The profile name of the pending join ("" if none). */
const char *invite_join_name(void);

#endif /* SMP_INVITE_H */
