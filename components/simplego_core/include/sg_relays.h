/**
 * SimpleGo - sg_relays.h
 * The relays and file servers this profile uses (Phone 19e: the Relays page)
 *
 * Only public server data: no queue ids, keys or contact names.
 * The host names are shown when the user asks for them and are never
 * logged.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SG_RELAYS_H
#define SG_RELAYS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SG_RELAYS_MAX        12
#define SG_FILE_SERVERS_MAX  12
#define SG_RELAY_ADDR_MAX    256

typedef struct {
    char host[64];              /* the clearnet host if there is one */
    char onion_host[64];        /* of the address, else of the preset list for
                                 * this key hash; "" if none is known */
    uint16_t port;
    uint8_t key_hash[32];       /* all zero: not stored (an old contact) */
    uint8_t op;                 /* SMP_OP_* (simplego_core.h) */
    uint8_t number;             /* 1.. among the listed ones of its operator */
    bool home;                  /* holds this device's queues */
    int subscribed;             /* home: queues subscribed now, -1 unknown */
    int32_t answer_ms;          /* home: the last PING's round trip, -1 unknown */
} sg_relay_use_t;

/** The home relay first, then the contacts' relays. Reads storage: not on
 *  the UI task, and from a task with an internal stack. */
int sg_relays_used(sg_relay_use_t *out, int cap);

typedef struct {
    char host[64];
    char onion_host[64];
    uint16_t port;
    uint8_t key_hash[32];
    uint8_t op;                 /* SMP_OP_SIMPLEX, _FLUX or _CUSTOM */
    uint8_t number;
    uint32_t received;          /* files loaded from it, this profile */
} sg_file_server_t;

/** The file servers files were loaded from. Reads storage (as above). */
int sg_file_servers_used(sg_file_server_t *out, int cap);

/** A file of the receive table (sg_xftp.h handle) was loaded: count its
 *  servers. Writes storage: from a task with an internal stack. */
void sg_file_servers_note(int rx_handle);

/** The full address, "smp://hash@host[,onion][:port]" (xftp:// for a file
 *  server); the default port is left out. */
bool sg_server_address(bool files, const char *host, const char *onion_host, uint16_t port,
                       const uint8_t key_hash[32], char *out, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* SG_RELAYS_H */
