/**
 * SimpleGo - xftp_policy.c
 * Which XFTP servers files may come from without asking (sg_xftp.h)
 *
 * Allowed without a question: every server in Tor mode (the apps do not
 * ask then either, chat Library/Internal.hs 859-866), the device's own
 * servers (CONFIG_SIMPLEGO_XFTP_OWN_SERVERS), the XFTP presets of the
 * operators the profile's relays belong to (SimpleX Chat, Flux), and the
 * servers the user approved for this profile.
 *
 * A server matches a known one only with the same key hash, the same port
 * and hosts that are all among the known one's hosts: a description cannot
 * borrow a preset's key hash to make the device connect to another host.
 * An approval is stored as SHA-256 over key hash, port and the host list,
 * in the profile's sealed records (key "xftp_ok"), so it goes with the
 * profile.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "xftp_policy.h"

#include <string.h>
#include "sodium.h"

#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#include "simplego_core.h"
#endif

#ifndef CONFIG_SIMPLEGO_XFTP_OWN_SERVERS
#define CONFIG_SIMPLEGO_XFTP_OWN_SERVERS ""
#endif

/* simplexmq src/Simplex/FileTransfer/Client/Presets.hs (76c2bd11) and
 * simplex-chat src/Simplex/Chat/Operators/Presets.hs (v7.1.5) */
typedef struct { uint8_t op; const char *addr; } preset_t;
static const preset_t PRESETS[] = {
    { XFTP_OP_SIMPLEX, "xftp://da1aH3nOT-9G8lV7bWamhxpDYdJ1xmW7j3JpGaDR5Ug=@xftp1.simplex.im,blisztokwh6alt5oem45f2eksm2xdowxszmhjesntcyolmhutoon7sid.onion" },
    { XFTP_OP_SIMPLEX, "xftp://5vog2Imy1ExJB_7zDZrkV1KDWi96jYFyy9CL6fndBVw=@xftp2.simplex.im,jk6jybnel5hin2am5omd7g3hyvb4tfkyl7ea4vx5ldi7gpvz5ogqtcqd.onion" },
    { XFTP_OP_SIMPLEX, "xftp://PYa32DdYNFWi0uZZOprWQoQpIk5qyjRJ3EF7bVpbsn8=@xftp3.simplex.im,pqhchr4bpkzef5wra4hnmzvppn5j5mjrpzkh5ixx6mhylnxxd6lmwnad.onion" },
    { XFTP_OP_SIMPLEX, "xftp://k_GgQl40UZVV0Y4BX9ZTyMVqX5ZewcLW0waQIl7AYDE=@xftp4.simplex.im,q2lrjgiyo2efyweksavwxh3dlsrxetaxjztde2x5nateugrtrwzvmdid.onion" },
    { XFTP_OP_SIMPLEX, "xftp://-bIo6o8wuVc4wpZkZD3tH-rCeYaeER_0lz1ffQcSJDs=@xftp5.simplex.im,2kikdbdhlrluburwt6q6rnoxvezcm2ifx2hj463jlunkeftlzm7hf3qd.onion" },
    { XFTP_OP_SIMPLEX, "xftp://6nSvtY9pJn6PXWTAIMNl95E1Kk1vD7FM2TeOA64CFLg=@xftp6.simplex.im,tg3fmu6houq7vfqlsipm2qqzhtpgxesnuydqozx3khojxydhs53sbbyd.onion" },
    { XFTP_OP_FLUX, "xftp://92Sctlc09vHl_nAqF2min88zKyjdYJ9mgxRCJns5K2U=@xftp1.simplexonflux.com,apl3pumq3emwqtrztykyyoomdx4dg6ysql5zek2bi3rgznz7ai3odkid.onion" },
    { XFTP_OP_FLUX, "xftp://YBXy4f5zU1CEhnbbCzVWTNVNsaETcAGmYqGNxHntiE8=@xftp2.simplexonflux.com,c5jjecisncnngysah3cz2mppediutfelco4asx65mi75d44njvua3xid.onion" },
    { XFTP_OP_FLUX, "xftp://ARQO74ZSvv2OrulRF3CdgwPz_AMy27r0phtLSq5b664=@xftp3.simplexonflux.com,dc4mohiubvbnsdfqqn7xhlhpqs5u4tjzp7xpz6v6corwvzvqjtaqqiqd.onion" },
    { XFTP_OP_FLUX, "xftp://ub2jmAa9U0uQCy90O-fSUNaYCj6sdhl49Jh3VpNXP58=@xftp4.simplexonflux.com,4qq5pzier3i4yhpuhcrhfbl6j25udc4czoyascrj4yswhodhfwev3nyd.onion" },
    { XFTP_OP_FLUX, "xftp://Rh19D5e4Eez37DEE9hAlXDB3gZa1BdFYJTPgJWPO9OI=@xftp5.simplexonflux.com,q7itltdn32hjmgcqwhow4tay5ijetng3ur32bolssw32fvc5jrwvozad.onion" },
    { XFTP_OP_FLUX, "xftp://0AznwoyfX8Od9T_acp1QeeKtxUi676IBIiQjXVwbdyU=@xftp6.simplexonflux.com,upvzf23ou6nrmaf3qgnhd6cn3d74tvivlmz3p7wdfwq6fhthjrjiiqid.onion" },
};

static uint8_t s_approved[XFTP_APPROVED_MAX][32];
static int s_napproved;
static bool s_loaded;

/* host tests: replaced storage, operators and own servers */
static const xftp_policy_store_t *s_store;
static int s_ops_override = -1;
static const char *s_own_override;

void xftp_policy_set_store(const xftp_policy_store_t *st) { s_store = st; s_loaded = false; }
void xftp_policy_set_operators(int op_mask) { s_ops_override = op_mask; }
void xftp_policy_set_own(const char *list) { s_own_override = list; }

void xftp_policy_wipe(void)
{
    sodium_memzero(s_approved, sizeof(s_approved));
    s_napproved = 0;
    s_loaded = false;
}

static int ops_used(void)
{
    if (s_ops_override >= 0) return s_ops_override;
    int mask = 0;
#ifdef ESP_PLATFORM
    int n = smp_servers_count();
    for (int i = 0; i < n; i++) {
        smp_server_t *s = smp_servers_get(i);
        if (!s || !s->enabled) continue;
        if (s->op == SMP_OP_SIMPLEX) mask |= XFTP_OP_SIMPLEX;
        if (s->op == SMP_OP_FLUX) mask |= XFTP_OP_FLUX;
    }
#endif
    return mask;
}

static bool host_in(const char *list, const char *h, size_t hl)
{
    const char *p = list;
    while (*p) {
        const char *e = strchr(p, ',');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        if (n == hl && memcmp(p, h, n) == 0) return true;
        p += n + (e ? 1 : 0);
    }
    return false;
}

/* srv names a subset of known's hosts, the same key hash and port */
static bool same_server(const xftp_server_t *srv, const xftp_server_t *known)
{
    if (sodium_memcmp(srv->key_hash, known->key_hash, 32) != 0 || srv->port != known->port)
        return false;
    const char *p = srv->hosts;
    while (*p) {
        const char *e = strchr(p, ',');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        if (!host_in(known->hosts, p, n)) return false;
        p += n + (e ? 1 : 0);
    }
    return true;
}

static bool in_list(const xftp_server_t *srv, const char *list)
{
    /* addresses separated by spaces */
    const char *p = list;
    while (p && *p) {
        while (*p == ' ') p++;
        const char *e = strchr(p, ' ');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        xftp_server_t k;
        if (n && xftp_server_parse(p, n, &k) == XFTP_D_OK && same_server(srv, &k)) return true;
        p += n;
    }
    return false;
}

bool xftp_policy_known(const xftp_server_t *srv)
{
    if (!srv) return false;
    if (in_list(srv, s_own_override ? s_own_override : CONFIG_SIMPLEGO_XFTP_OWN_SERVERS)) return true;
    int ops = ops_used();
    for (size_t i = 0; i < sizeof(PRESETS) / sizeof(PRESETS[0]); i++) {
        if (!(ops & PRESETS[i].op)) continue;
        xftp_server_t k;
        if (xftp_server_parse(PRESETS[i].addr, strlen(PRESETS[i].addr), &k) == XFTP_D_OK &&
            same_server(srv, &k))
            return true;
    }
    return false;
}

void xftp_policy_identity(const xftp_server_t *srv, uint8_t out[32])
{
    crypto_hash_sha256_state st;
    uint8_t port[2] = { (uint8_t)(srv->port >> 8), (uint8_t)srv->port };
    crypto_hash_sha256_init(&st);
    crypto_hash_sha256_update(&st, srv->key_hash, 32);
    crypto_hash_sha256_update(&st, port, 2);
    crypto_hash_sha256_update(&st, (const uint8_t *)srv->hosts, strlen(srv->hosts));
    crypto_hash_sha256_final(&st, out);
}

#ifdef ESP_PLATFORM
static bool esp_load(uint8_t *buf, size_t cap, size_t *len)
{
    return smp_storage_load_blob(XFTP_POLICY_KEY, buf, cap, len) == ESP_OK;
}
static bool esp_save(const uint8_t *buf, size_t len)
{
    return smp_storage_save_blob(XFTP_POLICY_KEY, buf, len) == ESP_OK;
}
static const xftp_policy_store_t ESP_STORE = { .load = esp_load, .save = esp_save };
#endif

static const xftp_policy_store_t *store(void)
{
#ifdef ESP_PLATFORM
    return s_store ? s_store : &ESP_STORE;
#else
    return s_store;
#endif
}

static void load(void)
{
    if (s_loaded) return;
    s_loaded = true;
    s_napproved = 0;
    const xftp_policy_store_t *st = store();
    size_t len = 0;
    if (!st || !st->load((uint8_t *)s_approved, sizeof(s_approved), &len)) return;
    if (len % 32 || len > sizeof(s_approved)) {
        sodium_memzero(s_approved, sizeof(s_approved));
        return;
    }
    s_napproved = (int)(len / 32);
}

bool xftp_policy_approved(const xftp_server_t *srv)
{
    if (!srv) return false;
    load();
    uint8_t id[32];
    xftp_policy_identity(srv, id);
    bool found = false;
    for (int i = 0; i < s_napproved; i++) found |= sodium_memcmp(id, s_approved[i], 32) == 0;
    sodium_memzero(id, sizeof(id));
    return found;
}

bool xftp_policy_allowed(const xftp_server_t *srv, bool tor)
{
    if (!srv) return false;
    return tor || xftp_policy_known(srv) || xftp_policy_approved(srv);
}

int xftp_policy_approve(const xftp_server_t *srv)
{
    if (!srv) return -1;
    if (xftp_policy_known(srv) || xftp_policy_approved(srv)) return 0;
    const xftp_policy_store_t *st = store();
    if (!st) return -1;
    if (s_napproved >= XFTP_APPROVED_MAX) {
        /* the oldest approval goes */
        memmove(s_approved[0], s_approved[1], (XFTP_APPROVED_MAX - 1) * 32);
        s_napproved--;
    }
    xftp_policy_identity(srv, s_approved[s_napproved]);
    s_napproved++;
    if (!st->save((const uint8_t *)s_approved, (size_t)s_napproved * 32)) {
        s_napproved--;
        sodium_memzero(s_approved[s_napproved], 32);
        return -1;
    }
    return 0;
}

bool sg_xftp_allowed(const char *address, bool tor)
{
    xftp_server_t s;
    if (!address || xftp_server_parse(address, strlen(address), &s) != XFTP_D_OK) return false;
    return xftp_policy_allowed(&s, tor);
}

int sg_xftp_approve(const char *address)
{
    xftp_server_t s;
    if (!address || xftp_server_parse(address, strlen(address), &s) != XFTP_D_OK) return -1;
    return xftp_policy_approve(&s);
}
