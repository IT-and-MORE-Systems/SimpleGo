/**
 * SimpleGo - p4_platform.h
 * The core's platform table on the ESP32-P4 JC4880 board
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef P4_PLATFORM_H
#define P4_PLATFORM_H

/** Register the board's sg_platform_t with the core (before
 *  simplego_core_init). */
void p4_platform_register(void);

#endif /* P4_PLATFORM_H */
