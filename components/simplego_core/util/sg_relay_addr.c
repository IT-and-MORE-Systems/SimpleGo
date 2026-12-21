/**
 * SimpleGo - sg_relay_addr.c
 * Phone 27c: an SMP server address an App gives, and what setting it as
 * the home relay does (see sg_relay_addr.h)
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "sg_relay_addr.h"

#include <string.h>

/* base64 value of c (URL and standard alphabet), -1 for any other byte */
static int b64v(unsigned char c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '-' || c == '+') return 62;
    if (c == '_' || c == '/') return 63;
    return -1;
}

/* 32 bytes from exactly 43 characters (or 44 with one "=" at the end);
 * the unused low bits of the last character must be zero (one spelling) */
static bool key_hash_decode(const char *s, size_t n, uint8_t out[32])
{
    if (n == 44 && s[43] == '=') n = 43;
    if (n != 43) return false;
    uint32_t acc = 0;
    int bits = 0;
    size_t o = 0;
    for (size_t i = 0; i < n; i++) {
        int v = b64v((unsigned char)s[i]);
        if (v < 0) return false;
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (o < 32) out[o++] = (uint8_t)(acc >> bits);
            acc &= (1u << bits) - 1u;
        }
    }
    return o == 32 && bits == 2 && acc == 0;
}

static bool is_digit(char c) { return c >= '0' && c <= '9'; }

/* A DNS name or an IPv4 address: letters, digits, '-' and '.', labels of
 * 1..63 that neither start nor end with '-'. A name of digits and dots
 * only must be a whole IPv4 address (four numbers 0..255). */
static bool host_ok(const char *h, size_t n)
{
    if (n == 0 || n > 63) return false;
    bool numeric = true;
    size_t label = 0;
    int labels = 0;
    for (size_t i = 0; i <= n; i++) {
        char c = i < n ? h[i] : '.';
        if (c == '.') {
            if (label == 0) return false;
            if (h[i - 1] == '-' || h[i - label] == '-') return false;
            labels++;
            label = 0;
            continue;
        }
        bool alpha = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
        if (!alpha && !is_digit(c) && c != '-') return false;
        if (!is_digit(c)) numeric = false;
        label++;
    }
    if (!numeric) return true;
    if (labels != 4) return false;
    unsigned v = 0, digits = 0;
    for (size_t i = 0; i <= n; i++) {
        if (i == n || h[i] == '.') {
            if (digits > 3 || v > 255) return false;
            v = 0;
            digits = 0;
        } else {
            v = v * 10 + (unsigned)(h[i] - '0');
            digits++;
        }
    }
    return true;
}

static bool ends_with_onion(const char *h, size_t n)
{
    static const char sfx[] = ".onion";
    const size_t k = sizeof(sfx) - 1;
    if (n < k) return false;
    for (size_t i = 0; i < k; i++) {
        char c = h[n - k + i];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        if (c != sfx[i]) return false;
    }
    return true;
}

int sg_relay_addr_parse(const char *address, sg_relay_addr_t *out)
{
    if (!out) return SG_HOME_RELAY_ERR_ARG;
    memset(out, 0, sizeof(*out));
    if (!address) return SG_HOME_RELAY_ERR_ARG;
    size_t len = strnlen(address, SG_RELAY_ADDR_TEXT_MAX + 1);
    if (len == 0 || len > SG_RELAY_ADDR_TEXT_MAX) return SG_HOME_RELAY_ERR_ARG;
    if (strncmp(address, "smp://", 6) != 0) return SG_HOME_RELAY_ERR_SCHEME;

    const char *auth = address + 6;
    const char *at = strchr(auth, '@');
    if (!at || at == auth) return SG_HOME_RELAY_ERR_KEY_HASH;
    const char *colon = memchr(auth, ':', (size_t)(at - auth));
    if (colon) return SG_HOME_RELAY_ERR_UNSUPPORTED;          /* KEYHASH:PASSWORD */
    if (!key_hash_decode(auth, (size_t)(at - auth), out->key_hash)) {
        memset(out, 0, sizeof(*out));
        return SG_HOME_RELAY_ERR_KEY_HASH;
    }

    const char *host = at + 1;
    size_t hn = strcspn(host, ":,");
    if (host[hn] == ',') {                                     /* a second host */
        memset(out, 0, sizeof(*out));
        return SG_HOME_RELAY_ERR_UNSUPPORTED;
    }
    if (hn > 0 && ends_with_onion(host, hn)) {                 /* onion: Tor only */
        memset(out, 0, sizeof(*out));
        return SG_HOME_RELAY_ERR_UNSUPPORTED;
    }
    if (!host_ok(host, hn)) {
        memset(out, 0, sizeof(*out));
        return SG_HOME_RELAY_ERR_HOST;
    }
    for (size_t i = 0; i < hn; i++) {
        char c = host[i];
        out->host[i] = (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
    }
    out->host[hn] = '\0';

    out->port = SG_RELAY_DEFAULT_PORT;
    if (host[hn] == ':') {
        const char *p = host + hn + 1;
        size_t pn = strlen(p);
        unsigned long v = 0;
        bool ok = pn >= 1 && pn <= 5;
        for (size_t i = 0; ok && i < pn; i++) {
            if (!is_digit(p[i])) ok = false;
            else v = v * 10 + (unsigned long)(p[i] - '0');
        }
        if (!ok || v == 0 || v > 65535) {
            memset(out, 0, sizeof(*out));
            return SG_HOME_RELAY_ERR_PORT;
        }
        out->port = (uint16_t)v;
    }
    return SG_HOME_RELAY_SET;
}

int sg_home_relay_plan(const sg_home_relay_state_t *st)
{
    if (!st) return SG_HOME_RELAY_ERR_ARG;
    if (st->test_relay) return SG_HOME_RELAY_ERR_TEST_RELAY;
    if (!st->loaded) return SG_HOME_RELAY_ERR_STATE;
    if (st->same_as_home) return SG_HOME_RELAY_UNCHANGED;
    if (st->conflict) return SG_HOME_RELAY_ERR_CONFLICT;
    if (st->rotation_active) return SG_HOME_RELAY_ERR_BUSY;
    if (st->list_full) return SG_HOME_RELAY_ERR_FULL;
    if (st->contacts > 0) return st->running ? SG_HOME_RELAY_ROTATING : SG_HOME_RELAY_ERR_STATE;
    return st->running ? SG_HOME_RELAY_NEXT_START : SG_HOME_RELAY_SET;
}
