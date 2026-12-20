/**
 * SimpleGo - sg_app_payload_int.h
 * Phone 27: the core's side of App payloads (sg_app_payload.h).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SG_APP_PAYLOAD_INT_H
#define SG_APP_PAYLOAD_INT_H

#include <stdbool.h>
#include <stddef.h>

/** App Task, once per turn: the queued payloads are sent (offline: each
 *  fails at once) and their routes hear the result */
void app_payload_process(bool offline);

/** The core stops: queued payloads are dropped (wiped) */
void app_payload_drop(void);

/** A received payload (CHAT_EV_APP) of contact slot: to its route */
void app_payload_received(int slot, const char *app_id, const char *b64, size_t n);

#endif /* SG_APP_PAYLOAD_INT_H */
