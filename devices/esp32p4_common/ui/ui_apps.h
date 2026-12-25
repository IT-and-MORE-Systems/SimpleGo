/**
 * SimpleGo - ui_apps.h
 * Template release 1, section 7: the App system of the Phone; Phone 26:
 * on the App host (components/sg_apphost, apps/p4_apps.h).
 *
 * Three Apps are compiled in: the Vault (simplego.vault), Tor
 * (simplego.tor) and Incognito (simplego.incognito; the calculator is one
 * of its disguise models). Each has a descriptor and a record: installed,
 * active, required. The Apps page reads them from the App manager and runs
 * Activate, Deactivate and Remove through it (on the UI worker):
 *  - Get (Phone 37, addendum 1): installed and activated in one step;
 *    Incognito asks for its calculation first and is not installed without
 *    one. If only the activation fails, the App is installed and off, and a
 *    sheet or a toast says why.
 *  - Activate: a conflict is explained first and needs the user's yes (a
 *    required App blocks it); a start that does not fit the broker's
 *    grants is refused with a clear sheet, nothing changes.
 *  - Deactivate: the App's policy (the Vault and Incognito are hidden and
 *    keep working, Tor stops).
 *  - Remove: a warning that names what is lost, then the App's wipe; a wipe
 *    that does not confirm is shown and can be tried again. A required App
 *    cannot be removed.
 * Nothing of this looks different from Phone 22 while no App conflicts and
 * every start fits.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef UI_APPS_H
#define UI_APPS_H

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    UI_APP_VAULT = 0,
    UI_APP_TOR,
    UI_APP_INCOGNITO,
    UI_APP_COUNT,
} ui_app_t;

/** The open profile's records, the Apps resumed (after the profile opened) */
void ui_apps_load(void);
/** The lock's teardown (LVGL task): every cell state goes, and a step that
 *  still runs writes none into the profile opened next */
void ui_apps_wipe(void);

bool ui_app_installed(ui_app_t a);
bool ui_app_active(ui_app_t a);         /* installed and switched on */
bool ui_app_required(ui_app_t a);

/** The Vault's files in bytes (its index, in RAM) */
uint64_t ui_apps_vault_bytes(void);

/** Phone 37: the calculator was switched on or off (the code page): the App
 *  Incognito follows; remove: it was switched off to remove the App */
void ui_apps_calculator_changed(bool remove);

/** Phone 37, LVGL task: an App's settings, or its own page while it is not
 *  active, from any page; the list of all settings (Settings > Apps) */
void ui_apps_show(ui_app_t a);
void ui_apps_show_settings(void);
/** ui_home.c: a section opens (the Apps section with its first page) */
void ui_apps_page_opens(void);

/** Once: the App host and the Apps page (registers its level-2 builder) */
void ui_apps_init(void);

/** Phone 26: a section_entry hook for the section sec is registered (the
 *  Vault's cell while its App is active) */
bool ui_apps_section(int sec);
/** Phone 26: an App's status_line hook has a line now; *tone 2: carried
 *  (Tor: "Connected over Tor"), 1: on its way */
bool ui_apps_status_line(uint8_t *tone);
/** The text of an App's i18n key (its name, its warning) */
const char *ui_apps_text(const char *key);

/** Tests: an App installed again, or marked required */
void ui_app_test_install(ui_app_t a);
void ui_app_test_required(ui_app_t a, bool on);
/** Tests: a lifecycle step on the worker ("act", "deact", "remove", "install"; ID or
 *  0..2), without sheets; the result in the log (APPOP) */
bool ui_apps_test_op(const char *op, const char *id, bool confirmed);
/** Tests: the Apps page's own flow (sheets included) for an App: its switch
 *  ("toggle") or its Remove ("remove") */
bool ui_apps_test_ui(const char *what, const char *id);

#endif /* UI_APPS_H */
