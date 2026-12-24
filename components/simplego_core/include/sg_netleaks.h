/**
 * SimpleGo - sg_netleaks.h
 * Phone 19t (CONFIG_SIMPLEGO_NET_LEAK_COUNT): what the IP stack sends
 * outside Tor, counted at lwIP's entry points (core/sg_netcount.c). No
 * destination is kept or logged.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SG_NETLEAKS_H
#define SG_NETLEAKS_H

#include <stdbool.h>
#include <stdint.h>

/** Tells whether a TCP target (IPv4 in network order, port) is one Tor
 *  connected to itself. Called inside lwIP's tcp_connect: cheap, no lock
 *  held for long. */
typedef bool (*sg_netleaks_is_tor_fn)(uint32_t ip_be, uint16_t port);

/** The classifier (before the network starts, and again after every
 *  simplego_core_init(): a profile lock resets the core's static state).
 *  Without one every TCP connect counts as not Tor's. */
void sg_netleaks_set_classifier(sg_netleaks_is_tor_fn fn);

/** Since boot, the last profile lock or the last switch from DIRECT to
 *  TOR_STRICT, whichever came last: TCP connects to a target not Tor's, DNS lookups tried (name lookups through lwIP), UDP datagrams
 *  other than DHCP. All 0 in a build without the counter. */
void sg_netleaks_get(uint32_t *tcp_not_tor, uint32_t *dns, uint32_t *udp_other);

/** All three from 0 again. The core calls it when a switch from DIRECT to
 *  TOR_STRICT is complete (every direct stream closed, the platform's own
 *  direct traffic off), and nowhere else: never while TOR_STRICT stays on,
 *  so that nothing sent beside Tor is hidden. */
void sg_netleaks_reset(void);

#endif /* SG_NETLEAKS_H */
