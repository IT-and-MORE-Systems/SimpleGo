/**
 * SimpleGo - p4_apps.h
 * Phone 26: the Phone's side of the App host (components/sg_apphost).
 *
 * Three Apps are compiled in, each with its descriptor (sg_app.h):
 *  - the Vault (app_vault.c): hidden while deactivated, keeps storing;
 *    hooks settings_page, section_entry, wipe;
 *  - Tor (app_tor.c): one service, the Tor transport (its start is the
 *    transport mode TOR_STRICT, its stop DIRECT; budgets 56 KB internal and
 *    the 8,000,000 B region); hooks settings_page, status_line, wipe,
 *    lock_state;
 *  - Incognito (app_incognito.c): hidden while deactivated; hooks
 *    settings_page, quick_fn (Standby, Deactivated, the Memory and Count
 *    hints), wipe.
 * The records stay where Phone 22 put them: the Vault's and Incognito's in
 * the open profile's sealed record "ui_apps" (with the Apps page's order),
 * Tor's the device's (active while the stored mode is TOR_STRICT, its
 * removal in the plain NVS p4_tor/removed; the boot's region rule reads
 * the same). A test build adds lab Apps (lab.fail, lab.order,
 * lab.conflict) that the Apps page shows only after "app lab show".
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef P4_APPS_H
#define P4_APPS_H

#include <stdbool.h>
#include <stdint.h>
#include "sg_apphost.h"

extern const sg_app_desc_t p4_app_vault;

/** How long the Tor App's stop waits for Tor's real stop (Sascha
 *  2026-12-20) */
#define APP_TOR_STOP_LIMIT_MS 120000u
/** Tests: the Tor App's stop waits ms instead (0: the 120 s again) */
void app_tor_test_stop_limit(uint32_t ms);
extern const sg_app_desc_t p4_app_tor;
extern const sg_app_desc_t p4_app_incognito;

#define P4_APP_VAULT_ID     "simplego.vault"
#define P4_APP_TOR_ID       "simplego.tor"
#define P4_APP_INCOGNITO_ID "simplego.incognito"

/** Once, before the first profile opens: the port, the Apps, the host's
 *  quick functions and its side of every hook type */
void p4_apps_init(void);

/** After a profile opened (its records readable): the Apps resumed, the
 *  Dock's keys loaded (made from today's Dock once: the migration) */
void p4_apps_open(void);
/** Before a profile closes (main task, the lock's teardown) */
void p4_apps_close(sg_lock_state_t why);
/** Standby (LVGL task) */
void p4_apps_lock_state(sg_lock_state_t s);

/* ---- the profile's record of the Vault and Incognito (Phone 22) ---- */

/** The Apps page's order: n entries of 0 Vault, 1 Tor, 2 Incognito */
const uint8_t *p4_apps_order(void);
/** Move an App to the top of the order (stored) */
void p4_apps_order_first(uint8_t app);

/** The hook types registered or removed since the last call (a bit per
 *  sg_hook_type_t): the UI refreshes what they show */
uint32_t p4_apps_dirty_take(void);

/** The UI's refresh (LVGL task): called soon after a hook or a record
 *  changed, while a profile is open */
void p4_apps_set_refresh(void (*fn)(void));

/** Tests: the next wipe of the App fails (n times), its Remove shows it */
void p4_apps_test_wipe_fail(const char *id, int n);
/** Tests: the next wipes of the App take ms longer (its "Removing…"
 *  state can be seen); 0 ends it */
void p4_apps_test_wipe_delay(const char *id, int ms);
/** Tests: lab.fail's second service fails its start (on) */
void p4_apps_test_fail_start(bool on);
/** Tests: the lab Apps on the Apps page */
void p4_apps_test_lab_show(bool on);
bool p4_apps_test_lab_shown(void);
/** Tests: one line per App (state, hooks, services) and the ledger */
void p4_apps_test_report(void);

/** Tests: Incognito's wipe switches the calculator off (on) or is a dry
 *  run (off, the default of a test build: the calculator is the device's
 *  boot entry for every profile) */
void app_incognito_test_wipe_real(bool on);

/* used by the descriptors' files */
bool p4_apps_wipe_should_fail(const char *id);

#endif /* P4_APPS_H */
