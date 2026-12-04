/**
 * SimpleGo - smp_agent.h
 * SimpleX agent protocol layer interface
 *
 * Copyright (c) 2025-2026 Sascha Dämgen, IT and More Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#pragma once

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "smp_contacts.h"

// Agent message tags
#define AGENT_TAG_CONFIRMATION 'K'  // PHConfirmation (with key): not supported
#define AGENT_TAG_EMPTY        '_'  // PHEmpty (fast confirmation, A_MSG)
#define AGENT_TAG_MSG          'M'  // A_MSG (chat message)
#define AGENT_TAG_INFO         'I'  // ConnInfo (Zstd compressed)
#define AGENT_TAG_REPLY        'D'  // AgentConnInfoReply

/**
 * Process a decrypted E2E plaintext (includes 2-byte unPad prefix).
 *
 * Dispatches to appropriate handler based on PrivHeader tag:
 * - 'K' (PHConfirmation, standard handshake with KEY): logged and ignored.
 * - '_' (PHEmpty): the fast confirmation (ratchet decrypt of the ConnInfo,
 *   Zstd) and A_MSG chat messages.
 *
 * @param plaintext              E2E decrypted data (with 2-byte unPad length prefix)
 * @param plaintext_len          Length of plaintext (cipher_len - MAC)
 * @param contact                Associated contact (may be NULL for Reply Queue)
 * @param fast_confirmed         OUT (may be NULL): true when a confirmation
 *                               without key (PHEmpty, fast handshake) was
 *                               accepted and decrypted: nothing left to do
 * @return true if message was handled successfully
 */
bool smp_agent_process_message(
    const uint8_t *plaintext, size_t plaintext_len,
    contact_t *contact,
    bool *fast_confirmed
);
