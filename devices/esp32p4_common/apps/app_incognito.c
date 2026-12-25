/**
 * SimpleGo - app_incognito.c
 * Phone 26: the Incognito App's descriptor (simplego.incognito). The
 * calculator is one of its disguise models.
 *
 * Phone 37: an App like any other. A fresh device does not have it; the user
 * installs it, activates it and chooses his calculation. It is active exactly
 * while the key store says that a calculation opens the device
 * (sg_profile_calc_enabled; activating it ends the host's PIN): its hook lock_surface, the calculator in front,
 * is refused by the host without one, so Activate without a calculation
 * changes nothing (p4_apps.c). Deactivate and Remove ask for the present
 * calculation and switch the calculator off (ui_apps.c, ui_calc_pages.c).
 * Its hooks: settings_page (its own page), quick_fn (the Memory and the
 * Count hint: the Dock's tokens simplego.incognito/memory_hint and so on;
 * Standby and Deactivated are the host's), lock_surface, wipe (the calculator off if it is still on, the
 * emergency profile kept).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "p4_apps.h"
#include "ui_main.h"
#include "ui_dock.h"
#include "ui_apps.h"
#include "screens/ui_screens.h"
#include "sg_profile.h"

#include "esp_log.h"

static const char *TAG = "APP_INCOGNITO";

static void inc_settings(void *ctx)
{
    (void)ctx;
    ui_apps_show(UI_APP_INCOGNITO);
}

static sg_app_err_t inc_wipe(void *ctx)
{
    (void)ctx;
    if (p4_apps_wipe_should_fail(P4_APP_INCOGNITO_ID)) return SG_APP_E_FAIL;
    /* off already after a Remove from the UI (the calculation was asked) */
    int rc = sg_profile_calc_enabled() ? sg_profile_calc_off(false) : 0;
    ESP_LOGI(TAG, "Incognito wiped: calculator off rc %d", rc);  // log-ok: a code
    return rc == 0 ? SG_APP_OK : SG_APP_E_FAIL;
}

/* ---- the quick functions (LVGL task) ---- */

static sg_app_err_t qf_hint(void *ctx)
{
    ui_dock_quick_hint((ui_hint_t)(intptr_t)ctx);
    return SG_APP_OK;
}

static bool qf_hint_on(void *ctx)
{
    return ui_dock_hint() == (ui_hint_t)(intptr_t)ctx;
}

static const sg_quickfn_t QUICK[] = {
    { "memory_hint", "S_DK_MEMORY", qf_hint, qf_hint_on, (void *)(intptr_t)UI_HINT_MEMORY },
    { "count_hint", "S_DK_COUNT", qf_hint, qf_hint_on, (void *)(intptr_t)UI_HINT_COUNT },
};

static const sg_hook_settings_ops_t SETTINGS = { inc_settings };
static const sg_hook_wipe_ops_t WIPE = { inc_wipe };

static const sg_hook_t HOOKS[] = {
    { SG_HOOK_SETTINGS_PAGE, "S_APP_INCOGNITO", &SETTINGS, NULL },
    { SG_HOOK_QUICK_FN, NULL, NULL, NULL },
    { SG_HOOK_LOCK_SURFACE, NULL, NULL, NULL },
    { SG_HOOK_WIPE, "S_APP_LOST_INCOGNITO", &WIPE, NULL },
};

/* what the Store says about it (each sentence true for this firmware) */
static const sg_app_info_t INFO = {
    .line_key = "S_AI_LINE",
    .about_key = "S_AI_ABOUT",
    .does = { "S_AI_D1", "S_AI_D4", "S_AI_D5", "S_AI_D6", "S_AI_D3" },
    .news = { "S_AI_N1", "S_AI_N2" },
    .date = 20261225,
    .category_key = "S_AP_C_PROT",
    .scope_key = "S_AP_DEVICE",
    .scope_sub_key = "S_AP_ALL_PROF",
    .stored_key = "S_AI_STORED",
    .leaves_key = "S_AP_NOTHING",
    .sees_key = "S_AP_NOTHING",
    .use = { { SG_APP_USE_LOCK, "S_AI_U1" },
             { SG_APP_USE_DOCK, "S_AI_U2" } },
    .know = { "S_AI_K1", "S_AI_K2", "S_AI_K3", "S_AI_K4" },
    .needs_key = "S_AP_NOTHING",
    .offline_key = "S_AP_WORKS",
    .settings_key = "S_AI_SET",
};

const sg_app_desc_t p4_app_incognito = {
    .sdk_version = SG_APP_SDK_VERSION,
    .id = P4_APP_INCOGNITO_ID,
    .name_key = "S_APP_INCOGNITO",
    .version = 1,
    .default_state = SG_APP_ABSENT,
    .deactivate_policy = SG_APP_STOP_KEEP_DATA,
    .hooks = HOOKS,
    .n_hooks = SG_APP_COUNT_OF(HOOKS),
    .quick = QUICK,
    .n_quick = SG_APP_COUNT_OF(QUICK),
    .remove_warning_key = "S_APP_LOST_INCOGNITO",
    .info = &INFO,
};
