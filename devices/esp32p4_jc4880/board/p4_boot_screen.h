/**
 * SimpleGo - p4_boot_screen.h
 * The SimpleGo mark centred on black (board code only)
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef P4_BOOT_SCREEN_H
#define P4_BOOT_SCREEN_H

/** Replace the active screen with the boot screen (takes the LVGL lock). */
void p4_boot_screen_show(void);

#endif /* P4_BOOT_SCREEN_H */
