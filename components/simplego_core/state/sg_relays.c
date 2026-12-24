/**
 * SimpleGo - sg_relays.c
 * The relays this profile uses (sg_relays.h)
 *
 * The home relay holds the queues; a contact's relay is in its stored
 * peer record. Nothing here logs a host.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "sg_relays.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>
#include "sodium.h"

#include "simplego_core.h"
#include "smp_contacts.h"
#include "smp_home_relay.h"
#include "smp_presets.h"
#include "smp_servers.h"
#include "smp_storage.h"
#include "smp_tasks.h"
#include "smp_types.h"

static bool zero_hash(const uint8_t h[32])
{
    return sodium_is_zero(h, 32);
}

/* appends the relay unless it is listed; the list's entry either way */
static void add_relay(sg_relay_use_t *out, int cap, int *n, const char *host, const char *onion,
                      uint16_t port, const uint8_t key_hash[32], bool home)
{
    /* the host a connection over Tor uses (smp_relay_host) */
    if (!onion || !onion[0]) onion = smp_relay_second_host(host, key_hash);
    for (int i = 0; i < *n; i++) {
        sg_relay_use_t *r = &out[i];
        bool same_key = !zero_hash(key_hash) && memcmp(r->key_hash, key_hash, 32) == 0;
        if (r->port != port || (!same_key && strcasecmp(r->host, host) != 0)) continue;
        if (!r->onion_host[0] && onion) snprintf(r->onion_host, sizeof(r->onion_host), "%s", onion);
        if (zero_hash(r->key_hash)) memcpy(r->key_hash, key_hash, 32);
        return;
    }
    if (*n >= cap) return;
    sg_relay_use_t *r = &out[(*n)++];
    memset(r, 0, sizeof(*r));
    snprintf(r->host, sizeof(r->host), "%s", host);
    if (onion) snprintf(r->onion_host, sizeof(r->onion_host), "%s", onion);
    r->port = port;
    memcpy(r->key_hash, key_hash, 32);
    smp_server_t *s = smp_servers_find_by_host(host);
    r->op = s ? s->op : SMP_OP_CUSTOM;
    r->home = home;
    r->subscribed = -1;
    r->answer_ms = -1;
    r->number = 1;
    for (int i = 0; i < *n - 1; i++) r->number += out[i].op == r->op;
}

int sg_relays_used(sg_relay_use_t *out, int cap)
{
    int n = 0;
    if (!out || cap <= 0) return 0;
    if (home_relay.host[0]) {
        add_relay(out, cap, &n, home_relay.host, NULL, home_relay.port ? home_relay.port : 5223,
                  home_relay.key_hash, true);
        if (smp_relay_link() == SG_RELAY_LINK_ONLINE) {
            out[0].subscribed = smp_sub_live_count();
            out[0].answer_ms = smp_relay_answer_ms();
        }
    }
    for (int i = 0; i < MAX_CONTACTS && contacts_db.contacts; i++) {
        if (!contacts_db.contacts[i].active) continue;
        char key[12];
        snprintf(key, sizeof(key), "peer_%02x", i);
        peer_queue_t p;
        memset(&p, 0, sizeof(p));
        size_t len = 0;
        if (smp_storage_load_blob(key, &p, sizeof(p), &len) == ESP_OK && len >= PEER_QUEUE_V1_SIZE &&
            p.valid && p.host[0]) {
            p.host[sizeof(p.host) - 1] = '\0';
            p.onion_host[sizeof(p.onion_host) - 1] = '\0';
            add_relay(out, cap, &n, p.host, p.onion_host, p.port > 0 ? (uint16_t)p.port : 5223,
                      p.key_hash, false);
        }
        sodium_memzero(&p, sizeof(p));
    }
    return n;
}

bool sg_server_address(bool files, const char *host, const char *onion_host, uint16_t port,
                       const uint8_t key_hash[32], char *out, size_t cap)
{
    if (!host || !host[0] || !out || !cap) return false;
    char hash[48] = "";
    if (key_hash && !zero_hash(key_hash))
        sodium_bin2base64(hash, sizeof(hash), key_hash, 32, sodium_base64_VARIANT_URLSAFE);
    bool onion = onion_host && onion_host[0] && strcasecmp(onion_host, host) != 0;
    char p[8] = "";
    if (port && port != (files ? 443 : 5223)) snprintf(p, sizeof(p), ":%u", (unsigned)port);
    int n = snprintf(out, cap, "%s://%s%s%s%s%s%s", files ? "xftp" : "smp", hash, hash[0] ? "@" : "", host,
                     onion ? "," : "", onion ? onion_host : "", p);
    return n > 0 && (size_t)n < cap;
}
