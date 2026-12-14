/**
 * simplego_tor.h - the Tor transport of SimpleGo (sg_transport.h, API v1)
 *
 * The transport runs Arti in the same process. The device owns its
 * lifecycle (sg_transport.h, "Lifecycle (C3)"):
 *
 *   simplego_tor_init()      once, before simplego_core_init(); the status
 *                            is SG_TRANSPORT_STATE_OFF
 *   simplego_core_register_tor_transport(simplego_tor_transport())
 *                            before simplego_core_init()
 *   simplego_tor_start()     from sg_platform_t.transport_mode_changed
 *                            (TOR_STRICT); returns at once, Tor starts on
 *                            its own thread from the stored Guard state and
 *                            directory, and status() reports progress
 *   simplego_tor_stop()      from transport_mode_changed (DIRECT); ends
 *                            every stream (read and write then return
 *                            SG_STREAM_CLOSED), cancels opens, stops Tor
 *   simplego_tor_network_changed(up)
 *                            from the device's network events (IP got or
 *                            lost); Tor waits for the link instead of
 *                            failing, and status() shows WAITING_NETWORK
 *
 * Time (#092): Tor establishes the wall clock itself, without any time from
 * outside: the floor in flash (newest valid-after of a verified consensus),
 * the authenticated NETINFO times of at least three relays (the stored
 * Guards first), and the lifetime of the verified consensus. Until the rule
 * holds, status() is SG_TRANSPORT_STATE_WAITING_TIME and no stream opens.
 * Then it sets libc and reports the time to the core with
 * sg_time_set(SG_TIME_SRC_TOR_VERIFIED) (simplego_tor_clock_set), and
 * re-estimates it every 3 hours (slewed). (#086 waited for the core's clock.)
 *
 * Entropy: every random byte of the Tor code comes from sg_entropy_fill()
 * (the device's build renames the Tor archive's esp_fill_random,
 * esp_random and getrandom to simplego_tor_fill_random and friends, which
 * fail closed as sg_entropy.h requires).
 *
 * Names never leave as a DNS query: onion names go to Arti's onion-service
 * client, DNS names and IPv4 literals to an exit, as text.
 *
 * LAB ONLY (#086, #092): the board's Tor client is the lab client of
 * experiments/arti-p4-desk.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SIMPLEGO_TOR_H
#define SIMPLEGO_TOR_H

#include <stdbool.h>
#include <stdint.h>
#include "sg_transport.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Status OFF, nothing running. Returns 0. */
int simplego_tor_init(void);

/** The transport table (static, API version 1). */
const sg_transport_t *simplego_tor_transport(void);

/** Start Tor in the background. 0: started or already running; -1: could
 *  not start the thread (status FAILED). Not from an ISR. */
int simplego_tor_start(void);

/** Stop Tor: streams end (SG_STREAM_CLOSED), opens are cancelled, the
 *  client and its runtime are dropped. Waits at most timeout_ms for the
 *  Tor thread; returns 0, or SG_STREAM_TIMEOUT if it is still finishing. */
int simplego_tor_stop(uint32_t timeout_ms);

/** The station got (true) or lost (false) its IP address. Any task. */
void simplego_tor_network_changed(bool up);

/** #092 lab: stop Tor and start it cold (an empty Guard state is
 *  provisioned; nothing else provisions one). Returns as simplego_tor_start. */
int simplego_tor_start_cold(void);

/** #092, called by the Tor service: the Tor-established wall clock (ms). */
void simplego_tor_clock_set(int64_t ms);

#ifdef __cplusplus
}
#endif

#endif /* SIMPLEGO_TOR_H */
