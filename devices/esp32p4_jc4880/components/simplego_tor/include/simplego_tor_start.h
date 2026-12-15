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
 * #113 (2026-12-14): the arena. #114 (2026-12-15): its fixed layout (one
 * text place, two list places), 7 MiB, and the stats' layout fields.
 * #113's note follows: The device may hand Tor one contiguous PSRAM
 * region, reserved at boot before its heap fragments; every Tor allocation of
 * CONFIG_SIMPLEGO_TOR_ARENA_THRESHOLD_KB (default 1024 KiB) or more is made
 * there and nowhere else. docs/integration-phone.md, section "The arena".
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SIMPLEGO_TOR_START_H
#define SIMPLEGO_TOR_START_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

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

/* ---- #113: the arena ----------------------------------------------------- */

/** #114: the region has a fixed layout: one text place (the region minus the
 *  two list places) for the one large text of the directory at a time
 *  (requests of 2 MiB or more: a download's decoded body, the stored consensus
 *  text, a diff's result), and two list places of this size each for the
 *  router lists (the old and the new one during a refresh). Measured on the
 *  desk board: router list 1,213,920 to 1,215,960 B; the place leaves 18 %
 *  for a growing network. docs/engineering/114-arena-layout-results.md. */
#define SIMPLEGO_TOR_ARENA_LIST_BYTES 1441792u

/** The region size to give Tor, in bytes (7 MiB): a text place of 4.25 MiB
 *  (the largest text measured 3,641,456 B, grown in steps of 64 KiB) and the
 *  two list places of SIMPLEGO_TOR_ARENA_LIST_BYTES. No fragmentation: each
 *  place holds one block. #113's shared heap needed 12 MiB for the same use.
 *  docs/engineering/114-arena-layout-results.md. With it set the start
 *  ceiling counts only Tor's normal heap (see that report for the value). */
#define SIMPLEGO_TOR_ARENA_MIN_BYTES 7340032u

/** Hand Tor a region for its large blocks. Call once per boot, before the
 *  first simplego_tor_start() (or the start's preload). `base`: PSRAM
 *  (8-bit capable), 16-byte aligned; `len`: SIMPLEGO_TOR_ARENA_MIN_BYTES or
 *  more (a smaller region is accepted down to two list places plus 2 MiB, but
 *  a start may then end BLOCKED, reason MEMORY; a larger one enlarges the text
 *  place). From then on every allocation
 *  of Tor at or above the threshold comes from the region only: one that does
 *  not fit ends the start with BLOCKED, reason MEMORY, never an abort and never
 *  the normal heap. The region is empty at every start; after
 *  simplego_tor_stop() or sgtor_start_cancel() has returned 0 nothing of Tor
 *  points into it, and the device may zero it. It is Tor's until the device
 *  restarts. Returns ESP_OK, ESP_ERR_INVALID_ARG (null, not 16-byte aligned,
 *  not PSRAM), ESP_ERR_INVALID_SIZE, ESP_ERR_INVALID_STATE (set already, or a
 *  start has begun) or ESP_FAIL. Without this call Tor allocates as 0.112.0. */
esp_err_t simplego_tor_set_arena(void *base, size_t len);

/** The region's figures, in bytes. */
typedef struct {
    size_t len;           /**< the region's length */
    size_t used;          /**< in use now (bytes of the live blocks); 0 after a stop */
    size_t peak;          /**< the most in use at once since the current start began */
    size_t largest_free;  /**< the largest free place now */
    size_t refused;       /**< requests that did not fit (since boot) */
    size_t blocks;        /**< blocks in use now */
    size_t refused_size;  /**< the size of the last refused request */
    size_t biggest;       /**< the largest single request (since boot) */
    /* #114 (appended): the layout. */
    size_t text_len;      /**< the text place */
    size_t list_len;      /**< each of the two list places */
    size_t text_peak;     /**< the largest block the text place held (current start) */
    size_t list_peak;     /**< the most the list places held at once (current start) */
    size_t busy_refused;  /**< refusals because the places of that kind were taken (since boot) */
} simplego_tor_arena_stats_t;

/** The region's figures; ESP_ERR_INVALID_STATE (all zero) without a region. */
esp_err_t simplego_tor_arena_stats(simplego_tor_arena_stats_t *out);

#ifdef __cplusplus
}
#endif

#endif /* SIMPLEGO_TOR_START_H */
