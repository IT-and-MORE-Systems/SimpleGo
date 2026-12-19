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
 * #130 (2026-12-17): one region for all of Tor. The region is registered as
 * a heap of its own; every allocation of Tor (Rust heap of every size, its C
 * heap, its thread stacks) comes from it and nothing of Tor's from the
 * device's PSRAM heap or internal RAM's heap. The places of #114 are gone;
 * CONFIG_SIMPLEGO_TOR_ARENA_THRESHOLD_KB has no effect with a region.
 * simplego_tor_region_stats() (new) shows the region's use.
 * #131: the region carries Tor's capability alone (no request of the device
 * can land in it); simplego_tor_region_wipe() (new) zeroes its free bytes after
 * a stop.
 * docs/integration-phone.md, section "One region for all of Tor".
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

/** The region size to give Tor, in bytes (#130: all of Tor, 8,000,000 B =
 *  7.63 MiB; CONFIG_SIMPLEGO_TOR_REGION_BYTES is the same value for a
 *  device that takes it from Kconfig). Since #130 the region holds Tor's
 *  whole memory: its Rust heap, its C heap and its thread stacks.
 *  docs/engineering/130-one-region-results.md. (#114's value was 7 MiB for
 *  the large blocks only.) */
#define SIMPLEGO_TOR_ARENA_MIN_BYTES 8000000u

/** Hand Tor its region. Call once per boot, before the first
 *  simplego_tor_start() (or the start's preload), and before anything of Tor
 *  allocates: #133: before simplego_tor_init(), which makes Tor's first Rust
 *  blocks (about 200 B of service statics; made before the region they stay
 *  outside it for the boot). `base`: PSRAM
 *  (8-bit capable), 16-byte aligned, for example one block the device took
 *  from its PSRAM heap at boot; `len`: SIMPLEGO_TOR_ARENA_MIN_BYTES (2 MiB
 *  to a larger value are accepted; a start in a smaller region may end
 *  BLOCKED, reason MEMORY). #130: the region becomes a heap of its own
 *  (ESP-IDF heap_caps_add_region_with_caps, capability MALLOC_CAP_PID7, which
 *  no code of the device may ask for); every allocation of Tor comes from it:
 *  its Rust heap, its C heap and its thread stacks. A request it cannot serve
 *  ends the start with BLOCKED, reason MEMORY, never an abort. The region is
 *  Tor's until the device restarts; the device must neither free nor zero it
 *  (#131: to clear Tor's data after a stop, simplego_tor_region_wipe()).
 *  Returns ESP_OK, ESP_ERR_INVALID_ARG (null, not 16-byte aligned, not PSRAM),
 *  ESP_ERR_INVALID_SIZE, ESP_ERR_INVALID_STATE (set already, or a start has
 *  begun) or ESP_FAIL (ESP-IDF refused the region). Without this call Tor
 *  allocates from the device's PSRAM heap as 0.112.0. */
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

/** The region's figures; ESP_ERR_INVALID_STATE (all zero) without a region.
 *  #130: len, used, peak, largest_free, refused, blocks, refused_size and
 *  biggest describe the one heap; the layout fields stay 0. */
esp_err_t simplego_tor_arena_stats(simplego_tor_arena_stats_t *out);

/* ---- #130: one region for all of Tor -------------------------------------- */

/** The region's figures (#130), in bytes unless said otherwise. Everything of
 *  Tor in the region is counted: blocks with the heap's own overhead, stacks,
 *  the C heap. */
typedef struct {
    size_t len;              /**< the region's length */
    size_t used;             /**< in use now */
    size_t peak;             /**< the most in use at once since the current start began */
    size_t peak_since_boot;  /**< the most in use at once since the region was set */
    size_t largest_free;     /**< the largest free block now */
    size_t blocks;           /**< blocks in use now */
    size_t free_blocks;      /**< free blocks now (fragmentation) */
    size_t refused;          /**< requests the region could not serve (since boot) */
    size_t refused_size;     /**< the size of the last refused request */
    size_t biggest;          /**< the largest single request (since boot) */
    size_t below_reserve;    /**< times the free part fell below `reserve` (each stops a start) */
    size_t reserve;          /**< free bytes kept for requests in flight when a start stops */
    size_t escaped;          /**< small requests served outside the region because it was full (expected 0) */
    size_t escaped_bytes;    /**< their bytes */
    size_t escaped_live;     /**< bytes of them still allocated outside */
    size_t starts;           /**< starts since boot */
    size_t used_at_start;    /**< in use when the last start began (what Tor kept from earlier starts) */
    size_t tor_block_bytes;  /**< Tor's heap blocks in the region (Rust and C heap; heap block sizes, stacks not) */
    size_t all_block_bytes;  /**< all blocks in the region; minus Tor's blocks and Tor's stacks: not Tor's (expected 0) */
} simplego_tor_region_stats_t;

/** The region's figures (#130); ESP_ERR_INVALID_STATE (all zero) without a region. */
esp_err_t simplego_tor_region_stats(simplego_tor_region_stats_t *out);

/* ---- #131: the secure wipe of the region ---------------------------------- */

/** What simplego_tor_region_wipe() did, in bytes unless said otherwise. */
typedef struct {
    size_t len;            /**< the region's length */
    size_t wiped;          /**< free bytes overwritten (with 0; 0xFE under comprehensive heap poisoning) */
    size_t metadata_free;  /**< bytes of the heap's own words in the free blocks (list and neighbour pointers into the region, no data), kept */
    size_t free_blocks;    /**< free blocks walked */
    size_t left_blocks;    /**< blocks still allocated in the region (Tor's boot-time statics after a stop; not wiped) */
    size_t left_bytes;     /**< their bytes (heap block sizes) */
    size_t not_wiped;      /**< free data bytes found not wiped by the check after the wipe (expected 0) */
    size_t escaped_live;   /**< bytes of Tor still allocated outside the region (expected 0) */
    size_t threads_alive;  /**< Tor's threads still there (the wipe refuses while any is) */
    int intact;            /**< 1: ESP-IDF's integrity check of the region's heap passed after the wipe */
} simplego_tor_region_wipe_t;

/** #131: the secure wipe. Call after simplego_tor_stop() has returned 0 (and
 *  before the next start): overwrites every free byte of the region with 0,
 *  keeping the heap's own words (the free list and neighbour pointers), so the
 *  region stays Tor's heap and the next start in the same boot uses it as
 *  before. Blocks still allocated (Tor's boot-time statics, `left_*`) are not
 *  touched. Since #131 a block of Tor's that had to be served outside the
 *  region (expected never) is zeroed when it is freed. Returns ESP_OK (wiped,
 *  checked: no free data byte left, heap intact), ESP_ERR_INVALID_STATE (no
 *  region, or a thread of Tor is still there: nothing wiped, call again
 *  later), ESP_ERR_INVALID_ARG (null) or ESP_FAIL (the check after the wipe
 *  failed: see `not_wiped`, `intact`). Takes the region heap's lock while it
 *  writes (about 8 MB of PSRAM). Not from an ISR. */
esp_err_t simplego_tor_region_wipe(simplego_tor_region_wipe_t *out);

#ifdef __cplusplus
}
#endif

#endif /* SIMPLEGO_TOR_START_H */
