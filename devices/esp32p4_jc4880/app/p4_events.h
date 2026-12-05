/**
 * SimpleGo - p4_events.h
 * The core's events on the ESP32-P4 board (serial log, no UI yet)
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef P4_EVENTS_H
#define P4_EVENTS_H

/** Queue, task and the core's event handler; before simplego_core_run. */
void p4_events_start(void);

#endif /* P4_EVENTS_H */
