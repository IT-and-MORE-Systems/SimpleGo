/**
 * SimpleGo - smp_rx_watch.h
 * A connection whose receive direction died (Phone 18t)
 *
 * Every SMP command gets an answer from the relay (PING gets PONG, SEND
 * gets OK or ERR). A connection that took a command and returns no byte at
 * all for SMP_RX_DEAD_MS is dead, even while writes still succeed (Tor run
 * d6-r2: 16 minutes, 32 PINGs into a stream that returned nothing).
 *
 * The watch remembers the time of the first command written since the
 * last byte was received; any received byte clears it. It is never moved
 * by later commands, so the limit counts from the first unanswered one
 * (the PING, on an idle main connection), not from the last send, and a
 * slow but working circuit, which answers within the limit, is never cut.
 * The core keeps one watch per TLS connection (smp_tls.c): the main, the
 * peer and the rotation connection all use it.
 *
 * Header only, no platform calls: the host tests drive it with their own
 * clock.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SMP_RX_WATCH_H
#define SMP_RX_WATCH_H

#include <stdbool.h>
#include <stdint.h>

#if defined(__has_include)
#if __has_include("sdkconfig.h")
#include "sdkconfig.h"
#endif
#endif

/* No byte for this long after an unanswered command: the connection is
 * lost (Kconfig SIMPLEGO_RX_DEAD_SEC, 60 s). */
#ifdef CONFIG_SIMPLEGO_RX_DEAD_SEC
#define SMP_RX_DEAD_MS  ((uint32_t)CONFIG_SIMPLEGO_RX_DEAD_SEC * 1000u)
#else
#define SMP_RX_DEAD_MS  60000u
#endif

typedef struct {
    int64_t since_ms;       /* first command not followed by any byte; 0 none */
} smp_rx_watch_t;

/** A command was written at now_ms. */
static inline void smp_rx_watch_sent(smp_rx_watch_t *w, int64_t now_ms)
{
    if (w->since_ms == 0) w->since_ms = now_ms > 0 ? now_ms : 1;
}

/** Bytes were received. */
static inline void smp_rx_watch_received(smp_rx_watch_t *w)
{
    w->since_ms = 0;
}

/** Milliseconds since the first unanswered command, 0 if none waits. */
static inline uint32_t smp_rx_watch_waiting(const smp_rx_watch_t *w, int64_t now_ms)
{
    if (w->since_ms == 0 || now_ms <= w->since_ms) return 0;
    int64_t d = now_ms - w->since_ms;
    return d > 0x7fffffff ? 0x7fffffffu : (uint32_t)d;
}

/** True once limit_ms passed after an unanswered command. */
static inline bool smp_rx_watch_dead(const smp_rx_watch_t *w, int64_t now_ms, uint32_t limit_ms)
{
    return w->since_ms != 0 && smp_rx_watch_waiting(w, now_ms) >= limit_ms;
}

#endif /* SMP_RX_WATCH_H */
