/**
 * simplego_tor_start.h - Tor's start on a device with little memory (#105)
 *
 * Separate from the frozen transport API v1 (sg_transport.h, simplego_tor.h),
 * which is unchanged. For a device with little memory: it bounds the start's
 * heap, cancels a start, frees what only the start needed, chooses the
 * directory store and asks for new circuits. docs/integration-phone.md
 * describes the sequence.
 *
 * #108 (2026-12-12): the lending of a device block to the start (#105) was
 * withdrawn: it took 0.0 to 0.3 MB off the peak. Tor no longer takes or
 * returns any block of the device.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SIMPLEGO_TOR_START_H
#define SIMPLEGO_TOR_START_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** A ceiling for Tor's normal heap during the start, in bytes (0: none). Set
 *  before simplego_tor_start(). Crossing it stops the start with the status
 *  BLOCKED, reason MEMORY (simplego_tor_status.h) instead of an allocation
 *  failure. */
void sgtor_set_start_ceiling(uint32_t bytes);

/** Free what only the start needed. Tor calls it at ready itself; returns
 *  the heap freed, in bytes. */
uint32_t sgtor_release_start_memory(void);

/** Cancel a start that runs (or stop a ready Tor), from any task with at
 *  least 24 KB of stack: the load of the stored directory and Arti's bootstrap
 *  stop, the client is dropped, what the start held is freed; Tor is off and
 *  simplego_tor_start() may be called again. Waits at most `timeout_ms`;
 *  returns 0, or SG_STREAM_TIMEOUT if it is still stopping. On the desk board
 *  (#107) a cancel during the bootstrap returned after 3.2 s. */
int sgtor_start_cancel(uint32_t timeout_ms);

/** Where the stored directory lives: 0 the `tor_dir` flash partition, 1 files
 *  in /sdcard/tor (the device mounts /sdcard), 2 memory only. The default is
 *  the Kconfig choice SIMPLEGO_TOR_DIR_STORE. With 1, a missing or unreadable
 *  card means memory only: a cold start from the network, never a wait. */
void sgtor_set_dir_store(uint8_t kind);

/** #105: new circuits, as Tor Browser's "New identity", from any task: no
 *  current circuit (general or onion service) is given out again, onion
 *  service connections and descriptors are forgotten, and every open stream
 *  ends (SG_STREAM_CLOSED), so the core reconnects its relay on a new circuit;
 *  messages wait in the core's outbox meanwhile. The Guards stay. The PUBLIC
 *  phase goes READY -> RECONNECTING -> READY (never back to the start phases),
 *  and this RECONNECTING is not counted in `reconnects`. 0, or -1 if Tor is
 *  not running. */
int sgtor_new_circuits(void);

#ifdef __cplusplus
}
#endif

#endif /* SIMPLEGO_TOR_START_H */
