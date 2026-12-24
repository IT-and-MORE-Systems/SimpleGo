/**
 * SimpleGo - smp_presets.h
 * The preset relays: public host, key hash and onion host, and the rule
 * which host of a relay the core connects to.
 *
 * A relay is known by its key hash (the identity its TLS certificate
 * proves), not by a name: an onion host of this list is used for every
 * relay with that key, whatever stored record or address it comes from. No
 * record in NVS holds the onion host of a preset relay.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#ifndef SMP_PRESETS_H
#define SMP_PRESETS_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    const char *host;           /* public name */
    const char *fingerprint;    /* key hash, base64url */
    const char *onion;          /* onion host */
    uint8_t     op;             /* SMP_OP_* */
    bool        listed;         /* in this device's relay list */
    bool        app_preset;     /* a preset of the SimpleX apps: links to it
                                 * leave out the port and the key hash */
} smp_preset_t;

/** Preset i, the listed ones first; NULL behind the last. */
const smp_preset_t *smp_preset_get(int i);

/** The preset's key hash as bytes. */
bool smp_preset_key_hash(const smp_preset_t *p, uint8_t key_hash[32]);

/** The onion host of the relay with this key hash; NULL if none is known. */
const char *smp_preset_onion(const uint8_t key_hash[32]);

/**
 * The one rule for the host of a relay connection, applied to every
 * connection where it is opened (smp_server_connect,
 * simplego_core_probe_relay):
 *   TOR_STRICT  the onion host of the address, else the one of the preset
 *               list for this key hash, else the public host. A relay with
 *               a known onion host is never reached by its public name, also
 *               not after the onion host failed: the choice does not depend
 *               on what happened before.
 *   DIRECT      the public host, never an onion host.
 * clear and onion: the hosts of the address, as smp_host_choose() takes
 * them. NULL if no host is usable in this mode.
 */
const char *smp_relay_host(const char *clear, const char *onion,
                           const uint8_t key_hash[32], bool tor_strict);

/** The onion host that goes behind host in an address of ours (a queue on
 *  the relay with this key hash); NULL if none is known or host is one. */
const char *smp_relay_second_host(const char *host, const uint8_t key_hash[32]);

#endif /* SMP_PRESETS_H */
