/**
 * SimpleGo - smp_peer.h
 * Peer server connection interface
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#ifndef SMP_PEER_H
#define SMP_PEER_H

#include <stdbool.h>
#include <stdint.h>
#include "smp_types.h"
#include "smp_cmd.h"

// ============== Global Declarations ==============

extern peer_queue_t pending_peer;

/** The host to connect to for q in the current mode (smp_host_choose of
 *  its hosts), NULL if none is usable. */
const char *peer_queue_host(const peer_queue_t *q);

/** Set q's hosts from h (the clearnet host in host if there is one, else
 *  the onion host; the onion host also in onion_host). */
void peer_queue_set_hosts(peer_queue_t *q, const smp_hosts_t *h);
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
 * the connection is refused and the UI shows why. slot: the contact slot
 * the connection is for (its isolation tuple), -1 for none (LGET).
 */
bool peer_connect(const char *host, int port, const uint8_t key_hash[32], int slot);

// Disconnect from peer
void peer_disconnect(void);

// Send AgentConfirmation to peer. With a sender-securable peer queue the queue is secured first with SKEY and the confirmation
// carries no key (fast handshake); *fast_out (may be NULL) tells which.
bool send_agent_confirmation(contact_t *contact, int contact_idx, bool *fast_out);

/* The pending peer queue is secured with our sender key already (LKEY of a
 * one-time short link): the next send_agent_confirmation() sends no SKEY.
 * Reset by that call. */
extern bool pending_peer_secured;

/**
 * Inviter side: our confirmation to the joining party's queue in
 * pending_peer (SKEY, then AgentConfirmation without e2e params whose
 * AgentConnInfo is ratchet-encrypted). The ratchet must have decrypted the
 * joining party's confirmation. True when the relay accepted it.
 */
bool peer_send_inviter_confirmation(contact_t *contact, int contact_idx,
                                    uint16_t agent_version);

/**
 * Contact request: send an AgentInvitation envelope to a contact address
 * queue on the open peer connection (one-time DH key, SEND not signed).
 */
bool peer_send_invitation(const uint8_t *queue_id, int queue_id_len,
                          const uint8_t queue_dh[32], const uint8_t *env, size_t env_len);

/**
 * Short link data from the open peer connection: LKEY signed with auth (a
 * one-time invitation; secures the queue with that key) or, auth_pub NULL,
 * LGET (an address). out points into block (SMP_BLOCK_SIZE). Returns 0, -3
 * if the relay refused with ERR AUTH (link used or gone), -2 for another
 * refusal, -1 if there was no answer.
 */
int peer_link_data(uint8_t *block, const uint8_t *link_id, uint8_t link_id_len,
                   const uint8_t *auth_pub, const uint8_t *auth_priv, smp_lnk_t *out);

// true if the last confirmation was refused by the peer's relay for good
// (ERR AUTH: no such queue, ERR BLOCKED): retrying the invitation is useless.
bool peer_confirmation_refused(void);


// Auftrag 44a: Send chat message to peer
bool peer_send_chat_message(contact_t *contact, const char *message);

/* Phone 18t: why a chat message was not sent */
typedef enum {
    PEER_SEND_OK = 0,
    PEER_SEND_NO_CONNECTION,   /* the contact's relay was not reachable; nothing of the
                                * message was encrypted or written (it may wait, smp_outbox.h) */
    PEER_SEND_FAILED,          /* refused, or failed after it was encrypted or written */
} peer_send_result_t;

/** peer_send_chat_message with the reason, and the chat message id to use
 *  (msg_id: 16 characters, or NULL for a new one). */
peer_send_result_t peer_send_chat_message_ex(contact_t *contact, const char *message,
                                             const char *msg_id);

/** Phone 18f: a whole chat message body (a file's x.msg.new, a part of
 *  its description), sent as peer_send_chat_message_ex sends a text. */
peer_send_result_t peer_send_chat_json(contact_t *contact, const char *json, size_t len);

/** Phone 23b: the same for a body that carries its own chat message id
 *  msg_id (16 characters): handshake_last_chat_msg_id() is then that id,
 *  as for a text sent with it. */
peer_send_result_t peer_send_chat_json_as(contact_t *contact, const char *json, size_t len,
                                          const char *msg_id);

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
