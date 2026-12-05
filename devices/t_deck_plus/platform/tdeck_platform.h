/**
 * SimpleGo - tdeck_platform.h
 * The T-Deck Plus side of the core's platform interface (sg_platform.h).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef TDECK_PLATFORM_H
#define TDECK_PLATFORM_H

/** Register the T-Deck's SD card, bus lock and network state with the
 *  core. Call before simplego_core_init(). */
void tdeck_platform_register(void);

#endif /* TDECK_PLATFORM_H */
