/**
 * SimpleGo - sg_app_route.c
 * Phone 27: App payload routes (see sg_app_route.h). No logging here: an
 * App ID per contact or a size per contact is never written to the log.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "sg_app_route.h"
#include "smp_chat.h"

#include <string.h>

typedef struct {
    char id[SG_APP_ID_MAX + 1];     /* "" free */
    sg_app_route_t r;
    int busy;                       /* calls into the route that run now */
} route_t;

static route_t s_routes[SG_APP_ROUTES_MAX];

static int find(const char *id)
{
    for (int i = 0; i < SG_APP_ROUTES_MAX; i++)
        if (s_routes[i].id[0] && strcmp(s_routes[i].id, id) == 0) return i;
    return -1;
}

int app_route_add(const char *app_id, const sg_app_route_t *r)
{
    if (!smp_chat_app_id_ok(app_id) || !r || !r->on_payload) return SG_APP_PAY_E_ARG;
    int rc = SG_APP_PAY_E_FULL;
    app_route_lock();
    if (find(app_id) >= 0) {
        rc = SG_APP_PAY_E_TAKEN;
    } else {
        for (int i = 0; i < SG_APP_ROUTES_MAX; i++) {
            /* a slot whose last call still runs stays taken until it ends */
            if (s_routes[i].id[0] || s_routes[i].busy) continue;
            memcpy(s_routes[i].id, app_id, strlen(app_id) + 1);
            s_routes[i].r = *r;
            rc = SG_APP_PAY_OK;
            break;
        }
    }
    app_route_unlock();
    return rc;
}

void app_route_remove(const char *app_id)
{
    if (!app_id) return;
    int i;
    app_route_lock();
    i = find(app_id);
    if (i >= 0) s_routes[i].id[0] = '\0';      /* no new call starts */
    app_route_unlock();
    if (i < 0) return;
    for (;;) {                                  /* the call that runs ends */
        app_route_lock();
        int busy = s_routes[i].busy;
        if (!busy && !s_routes[i].id[0]) memset(&s_routes[i].r, 0, sizeof(s_routes[i].r));
        app_route_unlock();
        if (!busy) return;
        app_route_yield();
    }
}

bool app_route_has(const char *app_id)
{
    if (!app_id) return false;
    app_route_lock();
    bool has = find(app_id) >= 0;
    app_route_unlock();
    return has;
}

bool app_route_hold(const char *app_id, sg_app_route_t *out, int *handle)
{
    if (!app_id || !out || !handle) return false;
    app_route_lock();
    int i = find(app_id);
    if (i >= 0) {
        s_routes[i].busy++;
        *out = s_routes[i].r;
        *handle = i;
    }
    app_route_unlock();
    return i >= 0;
}

void app_route_release(int handle)
{
    if (handle < 0 || handle >= SG_APP_ROUTES_MAX) return;
    app_route_lock();
    if (s_routes[handle].busy > 0) s_routes[handle].busy--;
    app_route_unlock();
}

int app_route_deliver(int slot, const char *app_id, const char *b64, size_t n, uint8_t *buf, size_t cap)
{
    if (!smp_chat_app_id_ok(app_id) || !b64 || !buf) return -2;
    sg_app_route_t r;
    int h;
    if (!app_route_hold(app_id, &r, &h)) return -1;
    int len = smp_chat_b64_decode(b64, n, buf, cap);
    if (len < 0) {
        app_route_release(h);
        return -2;
    }
    r.on_payload(slot, buf, (size_t)len, r.ctx);
    app_route_release(h);
    return 0;
}

void app_route_clear(void)
{
    app_route_lock();
    memset(s_routes, 0, sizeof(s_routes));
    app_route_unlock();
}
