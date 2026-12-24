/**
 * SimpleGo - smp_cmd.c
 * SMP command encoders and response decoders that depend on the
 * negotiated SMP version (see smp_cmd.h). Pure functions.
 *
 * Byte layouts: simplexmq protocol/simplex-messaging.md at v7.1.0
 * (SMP 15 to 23: "create", "queueIds", transmission, handshake, error
 * types) and at v7.0.1 (queue URI "q=m").
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "smp_cmd.h"
#include <stdio.h>
#include <string.h>

static const uint8_t ED25519_SPKI[12] = {
    0x30, 0x2a, 0x30, 0x05, 0x06, 0x03, 0x2b, 0x65, 0x70, 0x03, 0x21, 0x00
};
static const uint8_t X25519_SPKI[12] = {
    0x30, 0x2a, 0x30, 0x05, 0x06, 0x03, 0x2b, 0x65, 0x6e, 0x03, 0x21, 0x00
};

/* Small bounded writer: every put checks the remaining space. */
typedef struct {
    uint8_t *b;
    size_t cap;
    size_t n;
    bool err;
} wr_t;

static void put(wr_t *w, const void *src, size_t len) {
    if (w->err || len > w->cap - w->n) { w->err = true; return; }
    memcpy(w->b + w->n, src, len);
    w->n += len;
}

static void put_u8(wr_t *w, uint8_t v) { put(w, &v, 1); }

static void put_short(wr_t *w, const uint8_t *s, uint8_t len) {
    put_u8(w, len);
    if (len) put(w, s, len);
}

static void put_spki(wr_t *w, const uint8_t hdr[12], const uint8_t key[32]) {
    put_u8(w, SMP_SPKI_LEN);
    put(w, hdr, 12);
    put(w, key, 32);
}

static int done(const wr_t *w) {
    return w->err ? -1 : (int)w->n;
}

static void put_large(wr_t *w, const uint8_t *s, size_t len) {
    if (len > 0xFFFF) { w->err = true; return; }
    put_u8(w, (uint8_t)(len >> 8));
    put_u8(w, (uint8_t)len);
    if (len) put(w, s, len);
}

int smp_cmd_new_body_link(uint8_t *out, size_t cap,
                          const uint8_t corr_id[SMP_CORR_ID_LEN],
                          const uint8_t rcv_auth_ed25519[32],
                          const uint8_t rcv_dh_x25519[32],
                          uint16_t version, bool snd_secure,
                          const smp_new_link_t *link) {
    if (!out || !corr_id || !rcv_auth_ed25519 || !rcv_dh_x25519) return -1;
    if (link && (!snd_secure || !link->snd_id || link->snd_id_len == 0 ||
                 link->snd_id_len > SMP_QUEUE_ID_MAX ||
                 !link->enc_fixed || !link->enc_user)) return -1;
    wr_t w = { out, cap, 0, false };
    put_short(&w, corr_id, SMP_CORR_ID_LEN);
    put_u8(&w, 0);                          /* entityId: empty for NEW */
    put(&w, "NEW ", 4);
    put_spki(&w, ED25519_SPKI, rcv_auth_ed25519);
    put_spki(&w, X25519_SPKI, rcv_dh_x25519);
    put_u8(&w, '0');                        /* basicAuth: none */
    put_u8(&w, 'S');                        /* subscribeMode: subscribe */
    if (link) {
        put(&w, "1M1", 3);                  /* Just (QRMessaging (Just data)) */
        put_short(&w, link->snd_id, link->snd_id_len);
        put_large(&w, link->enc_fixed, link->enc_fixed_len);
        put_large(&w, link->enc_user, link->enc_user_len);
    } else if (snd_secure) {
        put(&w, "1M0", 3);                  /* Just (QRMessaging Nothing) */
    } else {
        put_u8(&w, '0');                    /* queueReqData: Nothing */
    }
    if (version >= SMP_VERSION_NTF_CREDS)
        put_u8(&w, '0');                    /* ntfCreds: Nothing */
    return done(&w);
}

int smp_cmd_new_body(uint8_t *out, size_t cap,
                     const uint8_t corr_id[SMP_CORR_ID_LEN],
                     const uint8_t rcv_auth_ed25519[32],
                     const uint8_t rcv_dh_x25519[32],
                     uint16_t version, bool snd_secure) {
    return smp_cmd_new_body_link(out, cap, corr_id, rcv_auth_ed25519, rcv_dh_x25519,
                                 version, snd_secure, NULL);
}

int smp_cmd_lkey_body(uint8_t *out, size_t cap,
                      const uint8_t corr_id[SMP_CORR_ID_LEN],
                      const uint8_t *link_id, uint8_t link_id_len,
                      const uint8_t sender_auth_ed25519[32]) {
    if (!out || !corr_id || !link_id || link_id_len == 0 ||
        link_id_len > SMP_QUEUE_ID_MAX || !sender_auth_ed25519) return -1;
    wr_t w = { out, cap, 0, false };
    put_short(&w, corr_id, SMP_CORR_ID_LEN);
    put_short(&w, link_id, link_id_len);
    put(&w, "LKEY ", 5);
    put_spki(&w, ED25519_SPKI, sender_auth_ed25519);
    return done(&w);
}

int smp_cmd_lget_body(uint8_t *out, size_t cap,
                      const uint8_t corr_id[SMP_CORR_ID_LEN],
                      const uint8_t *link_id, uint8_t link_id_len) {
    if (!out || !corr_id || !link_id || link_id_len == 0 ||
        link_id_len > SMP_QUEUE_ID_MAX) return -1;
    wr_t w = { out, cap, 0, false };
    put_short(&w, corr_id, SMP_CORR_ID_LEN);
    put_short(&w, link_id, link_id_len);
    put(&w, "LGET", 4);
    return done(&w);
}

int smp_cmd_parse_lnk(const uint8_t *cmd, int cmd_len, smp_lnk_t *out) {
    if (!cmd || !out || cmd_len < 4 || memcmp(cmd, "LNK ", 4) != 0) return -1;
    memset(out, 0, sizeof(*out));
    int p = 4;
    if (p >= cmd_len) return -1;
    int len = cmd[p++];
    if (len < 1 || len > SMP_QUEUE_ID_MAX || len > cmd_len - p) return -1;
    memcpy(out->snd_id, &cmd[p], (size_t)len);
    out->snd_id_len = (uint8_t)len;
    p += len;
    for (int f = 0; f < 2; f++) {
        if (cmd_len - p < 2) return -1;
        int n = (cmd[p] << 8) | cmd[p + 1];
        p += 2;
        if (n > cmd_len - p) return -1;
        if (f == 0) { out->enc_fixed = &cmd[p]; out->enc_fixed_len = (size_t)n; }
        else        { out->enc_user = &cmd[p];  out->enc_user_len = (size_t)n; }
        p += n;
    }
    return 0;
}

/* Maybe shortString at *p: '0', or '1' length bytes; copied to dst
 * (up to SMP_QUEUE_ID_MAX bytes) if dst is given. */
static int skip_maybe_short(const uint8_t *cmd, int cmd_len, int *p, bool *present,
                            uint8_t *dst, uint8_t *dst_len) {
    if (*p >= cmd_len) return -1;
    if (cmd[*p] == '0') { (*p)++; *present = false; return 0; }
    if (cmd[*p] != '1') return -1;
    (*p)++;
    if (*p >= cmd_len) return -1;
    int len = cmd[(*p)++];
    if (len > cmd_len - *p) return -1;
    if (dst) {
        if (len > SMP_QUEUE_ID_MAX) return -1;
        memcpy(dst, &cmd[*p], (size_t)len);
        *dst_len = (uint8_t)len;
    }
    *p += len;
    *present = true;
    return 0;
}

int smp_cmd_parse_ids(const uint8_t *cmd, int cmd_len, uint16_t version,
                      smp_ids_t *out) {
    if (!cmd || !out || cmd_len < 4 || memcmp(cmd, "IDS ", 4) != 0) return -1;
    memset(out, 0, sizeof(*out));
    int p = 4;

    /* rcvId, sndId: shortString, 1..24 bytes */
    for (int f = 0; f < 2; f++) {
        if (p >= cmd_len) return -1;
        int len = cmd[p++];
        if (len < 1 || len > SMP_QUEUE_ID_MAX || len > cmd_len - p) return -1;
        if (f == 0) { memcpy(out->rcv_id, &cmd[p], len); out->rcv_id_len = (uint8_t)len; }
        else        { memcpy(out->snd_id, &cmd[p], len); out->snd_id_len = (uint8_t)len; }
        p += len;
    }

    /* srvDhPublicKey: X25519 SPKI */
    if (p >= cmd_len) return -1;
    int dh_len = cmd[p++];
    if (dh_len != SMP_SPKI_LEN || dh_len > cmd_len - p) return -1;
    if (memcmp(&cmd[p], X25519_SPKI, 12) != 0) return -1;
    memcpy(out->srv_dh_public, &cmd[p + 12], 32);
    p += dh_len;

    /* queueMode: '0' | '1' ('M' | 'C') */
    if (p >= cmd_len) return -1;
    if (cmd[p] == '1') {
        if (p + 1 >= cmd_len || (cmd[p + 1] != 'M' && cmd[p + 1] != 'C')) return -1;
        out->queue_mode = (char)cmd[p + 1];
        p += 2;
    } else if (cmd[p] == '0') {
        p++;
    } else {
        return -1;
    }
    out->snd_secure = out->queue_mode == 'M';
    /* linkId */
    if (skip_maybe_short(cmd, cmd_len, &p, &out->has_link_id,
                         out->link_id, &out->link_id_len) != 0) return -1;
    /* serviceId */
    if (version >= SMP_VERSION_SERVICE &&
        skip_maybe_short(cmd, cmd_len, &p, &out->has_service_id, NULL, NULL) != 0) return -1;
    /* serverNtfCreds: notifierId srvNtfDh */
    if (version >= SMP_VERSION_NTF_CREDS) {
        if (p >= cmd_len) return -1;
        if (cmd[p] == '1') {
            p++;
            for (int f = 0; f < 2; f++) {
                if (p >= cmd_len) return -1;
                int len = cmd[p++];
                if (len > cmd_len - p) return -1;
                p += len;
            }
            out->has_ntf_creds = true;
        } else if (cmd[p] == '0') {
            p++;
        } else {
            return -1;
        }
    }
    return 0;
}

int smp_cmd_skey_body(uint8_t *out, size_t cap,
                      const uint8_t corr_id[SMP_CORR_ID_LEN],
                      const uint8_t *snd_id, uint8_t snd_id_len,
                      const uint8_t sender_auth_ed25519[32]) {
    if (!out || !corr_id || !snd_id || snd_id_len == 0 ||
        snd_id_len > SMP_QUEUE_ID_MAX || !sender_auth_ed25519) return -1;
    wr_t w = { out, cap, 0, false };
    put_short(&w, corr_id, SMP_CORR_ID_LEN);
    put_short(&w, snd_id, snd_id_len);
    put(&w, "SKEY ", 5);
    put_spki(&w, ED25519_SPKI, sender_auth_ed25519);
    return done(&w);
}

int smp_cmd_send_head(uint8_t *out, size_t cap,
                      const uint8_t corr_id[SMP_CORR_ID_LEN],
                      const uint8_t *snd_id, uint8_t snd_id_len,
                      bool notification) {
    if (!out || !corr_id ||
        !snd_id || snd_id_len == 0 || snd_id_len > SMP_QUEUE_ID_MAX) return -1;
    wr_t w = { out, cap, 0, false };
    put_short(&w, corr_id, SMP_CORR_ID_LEN);
    put_short(&w, snd_id, snd_id_len);
    put(&w, "SEND ", 5);
    put_u8(&w, notification ? 'T' : 'F');   /* msgFlags: notification */
    put_u8(&w, ' ');
    return done(&w);
}

int smp_cmd_authorized(uint8_t *out, size_t cap,
                       const uint8_t session_id[32],
                       const uint8_t *body, size_t body_len) {
    if (!out || !session_id || (!body && body_len)) return -1;
    wr_t w = { out, cap, 0, false };
    put_u8(&w, 32);
    put(&w, session_id, 32);
    put(&w, body, body_len);
    return done(&w);
}

int smp_cmd_transmission(uint8_t *out, size_t cap,
                         const uint8_t *sig, uint8_t sig_len,
                         const uint8_t *body, size_t body_len) {
    if (!out || (!sig && sig_len) || (!body && body_len)) return -1;
    wr_t w = { out, cap, 0, false };
    put_u8(&w, sig_len);
    if (sig_len) put(&w, sig, sig_len);
    put(&w, body, body_len);
    return done(&w);
}

int smp_cmd_wire_transmission(uint8_t *out, size_t cap,
                              const uint8_t *trans, size_t trans_len,
                              uint16_t version) {
    if (!out || !trans || trans_len < 1) return -1;
    size_t auth_end = 1 + (size_t)trans[0];
    if (auth_end > trans_len) return -1;
    wr_t w = { out, cap, 0, false };
    put(&w, trans, auth_end);
    if (trans[0] > 0 && version >= SMP_VERSION_SERVICE)
        put_u8(&w, '0');                    /* service signature: Nothing */
    put(&w, trans + auth_end, trans_len - auth_end);
    return done(&w);
}

int smp_cmd_client_hello(uint8_t *out, size_t cap, uint16_t version,
                         const uint8_t key_hash[32]) {
    if (!out || !key_hash) return -1;
    wr_t w = { out, cap, 0, false };
    put_u8(&w, (uint8_t)(version >> 8));
    put_u8(&w, (uint8_t)(version & 0xFF));
    put_short(&w, key_hash, 32);
    put_u8(&w, 'F');                        /* proxyServer: False */
    if (version >= SMP_VERSION_SERVICE)
        put_u8(&w, '0');                    /* clientService: Nothing */
    return done(&w);
}

bool smp_cmd_send_fits(size_t msg_body_len) {
    return msg_body_len <= SMP_MAX_SEND_BODY;
}

static bool is_word(const uint8_t *cmd, int cmd_len, const char *w) {
    int n = (int)strlen(w);
    return cmd_len == n && memcmp(cmd, w, (size_t)n) == 0;
}

static bool has_prefix(const uint8_t *cmd, int cmd_len, const char *w) {
    int n = (int)strlen(w);
    return cmd_len >= n && memcmp(cmd, w, (size_t)n) == 0;
}

smp_resp_kind_t smp_cmd_resp_kind(const uint8_t *cmd, int cmd_len) {
    if (!cmd || cmd_len <= 0) return SMP_RESP_UNKNOWN;
    if (is_word(cmd, cmd_len, "OK"))     return SMP_RESP_OK;
    if (has_prefix(cmd, cmd_len, "SOK ")) return SMP_RESP_SOK;
    if (has_prefix(cmd, cmd_len, "IDS ")) return SMP_RESP_IDS;
    if (has_prefix(cmd, cmd_len, "LNK ")) return SMP_RESP_LNK;
    if (has_prefix(cmd, cmd_len, "MSG ")) return SMP_RESP_MSG;
    if (is_word(cmd, cmd_len, "END"))    return SMP_RESP_END;
    if (is_word(cmd, cmd_len, "DELD"))   return SMP_RESP_DELD;
    if (has_prefix(cmd, cmd_len, "ERR ")) return SMP_RESP_ERR;
    if (is_word(cmd, cmd_len, "PONG"))   return SMP_RESP_PONG;
    return SMP_RESP_UNKNOWN;
}

bool smp_cmd_is_ok(const uint8_t *cmd, int cmd_len) {
    smp_resp_kind_t k = smp_cmd_resp_kind(cmd, cmd_len);
    if (k == SMP_RESP_OK) return true;
    /* "SOK " Maybe serviceId: '0', or '1' shortString */
    return k == SMP_RESP_SOK && cmd_len >= 5 && (cmd[4] == '0' || cmd[4] == '1');
}

/* Find "key": in s[0..n) and return the offset of its value, or -1. */
static int json_value(const uint8_t *s, int n, const char *key) {
    int kl = (int)strlen(key);
    for (int i = 0; i + kl + 3 <= n; i++) {
        if (s[i] == '"' && memcmp(s + i + 1, key, (size_t)kl) == 0 && s[i + 1 + kl] == '"') {
            int j = i + 2 + kl;
            while (j < n && s[j] == ' ') j++;
            if (j < n && s[j] == ':') {
                j++;
                while (j < n && s[j] == ' ') j++;
                return j;
            }
        }
    }
    return -1;
}

int smp_cmd_parse_err(const uint8_t *cmd, int cmd_len, smp_err_t *out) {
    if (!out) return -1;
    memset(out, 0, sizeof(*out));
    if (smp_cmd_resp_kind(cmd, cmd_len) != SMP_RESP_ERR) return -1;
    const uint8_t *e = cmd + 4;
    int n = cmd_len - 4;

    int t = 0;
    for (int i = 0; i < n && t < (int)sizeof(out->code) - 1 && e[i] >= 0x20 && e[i] < 0x7F; i++)
        out->code[t++] = (char)e[i];
    out->code[t] = '\0';

    if (has_prefix(e, n, "AUTH") && (n == 4 || e[4] == ' ')) {
        out->kind = SMP_ERR_AUTH;
    } else if (has_prefix(e, n, "QUOTA") && (n == 5 || e[5] == ' ')) {
        out->kind = SMP_ERR_QUOTA;
    } else if (has_prefix(e, n, "PROXY ")) {
        out->kind = SMP_ERR_PROXY;
    } else if (has_prefix(e, n, "BLOCKED ")) {
        out->kind = SMP_ERR_BLOCKED;
        const uint8_t *b = e + 8;
        int bn = n - 8;
        out->blocked_spam = has_prefix(b, bn, "reason=spam");
        int v = json_value(b, bn, "ttl");
        if (v >= 0 && v < bn && b[v] >= '0' && b[v] <= '9') {
            int64_t ttl = 0;
            for (int i = v; i < bn && b[i] >= '0' && b[i] <= '9' && ttl < (INT64_MAX / 10 - 9); i++)
                ttl = ttl * 10 + (b[i] - '0');
            out->has_ttl = true;
            out->ttl_s = ttl;
        }
    } else {
        out->kind = SMP_ERR_OTHER;
    }
    return 0;
}

int smp_cmd_priv_header_empty(uint8_t *out, size_t cap) {
    if (!out) return -1;
    wr_t w = { out, cap, 0, false };
    put_u8(&w, '_');
    return done(&w);
}

int smp_cmd_queue_info(uint8_t *out, size_t cap,
                       const char *host, const char *onion, int port,
                       const uint8_t key_hash[32],
                       const uint8_t *snd_id, uint8_t snd_id_len,
                       const uint8_t dh_x25519[32], bool sender_can_secure) {
    if (!out || !host || !key_hash || !snd_id || snd_id_len == 0 ||
        snd_id_len > SMP_QUEUE_ID_MAX || !dh_x25519 || port <= 0 || port > 65535) return -1;
    size_t host_len = strlen(host);
    size_t onion_len = onion ? strlen(onion) : 0;
    if (host_len == 0 || host_len > 255 || onion_len > 255) return -1;

    char port_str[6];
    int pl = 0;
    {   /* decimal port without printf (pure, also on the host) */
        char tmp[6];
        int v = port, t = 0;
        while (v > 0 && t < 5) { tmp[t++] = (char)('0' + v % 10); v /= 10; }
        while (t > 0) port_str[pl++] = tmp[--t];
    }

    wr_t w = { out, cap, 0, false };
    put_u8(&w, 0x00);
    put_u8(&w, SMP_CLIENT_VERSION_QUEUE_INFO);
    put_u8(&w, onion_len ? 2 : 1);                 /* hosts, the public one first */
    put_short(&w, (const uint8_t *)host, (uint8_t)host_len);
    if (onion_len) put_short(&w, (const uint8_t *)onion, (uint8_t)onion_len);
    put_short(&w, (const uint8_t *)port_str, (uint8_t)pl);
    put_short(&w, key_hash, 32);
    put_short(&w, snd_id, snd_id_len);
    put_spki(&w, X25519_SPKI, dh_x25519);
    if (sender_can_secure) put_u8(&w, 'M');       /* QueueMode QMMessaging */
    return done(&w);
}

static volatile bool s_onion_allowed;

void smp_set_onion_allowed(bool allowed) { s_onion_allowed = allowed; }
bool smp_onion_allowed(void) { return s_onion_allowed; }

bool smp_host_is_onion(const char *host, size_t len)
{
    static const char suf[] = ".onion";
    if (!host || len < sizeof(suf) - 1) return false;
    const char *t = host + len - (sizeof(suf) - 1);
    for (size_t i = 0; i < sizeof(suf) - 1; i++) {
        char c = t[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        if (c != suf[i]) return false;
    }
    return true;
}

void smp_hosts_add(smp_hosts_t *h, const char *host, size_t len)
{
    if (!h || !host || len == 0 || len >= SMP_HOST_MAX) return;
    char *dst = smp_host_is_onion(host, len) ? h->onion : h->clear;
    if (dst[0]) return;                       /* the first of its kind counts */
    memcpy(dst, host, len);
    dst[len] = '\0';
}

void smp_hosts_add_list(smp_hosts_t *h, const char *list, size_t len)
{
    size_t start = 0;
    for (size_t i = 0; list && i <= len; i++) {
        if (i == len || list[i] == ',') {
            smp_hosts_add(h, list + start, i - start);
            start = i + 1;
        }
    }
}

const char *smp_host_choose(const char *clear, const char *onion, bool tor_strict)
{
    if (clear && !clear[0]) clear = NULL;
    if (onion && !onion[0]) onion = NULL;
    if (clear && smp_host_is_onion(clear, strlen(clear))) {
        if (!onion) onion = clear;
        clear = NULL;
    }
    if (onion && !smp_host_is_onion(onion, strlen(onion))) onion = NULL;
    if (tor_strict && onion) return onion;
    return clear;
}

const char *smp_hosts_use(const smp_hosts_t *h)
{
    return h ? smp_host_choose(h->clear, h->onion, smp_onion_allowed()) : NULL;
}

int smp_uri_server(const char *uri, size_t len, smp_hosts_t *h, int *port)
{
    if (!uri || !h || !port) return -1;
    memset(h, 0, sizeof(*h));
    *port = 5223;
    if (len < 6 || memcmp(uri, "smp://", 6) != 0) return -1;
    const char *end = uri + len;
    const char *at = memchr(uri + 6, '@', len - 6);
    if (!at) return -1;
    const char *a = at + 1;
    const char *slash = a;
    while (slash < end && *slash != '/' && *slash != '#' && *slash != '?') slash++;
    size_t auth_len = (size_t)(slash - a);
    const char *colon = memchr(a, ':', auth_len);
    if (colon) {
        int p = 0;
        const char *q = colon + 1;
        if (q == slash) return -1;
        for (; q < slash; q++) {
            if (*q < '0' || *q > '9' || (p = p * 10 + (*q - '0')) > 65535) return -1;
        }
        if (p == 0) return -1;
        *port = p;
        auth_len = (size_t)(colon - a);
    }
    smp_hosts_add_list(h, a, auth_len);

    /* "srv=" of this queue's own query: up to a nested link */
    const char *qe = end;
    for (const char *s = slash; s + 6 <= end; s++) {
        if (memcmp(s, "smp://", 6) == 0 || (s + 8 <= end && memcmp(s, "simplex:", 8) == 0)) {
            qe = s;
            break;
        }
    }
    for (const char *s = slash; s + 4 <= qe; s++) {
        if ((s[-1] == '?' || s[-1] == '&') && memcmp(s, "srv=", 4) == 0) {
            const char *v = s + 4, *ve = v;
            while (ve < qe && *ve != '&' && *ve != '#' && *ve != ' ') ve++;
            smp_hosts_add_list(h, v, (size_t)(ve - v));
            break;
        }
    }
    return (h->clear[0] || h->onion[0]) ? 0 : -1;
}

int smp_cmd_parse_queue_info(const uint8_t *p, size_t n, smp_queue_info_t *out,
                             size_t *used) {
    if (!p || !out) return -1;
    memset(out, 0, sizeof(*out));
    size_t o = 0;
    if (n < 3) return -1;
    out->client_version = (uint16_t)((p[0] << 8) | p[1]);
    if (out->client_version < 2) return -1;      /* legacy server encoding */
    o = 2;

    /* every host is noted; the one to use is smp_hosts_use() */
    uint8_t hosts = p[o++];
    if (hosts == 0) return -1;
    for (uint8_t h = 0; h < hosts; h++) {
        if (o >= n) return -1;
        uint8_t hl = p[o++];
        if (hl == 0 || o + hl > n) return -1;
        smp_hosts_add(&out->hosts, (const char *)&p[o], hl);
        o += hl;
    }
    const char *use = smp_hosts_use(&out->hosts);
    if (use) snprintf(out->host, sizeof(out->host), "%s", use);
    if (!out->host[0]) return -1;

    /* port: decimal digits, empty for the default */
    if (o >= n) return -1;
    uint8_t pl = p[o++];
    if (pl > 5 || o + pl > n) return -1;
    uint32_t port = 0;
    for (uint8_t k = 0; k < pl; k++) {
        uint8_t c = p[o + k];
        if (c < '0' || c > '9') return -1;
        port = port * 10 + (uint32_t)(c - '0');
    }
    if (pl == 0) port = 5223;
    if (port == 0 || port > 65535) return -1;
    out->port = (uint16_t)port;
    o += pl;

    if (o >= n || p[o] != 32 || o + 1 + 32 > n) return -1;
    memcpy(out->key_hash, &p[o + 1], 32);
    o += 1 + 32;

    if (o >= n) return -1;
    uint8_t sl = p[o++];
    if (sl == 0 || sl > SMP_QUEUE_ID_MAX || o + sl > n) return -1;
    memcpy(out->snd_id, &p[o], sl);
    out->snd_id_len = sl;
    o += sl;

    if (o >= n || p[o] != 44 || o + 1 + 44 > n) return -1;
    if (memcmp(&p[o + 1], X25519_SPKI, 12) != 0) return -1;
    memcpy(out->dh_public, &p[o + 13], 32);
    o += 1 + 44;

    /* queueMode (client version 4) or sndSecure (version 3), if present */
    if (o < n) {
        switch (p[o]) {
        case 'M': case 'T': out->mode = 'M'; o++; break;
        case 'C': case 'F': out->mode = 'C'; o++; break;
        default: break;
        }
    }
    if (used) *used = o;
    return 0;
}

/* true if s[0..len) at position i starts query parameter "name=value",
 * i.e. is preceded by '?' or '&' and followed by '&', '#', ' ' or end. */
static bool param_at(const char *s, size_t len, size_t i, const char *nv) {
    size_t n = strlen(nv);
    if (i == 0 || (s[i - 1] != '?' && s[i - 1] != '&')) return false;
    if (n > len - i || memcmp(s + i, nv, n) != 0) return false;
    size_t e = i + n;
    return e == len || s[e] == '&' || s[e] == '#' || s[e] == ' ' || s[e] == '\0';
}

bool smp_uri_sender_can_secure(const char *uri, size_t len) {
    if (!uri || len < 6 || memcmp(uri, "smp://", 6) != 0) return false;
    /* The queue's own query starts after its fragment "#/?". */
    size_t q = 6;
    while (q + 3 <= len && !(uri[q] == '#' && uri[q + 1] == '/' && uri[q + 2] == '?')) q++;
    if (q + 3 > len) return false;
    for (size_t i = q + 3; i < len && uri[i] != '\0'; i++) {
        /* a nested link starts a different queue */
        if (len - i >= 6 && memcmp(uri + i, "smp://", 6) == 0) break;
        if (len - i >= 8 && memcmp(uri + i, "simplex:", 8) == 0) break;
        if (param_at(uri, len, i, "q=m")) return true;
    }
    return false;
}

static int parse_u16(const char *s, size_t len, size_t *i, uint16_t *out) {
    uint32_t v = 0;
    size_t start = *i;
    while (*i < len && s[*i] >= '0' && s[*i] <= '9') {
        v = v * 10 + (uint32_t)(s[*i] - '0');
        if (v > 0xFFFF) return -1;
        (*i)++;
    }
    if (*i == start) return -1;
    *out = (uint16_t)v;
    return 0;
}

int smp_link_agent_version(const char *uri, size_t len, uint16_t min_v, uint16_t max_v,
                           uint16_t *agreed) {
    if (!uri || !agreed) return -1;
    size_t q = 0;
    while (q + 3 <= len && !(uri[q] == '#' && uri[q + 1] == '/' && uri[q + 2] == '?')) q++;
    if (q + 3 > len) return -1;
    for (size_t i = q + 3; i + 2 < len && uri[i] != '\0'; i++) {
        if (len - i >= 4 && memcmp(uri + i, "smp=", 4) == 0) break;
        if (len - i >= 6 && memcmp(uri + i, "smp://", 6) == 0) break;
        if (uri[i] != 'v' || uri[i + 1] != '=' ||
            (uri[i - 1] != '?' && uri[i - 1] != '&')) continue;
        size_t p = i + 2;
        uint16_t lo, hi;
        if (parse_u16(uri, len, &p, &lo) != 0) return -1;
        hi = lo;
        if (p < len && uri[p] == '-') {
            p++;
            if (parse_u16(uri, len, &p, &hi) != 0) return -1;
        }
        if (p < len && uri[p] != '&' && uri[p] != '#' && uri[p] != '\0') return -1;
        if (hi < lo) return -1;
        uint16_t top = hi < max_v ? hi : max_v;
        if (top < min_v || top < lo) return -1;
        *agreed = top;
        return 0;
    }
    return -1;
}

uint32_t smp_retry_next_ms(uint32_t prev_ms, bool version_refused) {
    if (version_refused) return SMP_RETRY_MAX_MS;
    if (prev_ms == 0) return SMP_RETRY_FIRST_MS;
    if (prev_ms >= SMP_RETRY_MAX_MS / 2) return SMP_RETRY_MAX_MS;
    return prev_ms * 2;
}
