/**
 * SimpleGo - app_incognito.c
 * Phone 26: the Incognito App's descriptor (simplego.incognito). The
 * calculator is one of its disguise models.
 *
 * Deactivate hides it (HIDE_KEEP_RUNNING), as in Phone 22: the calculator
 * keeps locking. Its hooks: settings_page (Settings > Lock), quick_fn
 * (Standby, Deactivated, the Memory and the Count hint: the Dock's tokens
 * simplego.incognito/standby and so on), wipe (the calculator off, the
 * emergency profile kept). The lock surface, its unlock path, the hints on
 * it and the boot entry stay the host's code until build step 4.
 *
 * A test build never switches the calculator off by itself: the wipe is a
 * dry run there unless the test console armed it ("app incwipe real"):
 * the calculator is the device's boot entry for every profile.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "p4_apps.h"
#include "ui_main.h"
#include "ui_dock.h"
#include "screens/ui_screens.h"
#include "sg_profile.h"

#include "esp_log.h"

static const char *TAG = "APP_INCOGNITO";

static void inc_settings(void *ctx)
{
    (void)ctx;
    ui_nav_push(&ui_pg_set_lock, 0, UI_TR_PUSH);
}

#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
static bool s_wipe_real;

void app_incognito_test_wipe_real(bool on)
{
    s_wipe_real = on;
    ESP_LOGW(TAG, "test: Incognito's wipe is %s", on ? "REAL (the calculator goes off)" : "a dry run");
}
#endif

static sg_app_err_t inc_wipe(void *ctx)
{
    (void)ctx;
    if (p4_apps_wipe_should_fail(P4_APP_INCOGNITO_ID)) return SG_APP_E_FAIL;
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
    if (!s_wipe_real) {
        ESP_LOGW(TAG, "Incognito wiped (test build, dry run): the calculator stays on (%d)", sg_profile_calc_enabled());
        return SG_APP_OK;
    }
#endif
    /* the calculator off (the emergency profile kept, as Settings does) */
    int rc = sg_profile_calc_enabled() ? sg_profile_calc_off(false) : 0;
    ESP_LOGI(TAG, "Incognito wiped: calculator off rc %d", rc);  // log-ok: a code
    return rc == 0 ? SG_APP_OK : SG_APP_E_FAIL;
}

/* ---- the quick functions (LVGL task) ---- */

static sg_app_err_t qf_standby(void *ctx)
{
    (void)ctx;
    ui_lock_standby();
    return SG_APP_OK;
}

static sg_app_err_t qf_deactivate(void *ctx)
{
    (void)ctx;
    ui_lock_deactivate();
    return SG_APP_OK;
}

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
    { "standby", "S_DK_STANDBY", qf_standby, NULL, NULL },
    { "deactivate", "S_DK_DEACT", qf_deactivate, NULL, NULL },
    { "memory_hint", "S_DK_MEMORY", qf_hint, qf_hint_on, (void *)(intptr_t)UI_HINT_MEMORY },
    { "count_hint", "S_DK_COUNT", qf_hint, qf_hint_on, (void *)(intptr_t)UI_HINT_COUNT },
};

static const sg_hook_settings_ops_t SETTINGS = { inc_settings };
static const sg_hook_wipe_ops_t WIPE = { inc_wipe };

static const sg_hook_t HOOKS[] = {
    { SG_HOOK_SETTINGS_PAGE, "S_APP_INCOGNITO", &SETTINGS, NULL },
    { SG_HOOK_QUICK_FN, NULL, NULL, NULL },
    { SG_HOOK_WIPE, "S_APP_LOST_INCOGNITO", &WIPE, NULL },
};

const sg_app_desc_t p4_app_incognito = {
    .sdk_version = SG_APP_SDK_VERSION,
    .id = P4_APP_INCOGNITO_ID,
    .name_key = "S_APP_INCOGNITO",
    .version = 1,
    .default_state = SG_APP_ACTIVE,
    .deactivate_policy = SG_APP_HIDE_KEEP_RUNNING,
    .hooks = HOOKS,
    .n_hooks = SG_APP_COUNT_OF(HOOKS),
    .quick = QUICK,
    .n_quick = SG_APP_COUNT_OF(QUICK),
    .remove_warning_key = "S_APP_LOST_INCOGNITO",
};
