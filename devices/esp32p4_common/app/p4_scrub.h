/**
 * SimpleGo - p4_scrub.h
 * The free RAM zeroed after the Deactivated lock, behind the calculator
 * (Phone 15b, 15c, 17; Phone 19h: in large steps, on its own task).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef P4_SCRUB_H
#define P4_SCRUB_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

/** The lock, after the keys, the core's blocks and the shared block are
 *  zeroed: every free heap byte is zeroed on a task of its own on CPU 1
 *  (the frame interrupt is on CPU 0), while the core starts again and the
 *  calculator takes a calculation. */
void p4_scrub_start(void);

/** Blocks until the zeroing that p4_scrub_start began is done (at once if
 *  none runs). Before anything of a profile is loaded again. Returns the
 *  microseconds waited. */
int64_t p4_scrub_wait(void);

/** Test builds: "wipe plant" (blocks in PSRAM and internal RAM filled with
 *  a test pattern, then freed) and "wipe scan" (the pattern counted in
 *  every heap, used and free, and the static data). True: the line was
 *  one of these. */
bool p4_scrub_test_line(const char *line);

#endif /* P4_SCRUB_H */
