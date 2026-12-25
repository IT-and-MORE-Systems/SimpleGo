/**
 * SimpleGo - app_tor.c
 * Phone 26: the Tor App's descriptor (simplego.tor).
 *
 * One service, "tor": the Tor transport. Its start is the transport mode
 * TOR_STRICT (stored; Tor starts), its stop DIRECT (Tor stops). Budgets:
 * 56 KB internal RAM (Phone 19z3: tor-rt 32 to 43 KB at the lowest point,
 * tor-main's 4 KB stack, the 8 KB card buffer while the directory is read
 * or written) and the 8,000,000 B region reserved at boot while the App is
 * active. Deactivate stops it and waits for the real stop (STOP_KEEP_DATA); a Deactivated lock and a
 * profile switch end its start (p4_tor_end). Phone 37: a fresh device does
 * not have it. Hooks: settings_page (its own page), status_line ("Connected over Tor" and "Connecting over
 * Tor" in the header), wipe (the "tor_state" partition and /sdcard/tor),
 * lock_state.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "p4_apps.h"
#include "p4_tor.h"
#include "ui_main.h"
#include "ui_apps.h"
#include "screens/ui_screens.h"
#include "widgets/ui_go.h"
#include "simplego_core.h"
#include "sg_transport.h"

#include "esp_log.h"

static const char *TAG = "APP_TOR";

#define MODE_MS 8000

/* ---- the service ---- */

static sg_app_err_t tor_start(void *ctx)
{
    (void)ctx;
    if (simplego_core_transport_mode() == SG_TRANSPORT_TOR_STRICT) return SG_APP_OK;     /* resumed: runs */
    int rc = simplego_core_set_transport_mode(SG_TRANSPORT_TOR_STRICT, MODE_MS);
    ESP_LOGI(TAG, "Tor App: mode switch to TOR_STRICT rc %d", rc);  // log-ok: a code
    /* a switch that timed out goes on in the core (the mode is stored);
     * only a refused one is a failed start */
    return rc == SG_STREAM_ERR_ARG ? SG_APP_E_FAIL : SG_APP_OK;
}

/* Sascha 2026-12-20: Deactivate returns when Tor has really stopped (its
 * start too, if one was on its way), at most P4_TOR_STOP_WAIT_MS (120 s before
 * Phone 30, when a stop waited for a save); then "Tor did not stop" with "Try
 * again" */
static uint32_t s_stop_limit_ms = P4_TOR_STOP_WAIT_MS;

void app_tor_test_stop_limit(uint32_t ms)
{
    s_stop_limit_ms = ms ? ms : P4_TOR_STOP_WAIT_MS;
    ESP_LOGW(TAG, "test: Tor's stop is waited for %lu ms", (unsigned long)s_stop_limit_ms);
}

static sg_app_err_t tor_stop(void *ctx)
{
    (void)ctx;
    if (simplego_core_transport_mode() == SG_TRANSPORT_TOR_STRICT) {
        int rc = simplego_core_set_transport_mode(SG_TRANSPORT_DIRECT, MODE_MS);
        ESP_LOGI(TAG, "Tor App: mode switch to DIRECT rc %d", rc);  // log-ok: a code
    }
    return p4_tor_stop_wait_ms(s_stop_limit_ms) ? SG_APP_OK : SG_APP_E_STOP;
}

/* Phone 34: a stop that outlasted its time has ended: the App host's own
 * state follows (after a lock there is none, and nothing changes) */
static void tor_ended(void)
{
    sg_apphost_service_ended(P4_APP_TOR_ID, "tor");
}

void app_tor_init(void)
{
    p4_tor_on_stopped(tor_ended);
}

static void tor_on_lock(sg_lock_state_t st, void *ctx)
{
    (void)ctx;
    /* Standby: the messenger stays connected, Tor keeps running.
     * Deactivated and a profile switch: Tor's stop begins and finishes in
     * the background (Sascha 2026-12-20: the lock never waits) */
    if (st != SG_LOCK_STANDBY) p4_tor_end();
}

/* ---- the hooks ---- */

static void tor_settings(void *ctx)
{
    (void)ctx;
    ui_apps_show(UI_APP_TOR);
}

/* "Connected over Tor" only while Tor really carries the connection (the
 * core is in TOR_STRICT, its transport is ready and the relay is online);
 * "Connecting over Tor" while it is on its way; nothing in DIRECT */
static bool tor_line(const char **key, uint8_t *tone, void *ctx)
{
    (void)ctx;
    if (simplego_core_transport_mode() != SG_TRANSPORT_TOR_STRICT) return false;
    bool carried = ui_go_status() == UI_GO_ST_ONLINE && !smp_relay_transport_not_ready();
    *key = carried ? "S_HEAD_TOR" : "S_HEAD_TOR_WAIT";
    *tone = carried ? 2 : 1;
    return true;
}

static sg_app_err_t tor_wipe(void *ctx)
{
    (void)ctx;
    if (p4_apps_wipe_should_fail(P4_APP_TOR_ID)) return SG_APP_E_FAIL;
    return p4_tor_app_wipe() == 0 ? SG_APP_OK : SG_APP_E_FAIL;
}

static const sg_service_desc_t SERVICES[] = {
    {
        .id = "tor",
        .svc_start = tor_start,
        .svc_stop = tor_stop,
        .svc_on_lock = tor_on_lock,
        .budget_internal = 56 * 1024,
        .budget_psram = P4_TOR_REGION_BYTES,
        .radios = SG_RADIO_WIFI,
        .flags = SG_SVC_PSRAM_REGION,
    },
};

static const sg_hook_settings_ops_t SETTINGS = { tor_settings };
static const sg_hook_status_ops_t STATUS = { tor_line };
static const sg_hook_wipe_ops_t WIPE = { tor_wipe };
static const sg_hook_lock_state_ops_t LOCK = { NULL };

static const sg_hook_t HOOKS[] = {
    { SG_HOOK_SETTINGS_PAGE, "S_APP_TOR", &SETTINGS, NULL },
    { SG_HOOK_STATUS_LINE, "S_HEAD_TOR", &STATUS, NULL },
    { SG_HOOK_WIPE, "S_APP_LOST_TOR", &WIPE, NULL },
    { SG_HOOK_LOCK_STATE, NULL, &LOCK, NULL },
};

/* what the Store says about it (each sentence true for this firmware) */
static const sg_app_info_t INFO = {
    .line_key = "S_AT_LINE",
    .about_key = "S_AT_ABOUT",
    .does = { "S_AT_D1", "S_AT_D2", "S_AT_D3", "S_AT_D4", "S_AT_D5" },
    .news = { "S_AT_N1", "S_AT_N2" },
    .date = 20261225,
    .category_key = "S_AP_C_CONN",
    .scope_key = "S_AP_DEVICE",
    .scope_sub_key = "S_AP_ALL_PROF",
    .stored_key = "S_AT_STORED",
    .leaves_key = "S_AT_LEAVES",
    .sees_key = "S_AT_SEES",
    .use = { { SG_APP_USE_NETWORK, "S_AT_U1" },
             { SG_APP_USE_CARD, "S_AT_U2" } },
    .know = { "S_AT_K1", "S_AT_K2", "S_AT_K3", "S_AT_K4" },
    .needs_key = "S_AT_NEEDS",
    .offline_key = "S_AT_OFF",
    .settings_key = "S_AT_SET",
};

const sg_app_desc_t p4_app_tor = {
    .sdk_version = SG_APP_SDK_VERSION,
    .id = P4_APP_TOR_ID,
    .name_key = "S_APP_TOR",
    .version = 1,
    .default_state = SG_APP_ABSENT,
    .deactivate_policy = SG_APP_STOP_KEEP_DATA,
    .services = SERVICES,
    .n_services = SG_APP_COUNT_OF(SERVICES),
    .hooks = HOOKS,
    .n_hooks = SG_APP_COUNT_OF(HOOKS),
    .remove_warning_key = "S_APP_LOST_TOR",
    .info = &INFO,
};
