/**
 * SimpleGo - smp_types.h
 * Shared data structures and constants
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#ifndef SMP_TYPES_H
#define SMP_TYPES_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "sodium.h"
#include "simplego_core.h"   // SG_MAX_CONTACTS

// ============== Constants ==============

#define SMP_BLOCK_SIZE      16384
#define MAX_CONTACTS        SG_MAX_CONTACTS  // 128, Session 33: Multi-contact (35KB in PSRAM)
#define NVS_NAMESPACE       "simplego"
#define SPKI_KEY_SIZE       44  // 12 header + 32 key

/* SMP transport versions this device speaks: the one place they are set.
 * Every connection reads the relay's range from the server hello and picks
 * the highest common version; without overlap the connection is closed.
 * The range of the current SimpleX clients (simplexmq 7.1): 15 to 23.
 * What changes with the version is in smp_cmd.h. */
#define SMP_CLIENT_VERSION_MIN  15
#define SMP_CLIENT_VERSION_MAX  23

/* Agent protocol versions (simplexmq 7.1.1.1, the agent of SimpleX Chat
 * 7.1.6): 6 to 8. The agreed version of a connection is the highest
 * common one; the apps write their highest version into every message
 * envelope and raise the agreed version when the peer's envelopes carry
 * a higher one, so the device writes 8 into every envelope too. */
#define SMP_AGENT_VERSION_MIN   6
#define SMP_AGENT_VERSION_MAX   8

// X448 key size (for E2E ratchet)
#define X448_KEY_SIZE       56  // 448 / 8 = 56 bytes

// ============== Contact Structure ==============

typedef struct {
    char name[32];                                    // Contact name
    uint8_t rcv_auth_secret[crypto_sign_SECRETKEYBYTES]; // 64 bytes
    uint8_t rcv_auth_public[crypto_sign_PUBLICKEYBYTES]; // 32 bytes
    uint8_t rcv_dh_secret[32];                        // X25519 secret
    uint8_t rcv_dh_public[32];                        // X25519 public
    uint8_t recipient_id[24];                         // Queue recipient ID
    uint8_t recipient_id_len;
    uint8_t sender_id[24];                            // Queue sender ID
    uint8_t sender_id_len;
    uint8_t srv_dh_public[32];                        // Server DH public key
    uint8_t have_srv_dh;                              // 1 if srv_dh_public is valid
    uint8_t active;                                   // 1=active, 0=slot free
    // Phone 18s: files sent to this contact lose their metadata as in
    // Settings (SG_STRIP_INHERIT), always (ON) or never (OFF): sg_send.h.
    // Appended: a record stored before (CONTACT_V1_SIZE) loads as INHERIT.
    uint8_t strip_override;
} contact_t;

/* Size of a contact_t record stored before strip_override existed. */
#define CONTACT_V1_SIZE  offsetof(contact_t, strip_override)

typedef struct {
    uint8_t num_contacts;
    contact_t *contacts;          // Session 33: PSRAM-allocated array
} contacts_db_t;

// ============== Peer Queue Structure ==============

typedef struct {
    char host[64];                      // the relay's host (its clearnet one if it has one)
    int port;
    uint8_t key_hash[32];
    char key_hash_b64[48];
    uint8_t queue_id[32];
    int queue_id_len;
    uint8_t dh_public[32];              // X25519 for SMP-level encryption
    int has_dh;                         // 1 if dh_public is valid
    
    // E2E Ratchet keys (X448) - received from peer's invitation
    uint8_t e2e_key1[X448_KEY_SIZE];    // First X448 public key for X3DH
    uint8_t e2e_key2[X448_KEY_SIZE];    // Second X448 public key for X3DH
    int has_e2e;                        // 1 if e2e keys are present
    
    int valid;

    // Phone 18t: the relay's onion host if its address lists one, "" if
    // not. Stored after the older fields: a record without it (Phone 18
    // and before) still loads. The host used is peer_queue_host().
    char onion_host[64];
} peer_queue_t;

/* Size of a peer_queue_t record stored before onion_host existed. */
#define PEER_QUEUE_V1_SIZE  offsetof(peer_queue_t, onion_host)

// ============== Peer Connection Structure ==============

typedef struct {
    uint8_t session_id[32];
    bool connected;
} peer_connection_t;

#endif // SMP_TYPES_H