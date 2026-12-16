/**
 * SimpleGo - smp_chat_rx.h
 * What the device does with the chat messages of a contact: messages and
 * info lines into the chat and the SD history, edits, deletions and
 * reactions applied to stored messages, the peer's display name, calls
 * declined. App Task only.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#ifndef SMP_CHAT_RX_H
#define SMP_CHAT_RX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "smp_history.h"

/** Once at start: the JSON parser allocates from PSRAM. */
void chat_rx_init(void);

/**
 * The msgBody of an A_MSG from contact_idx. Returns true if the sender
 * expects a delivery receipt (a new message, call or group invitation).
 */
bool chat_rx_msg_body(int contact_idx, const uint8_t *body, size_t len);

/** The connInfo of the peer's confirmation ('I'): its profile. */
void chat_rx_conn_info(int contact_idx, const uint8_t *info, size_t len);

/**
 * Turn a stored message into the text the chat shows: "Message deleted",
 * the "(forwarded)" and "(edited)" marks and the reaction marks. In place,
 * for display only.
 */
void chat_rx_display_text(history_message_t *m);

/**
 * The stored reactions, the peer's and (Phone 23b) the device's own (one
 * code each, CHAT_REACT_*), as the batch carries them to a UI without
 * display marks: emoji, space separated, "?" for one outside SimpleX's set
 * (simplego_core.h, history_message_t). In place.
 */
void chat_rx_reactions_emoji(history_message_t *m);

/** A notice of the device itself (SG_INFO_RENEGOTIATED or
 *  SG_INFO_RENEG_FAILED) into the chat and the SD history, as an info
 *  record. */
void chat_rx_info(int contact_idx, sg_info_type_t type);

/** A new random chat message id (12 bytes, base64url, 16 chars + NUL).
 *  False when the entropy pool fails: out is "" and must not be sent. */
bool chat_rx_new_msg_id(char out[17]);

#endif /* SMP_CHAT_RX_H */
