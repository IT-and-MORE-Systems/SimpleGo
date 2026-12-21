/**
 * SimpleGo - smp_home_relay.h
 * The relay that holds this device's queues (contact addresses and reply
 * queues): host, port and keyHash, plus the contact-queue E2E keypair a
 * queue rotation hands out. One record in NVS under "home_relay".
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#ifndef SMP_HOME_RELAY_H
#define SMP_HOME_RELAY_H

#include <stdint.h>
#include <stdbool.h>

typedef struct {
    char     host[64];
    uint16_t port;
    uint8_t  key_hash[32];
    bool     has_cq_e2e;          /* set by a queue rotation */
    uint8_t  cq_e2e_public[32];
    uint8_t  cq_e2e_private[32];
} home_relay_t;

/* Valid after home_relay_load() or home_relay_set() returned true. */
extern home_relay_t home_relay;

/** Read the record from NVS. false if there is none. */
bool home_relay_load(void);

/** Set host, port and keyHash (the E2E keypair is kept). persist false:
 *  RAM only (test relay builds must not change the stored record). */
bool home_relay_set(const char *host, uint16_t port, const uint8_t key_hash[32],
                    bool persist);

/** Phone 27c: store host, port and keyHash for the next start only (the
 *  record in NVS; the record in RAM, which the running core uses, stays).
 *  The E2E keypair is kept. */
bool home_relay_store_next(const char *host, uint16_t port, const uint8_t key_hash[32]);

/** Set the contact-queue E2E keypair (queue rotation) and save. */
bool home_relay_set_cq_e2e(const uint8_t pub[32], const uint8_t priv[32]);

/** Delete the NVS keys of the removed global queue ("queue_our",
 *  "queue_e2e") if they still exist. */
void home_relay_drop_old_keys(void);

#endif /* SMP_HOME_RELAY_H */
