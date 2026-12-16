/**
 * SimpleGo - ui_apps.h
 * Template release 1, section 7: the App system of the Phone.
 *
 * Three Apps are compiled in: the Vault (simplego.vault), Tor
 * (simplego.tor) and Incognito (simplego.incognito; the calculator is one
 * of its disguise models). Each has a record: installed, active, required.
 *  - Deactivate: the App is hidden; its data and its function stay (the
 *    Vault keeps storing received files, encrypted, invisibly).
 *  - Remove: a warning that names what is lost, then everything of the App
 *    is wiped (Vault: all files and all their links in Spaces; Tor: its
 *    Guard state and directory; Incognito: the calculator and its
 *    settings). A required App cannot be removed.
 * The Vault's and Incognito's records belong to the open profile (sealed
 * with it); Tor's are the device's: it is active while the stored mode is
 * TOR_STRICT (its 7 MiB region is reserved at boot only then) and its
 * removal is noted in the plain NVS (p4_tor.h).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef UI_APPS_H
#define UI_APPS_H

#include <stdbool.h>

typedef enum {
    UI_APP_VAULT = 0,
    UI_APP_TOR,
    UI_APP_INCOGNITO,
    UI_APP_COUNT,
} ui_app_t;

/** The open profile's records (after the profile opened; defaults before) */
void ui_apps_load(void);

bool ui_app_installed(ui_app_t a);
bool ui_app_active(ui_app_t a);         /* installed and switched on */
bool ui_app_required(ui_app_t a);

/** The Vault's files in bytes (its index, in RAM) */
#include <stdint.h>
uint64_t ui_apps_vault_bytes(void);

/** The Apps page (registers its level-2 builder) */
void ui_apps_init(void);

/** Tests: an App installed again, or marked required */
void ui_app_test_install(ui_app_t a);
void ui_app_test_required(ui_app_t a, bool on);

#endif /* UI_APPS_H */
