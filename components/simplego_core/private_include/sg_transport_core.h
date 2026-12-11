/**
 * SimpleGo - sg_transport_core.h
 * The core's side of sg_transport.h: mode, stream registry, epoch
 *
 * Every relay connection of the core opens through sg_core_net(), a
 * transport table of the core's own that wraps the transport of the
 * current mode (the built-in direct one, or the registered Tor transport):
 *
 *  - Mode: DIRECT or TOR_STRICT, stored in NVS (namespace "simplego", key
 *    "tr_mode"), default DIRECT. In TOR_STRICT every open goes to the Tor
 *    transport; without one, or while its status is not READY, open()
 *    returns SG_STREAM_NOT_READY. Never a fallback to direct.
 *  - Registry (#004 C2): every open stream is in a table under a mutex.
 *    shutdown() reaches the inner transport only for a registered stream,
 *    under that mutex; close() unregisters under it before the inner
 *    close().
 *  - Epoch: incremented by every mode change. A mode change (1) increments
 *    the epoch and blocks new opens (they return SG_STREAM_NOT_READY),
 *    (2) calls cancel_opens() and shuts down every registered stream,
 *    (3) waits until every old open has returned and every old stream is
 *    closed by its owner, (4) calls sg_platform_t.transport_mode_changed,
 *    (5) allows opens again. An open whose epoch is not the current one
 *    when the inner open() returns is closed at once and reported as
 *    SG_STREAM_CANCELLED.
 *    If step 3 does not finish within the caller's timeout,
 *    simplego_core_set_transport_mode() returns SG_STREAM_TIMEOUT and
 *    steps 4 and 5 run on the task that closes the last old stream (or
 *    whose old open returns last).
 *  - Isolation (C5): the tuple of every stream is kept with it, so the
 *    streams of a deleted contact slot can be shut down; a generation per
 *    contact slot is kept in NVS ("slot_gen") and bumped when the slot is
 *    freed.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SG_TRANSPORT_CORE_H
#define SG_TRANSPORT_CORE_H

#include <stdbool.h>
#include <stdint.h>
#include "sg_transport.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Streams the registry holds at most (main, rotation, peer, probes, tests). */
#define SG_CORE_MAX_STREAMS  16

/** The core's managed transport (see above). Its stream pointers are only
 *  valid with its own functions. */
const sg_transport_t *sg_core_net(void);

/** After NVS is up (simplego_core_load): read the mode and the slot
 *  generations, then tell the device the stored mode once
 *  (transport_mode_changed). */
void sg_core_transport_load(void);

/** True if the transport of the current mode exists and reports READY;
 *  *st (may be NULL) gets its status (state OFF and a detail if there is
 *  none). False while a mode change runs. */
bool sg_core_transport_ready(sg_transport_status_t *st);

/** True while a mode change waits for old streams (step 3): an owner of an
 *  idle stream (peer, rotation) closes it now instead of at its next use,
 *  so the change completes without waiting for the caller's timeout. */
bool sg_core_switch_waiting(void);

/** True in TOR_STRICT: onion hosts may be chosen and opened. */
bool sg_core_onion_allowed(void);

/** True if the current mode's transport may share circuits between
 *  streams, i.e. the isolation tuple matters (not the direct transport). */
bool sg_core_isolation_matters(void);

/** Fill iso for a relay connection. relay_id: the relay's keyHash. slot and
 *  its generation are used for SG_PURPOSE_PEER only (-1: no slot yet, as
 *  for the LGET of a link before a contact exists). */
void sg_core_isolation(sg_stream_isolation_t *iso, const uint8_t relay_id[SG_RELAY_ID_LEN],
                       sg_stream_purpose_t purpose, int slot);

/** Generation of a contact slot (0 if never freed). */
uint32_t sg_core_slot_generation(int slot);

/** The core stops (a profile lock, Phone 15b): opens in progress are
 *  cancelled, every registered stream is shut down, and every later open
 *  returns SG_STREAM_CANCELLED. The owners close their streams. */
void sg_core_transport_stop(void);

/** Wait until no stream is registered and no open runs (true), at most
 *  timeout_ms. */
bool sg_core_transport_idle(uint32_t timeout_ms);

/** A contact slot was freed: bump its generation in NVS (internal RAM
 *  stack) and shut down the slot's PEER streams (their owners see
 *  SG_STREAM_CLOSED and close them). Any task. */
void sg_core_slot_freed(int slot);

/** Shut down every registered stream with this purpose (and, for
 *  SG_PURPOSE_PEER, this slot; -1 = any). Returns how many. Any task. */
int sg_core_shutdown_streams(sg_stream_purpose_t purpose, int slot);

/** Streams in the registry now, and opens in progress (tests, logs). */
void sg_core_transport_counts(int *streams, int *opens);

/** Test builds (CONFIG_SIMPLEGO_TEST_TRANSPORT): opens tried since the last
 *  reset: [0] direct to a DNS name or address, [1] direct to an onion name,
 *  [2] the Tor transport to a DNS name or address, [3] the Tor transport to
 *  an onion name. reset: start again from 0. */
void sg_core_open_counts(unsigned out[4], bool reset);

#ifdef __cplusplus
}
#endif

#endif /* SG_TRANSPORT_CORE_H */
