/**
 * SimpleGo - smp_handshake.h
 * SMP connection handshake protocol interface
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#ifndef SMP_HANDSHAKE_H
#define SMP_HANDSHAKE_H

#include <stdint.h>
#include <stdbool.h>
#include "smp_tls.h"
#include "smp_ratchet.h"
#include "smp_types.h"
#include "smp_cmd.h"

/**
 * Send a chat message (A_MSG) to peer.
 * Auftrag 44a: First bidirectional chat message.
 *
 * Encrypt chain: Ratchet → E2E → SEND.
 *
 * @param ssl               TLS context for peer connection
 * @param block             Work buffer (SMP_BLOCK_SIZE)
 * @param session_id        Current session ID (32 bytes)
 * @param peer_queue_id     Peer's queue ID
 * @param peer_queue_id_len Length of peer's queue ID
 * @param peer_dh_public    Peer's X25519 DH public key (32 bytes)
 * @param our_dh_private    Our X25519 DH private key (32 bytes)
 * @param our_dh_public     Our X25519 DH public key (32 bytes)
 * @param ratchet           Ratchet state for encryption
 * @param snd_auth_private  Ed25519 private key for signing SEND (64 bytes)
 * @param message           UTF-8 message text to send
 * @return true on success
 */
/** The chat message id (msgId) of the last message built for sending. */
const char *handshake_last_chat_msg_id(void);

/** The next chat message built for sending carries this msgId (16
 *  characters, drawn earlier by chat_rx_new_msg_id: a message that waited
 *  in the outbox keeps the id its history record has). One-shot; NULL or
 *  "" clears it. */
void handshake_use_chat_msg_id(const char *msg_id);

/** Phone 18f: the next send_chat_message sends this whole chat message
 *  body (JSON with its own msgId) instead of a text; one-shot, cleared
 *  by the send (and by NULL). */
void handshake_use_chat_body(const char *json, size_t len);

bool send_chat_message(
    smp_tls_t *ssl,
    uint8_t *block,
    const uint8_t *session_id,
    const uint8_t *peer_queue_id,
    int peer_queue_id_len,
    const uint8_t *peer_dh_public,
    const uint8_t *our_dh_private,
    const uint8_t *our_dh_public,
    ratchet_state_t *ratchet,
    const uint8_t *snd_auth_private,
    const char *message
);

/**
 * Send a delivery receipt (A_RCVD) to peer.
 * Auftrag 49b: Enables double-check marks in SimpleX app.
 *
 * Uses same encrypt chain as A_MSG but with:
 *   - Receipt payload ('V' tag) instead of message ('M' tag)
 *   - Silent flag (no push notification)
 *   - CorrId = 'R'
 *
 * @param ssl               TLS context for peer connection
 * @param block             Work buffer (SMP_BLOCK_SIZE)
 * @param session_id        Current session ID (32 bytes)
 * @param peer_queue_id     Peer's queue ID
 * @param peer_queue_id_len Length of peer's queue ID
 * @param peer_dh_public    Peer's X25519 DH public key (32 bytes)
 * @param our_dh_private    Our X25519 DH private key (32 bytes)
 * @param our_dh_public     Our X25519 DH public key (32 bytes)
 * @param ratchet           Ratchet state for encryption
 * @param snd_auth_private  Ed25519 private key for signing SEND (64 bytes)
 * @param peer_snd_msg_id   The sndMsgId from the received message
 * @param msg_hash          SHA256 hash of the decrypted body (32 bytes)
 * @return true on success
 */
bool send_receipt_message(
    smp_tls_t *ssl,
    uint8_t *block,
    const uint8_t *session_id,
    const uint8_t *peer_queue_id,
    int peer_queue_id_len,
    const uint8_t *peer_dh_public,
    const uint8_t *our_dh_private,
    const uint8_t *our_dh_public,
    ratchet_state_t *ratchet,
    const uint8_t *snd_auth_private,
    uint64_t peer_snd_msg_id,
    const uint8_t *msg_hash
);

/**
 * Send a raw agent message (QADD/QKEY/QUSE/QTEST) to peer.
 * Wraps the caller-provided aMessage payload in agentMessage header,
 * encrypts via Double Ratchet + NaCl layers, and sends as SEND command.
 *
 * Same encrypt pipeline as send_chat_message and send_receipt_message.
 * The aMessage payload must include its own tag (e.g. "QA" for QADD).
 *
 * @param ssl               TLS context for peer connection
 * @param block             Work buffer (SMP_BLOCK_SIZE)
 * @param session_id        Current session ID (32 bytes)
 * @param peer_queue_id     Peer's queue ID
 * @param peer_queue_id_len Length of peer's queue ID
 * @param peer_dh_public    Peer's X25519 DH public key (32 bytes)
 * @param our_dh_private    Our X25519 DH private key (32 bytes)
 * @param our_dh_public     Our X25519 DH public key (32 bytes)
 * @param ratchet           Ratchet state for encryption
 * @param snd_auth_private  Ed25519 private key for signing SEND (64 bytes)
 * @param a_message         Raw aMessage payload (tag + data)
 * @param a_message_len     Length of aMessage
 * @param notify            true = push notification, false = silent
 * @param label             Logging label (e.g. "QADD")
 * @return true on success
 */
bool send_raw_agent_message(
    smp_tls_t *ssl,
    uint8_t *block,
    const uint8_t *session_id,
    const uint8_t *peer_queue_id,
    int peer_queue_id_len,
    const uint8_t *peer_dh_public,
    const uint8_t *our_dh_private,
    const uint8_t *our_dh_public,
    ratchet_state_t *ratchet,
    const uint8_t *snd_auth_private,
    const uint8_t *a_message,
    int a_message_len,
    bool notify,
    const char *label
);


/**
 * Send our AgentRatchetKey envelope (ratchet resync, see
 * smp_ratchet_sync.h) with the queue encryption only. info_off: where its
 * info starts (the hash chain covers the info). Takes the next message id.
 */
bool send_ratchet_key_message(
    smp_tls_t *ssl,
    uint8_t *block,
    const uint8_t *session_id,
    const uint8_t *peer_queue_id,
    int peer_queue_id_len,
    const uint8_t *peer_dh_public,
    const uint8_t *our_dh_private,
    const uint8_t *our_dh_public,
    const uint8_t *snd_auth_private,
    const uint8_t *envelope,
    int envelope_len,
    size_t info_off
);

/** The relay's ERR for the last chat, receipt or agent SEND, if it answered
 *  with one (false after a SEND that worked or got no answer). */
bool handshake_last_send_error(smp_err_t *out);

// Session 33: Multi-contact handshake support
bool handshake_multi_init(void);
void handshake_set_active(uint8_t idx);

// ============== Persistence (Auftrag 50d) ==============

/**
 * Save handshake send-state (msg_id + prev_msg_hash) to NVS.
 * NVS key: "hand_00" (contact 0, expandable later).
 * Must be called after every successful SEND (Evgeny's Rule).
 *
 * @return true on success
 */
bool handshake_save_state(void);

/**
 * After our confirmation was accepted: the peer counts it as our message
 * 1, with the hash of conn_info (the AgentConnInfoReply body that was
 * ratchet-encrypted). Sets msg_id 1 and that hash for the active slot and
 * saves them, so the next message is 2 and chains correctly.
 */
bool handshake_set_confirmation_sent(const uint8_t *conn_info, size_t conn_info_len);

/**
 * Load handshake send-state from NVS.
 * Restores msg_id and prev_msg_hash so next send has correct sequence.
 *
 * @return true on success
 */
bool handshake_load_state(void);

/**
 * Get the msg_id used in the most recent send operation.
 * Used by delivery status tracking to map UI seq -> protocol msg_id.
 *
 * @return Last used msg_id (post-increment value from build_chat_message)
 */
uint64_t handshake_get_last_msg_id(void);

// ============== Retry After Write Failure (Bug #20) ==============

/**
 * Retry sending the last failed message after reconnect.
 * Re-signs with new session_id - no re-encryption, no ratchet mutation.
 *
 * @param ssl            New SSL context (after reconnect)
 * @param block          SMP block buffer (SMP_BLOCK_SIZE)
 * @param new_session_id New 32-byte session ID from reconnected peer
 * @return true if retry succeeded
 */
bool handshake_retry_send(smp_tls_t *ssl, uint8_t *block,
                          const uint8_t *new_session_id);

/**
 * Check if a retry buffer is pending (write failed, waiting for reconnect).
 */
bool handshake_has_retry_pending(void);

/**
 * Clear the retry buffer and securely zero all sensitive data.
 */
void handshake_clear_retry(void);

#endif // SMP_HANDSHAKE_H