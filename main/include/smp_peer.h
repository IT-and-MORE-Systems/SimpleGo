/**
 * SimpleGo - smp_peer.h
 * Peer server connection interface
 *
 * Copyright (c) 2025-2026 Sascha Dämgen, IT and More Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#ifndef SMP_PEER_H
#define SMP_PEER_H

#include <stdbool.h>
#include <stdint.h>
#include "smp_types.h"

// ============== Global Declarations ==============

extern peer_queue_t pending_peer;
/* The pending peer queue is sender-securable ("q=m" in its URI):
 * set by the invitation parser, read by send_agent_confirmation(). */
extern bool pending_peer_snd_secure;
/* Agreed agent version with the pending peer (from the invitation's
 * version range): written into our confirmation. */
extern uint16_t pending_peer_agent_version;
extern peer_connection_t peer_conn;

/**
 * Connect to the peer's SMP relay through smp_server_connect(), which
 * authenticates it against key_hash. key_hash all zero (a contact stored
 * before keyHash pinning) falls back to the server list; with no keyHash
 * the connection is refused and the UI shows why.
 */
bool peer_connect(const char *host, int port, const uint8_t key_hash[32]);

// Disconnect from peer
void peer_disconnect(void);

// Send AgentConfirmation to peer. With a sender-securable peer queue the queue is secured first with SKEY and the confirmation
// carries no key (fast handshake); *fast_out (may be NULL) tells which.
bool send_agent_confirmation(contact_t *contact, int contact_idx, bool *fast_out);

// true if the last confirmation was refused by the peer's relay for good
// (ERR AUTH: no such queue, ERR BLOCKED): retrying the invitation is useless.
bool peer_confirmation_refused(void);


// Auftrag 44a: Send chat message to peer
bool peer_send_chat_message(contact_t *contact, const char *message);

// Auftrag 49b: Send delivery receipt to peer (enables checkmarks)
bool peer_send_receipt(contact_t *contact, uint64_t peer_snd_msg_id, const uint8_t *msg_hash);

// Session 49: Send raw agent message (QADD/QKEY/QUSE/QTEST) to peer via Double Ratchet
bool peer_send_raw_agent_msg(contact_t *contact,
                              const uint8_t *a_message, int a_message_len,
                              const char *label);

/**
 * Ratchet resync: send our AgentRatchetKey envelope (smp_ratchet_sync.h)
 * with the queue encryption only. info_off: where its info starts.
 */
bool peer_send_ratchet_key(contact_t *contact, const uint8_t *envelope, int envelope_len,
                           size_t info_off);

/**
 * The peer moves the queue we send to (QADD, agent version 8): secure the
 * new queue (SKEY), confirm it, send QEND for the old one and send to the
 * new one from now on. payload follows the "QA" tag. True when the device
 * sends to the new queue (also for a repeated QADD).
 */
bool peer_switch_send_queue(int contact_idx, const uint8_t *payload, size_t len);

// ============== Persistence (Auftrag 50c) ==============

/**
 * Save peer state (pending_peer) to NVS.
 * Session 34: Dynamic NVS key "peer_%02x" per contact slot.
 * Uses save_blob_sync for Write-Before-Send safety.
 *
 * @param contact_idx  Contact slot index (0-127)
 * @return true on success
 */
bool peer_save_state(uint8_t contact_idx);

/**
 * Load peer state from NVS.
 * Restores pending_peer and sets the relay host, port and keyHash for reconnect.
 * Session 34: Dynamic NVS key "peer_%02x" with legacy "peer_00" fallback for slot 0.
 *
 * @param contact_idx  Contact slot index (0-127)
 * @return true on success (peer state restored, ready for reconnect)
 */
bool peer_load_state(uint8_t contact_idx);

#endif // SMP_PEER_H
