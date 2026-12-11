/**
 * SimpleGo - ui_dock.h
 * Phone 19: what the Dock's side handles do, and the lock settings that go
 * with them (Settings > GO).
 *
 * The right handle shows one of its functions (Standby, Deactivated), the
 * left one one of its own (Mute, the Memory hint, the Count hint). A tap
 * on a handle runs the function it shows; a tile in the opened Dock only
 * chooses it. The choice, the hint and the double tap's lock are a record
 * of the open profile (sealed, wiped with it). Mute is not stored: it is
 * the network switched off until the left handle switches it on again (or
 * a Deactivated lock, after which the phone connects again).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef UI_DOCK_PREFS_H
#define UI_DOCK_PREFS_H

#include <stdbool.h>

typedef enum {
    UI_DOCK_R_STANDBY = 0,
    UI_DOCK_R_DEACTIVATED,
    UI_DOCK_R_COUNT,
} ui_dock_right_t;

typedef enum {
    UI_DOCK_L_MUTE = 0,
    UI_DOCK_L_MEMORY,
    UI_DOCK_L_COUNTHINT,
    UI_DOCK_L_COUNT,
} ui_dock_left_t;

/** The hint the calculator shows on standby while messages wait */
typedef enum {
    UI_HINT_NONE = 0,
    UI_HINT_MEMORY,     /* "M" */
    UI_HINT_COUNT,      /* "( 3" */
} ui_hint_t;

/** What a lock without a named kind does (GO's double tap, auto-lock,
 *  Lock now): Settings > GO > Double tap */
typedef enum {
    UI_LOCK_STANDBY = 0,
    UI_LOCK_DEACTIVATED,
} ui_lock_kind_t;

/** The open profile's record (after the profile opened; defaults before) */
void ui_dock_load(void);

ui_dock_right_t ui_dock_right(void);
ui_dock_left_t ui_dock_left(void);
void ui_dock_right_set(ui_dock_right_t f);
void ui_dock_left_set(ui_dock_left_t f);

ui_hint_t ui_dock_hint(void);
void ui_dock_hint_set(ui_hint_t h);

ui_lock_kind_t ui_dock_lock_kind(void);
void ui_dock_lock_kind_set(ui_lock_kind_t k);

/** Settings > GO > Connection status: the status bar above the Dock */
bool ui_dock_status_bar(void);
void ui_dock_status_bar_set(bool on);

/** Mute: the network off (true) or on again; the Wi-Fi is switched on the
 *  UI worker. The handle and GO show it at once. */
bool ui_dock_muted(void);
void ui_dock_mute_set(bool on);
/** After a Deactivated lock the phone connects again: mute is off */
void ui_dock_mute_forget(void);

/** A tap on a handle: the function it shows runs (right) or switches
 *  (left: mute on or off, the hint on or off) */
void ui_dock_tap_right(void);
void ui_dock_tap_left(void);

/** The left handle's function is switched on (mute on, or its hint chosen) */
bool ui_dock_left_on(void);

#endif /* UI_DOCK_PREFS_H */
