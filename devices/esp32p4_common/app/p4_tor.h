/**
 * SimpleGo - p4_tor.h
 * Phone 19d: what the P4 knows of Tor's start, for the locked Tor start
 * screen (ui_torstart.c).
 *
 * The source is the Tor component's status interface (the start screen
 * reads the PUBLIC class only, simplego_tor_status.h). The release build shows the start screen only
 * when that interface is linked and the core is in TOR_STRICT (rule 8):
 * without Tor in the image nothing here ever reports a start. Test builds
 * add a simulator that plays a warm start of about 50 s (the phase times
 * of the Tor chat's #096 measurements, shortened).
 *
 * The sequence: unlock, p4_tor_begin() starts Tor, the start screen ends
 * at READY and the UI is built. Tor gets none of the shared 9 MB block
 * (phone-tor-comm-023: it helped Tor's peak by 0.0 to 0.3 MB): it stays
 * with the Phone for Argon2id and the page images.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef P4_TOR_H
#define P4_TOR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "simplego_tor_status.h"

typedef struct {
    sg_tor_status_public_v2_t pub;  /* PUBLIC class only */
    int32_t remaining_s;            /* estimated seconds to ready, -1: no estimate */
    bool uncertain;                 /* Phone 19z5: Tor's estimate is rough (past its measured time or an early rate) */
    bool sim;                       /* from the test simulator */
} p4_tor_view_t;

/** Tor's start is running (TOR_STRICT, Tor linked or simulated) and has
 *  not reached READY: the UI shows the start screen instead of the chats */
bool p4_tor_start_pending(void);

/** The current view (any task, cheap); false: no Tor start to show */
bool p4_tor_view(p4_tor_view_t *out);

/* ---- Phone 19t: the real Tor (a build with sdkconfig.defaults.devtor);
 * without the component these do nothing ---- */

/** Once at boot, before the first simplego_core_init() */
void p4_tor_init(void);
/** Phone 19v: Tor's PSRAM region (SIMPLEGO_TOR_ARENA_MIN_BYTES, 8,000,000 B),
 *  reserved at boot right after the shared block, only when the stored
 *  mode is TOR_STRICT; false if not reserved. Handed to Tor with
 *  simplego_tor_set_arena() before its first start. */
bool p4_tor_region_reserve(void);
#define P4_TOR_REGION_BYTES 8000000u    /* SIMPLEGO_TOR_ARENA_MIN_BYTES (Kconfig SIMPLEGO_TOR_REGION_BYTES) */
bool p4_tor_region(void **base, size_t *len);
/** Test builds: the region's figures (simplego_tor_arena_stats), numbers only */
void p4_tor_arena_log(void);
/* ---- template release 1: Tor is the Tor App (simplego.tor, comm-036) ----
 * Compiled in or not (linked); active while the stored mode is TOR_STRICT;
 * removed: its region is never reserved, and its Guard state (the
 * "tor_state" partition) and its directory (/sdcard/tor) are wiped. The
 * removal is noted in the plain NVS (the device's, not a profile's). */
bool p4_tor_linked(void);
bool p4_tor_app_removed(void);
/** Phone 26, the Tor App's wipe hook: its Guard state and its stored
 *  directory deleted (a stop still on its way is waited for); 0 when both
 *  are gone, -1 otherwise (TOR_STRICT, Tor still running, an erase or a
 *  file that failed). Not on the LVGL task (it writes the flash). */
int p4_tor_app_wipe(void);
/** The device's note that the Tor App is removed (its record) */
void p4_tor_app_set_removed(bool on);
/** Phone 26 (Sascha 2026-12-20): Tor has really stopped: no start task
 *  waits, no stop runs (its wipe of the region included), nothing of Tor
 *  runs (Phone 30: simplego_tor_stopped) */
bool p4_tor_stopped(void);
/** No stop is on its way and Tor is not started: a stop that was waited for
 *  has ended. Unlike p4_tor_stopped() it does not ask Tor itself, so it may
 *  be asked often and from any task. */
bool p4_tor_stop_over(void);
/** Phone 30 (archive 0.161.0): a stop never waits for a directory save (the
 *  save is dropped, the last complete directory stays): 0.5 to 2.7 s. After
 *  P4_TOR_STOP_LATE_MS it counts as late (logged; it goes on, and the region
 *  is wiped only when nothing of Tor runs). P4_TOR_STOP_WAIT_MS: how long
 *  Deactivate and Remove of the Tor App wait for it, the wipe (0.2 s)
 *  included; then the sheet with "Try again". The lock never waits. With an
 *  expired stored directory Tor stops only after about 590 s (known,
 *  Native Tor #167), past this wait. */
#define P4_TOR_STOP_LATE_MS 3000u
#define P4_TOR_STOP_WAIT_MS 15000u
/** A stop, and wait until Tor has really stopped, at most ms; true:
 *  stopped. Not on the LVGL task. */
bool p4_tor_stop_wait_ms(uint32_t ms);
/** Phone 34: fn is called after every stop of Tor, when nothing of it runs
 *  any more, however long the stop took. On the stop's task: a stack in
 *  PSRAM, no NVS. One function, set once at start. */
void p4_tor_on_stopped(void (*fn)(void));
/** Phone 33: a p4_tor_stop_wait_ms is waiting for Tor now (the Tor App's
 *  cell says "Stopping Tor…"); fn (on the waiting task) hears its begin
 *  and end */
bool p4_tor_stop_waiting(void);
void p4_tor_on_stop_wait(void (*fn)(void));

/** After every simplego_core_init(): Tor's transport for TOR_STRICT */
void p4_tor_register(void);
/** The core's transport mode (sg_platform_t.transport_mode_changed):
 *  TOR_STRICT starts Tor, DIRECT stops it */
void p4_tor_mode(bool strict);
/** The Wi-Fi: associated or not (link), an address got or lost (ip) */
void p4_tor_link(bool up);
void p4_tor_ip(bool up);

/** After the unlock: Tor's start begins. Main task. */
void p4_tor_begin(void);

/** The profile closes (a Deactivated lock): Tor's stop begins and goes on
 *  in the background (Phone 26: the lock never waits for it; an unlock
 *  during it waits for the stop and then starts Tor), the simulated start
 *  stops. Main task. */
void p4_tor_end(void);

/** Addendum 1: Cancel on the start screen. Tor's start stops and the
 *  phone stays offline (never a direct connection): the caller switches
 *  the Wi-Fi off. LVGL task. */
void p4_tor_cancel(void);
/** Offline after a Cancel, until p4_tor_restart() */
bool p4_tor_offline(void);
/** Tor's start again after a Cancel (the caller switches the Wi-Fi on and
 *  shows the start screen). LVGL task. */
void p4_tor_restart(void);

/* ---- Phone 19e: the security centre ---- */

/** The counts and ages of simplego_tor_status.h, v2 (UNLOCKED class: an
 *  unlocked device only; rounded there). False: no Tor on the device. */
bool p4_tor_unlocked(sg_tor_status_unlocked_v2_t *out);

/** A new Tor identity (all circuits retired and built again, the guards
 *  stay): sgtor_new_circuits() when Tor is linked, else the test simulator.
 *  supported: a call exists; possible: Tor is ready now and no rebuild runs;
 *  rebuilding: a rebuild the user asked for is not yet READY again. LVGL
 *  task. */
bool p4_tor_rebuild_supported(void);
bool p4_tor_rebuild_possible(void);
bool p4_tor_rebuilding(void);
bool p4_tor_rebuild(void);

/** A phase's short English name for the log */
const char *p4_tor_phase_name(int phase);

#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
typedef enum {
    P4_TORSIM_WARM = 0,     /* a warm start with an estimate */
    P4_TORSIM_NOEST,        /* the same without an estimate */
    P4_TORSIM_BLOCK,        /* stops at "guard unreachable" after 20 s */
} p4_torsim_kind_t;

/** Test console: the next p4_tor_begin() (the next unlock) simulates a
 *  start of this kind; off: no simulation */
void p4_torsim_arm(bool on, p4_torsim_kind_t kind);
/** Test console: a simulated start now (the UI shows the start screen) */
void p4_torsim_now(p4_torsim_kind_t kind);
/** Test console: one line with the view */
void p4_torsim_print(void);
/** Test console: the simulated start holds where it is (no new phase)
 *  or goes on */
void p4_torsim_pause(bool on);
/** Phone 19i: a simulated start runs and is not READY: the core is kept
 *  from the relay as a real Tor start keeps it (TOR_STRICT) */
bool p4_torsim_holds_relay(void);
/** Phone 19t, test console "tor [cold|dirclear]": the real Tor's state;
 *  cold: the next start provisions an empty Guard state; dirclear: the
 *  stored directory on the card goes (only while Tor is stopped) */
void p4_tor_console(const char *arg);
#endif

#endif /* P4_TOR_H */
