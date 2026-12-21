/**
 * SimpleGo - sg_transport_direct.h
 * The built-in direct transport: plain TCP through lwIP (sg_transport.h)
 *
 * What smp_tcp_connect() did before API version 1, behind the
 * sg_transport_t table: the host name is resolved inside open() (lwIP DNS,
 * IPv4 as before), TCP keep-alive (defaults idle 30 s, interval 15 s,
 * count 4 as the Haskell client; Phone 27c: set at run time), connect within
 * opts->connect_timeout_ms. Onion names are
 * refused with SG_STREAM_ERR_UNREACHABLE; isolation is ignored.
 *
 * The socket is non-blocking. read() and write() wait with select() in
 * slices of at most SG_DIRECT_SLICE_MS against a deadline on the monotonic
 * clock, so shutdown() from another task is seen within one slice even if
 * the stack does not wake the select(); SO_RCVTIMEO is not used.
 *
 * The same file builds for the host tests (tests/host, Windows sockets).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SG_TRANSPORT_DIRECT_H
#define SG_TRANSPORT_DIRECT_H

#include "sg_transport.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Longest single select() wait: the bound on how late a shutdown() or a
 * cancel_opens() is noticed (well inside SG_STREAM_CANCEL_MAX_MS). */
#define SG_DIRECT_SLICE_MS  100u

/** The direct transport's table (static, never NULL). */
const sg_transport_t *sg_transport_direct(void);

/** The TCP keep-alive of every stream (simplego_core_set_keepalive, which
 *  checks the values): new streams at once, open ones at their next read
 *  or write. Any task. */
void sg_transport_direct_set_keepalive(uint32_t idle_s, uint32_t intvl_s, uint32_t cnt);
void sg_transport_direct_get_keepalive(uint32_t *idle_s, uint32_t *intvl_s, uint32_t *cnt);

/** True if host is a v3 onion name or any name ending in ".onion"
 *  (case-insensitive). Shared with the core's onion-host policy. */
bool sg_host_is_onion(const char *host);

#ifdef __cplusplus
}
#endif

#endif /* SG_TRANSPORT_DIRECT_H */
