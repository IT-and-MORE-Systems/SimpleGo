/**
 * SimpleGo - p4_memwatch.h
 * The internal RAM of the ESP32-P4 board, watched: allocations that
 * failed (always), and in test builds (CONFIG_SIMPLEGO_P4_MEM_WATCH) the
 * lowest free internal RAM per state, the moments it reached a new low,
 * the stack never used by every task and, with heap tracing, the
 * allocations that hold the internal RAM at its lowest.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef P4_MEMWATCH_H
#define P4_MEMWATCH_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

/* what the device is doing, for the lowest internal RAM per state */
typedef enum {
    P4_MEM_START = 0,       /* boot until the relay is online */
    P4_MEM_IDLE,            /* online, nothing under way */
    P4_MEM_INVITATION,      /* a one-time link being made */
    P4_MEM_HANDSHAKE,       /* a contact used it, until it is connected */
    P4_MEM_MESSAGE,         /* a message in or out (a few seconds) */
    P4_MEM_STATE_COUNT,
} p4_mem_state_t;

/** Counts failed allocations; in test builds starts the watcher. Early in
 *  app_main. */
void p4_mem_init(void);

/** The state from now on (test builds: the lowest RAM is kept per state) */
void p4_mem_state(p4_mem_state_t s);

/** Allocations that failed since the start, and the size of the last */
uint32_t p4_mem_failures(size_t *last_size);

/** Log the lowest internal RAM per state, the new lows (when, in which
 *  state, the largest block then), the stack never used by every task and
 *  the allocation failures */
void p4_mem_report(void);

/** Test builds with heap tracing: trace the allocations from now on and
 *  keep the ones still held when the free internal RAM (psram: the free
 *  PSRAM) first goes below below_kb; logged by p4_mem_report. 0 stops. */
void p4_mem_trace(int below_kb, bool psram);

/** Test builds (Phone 18f addendum 1): sample the largest free PSRAM
 *  block and the free PSRAM every 100 ms from on until off; off logs the
 *  first block, the lowest block and the lowest free total (numbers
 *  only). label names the window in the log. No-op in other builds. */
void p4_mem_psram_window(bool on, const char *label);

#endif /* P4_MEMWATCH_H */
