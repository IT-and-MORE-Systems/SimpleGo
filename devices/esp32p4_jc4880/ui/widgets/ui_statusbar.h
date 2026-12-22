/**
 * SimpleGo - ui_statusbar.h
 * Phone 19: the connection status bar above the dock. It slides up from
 * behind the dock while the phone connects and shows the newest step the
 * core reported (Settings > GO > Connection status switches it off).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef UI_STATUSBAR_H
#define UI_STATUSBAR_H

#include <stdbool.h>
#include <stdint.h>
#include "lvgl.h"
#include "ui_strings.h"

/** Create the bar on screen, behind dock (ui_go_init) */
void ui_statusbar_init(lv_obj_t *screen, lv_obj_t *dock);

/** A status line of the core (English, as the T-Deck showed it), from any
 *  task: shown in its turn if it is a step (ui_status_step) */
void ui_statusbar_core(const char *text);

/** A step of the device itself (the Wi-Fi), on the LVGL task */
void ui_statusbar_local(const char *en);

/** Mute switched: a note alone ("Mute on: nothing arrives", "Mute off") */
void ui_statusbar_mute(bool on);

/** Phone 19d addendum 1: a note of the step table that stays up (en; NULL
 *  ends it) and makes the bar a button: tap runs on a tap */
void ui_statusbar_sticky(const char *en, void (*tap)(void));

/** The px the field of a conversation moves up for the bar (0 or 36) */
int32_t ui_statusbar_lift(void);

/** The px the bar covers above the dock now, on any page (0 or 36) */
int32_t ui_statusbar_over(void);

/** The bar and the dock in front of the pages */
void ui_statusbar_front(void);

/** ui_conv.c: the bar came or went, the open conversation lays out again */
void ui_conv_status_bar_changed(void);

#endif /* UI_STATUSBAR_H */
