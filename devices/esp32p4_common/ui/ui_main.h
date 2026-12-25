/**
 * SimpleGo - ui_main.h
 * The P4 UI: start, the core's events, shared state (network status,
 * brightness, time formatting) and the frame counter.
 *
 * Every function here runs on the LVGL task or under lvgl_port_lock(),
 * except ui_start and ui_core_event, which take the lock themselves.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef UI_MAIN_H
#define UI_MAIN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "simplego_core.h"
#include "ui_nav.h"
#include "widgets/ui_bg.h"
#include "ui_prefs_rules.h"

/** Build the first page: setup while no profile or no Wi-Fi network is
 *  stored, otherwise the chats. After simplego_core_load and the SD card
 *  mount; takes the LVGL lock. */
void ui_start(void);

/** A core event (from the device's event task): takes the LVGL lock */
void ui_core_event(const sg_event_t *e);

/** Test builds: a serial console line for the UI (tap, swipe, go, type,
 *  shot, ...). Takes the LVGL lock. True if it was a UI line. */
bool ui_test_line(const char *line);

/** Test builds (CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE): read the serial
 *  console on a task of its own, from boot on (before ui_start). */
void ui_test_start(void);

/** Entropy safe state (ui_safe.c): replace the boot screen with the
 *  safe-state screen (simplego_core_init returned
 *  SIMPLEGO_CORE_SAFE_STATE). The only UI call in that state. */
void ui_safe_state_show(void);

/** The setup is done: go to the chats (from the last setup page) */
void ui_setup_done(void);

/** First setup step still to do, or NULL if none: page definition */
const ui_page_def_t *ui_setup_first(void);

/** The stored UI settings: language, time zone, brightness, auto-lock
 *  (the lock screen needs them before ui_start). Under the LVGL lock. */
void ui_prefs_load(void);

/* ---- appearance (Phone 17): a record of the open profile ---- */

/** The profile's accent and GO position, read and applied (the accent's
 *  images recoloured): ui_start, before the first page. LVGL task. */
void ui_appear_load(void);

/** The accent stored for the open profile; the caller applies it */
void ui_appear_set_accent(int accent);

/** A swatch was tapped: the accent's images are made on the worker, then
 *  the screen fades to it (ui_nav_fade) and the profile keeps it. false:
 *  nothing to do (the accent in use, or one still being made). */
bool ui_appear_pick(int accent);
bool ui_appear_busy(void);

/** The chat list's Contacts sorted by name, A-Z (false: by the last
 *  message, the default); stored with the accent */
bool ui_contacts_by_name(void);
void ui_contacts_by_name_set(bool on);
/** Phone 18 addendum 3: a vault area (sg_area_t) shows thumbnails (true)
 *  or the detail list; kept per profile */
bool ui_vault_grid(int area);
void ui_vault_grid_set(int area, bool grid);

/** GO in the field of a conversation (false: GO in the dock) */
bool ui_go_in_field(void);
void ui_go_in_field_set(bool on);

/** Phone 17b: the backgrounds of the open profile (stored with the
 *  accent; before an unlock the defaults, which nothing shows) */
const ui_bg_prefs_t *ui_bg_prefs(void);
void ui_bg_prefs_set(const ui_bg_prefs_t *b);

/* ---- the lock (ui_lock.c): the PIN entry, the calculator, or neither
 * (then a lock makes the screen dark and a touch opens it) ---- */

/** The PIN entry or the calculator on the screen (the key store says
 *  which): from
 *  app_main after NVS and sg_profile_boot; takes the LVGL lock. Starts
 *  the task that checks the calculations. */
void ui_lock_show(void);

/** Block until a calculation opened a profile (app_main) */
void ui_lock_wait(void);

/** app_main after ui_start: the chats come in from the right over the
 *  calculator (if there is one); then the profile counts as open. */
void ui_lock_opened(void);

/** Lock now (LVGL task; nothing while no profile is open): the open page leaves to the right over the
 *  calculator, which then stays; the core is told to stop. app_main takes
 *  the rest down without a restart (ui_lock_wait_closed). */
void ui_lock_now(void);

/** Phone 19: the two locks. Deactivated: the lock above (network off,
 *  keys wiped). Standby: the calculator over the open profile, which stays
 *  connected and keeps receiving (ui_lock.c). ui_lock_now does what
 *  Settings > GO says. */
void ui_lock_deactivate(void);
void ui_lock_standby(void);
bool ui_lock_standby_on(void);
/** A lock's surface is in front, comes or gives way (Phone 37) */
bool ui_lock_covers(void);
/** Phone 24e: the profile is open and shown (not the calculator, not
 *  standby): only then may a notice of the profile appear */
bool ui_lock_is_open(void);
/** A core event (the LVGL task): the standby hint follows the messages */
void ui_lock_event(const sg_event_t *e);

/** app_main, after simplego_core_run returned: blocks until a lock. */
void ui_lock_wait_closed(void);

/** When the last Deactivated lock began (esp_timer us: the tap, or the
 *  call of ui_lock_now), for the lock's timings */
int64_t ui_lock_started_us(void);
/** Phone 26: the profile that closes now closes for another one (the
 *  emergency calculation typed on standby: a profile switch) */
bool ui_lock_closing_is_switch(void);

/** Phone 26 (Sascha 2026-12-20): a restart that waits until Tor has
 *  stopped and its region is wiped, with "Stopping Tor…" on the screen (1 to
 *  3 s, at most 10 s); then the chip restarts. LVGL task. (The Phone's Settings have
 *  no Restart or Power off yet; the test console's "reboot" uses it.) */
void ui_restart(void);

/** app_main, the core stopped: the UI's part of the lock. Jobs of the
 *  worker end, every page and image cache goes, the buffers that held
 *  pages and the free stack of the LVGL task and the worker are zeroed,
 *  and all three frame buffers are drawn again with the calculator. */
void ui_lock_teardown(void);

/** app_main, the core started again with the profile locked: the unlock
 *  task checks calculations again (one typed meanwhile at once). */
void ui_lock_rearm(void);

/** Overwrite the calling task's unused stack below the caller (with the
 *  FreeRTOS fill byte; the overflow canary at its end is kept). */
void ui_stack_wipe(void);
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
/** Phone 19y: the fewest stack bytes a task of this name had left before
 *  one of its wipes (UINT32_MAX: it never wiped). */
uint32_t ui_stack_peak_before_wipes(const char *name);
extern volatile bool g_ui_stack_peak_pause;
#endif

/** Auto-lock without touch: the choice 0: 1 minute, 1: 5, 2: 15 minutes
 *  (UI_AUTOLOCK_COUNT and the stored values: ui_prefs_rules.h) */
int ui_autolock(void);
void ui_autolock_set(int i);
void ui_autolock_load(void);
/** The wait in words ("1 minute", "15 minutes") */
const char *ui_autolock_text(int i);
/** The timer that locks after the wait (ui_start) */
void ui_autolock_start(void);

/* ---- network status (Chats status line) ---- */

typedef enum {
    UI_NET_OFFLINE = 0,     /* no Wi-Fi */
    UI_NET_CONNECTING,      /* Wi-Fi up, the home relay is not online yet */
    UI_NET_CONNECTED,       /* the home relay is online */
    UI_NET_TOR_WAIT,        /* Wi-Fi up, the transport (Tor) is not ready */
} ui_net_t;

ui_net_t ui_net_state(void);

/* ---- display ---- */

int ui_brightness(void);
void ui_brightness_set(int percent, bool store);

/* ---- time ---- */

/** The time zones to choose from (Settings, Display and language) */
int ui_tz_count(void);

/** Zone i's city in the UI language ("Berlin", "Wien") */
const char *ui_tz_city(int i);

/** The chosen zone (Europe/Berlin on a new device) */
int ui_tz_current(void);

/** Choose zone i: stored, in effect at once (every time shown is local) */
void ui_tz_set(int i);

/** Zone i's offset from UTC now, daylight saving included: "UTC+1" */
void ui_tz_offset_text(int i, char *out, size_t cap);

/** A message time for a list: "09:12", "Yesterday", "Mon", "5 Dec" */
void ui_time_list(int64_t ts, char *out, size_t cap);

/** A message time in a bubble: "09:12" */
void ui_time_clock(int64_t ts, char *out, size_t cap);

/** A date separator: "Today", "Yesterday", "Monday 1 Dec" style */
void ui_time_day(int64_t ts, char *out, size_t cap);

/** The local day number of a timestamp (for date separators) */
int32_t ui_day_of(int64_t ts);

/* ---- frame counter (transitions, scrolling) ---- */

void ui_fps_start(void);
void ui_fps_stop(void);
void ui_fps_frame(void);
uint32_t ui_fps_frames(void);
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
void ui_fps_gap_reset(void);
void ui_fps_gap_get(uint32_t *max_us, uint32_t *late);
#endif

/* ---- LVGL heap (PSRAM, ui_lv_mem.c) ---- */

size_t ui_lv_mem_used(void);

/* ---- contacts ---- */

/** A contact's name for the screen ("Contact N" if it has none) */
void ui_contact_name(int idx, char *out, size_t cap);

#endif /* UI_MAIN_H */
