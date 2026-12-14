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
 * with the day it was given and the server's first host (Settings shows
 * them), in the profile's sealed records (key "xftp_ok"), so it goes with
 * the profile:
 *   'T' '2' | per approval: identity (32) | since (i64 LE) | host (u8 + bytes)
 * The record of 18a (identities only, 32 bytes each) is read as well.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "xftp_policy.h"

#include <string.h>
#include <time.h>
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
static int64_t s_since[XFTP_APPROVED_MAX];
static char s_host[XFTP_APPROVED_MAX][SG_XFTP_HOST_MAX];
static int s_napproved;
static bool s_loaded;

#define REC_MAX (2 + XFTP_APPROVED_MAX * (32 + 8 + 1 + SG_XFTP_HOST_MAX))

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
    sodium_memzero(s_since, sizeof(s_since));
    sodium_memzero(s_host, sizeof(s_host));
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

int xftp_policy_ops_used(void)
{
    return ops_used();
}

int xftp_policy_upload_servers(xftp_server_t *out, int cap)
{
    if (!out || cap <= 0) return 0;
    int n = 0;
    /* the device's own servers, if it has any: only those */
    const char *p = s_own_override ? s_own_override : CONFIG_SIMPLEGO_XFTP_OWN_SERVERS;
    while (p && *p && n < cap) {
        while (*p == ' ') p++;
        const char *e = strchr(p, ' ');
        size_t k = e ? (size_t)(e - p) : strlen(p);
        if (k && xftp_server_parse(p, k, &out[n]) == XFTP_D_OK) n++;
        p += k;
    }
    if (n) return n;
    /* else the presets of the operators the profile's relays belong to,
     * as the apps' default file servers (SimpleX's when none is known) */
    int ops = ops_used();
    if (!(ops & (XFTP_OP_SIMPLEX | XFTP_OP_FLUX))) ops = XFTP_OP_SIMPLEX;
    for (size_t i = 0; i < sizeof(PRESETS) / sizeof(PRESETS[0]) && n < cap; i++) {
        if (!(ops & PRESETS[i].op)) continue;
        if (xftp_server_parse(PRESETS[i].addr, strlen(PRESETS[i].addr), &out[n]) == XFTP_D_OK) n++;
    }
    return n;
}

int xftp_policy_preset_op(const xftp_server_t *srv)
{
    for (size_t i = 0; srv && i < sizeof(PRESETS) / sizeof(PRESETS[0]); i++) {
        xftp_server_t k;
        if (xftp_server_parse(PRESETS[i].addr, strlen(PRESETS[i].addr), &k) == XFTP_D_OK &&
            sodium_memcmp(srv->key_hash, k.key_hash, 32) == 0 && srv->port == k.port)
            return PRESETS[i].op;
    }
    return 0;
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
    static uint8_t buf[REC_MAX];
    if (!st || !st->load(buf, sizeof(buf), &len) || len > sizeof(buf)) return;
    if (len >= 2 && buf[0] == 'T' && buf[1] == '2') {
        size_t p = 2;
        while (p < len && s_napproved < XFTP_APPROVED_MAX) {
            if (p + 32 + 8 + 1 > len) break;
            int i = s_napproved;
            memcpy(s_approved[i], buf + p, 32);
            p += 32;
            uint64_t t = 0;
            for (int k = 7; k >= 0; k--) t = (t << 8) | buf[p + (size_t)k];
            s_since[i] = (int64_t)t;
            p += 8;
            size_t hl = buf[p++];
            if (hl >= SG_XFTP_HOST_MAX || p + hl > len) break;
            memcpy(s_host[i], buf + p, hl);
            s_host[i][hl] = '\0';
            p += hl;
            s_napproved++;
        }
        if (p != len) {
            /* damaged: none of it */
            xftp_policy_wipe();
            s_loaded = true;
        }
    } else if (len % 32 == 0 && len <= XFTP_APPROVED_MAX * 32) {
        /* 18a: identities only */
        s_napproved = (int)(len / 32);
        for (int i = 0; i < s_napproved; i++) memcpy(s_approved[i], buf + 32 * (size_t)i, 32);
    }
    sodium_memzero(buf, sizeof(buf));
}

static bool save(void)
{
    const xftp_policy_store_t *st = store();
    if (!st) return false;
    static uint8_t buf[REC_MAX];
    size_t p = 0;
    buf[p++] = 'T';
    buf[p++] = '2';
    for (int i = 0; i < s_napproved; i++) {
        memcpy(buf + p, s_approved[i], 32);
        p += 32;
        for (int k = 0; k < 8; k++) buf[p++] = (uint8_t)((uint64_t)s_since[i] >> (8 * k));
        size_t hl = strnlen(s_host[i], SG_XFTP_HOST_MAX - 1);
        buf[p++] = (uint8_t)hl;
        memcpy(buf + p, s_host[i], hl);
        p += hl;
    }
    bool ok = st->save(buf, p);
    sodium_memzero(buf, sizeof(buf));
    return ok;
}

/* the first of a server's hosts (the one shown) */
static void first_host(const xftp_server_t *srv, char out[SG_XFTP_HOST_MAX])
{
    size_t n = strcspn(srv->hosts, ",");
    if (n > SG_XFTP_HOST_MAX - 1) n = SG_XFTP_HOST_MAX - 1;
    memcpy(out, srv->hosts, n);
    out[n] = '\0';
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
    if (!store()) return -1;
    if (s_napproved >= XFTP_APPROVED_MAX) {
        /* the oldest approval goes */
        memmove(s_approved[0], s_approved[1], (XFTP_APPROVED_MAX - 1) * 32);
        memmove(&s_since[0], &s_since[1], (XFTP_APPROVED_MAX - 1) * sizeof(s_since[0]));
        memmove(s_host[0], s_host[1], (XFTP_APPROVED_MAX - 1) * SG_XFTP_HOST_MAX);
        s_napproved--;
    }
    int i = s_napproved;
    xftp_policy_identity(srv, s_approved[i]);
    s_since[i] = (int64_t)time(NULL);
    first_host(srv, s_host[i]);
    s_napproved++;
    if (!save()) {
        s_napproved--;
        sodium_memzero(s_approved[i], 32);
        sodium_memzero(s_host[i], SG_XFTP_HOST_MAX);
        s_since[i] = 0;
        return -1;
    }
    return 0;
}

int xftp_policy_approvals(uint8_t *ops, int cap)
{
    load();
    for (int i = 0; i < s_napproved && i < cap; i++) {
        ops[i] = 0;
        size_t hl = strlen(s_host[i]);
        for (size_t k = 0; hl && k < sizeof(PRESETS) / sizeof(PRESETS[0]) && !ops[i]; k++) {
            xftp_server_t p;
            if (xftp_server_parse(PRESETS[k].addr, strlen(PRESETS[k].addr), &p) == XFTP_D_OK &&
                host_in(p.hosts, s_host[i], hl))
                ops[i] = PRESETS[k].op;
        }
    }
    return s_napproved;
}

static bool ends_with(const char *s, const char *tail)
{
    size_t a = strlen(s), b = strlen(tail);
    return a >= b && strcmp(s + a - b, tail) == 0;
}

int xftp_policy_approval_kind(int i)
{
    load();
    if (i < 0 || i >= s_napproved || !s_host[i][0]) return 0;
    const char *h = s_host[i];
    if (ends_with(h, ".simplex.im")) return 1;
    if (ends_with(h, ".simplexonflux.com")) return 2;
    if (ends_with(h, ".onion")) return 3;
    bool ip = true;
    for (const char *c = h; *c; c++) ip &= (*c >= '0' && *c <= '9') || *c == '.' || *c == ':' || *c == '[' || *c == ']';
    return ip ? 4 : 5;
}

int xftp_policy_host_approval(const xftp_server_t *srv)
{
    if (!srv) return -1;
    load();
    char h[SG_XFTP_HOST_MAX];
    first_host(srv, h);
    int r = -1;
    for (int i = 0; i < s_napproved && r < 0; i++)
        if (strcmp(h, s_host[i]) == 0) r = i;
    sodium_memzero(h, sizeof(h));
    return r;
}

int sg_xftp_trusted_list(sg_xftp_trusted_t *out, int cap)
{
    if (cap > 0 && !out) return -1;
    load();
    /* newest first */
    int n = 0;
    for (int i = s_napproved - 1; i >= 0 && n < cap; i--, n++) {
        memcpy(out[n].host, s_host[i], SG_XFTP_HOST_MAX);
        out[n].since = s_since[i];
    }
    return s_napproved;
}

int sg_xftp_trusted_remove(int index)
{
    load();
    if (index < 0 || index >= s_napproved || !store()) return -1;
    int i = s_napproved - 1 - index;     /* the list is newest first */
    uint8_t id[32], host[SG_XFTP_HOST_MAX];
    int64_t since = s_since[i];
    memcpy(id, s_approved[i], 32);
    memcpy(host, s_host[i], SG_XFTP_HOST_MAX);
    memmove(s_approved[i], s_approved[i + 1], (size_t)(s_napproved - 1 - i) * 32);
    memmove(&s_since[i], &s_since[i + 1], (size_t)(s_napproved - 1 - i) * sizeof(s_since[0]));
    memmove(s_host[i], s_host[i + 1], (size_t)(s_napproved - 1 - i) * SG_XFTP_HOST_MAX);
    s_napproved--;
    sodium_memzero(s_approved[s_napproved], 32);
    sodium_memzero(s_host[s_napproved], SG_XFTP_HOST_MAX);
    s_since[s_napproved] = 0;
    if (!save()) {
        /* put it back */
        memmove(s_approved[i + 1], s_approved[i], (size_t)(s_napproved - i) * 32);
        memmove(&s_since[i + 1], &s_since[i], (size_t)(s_napproved - i) * sizeof(s_since[0]));
        memmove(s_host[i + 1], s_host[i], (size_t)(s_napproved - i) * SG_XFTP_HOST_MAX);
        memcpy(s_approved[i], id, 32);
        memcpy(s_host[i], host, SG_XFTP_HOST_MAX);
        s_since[i] = since;
        s_napproved++;
        return -1;
    }
    sodium_memzero(id, sizeof(id));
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
