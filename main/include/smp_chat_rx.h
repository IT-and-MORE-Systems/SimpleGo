/**
 * SimpleGo - smp_chat_rx.h
 * What the device does with the chat messages of a contact: messages and
 * info lines into the chat and the SD history, edits, deletions and
 * reactions applied to stored messages, the peer's display name, calls
 * declined. App Task only.
 *
 * Copyright (c) 2025-2026 Sascha Dämgen, IT and More Systems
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
 * the "(edited)" mark and the reaction marks. In place, for display only.
 */
void chat_rx_display_text(history_message_t *m);

/** A line from the device itself into the chat and the SD history. */
void chat_rx_info_line(int contact_idx, const char *text);

/** A new random chat message id (12 bytes, base64url, 16 chars + NUL). */
void chat_rx_new_msg_id(char out[17]);

#endif /* SMP_CHAT_RX_H */
