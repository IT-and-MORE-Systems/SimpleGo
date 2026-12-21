/**
 * SimpleGo - sg_relay_addr.h
 * Phone 27c: an SMP server address an App gives (simplego_core_set_home_relay)
 * and what setting it as the home relay does
 *
 * No platform calls (util/sg_relay_addr.c): the host tests run both.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SG_RELAY_ADDR_H
#define SG_RELAY_ADDR_H

#include <stdbool.h>
#include <stdint.h>

#include "simplego_core.h"   /* sg_home_relay_result_t */

#define SG_RELAY_ADDR_TEXT_MAX  255   /* longest address taken */
#define SG_RELAY_DEFAULT_PORT   5223

typedef struct {
    char host[64];          /* lower case, NUL-terminated */
    uint16_t port;
    uint8_t key_hash[32];
} sg_relay_addr_t;

/** Parse "smp://KEYHASH@host[:port]" (simplego_core.h). SG_HOME_RELAY_SET
 *  and *out filled, or an SG_HOME_RELAY_ERR_* with *out zeroed. */
int sg_relay_addr_parse(const char *address, sg_relay_addr_t *out);

/** What the core knows when an App sets the home relay. */
typedef struct {
    bool loaded;            /* simplego_core_load() ran: contacts and servers are known */
    bool running;           /* simplego_core_run() started (connected or trying) */
    bool test_relay;        /* a build with CONFIG_SIMPLEGO_TEST_RELAY */
    bool rotation_active;   /* a queue rotation runs */
    int contacts;           /* active contacts: their queues are on the home relay */
    bool same_as_home;      /* host, port and key hash equal the home relay record */
    bool conflict;          /* the host is in the server list with another key hash or port */
    bool list_full;         /* not in the list and no room for it */
} sg_home_relay_state_t;

/** The result for that state (simplego_core.h): what the call does, or
 *  why it is refused. Checked in this order: test relay, not loaded, the
 *  same relay, a conflict, a rotation, a full list, then by contacts and
 *  whether the core runs. */
int sg_home_relay_plan(const sg_home_relay_state_t *st);

#endif /* SG_RELAY_ADDR_H */
