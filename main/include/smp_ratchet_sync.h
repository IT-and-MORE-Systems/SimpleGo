/**
 * SimpleGo - smp_ratchet_sync.h
 * Ratchet re-synchronisation of the SimpleX agent: the messages, pure
 * (no ESP-IDF).
 *
 * After a decryption error an app starts a new double ratchet for the
 * connection. Both sides exchange an AgentRatchetKey, encrypted with the
 * queue key only (not with the broken ratchet):
 *
 *   AgentRatchetKey = agentVersion(2) 'R' e2eParams info
 *   e2eParams       = e2eVersion(2) k1 k2 kem
 *                     k1, k2: X448 public keys, len(1) = 68 + SPKI
 *                     kem: '0' | '1' ('P' pk | 'A' ct pk), each Large
 *   info            = 'R' answeredKeyHash (Tail)
 *   answeredKeyHash = '0' | '1' len(1) = 32 + sha256(k1 || k2 of the
 *                     AgentRatchetKey it answers)
 *
 * The side with the smaller sha256(k1 || k2) becomes the receiving
 * ratchet, the other the sending one; the sender then sends EREADY:
 *   EREADY = 'E' lastExternalSndId(8, BE), inside the new ratchet.
 *
 * Copyright (c) 2025-2026 Sascha Dämgen, IT and More Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#ifndef SMP_RATCHET_SYNC_H
#define SMP_RATCHET_SYNC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define RATCHET_SYNC_E2E_VERSION   3     /* the only e2e version current apps use */
#define RATCHET_SYNC_KEY_LEN       56    /* X448 public key */
#define RATCHET_SYNC_HASH_LEN      32
#define RATCHET_SYNC_ENVELOPE_MAX  256   /* our AgentRatchetKey: 2+1+141+36 bytes */

typedef struct {
    uint16_t e2e_version;
    uint8_t k1[RATCHET_SYNC_KEY_LEN];
    uint8_t k2[RATCHET_SYNC_KEY_LEN];
    bool has_kem;                        /* the peer offered a KEM key */
    bool has_answer;                     /* info answers our own key */
    uint8_t answered_hash[RATCHET_SYNC_HASH_LEN];
} ratchet_key_msg_t;

/* E2E ratchet parameters of the sender (SndE2ERatchetParams), as in an
 * AgentRatchetKey or an AgentConfirmation of the joining party. */
typedef struct {
    uint16_t e2e_version;
    uint8_t k1[RATCHET_SYNC_KEY_LEN];
    uint8_t k2[RATCHET_SYNC_KEY_LEN];
    bool has_kem;                        /* a KEM key or ciphertext is offered */
} ratchet_e2e_params_t;

/**
 * Parse e2eParams: e2eVersion(2) k1 k2 [kem (version 3 on)]. *used (may
 * be NULL) is set to the bytes read. Returns 0, or -1 if malformed.
 */
int ratchet_e2e_params_parse(const uint8_t *p, size_t n, ratchet_e2e_params_t *out,
                             size_t *used);

/**
 * Parse an AgentRatchetKey after agentVersion and 'R'. Returns 0, or -1 if
 * the keys are malformed (a malformed info counts as no answer, as in the
 * apps).
 */
int ratchet_key_parse(const uint8_t *p, size_t n, ratchet_key_msg_t *out);

/** rkHash: sha256(k1 || k2) of raw X448 public keys. */
void ratchet_key_hash(const uint8_t k1[RATCHET_SYNC_KEY_LEN],
                      const uint8_t k2[RATCHET_SYNC_KEY_LEN],
                      uint8_t out[RATCHET_SYNC_HASH_LEN]);

/**
 * The info of our AgentRatchetKey: 'R' + answeredKeyHash (NULL: Nothing).
 * Returns its length (2 or 35), or -1 if cap is too small.
 */
int ratchet_key_info(uint8_t *out, size_t cap, const uint8_t *answered_hash);

/**
 * Our whole AgentRatchetKey envelope, without a KEM key. Returns its
 * length, or -1 if cap is too small. *info_off is where info starts.
 */
int ratchet_key_encode(uint8_t *out, size_t cap, uint16_t agent_version,
                       const uint8_t k1[RATCHET_SYNC_KEY_LEN],
                       const uint8_t k2[RATCHET_SYNC_KEY_LEN],
                       const uint8_t *answered_hash, size_t *info_off);

/** The aMessage EREADY: 'E' + id (8 bytes, BE). Returns 9. */
int ratchet_eready_encode(uint8_t out[9], uint64_t last_ext_snd_id);

/** True if our keys make us the receiving ratchet (own hash <= peer's). */
bool ratchet_sync_we_receive(const uint8_t own_hash[RATCHET_SYNC_HASH_LEN],
                             const uint8_t peer_hash[RATCHET_SYNC_HASH_LEN]);

#endif /* SMP_RATCHET_SYNC_H */
