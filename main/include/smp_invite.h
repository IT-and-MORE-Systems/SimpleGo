/**
 * SimpleGo - smp_invite.h
 * One-time invitations the device makes (it is the inviting party).
 *
 * Inviting party: our reply queue is offered as a one-time invitation, in
 * the device's own short link (NEW with link data) or in the contact
 * request the device sends to an address. The joining party secures it
 * and confirms with its e2e params and its own queue (AgentConnInfoReply
 * 'D'); the device answers on that queue with its profile and both sides
 * are connected. The X448 key pairs of the invitation are kept until then
 * in NVS "inv_XX".
 *
 * Threads: invite_keys_stage() may be called from the Network Task, the
 * rest runs on the App Task (peer connection, NVS).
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
 *  PSRAM. Without it no invitation keys are kept. */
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

#endif /* SMP_INVITE_H */
