/* sg_tor_eta.h - internal: the estimate to READY from progress (#133, sg_tor_eta.c). Not a public header of the
 * component's API (no simplego_ prefix); the public call is simplego_tor_status_eta() in simplego_tor_status.h.
 * SPDX-License-Identifier: AGPL-3.0 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "simplego_tor_status.h"
/* #135: the measured phase times to READY (0.1 s, per SG_TOR_PHASE_*; 0: none): warm (#105) or cold under load (#134). */
const uint16_t *sgtor_eta_table(bool warm);
/* Seconds to READY. table_ds: the phase's measured time to READY (0.1 s); next_ds: the next phase's; in_ms: time
 * in the phase; done/total: the phase's progress (total <= 0: none). Out: uncertain (1: an overrun or an early
 * rate), by_progress (1: from the rate), permille (progress, 0xFFFF: none). */
/* #135 flags: the phase's progress figure may run ahead of the phase (the consensus phase's channel bytes,
 * other streams included): the rest is never below the time rest. */
#define SGTOR_ETA_RATE_FLOOR 1u
/* #137 flag: the figure is the consensus response body's own bytes (not the phase): the phase goes on after the
 * body (decoding, checks: 5/8 of its measured time, #134/#136). The rest is the body's rate rest plus that part;
 * once the body is complete, the time rest. */
#define SGTOR_ETA_BODY 2u
/* #137: the cold table chosen by the consensus body's measured rate: quiet (no other load: #134 A, #136 A) or
 * under load (#134 B, E). */
const uint16_t *sgtor_eta_table_cold(bool quiet);
/* #137: from the consensus body's KiB after in_ms in the phase: 1 quiet, 0 under load, -1 not known yet (under
 * 5 % of 742 KiB or under 3 s). */
#define SGTOR_ETA_QUIET_KIBPS 25u
int sgtor_eta_quiet(int32_t body_kib, uint32_t in_ms);
uint16_t sgtor_eta_calc(uint16_t table_ds, uint16_t next_ds, uint32_t in_ms, int32_t done, int32_t total,
                        uint8_t flags, uint8_t *uncertain, uint8_t *by_progress, uint16_t *permille);
/* #139: the phase whose table and progress estimate a BLOCKED start that Arti retries by itself: the phase it blocked
 * in (`before`), the consensus phase for the phases before it; SG_TOR_PHASE_COUNT: none. */
uint8_t sgtor_eta_retry_phase(uint8_t before);
