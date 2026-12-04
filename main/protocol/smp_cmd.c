/**
 * SimpleGo - smp_cmd.c
 * SMP command encoders and response decoders that depend on the
 * negotiated SMP version (see smp_cmd.h). Pure functions.
 *
 * Byte layouts: simplexmq protocol/simplex-messaging.md at v6.0.0
 * (SMP 9: "create", "queueIds", "sndSecure") and at v7.0.1 (transmission,
 * queue URI "k=s" / "q=m").
 *
 * Copyright (c) 2025-2026 Sascha Dämgen, IT and More Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "smp_cmd.h"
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

int smp_cmd_new_body(uint8_t *out, size_t cap,
                     const uint8_t *corr_id, uint8_t corr_len,
                     const uint8_t rcv_auth_ed25519[32],
                     const uint8_t rcv_dh_x25519[32],
                     uint16_t version, bool snd_secure) {
    if (!out || !corr_id || corr_len == 0 || corr_len > SMP_CORR_ID_LEN ||
        !rcv_auth_ed25519 || !rcv_dh_x25519) return -1;
    wr_t w = { out, cap, 0, false };
    put_short(&w, corr_id, corr_len);
    put_u8(&w, 0);                          /* entityId: empty for NEW */
    put(&w, "NEW ", 4);
    put_spki(&w, ED25519_SPKI, rcv_auth_ed25519);
    put_spki(&w, X25519_SPKI, rcv_dh_x25519);
    if (version >= SMP_VERSION_SND_SECURE) {
        put_u8(&w, '0');                    /* basicAuth: none */
        put_u8(&w, 'S');                    /* subscribeMode: subscribe */
        put_u8(&w, snd_secure ? 'T' : 'F'); /* sndSecure */
    } else {
        put_u8(&w, 'S');                    /* v6..v8: no basicAuth, no sndSecure */
    }
    return done(&w);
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

    if (version >= SMP_VERSION_SND_SECURE) {
        if (p >= cmd_len) return -1;
        if (cmd[p] == 'T') out->snd_secure = true;
        else if (cmd[p] == 'F') out->snd_secure = false;
        else return -1;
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
                      const uint8_t *corr_id, uint8_t corr_len,
                      const uint8_t *snd_id, uint8_t snd_id_len,
                      bool notification) {
    if (!out || !corr_id || corr_len == 0 || corr_len > SMP_CORR_ID_LEN ||
        !snd_id || snd_id_len == 0 || snd_id_len > SMP_QUEUE_ID_MAX) return -1;
    wr_t w = { out, cap, 0, false };
    put_short(&w, corr_id, corr_len);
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

int smp_cmd_priv_header(uint8_t *out, size_t cap,
                        const uint8_t *sender_auth_ed25519) {
    if (!out) return -1;
    wr_t w = { out, cap, 0, false };
    if (sender_auth_ed25519) {
        put_u8(&w, 'K');
        put_spki(&w, ED25519_SPKI, sender_auth_ed25519);
    } else {
        put_u8(&w, '_');
    }
    return done(&w);
}

int smp_cmd_queue_info(uint8_t *out, size_t cap,
                       const char *host, int port, const uint8_t key_hash[32],
                       const uint8_t *snd_id, uint8_t snd_id_len,
                       const uint8_t dh_x25519[32], bool sender_can_secure) {
    if (!out || !host || !key_hash || !snd_id || snd_id_len == 0 ||
        snd_id_len > SMP_QUEUE_ID_MAX || !dh_x25519 || port <= 0 || port > 65535) return -1;
    size_t host_len = strlen(host);
    if (host_len == 0 || host_len > 255) return -1;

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
    put_u8(&w, 1);                                 /* one host */
    put_short(&w, (const uint8_t *)host, (uint8_t)host_len);
    put_short(&w, (const uint8_t *)port_str, (uint8_t)pl);
    put_short(&w, key_hash, 32);
    put_short(&w, snd_id, snd_id_len);
    put_spki(&w, X25519_SPKI, dh_x25519);
    if (sender_can_secure) put_u8(&w, 'M');       /* QueueMode QMMessaging */
    return done(&w);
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
        if (param_at(uri, len, i, "q=m") || param_at(uri, len, i, "k=s")) return true;
    }
    return false;
}

uint32_t smp_retry_next_ms(uint32_t prev_ms, bool version_refused) {
    if (version_refused) return SMP_RETRY_MAX_MS;
    if (prev_ms == 0) return SMP_RETRY_FIRST_MS;
    if (prev_ms >= SMP_RETRY_MAX_MS / 2) return SMP_RETRY_MAX_MS;
    return prev_ms * 2;
}
