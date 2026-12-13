/**
 * SimpleGo - p4_tor.h
 * Phone 19d: what the P4 knows of Tor's start, for the locked Tor start
 * screen (ui_torstart.c), and the shared block lent to Tor meanwhile.
 *
 * The source is the Tor component's status interface, PUBLIC class only
 * (simplego_tor_status.h). The release build shows the start screen only
 * when that interface is linked and the core is in TOR_STRICT (rule 8):
 * without Tor in the image nothing here ever reports a start. Test builds
 * add a simulator that plays a warm start of about 50 s (the phase times
 * of the Tor chat's #096 measurements, shortened), lends the shared block
 * as Tor would and returns it when its Tor is ready.
 *
 * The sequence (phone-tor-comm-015/016): the unlock's Argon2id hands the
 * shared block back; p4_tor_begin() lends it to Tor's start; Tor returns
 * it when it is ready (sgtor_release_start_memory() calls
 * sg_mem_lend_return()); the start screen ends at READY and the UI is
 * built. A lock or a calculation check takes the block back at once
 * (sg_mem.h).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef P4_TOR_H
#define P4_TOR_H

#include <stdbool.h>
#include <stdint.h>
#include "simplego_tor_status.h"

typedef struct {
    sg_tor_status_public_v2_t pub;  /* PUBLIC class only */
    int32_t remaining_s;            /* estimated seconds to ready, -1: no estimate */
    bool sim;                       /* from the test simulator */
} p4_tor_view_t;

/** Tor's start is running (TOR_STRICT, Tor linked or simulated) and has
 *  not reached READY: the UI shows the start screen instead of the chats */
bool p4_tor_start_pending(void);

/** The current view (any task, cheap); false: no Tor start to show */
bool p4_tor_view(p4_tor_view_t *out);

/** After the unlock (the shared block is free again): Tor's start begins
 *  and gets the shared block. Main task. */
void p4_tor_begin(void);

/** The profile closes (a Deactivated lock): the simulated start stops and
 *  a lent block comes back. Main task. */
void p4_tor_end(void);

/** Addendum 1: Cancel on the start screen. Tor's start stops, a lent
 *  block comes back zeroed, and the phone stays offline (never a direct
 *  connection): the caller switches the Wi-Fi off. LVGL task. */
void p4_tor_cancel(void);
/** Offline after a Cancel, until p4_tor_restart() */
bool p4_tor_offline(void);
/** Tor's start again after a Cancel (the caller switches the Wi-Fi on and
 *  shows the start screen): the shared block is taken back from the page
 *  images and lent again. LVGL task. */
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
/** Test console: one line with the view and the lend counters */
void p4_torsim_print(void);
/** Test console: the simulated start holds where it is (no new phase)
 *  or goes on */
void p4_torsim_pause(bool on);
#endif

#endif /* P4_TOR_H */
