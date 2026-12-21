/**
 * SimpleGo - smp_keepalive.h
 * When the core checks an idle relay connection (Phone 27c)
 *
 * Two checks keep a relay connection known to be alive:
 *
 *   - the SMP PING on the home relay connection, sent only after
 *     ping_idle_s seconds in which nothing moved on that connection (no
 *     command written, no byte received), never right after other traffic.
 *     Any traffic starts the idle time again; so does the PING itself, and
 *     its PONG. The relay's PONG is the end-to-end proof that the relay
 *     still serves this connection;
 *   - the TCP keep-alive of the direct transport (lwIP): a probe after
 *     tcp_idle_s seconds without a received segment, then every
 *     tcp_intvl_s seconds; tcp_cnt unanswered probes end the connection.
 *     About 40 bytes each way per probe instead of a 16 KB block.
 *
 * A connection that answers no command for SMP_RX_DEAD_MS is lost as well
 * (smp_rx_watch.h). With a long PING interval the TCP keep-alive finds a
 * dead path: tcp_idle_s + tcp_cnt * tcp_intvl_s after the last received
 * segment (90 s with the defaults).
 *
 * The values (sg_keepalive_t) come from Kconfig and can be changed at run
 * time through simplego_core_set_keepalive() (simplego_core.h). Out of
 * range values are refused, never clamped.
 *
 * Header only, no platform calls: the host tests drive it with their own
 * clock.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SMP_KEEPALIVE_H
#define SMP_KEEPALIVE_H

#include <stdbool.h>
#include <stdint.h>

#if defined(__has_include)
#if __has_include("sdkconfig.h")
#include "sdkconfig.h"
#endif
#endif

#include "simplego_core.h"   /* sg_keepalive_t, the bounds, the results */

/* The defaults (Kconfig; the host tests: today's values) */
#ifdef CONFIG_SIMPLEGO_PING_IDLE_SEC
#define SMP_KA_DEF_PING_S       ((uint32_t)CONFIG_SIMPLEGO_PING_IDLE_SEC)
#define SMP_KA_DEF_TCP_IDLE_S   ((uint32_t)CONFIG_SIMPLEGO_TCP_KEEPIDLE_SEC)
#define SMP_KA_DEF_TCP_INTVL_S  ((uint32_t)CONFIG_SIMPLEGO_TCP_KEEPINTVL_SEC)
#define SMP_KA_DEF_TCP_CNT      ((uint32_t)CONFIG_SIMPLEGO_TCP_KEEPCNT)
#else
#define SMP_KA_DEF_PING_S       30u
#define SMP_KA_DEF_TCP_IDLE_S   30u
#define SMP_KA_DEF_TCP_INTVL_S  15u
#define SMP_KA_DEF_TCP_CNT      4u
#endif

static inline void smp_keepalive_defaults(sg_keepalive_t *ka)
{
    ka->ping_idle_s = SMP_KA_DEF_PING_S;
    ka->tcp_idle_s = SMP_KA_DEF_TCP_IDLE_S;
    ka->tcp_intvl_s = SMP_KA_DEF_TCP_INTVL_S;
    ka->tcp_cnt = SMP_KA_DEF_TCP_CNT;
}

/** SG_KEEPALIVE_OK, or the first field out of its range. */
static inline int smp_keepalive_check(const sg_keepalive_t *ka)
{
    if (!ka) return SG_KEEPALIVE_ERR_ARG;
    if (ka->ping_idle_s < SG_PING_IDLE_MIN_S || ka->ping_idle_s > SG_PING_IDLE_MAX_S)
        return SG_KEEPALIVE_ERR_PING;
    if (ka->tcp_idle_s < SG_TCP_IDLE_MIN_S || ka->tcp_idle_s > SG_TCP_IDLE_MAX_S)
        return SG_KEEPALIVE_ERR_TCP_IDLE;
    if (ka->tcp_intvl_s < SG_TCP_INTVL_MIN_S || ka->tcp_intvl_s > SG_TCP_INTVL_MAX_S)
        return SG_KEEPALIVE_ERR_TCP_INTVL;
    if (ka->tcp_cnt < SG_TCP_CNT_MIN || ka->tcp_cnt > SG_TCP_CNT_MAX)
        return SG_KEEPALIVE_ERR_TCP_CNT;
    return SG_KEEPALIVE_OK;
}

/** A PING is due: nothing moved for ping_idle_s seconds. idle_ms is the
 *  time since the last byte moved on the connection either way. */
static inline bool smp_ping_due(uint32_t idle_ms, uint32_t ping_idle_s)
{
    return idle_ms >= ping_idle_s * 1000u;
}

/** The longest a dead path stays unnoticed by the TCP keep-alive after
 *  the last received segment (lwIP: idle, then cnt probes intvl apart). */
static inline uint32_t smp_ka_tcp_dead_s(uint32_t idle_s, uint32_t intvl_s, uint32_t cnt)
{
    return idle_s + intvl_s * cnt;
}

#endif /* SMP_KEEPALIVE_H */
