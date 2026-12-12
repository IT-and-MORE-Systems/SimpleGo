/**
 * SimpleGo - xftp_usage.c
 * Which file servers files were loaded from, and how many (sg_relays.h)
 *
 * One sealed record of the open profile: per server its public address
 * and a count. No file names, contacts or times.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "sg_relays.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sodium.h"

#include "simplego_core.h"
#include "smp_storage.h"
#include "xftp_policy.h"
#include "xftp_rx.h"

#define USAGE_KEY       "xftp_used"
#define USAGE_VERSION   1
#define FILE_SERVERS_PER_FILE 8

typedef struct {
    uint8_t key_hash[32];
    char host[64];
    char onion_host[64];
    uint16_t port;
    uint16_t pad;
    uint32_t received;
} usage_rec_t;

typedef struct {
    uint8_t version, count, pad[2];
    usage_rec_t e[SG_FILE_SERVERS_MAX];
} usage_t;

static usage_t *load(void)
{
    usage_t *u = calloc(1, sizeof(*u));
    if (!u) return NULL;
    size_t len = 0;
    if (smp_storage_load_blob(USAGE_KEY, u, sizeof(*u), &len) != ESP_OK || len != sizeof(*u) ||
        u->version != USAGE_VERSION || u->count > SG_FILE_SERVERS_MAX) {
        memset(u, 0, sizeof(*u));
        u->version = USAGE_VERSION;
    }
    return u;
}

static void unload(usage_t *u)
{
    sodium_memzero(u, sizeof(*u));
    free(u);
}

/* "host1,host2": the first clearnet host and the first onion host */
static void split_hosts(const char *hosts, char *clear, char *onion, size_t cap)
{
    clear[0] = onion[0] = '\0';
    for (const char *p = hosts; *p;) {
        size_t n = strcspn(p, ",");
        bool is_onion = n > 6 && memcmp(p + n - 6, ".onion", 6) == 0;
        char *out = is_onion ? onion : clear;
        if (!out[0] && n < cap) {
            memcpy(out, p, n);
            out[n] = '\0';
        }
        p += n + (p[n] == ',');
    }
    if (!clear[0]) snprintf(clear, cap, "%s", onion);
}

void sg_file_servers_note(int rx_handle)
{
    xftp_server_t *s = calloc(FILE_SERVERS_PER_FILE, sizeof(*s));
    usage_t *u = s ? load() : NULL;
    int n = u ? xftp_rx_servers(rx_handle, s, FILE_SERVERS_PER_FILE) : 0;
    for (int i = 0; i < n; i++) {
        usage_rec_t r = { .port = s[i].port };
        memcpy(r.key_hash, s[i].key_hash, sizeof(r.key_hash));
        split_hosts(s[i].hosts, r.host, r.onion_host, sizeof(r.host));
        if (!r.host[0]) continue;
        int k = 0;
        while (k < u->count && !(u->e[k].port == r.port && memcmp(u->e[k].key_hash, r.key_hash, 32) == 0 &&
                                 strcmp(u->e[k].host, r.host) == 0))
            k++;
        if (k == u->count) {
            if (u->count < SG_FILE_SERVERS_MAX) {
                u->count++;
            } else {
                /* full: the one with the fewest files makes room */
                k = 0;
                for (int j = 1; j < u->count; j++)
                    if (u->e[j].received < u->e[k].received) k = j;
            }
            u->e[k] = r;
        }
        u->e[k].received++;
    }
    if (n > 0) smp_storage_save_blob(USAGE_KEY, u, sizeof(*u));
    if (u) unload(u);
    free(s);
}

int sg_file_servers_used(sg_file_server_t *out, int cap)
{
    if (!out || cap <= 0) return 0;
    usage_t *u = load();
    if (!u) return 0;
    int n = 0;
    for (int i = 0; i < u->count && n < cap; i++) {
        const usage_rec_t *r = &u->e[i];
        sg_file_server_t *o = &out[n];
        memset(o, 0, sizeof(*o));
        memcpy(o->host, r->host, sizeof(o->host) - 1);
        memcpy(o->onion_host, r->onion_host, sizeof(o->onion_host) - 1);
        o->port = r->port;
        memcpy(o->key_hash, r->key_hash, sizeof(o->key_hash));
        o->received = r->received;
        xftp_server_t x = { .port = r->port };
        memcpy(x.key_hash, r->key_hash, sizeof(x.key_hash));
        int op = xftp_policy_preset_op(&x);
        o->op = op == XFTP_OP_SIMPLEX ? SMP_OP_SIMPLEX : op == XFTP_OP_FLUX ? SMP_OP_FLUX : SMP_OP_CUSTOM;
        o->number = 1;
        for (int j = 0; j < n; j++) o->number += out[j].op == o->op;
        n++;
    }
    unload(u);
    return n;
}
