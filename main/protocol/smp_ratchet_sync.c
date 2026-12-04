/**
 * SimpleGo - smp_ratchet_sync.c
 * Ratchet re-synchronisation messages (see smp_ratchet_sync.h).
 *
 * Copyright (c) 2025-2026 Sascha Dämgen, IT and More Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "smp_ratchet_sync.h"

#include <string.h>

#include "mbedtls/sha256.h"

/* SubjectPublicKeyInfo prefix of an X448 public key (OID 1.3.101.111) */
static const uint8_t X448_SPKI_PREFIX[12] = {
    0x30, 0x42, 0x30, 0x05, 0x06, 0x03, 0x2b, 0x65, 0x6f, 0x03, 0x39, 0x00
};
#define SPKI_LEN (sizeof(X448_SPKI_PREFIX) + RATCHET_SYNC_KEY_LEN)

typedef struct {
    const uint8_t *p;
    size_t n;
    size_t o;
} rd_t;

static bool rd_key(rd_t *r, uint8_t out[RATCHET_SYNC_KEY_LEN])
{
    if (r->o + 1 + SPKI_LEN > r->n || r->p[r->o] != SPKI_LEN) return false;
    const uint8_t *k = &r->p[r->o + 1];
    if (memcmp(k, X448_SPKI_PREFIX, sizeof(X448_SPKI_PREFIX)) != 0) return false;
    memcpy(out, k + sizeof(X448_SPKI_PREFIX), RATCHET_SYNC_KEY_LEN);
    r->o += 1 + SPKI_LEN;
    return true;
}

/* Large: length (2 bytes, BE) + bytes */
static bool rd_large(rd_t *r)
{
    if (r->o + 2 > r->n) return false;
    size_t len = ((size_t)r->p[r->o] << 8) | r->p[r->o + 1];
    if (r->o + 2 + len > r->n) return false;
    r->o += 2 + len;
    return true;
}

int ratchet_e2e_params_parse(const uint8_t *p, size_t n, ratchet_e2e_params_t *out,
                             size_t *used)
{
    memset(out, 0, sizeof(*out));
    rd_t r = { p, n, 0 };

    if (n < 2) return -1;
    out->e2e_version = (uint16_t)((p[0] << 8) | p[1]);
    r.o = 2;
    if (!rd_key(&r, out->k1) || !rd_key(&r, out->k2)) return -1;

    /* kem: Maybe ARKEMParams, from e2e version 3 on */
    if (out->e2e_version >= 3) {
        if (r.o >= n) return -1;
        uint8_t m = p[r.o++];
        if (m == '1') {
            if (r.o >= n) return -1;
            uint8_t s = p[r.o++];
            if (s == 'P') {
                if (!rd_large(&r)) return -1;
            } else if (s == 'A') {
                if (!rd_large(&r) || !rd_large(&r)) return -1;
            } else {
                return -1;
            }
            out->has_kem = true;
        } else if (m != '0') {
            return -1;
        }
    }
    if (used) *used = r.o;
    return 0;
}

int ratchet_key_parse(const uint8_t *p, size_t n, ratchet_key_msg_t *out)
{
    memset(out, 0, sizeof(*out));
    ratchet_e2e_params_t e;
    size_t o = 0;
    if (ratchet_e2e_params_parse(p, n, &e, &o) != 0) return -1;
    out->e2e_version = e.e2e_version;
    memcpy(out->k1, e.k1, sizeof(out->k1));
    memcpy(out->k2, e.k2, sizeof(out->k2));
    out->has_kem = e.has_kem;

    /* info (Tail): 'R' + Maybe answeredKeyHash; anything else is no answer */
    if (o + 3 + RATCHET_SYNC_HASH_LEN <= n && p[o] == 'R' && p[o + 1] == '1' &&
        p[o + 2] == RATCHET_SYNC_HASH_LEN) {
        memcpy(out->answered_hash, &p[o + 3], RATCHET_SYNC_HASH_LEN);
        out->has_answer = true;
    }
    return 0;
}

void ratchet_key_hash(const uint8_t k1[RATCHET_SYNC_KEY_LEN],
                      const uint8_t k2[RATCHET_SYNC_KEY_LEN],
                      uint8_t out[RATCHET_SYNC_HASH_LEN])
{
    uint8_t both[2 * RATCHET_SYNC_KEY_LEN];
    memcpy(both, k1, RATCHET_SYNC_KEY_LEN);
    memcpy(both + RATCHET_SYNC_KEY_LEN, k2, RATCHET_SYNC_KEY_LEN);
    mbedtls_sha256(both, sizeof(both), out, 0);
}

int ratchet_key_info(uint8_t *out, size_t cap, const uint8_t *answered_hash)
{
    size_t len = answered_hash ? 3 + RATCHET_SYNC_HASH_LEN : 2;
    if (cap < len) return -1;
    out[0] = 'R';
    if (!answered_hash) {
        out[1] = '0';
    } else {
        out[1] = '1';
        out[2] = RATCHET_SYNC_HASH_LEN;
        memcpy(&out[3], answered_hash, RATCHET_SYNC_HASH_LEN);
    }
    return (int)len;
}

int ratchet_key_encode(uint8_t *out, size_t cap, uint16_t agent_version,
                       const uint8_t k1[RATCHET_SYNC_KEY_LEN],
                       const uint8_t k2[RATCHET_SYNC_KEY_LEN],
                       const uint8_t *answered_hash, size_t *info_off)
{
    const size_t keys = 2 * (1 + SPKI_LEN);
    if (cap < 3 + 2 + keys + 1) return -1;
    size_t o = 0;
    out[o++] = (uint8_t)(agent_version >> 8);
    out[o++] = (uint8_t)(agent_version & 0xFF);
    out[o++] = 'R';
    out[o++] = 0x00;
    out[o++] = RATCHET_SYNC_E2E_VERSION;
    const uint8_t *k[2] = { k1, k2 };
    for (int i = 0; i < 2; i++) {
        out[o++] = (uint8_t)SPKI_LEN;
        memcpy(&out[o], X448_SPKI_PREFIX, sizeof(X448_SPKI_PREFIX));
        o += sizeof(X448_SPKI_PREFIX);
        memcpy(&out[o], k[i], RATCHET_SYNC_KEY_LEN);
        o += RATCHET_SYNC_KEY_LEN;
    }
    out[o++] = '0';                       /* no KEM key */
    if (info_off) *info_off = o;
    int il = ratchet_key_info(&out[o], cap - o, answered_hash);
    if (il < 0) return -1;
    return (int)(o + (size_t)il);
}

int ratchet_eready_encode(uint8_t out[9], uint64_t last_ext_snd_id)
{
    out[0] = 'E';
    for (int i = 0; i < 8; i++)
        out[1 + i] = (uint8_t)(last_ext_snd_id >> (56 - 8 * i));
    return 9;
}

bool ratchet_sync_we_receive(const uint8_t own_hash[RATCHET_SYNC_HASH_LEN],
                             const uint8_t peer_hash[RATCHET_SYNC_HASH_LEN])
{
    /* ByteString order: bytewise, as memcmp on equal lengths */
    return memcmp(own_hash, peer_hash, RATCHET_SYNC_HASH_LEN) <= 0;
}
