/**
 * SimpleGo - sg_netcount.h
 * Test builds (CONFIG_SIMPLEGO_TEST_NET_COUNT): counts of outgoing
 * connections, UDP datagrams and name lookups (sg_netcount.c).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SG_NETCOUNT_H
#define SG_NETCOUNT_H

#include <stdbool.h>

/** "netcount" prints the counts, "netcount reset" clears them. Phone 27c:
 *  "netbytes [reset]" the TCP bytes both ways (IP and TCP headers
 *  included), lwIP's keep-alive probes and the PINGs sent; "netcut PORT"
 *  drops every TCP packet to and from that remote port (a dead path),
 *  "netcut off" ends it. True if the line was one of them. */
bool sg_netcount_line(const char *line);

#endif /* SG_NETCOUNT_H */
