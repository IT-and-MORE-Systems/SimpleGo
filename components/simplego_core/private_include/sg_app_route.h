/**
 * SimpleGo - sg_app_route.h
 * Phone 27: the App payload routes (sg_app_payload.h): which App takes the
 * payloads of an App ID, and the delivery of a received one. Portable C:
 * the core gives the lock (sg_app_payload.c), the host test its own.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SG_APP_ROUTE_H
#define SG_APP_ROUTE_H

#include "sg_app_payload.h"

/* given by the core (or the host test): a short critical section, and a
 * short wait while a route's call runs */
void app_route_lock(void);
void app_route_unlock(void);
void app_route_yield(void);

int  app_route_add(const char *app_id, const sg_app_route_t *r);
void app_route_remove(const char *app_id);
bool app_route_has(const char *app_id);

/** The route of app_id, held (it is not removed before app_route_release);
 *  false if none */
bool app_route_hold(const char *app_id, sg_app_route_t *out, int *handle);
void app_route_release(int handle);

/** A received payload: base64 (n characters) decoded into buf (cap bytes)
 *  and given to the App that registered app_id. 0 delivered, -1 no route,
 *  -2 malformed or over cap (nothing delivered). */
int app_route_deliver(int slot, const char *app_id, const char *b64, size_t n, uint8_t *buf, size_t cap);

/** Forget every route (the core resets) */
void app_route_clear(void);

#endif /* SG_APP_ROUTE_H */
