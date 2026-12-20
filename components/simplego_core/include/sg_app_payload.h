/**
 * SimpleGo - sg_app_payload.h
 * Phone 27: App payloads - an App's bytes to and from a contact, through
 * the core, as SimpleX chat messages.
 *
 * Wire format (one chat message per payload, nothing split or joined):
 *   x.msg.new  params {"content":{"type":"simplego.app","app":<App ID>,
 *              "data":<base64>,"text":"SimpleGo app data"}}
 * The App ID is the App's catalog ID ("simplego.track"): 1..SG_APP_ID_MAX
 * characters of [a-z0-9._-]. data is standard base64 with padding (RFC
 * 4648 section 4); the receiver also takes the URL alphabet and no
 * padding. SimpleX does not know the content type: simplex-chat keeps the
 * object as it came (MCUnknown) and hands it unchanged to a bot through its
 * API (a CLI bot reads chatItem.content.msgContent.app and .data); the
 * SimpleX apps show the "text" as the message. A SimpleGo device gives the
 * payload to the App that registered the App ID and shows nothing in the
 * chat.
 *
 * Size: SG_APP_PAYLOAD_MAX bytes per payload: base64 and the envelope
 * (198 bytes with a 48-character App ID) within SG_CHAT_BODY_MAX, the body
 * that fits the post-quantum ratchet's message. Received payloads are taken
 * up to SG_APP_PAYLOAD_RX_MAX (a peer without post-quantum can send more).
 *
 * Routes: an App registers its App ID once (while it is active: the App
 * host registers the route with the App's payload hook and removes it at
 * Deactivate). Only that App receives payloads of its ID, and an App sends
 * only under an ID registered on this device. A payload for an ID nobody
 * registered is dropped (its receipt still goes, as for any message).
 *
 * Nothing of a payload, no App ID per contact and no size per contact is
 * logged (test builds log a hash for the lab).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SG_APP_PAYLOAD_H
#define SG_APP_PAYLOAD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SG_APP_ID_MAX           48      /* characters, without the NUL */
#define SG_APP_PAYLOAD_MAX      9885    /* bytes one payload carries (sent) */
#define SG_APP_PAYLOAD_RX_MAX   12288   /* bytes a received payload may have */
#define SG_APP_ROUTES_MAX       8       /* registered App IDs */

typedef enum {
    SG_APP_PAY_OK = 0,              /* registered; or queued for the App Task */
    SG_APP_PAY_E_TOO_LARGE = -1,    /* over SG_APP_PAYLOAD_MAX: nothing queued */
    SG_APP_PAY_E_NOT_READY = -2,    /* no such contact, or its connection is not complete */
    SG_APP_PAY_E_QUEUE_FULL = -3,   /* SG_APP_PAY_QUEUE_MAX wait: try again */
    SG_APP_PAY_E_ARG = -4,          /* a malformed App ID, no data, no route ops */
    SG_APP_PAY_E_NO_MEMORY = -5,
    SG_APP_PAY_E_NO_ROUTE = -6,     /* send: the App ID is not registered on this device */
    SG_APP_PAY_E_TAKEN = -7,        /* register: the App ID is registered already */
    SG_APP_PAY_E_FULL = -8,         /* register: SG_APP_ROUTES_MAX are registered */
} sg_app_pay_err_t;

#define SG_APP_PAY_QUEUE_MAX    4

/** What became of a payload this device sent (on_status) */
typedef enum {
    SG_APP_PAY_SENT = 0,            /* the contact's relay took it */
    SG_APP_PAY_FAILED,              /* not sent: no connection, offline, refused;
                                     * it is not kept (the App decides on a retry) */
} sg_app_pay_status_t;

typedef struct {
    /* a payload of the route's App ID from contact slot; data is valid only
     * during the call (copy what is kept). Called on the core's App Task:
     * do not block, do not call into the UI toolkit. */
    void (*on_payload)(int slot, const uint8_t *data, size_t len, void *ctx);
    /* the result of sg_app_payload_send's seq; optional (NULL) */
    void (*on_status)(int slot, uint32_t seq, sg_app_pay_status_t st, void *ctx);
    void *ctx;
} sg_app_route_t;

/** Register the route of app_id (the ops are copied). Any task.
 *  SG_APP_PAY_OK, _E_ARG, _E_TAKEN or _E_FULL. */
int sg_app_route_register(const char *app_id, const sg_app_route_t *route);

/** Remove the route of app_id (nothing if none). Any task; returns once no
 *  call into the route runs or will start (so never from inside the
 *  route's own on_payload or on_status: that would wait for itself). */
void sg_app_route_unregister(const char *app_id);

/** True if app_id has a route now */
bool sg_app_route_registered(const char *app_id);

/** Send len bytes (1..SG_APP_PAYLOAD_MAX) to contact slot as app_id's
 *  payload. Copies the bytes; any task. SG_APP_PAY_OK: queued, *seq (if not
 *  NULL) is the number on_status will name (never 0); otherwise
 *  SG_APP_PAY_E_TOO_LARGE, _E_NOT_READY (no such contact or not connected),
 *  _E_NO_ROUTE, _E_QUEUE_FULL, _E_ARG, _E_NO_MEMORY, and nothing is kept.
 *  The App Task sends it on its next turn; without a relay connection it
 *  fails (on_status SG_APP_PAY_FAILED) and is not kept. */
int sg_app_payload_send(int slot, const char *app_id, const uint8_t *data, size_t len, uint32_t *seq);

/** A short English name of a result, for logs and tests */
const char *sg_app_pay_err_name(int rc);

#ifdef __cplusplus
}
#endif

#endif /* SG_APP_PAYLOAD_H */
