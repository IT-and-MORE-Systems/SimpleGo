/**
 * SimpleGo - ui_dock.c
 * Phone 19: the Dock's side handles and the lock settings (ui_dock.h)
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_dock.h"
#include "ui_main.h"
#include "ui_strings.h"
#include "screens/ui_screens.h"
#include "widgets/ui_go.h"
#include "widgets/ui_statusbar.h"
#include "theme/ui_theme.h"
#include "simplego_core.h"
#include "sg_profile.h"
#include "p4_wifi.h"
#include "p4_apps.h"

#include <stdio.h>
#include <string.h>
#include "esp_log.h"

static const char *TAG = "UI_DOCK";

#define DOCK_KEY        "ui_dock"
#define DOCK_VERSION    1

typedef struct {
    uint8_t version;
    uint8_t right;              /* ui_dock_right_t */
    uint8_t left;               /* ui_dock_left_t */
    uint8_t hint;               /* ui_hint_t */
    uint8_t lock;               /* ui_lock_kind_t: Settings > GO > Double tap */
    uint8_t status_bar;         /* 1: the connection status bar (default) */
    uint8_t pad[2];
} dock_t;

#define DOCK_DEFAULT { DOCK_VERSION, UI_DOCK_R_STANDBY, UI_DOCK_L_MUTE, UI_HINT_NONE, UI_LOCK_STANDBY, 1, { 0 } }

static dock_t s_dock = DOCK_DEFAULT;
static bool s_muted;
static bool s_mute_applied;     /* what the Wi-Fi was last switched to */
static volatile bool s_mute_busy;

static void save(void)
{
    if (smp_storage_save_blob(DOCK_KEY, &s_dock, sizeof(s_dock)) != ESP_OK) {
        ESP_LOGW(TAG, "dock settings not stored");
    }
}

void ui_dock_load(void)
{
    dock_t d;
    size_t n = 0;
    s_dock = (dock_t)DOCK_DEFAULT;
    if (smp_storage_load_blob(DOCK_KEY, &d, sizeof(d), &n) == ESP_OK && n == sizeof(d) &&
        d.version == DOCK_VERSION && d.right < UI_DOCK_R_COUNT && d.left < UI_DOCK_L_COUNT &&
        d.hint <= UI_HINT_COUNT && d.lock <= UI_LOCK_DEACTIVATED) {
        s_dock = d;
        s_dock.status_bar = d.status_bar ? 1 : 0;
    }
    ESP_LOGI(TAG, "dock: right %u, left %u, hint %u, double tap %u", s_dock.right, s_dock.left,
             s_dock.hint, s_dock.lock);  // log-ok: setting numbers, no user data
    ui_go_handles_sync();
}

ui_dock_right_t ui_dock_right(void)
{
    return (ui_dock_right_t)s_dock.right;
}

ui_dock_left_t ui_dock_left(void)
{
    return (ui_dock_left_t)s_dock.left;
}

void ui_dock_right_set(ui_dock_right_t f)
{
    if (f >= UI_DOCK_R_COUNT || f == s_dock.right) return;
    s_dock.right = (uint8_t)f;
    save();
    ESP_LOGI(TAG, "right handle: %u", f);  // log-ok: setting number
    ui_go_handles_sync();
}

void ui_dock_left_set(ui_dock_left_t f)
{
    if (f >= UI_DOCK_L_COUNT || f == s_dock.left) return;
    s_dock.left = (uint8_t)f;
    save();
    ESP_LOGI(TAG, "left handle: %u", f);  // log-ok: setting number
    ui_go_handles_sync();
}

ui_hint_t ui_dock_hint(void)
{
    return (ui_hint_t)s_dock.hint;
}

void ui_dock_hint_set(ui_hint_t h)
{
    if (h > UI_HINT_COUNT || h == s_dock.hint) return;
    s_dock.hint = (uint8_t)h;
    save();
    ESP_LOGI(TAG, "hint: %u", h);  // log-ok: setting number
    ui_go_handles_sync();
}

ui_lock_kind_t ui_dock_lock_kind(void)
{
    return (ui_lock_kind_t)s_dock.lock;
}

void ui_dock_lock_kind_set(ui_lock_kind_t k)
{
    if (k > UI_LOCK_DEACTIVATED || k == s_dock.lock) return;
    s_dock.lock = (uint8_t)k;
    save();
    ESP_LOGI(TAG, "double tap: %u", k);  // log-ok: setting number
    /* Phone 26: the double tap's key follows (Incognito's function while
     * Incognito is active; else it stays host/lock, which does this lock) */
    sg_dock_set(SG_DOCK_DOUBLE_TAP, k == UI_LOCK_DEACTIVATED ? P4_APP_INCOGNITO_ID "/deactivate"
                                                             : P4_APP_INCOGNITO_ID "/standby");
}

bool ui_dock_status_bar(void)
{
    return s_dock.status_bar != 0;
}

void ui_dock_status_bar_set(bool on)
{
    if ((s_dock.status_bar != 0) == on) return;
    s_dock.status_bar = on ? 1 : 0;
    save();
    ui_go_status_bar_sync();
}

/* ---- mute ---- */

static void mute_work(void *arg)
{
    bool on = (bool)(intptr_t)arg;
    if (on) p4_wifi_stop();
    else p4_wifi_start();
}

static void mute_done(void *arg)
{
    s_mute_applied = (bool)(intptr_t)arg;
    s_mute_busy = false;
    /* switched again while the Wi-Fi was being switched: once more */
    if (s_muted != s_mute_applied) ui_dock_mute_set(s_muted);
}

bool ui_dock_muted(void)
{
    return s_muted;
}

void ui_dock_mute_set(bool on)
{
    if (on != s_muted) {
        s_muted = on;
        ESP_LOGI(TAG, "mute %s", on ? "on" : "off");  // log-ok: fixed state
        ui_go_handles_sync();
    }
    if (s_mute_busy || on == s_mute_applied) return;
    s_mute_busy = true;
    if (!ui_work(mute_work, mute_done, (void *)(intptr_t)on)) {
        s_mute_busy = false;
        ESP_LOGE(TAG, "mute: no worker");
    }
}

void ui_dock_mute_forget(void)
{
    s_muted = false;
    s_mute_applied = false;
}

/* ---- the handles ---- */

void ui_dock_tap_right(void)
{
    if (!sg_profile_calc_enabled()) {
        ui_toast(ui_str(S_DOCK_NEED_CALC));
        return;
    }
    if (s_dock.right == UI_DOCK_R_DEACTIVATED) ui_lock_deactivate();
    else ui_lock_standby();
}

void ui_dock_quick_mute(void)
{
    ui_dock_mute_set(!s_muted);
    /* Phone 19: the status bar says it; without the bar a toast */
    if (ui_dock_status_bar()) ui_statusbar_mute(s_muted);
    else ui_toast(ui_str(s_muted ? S_DOCK_MUTE_ON : S_DOCK_MUTE_OFF));
}

void ui_dock_quick_hint(ui_hint_t h)
{
    char t[64];
    ui_dock_hint_set(s_dock.hint == h ? UI_HINT_NONE : h);
    if (s_dock.hint == UI_HINT_NONE) {
        ui_toast(ui_str(S_DOCK_HINT_OFF));
    } else {
        snprintf(t, sizeof(t), ui_str(S_DOCK_HINT_ON), h == UI_HINT_MEMORY ? "M" : "( 3");
        ui_toast(t);
    }
}

void ui_dock_tap_left(void)
{
    switch ((ui_dock_left_t)s_dock.left) {
    case UI_DOCK_L_MUTE:
        ui_dock_quick_mute();
        break;
    case UI_DOCK_L_MEMORY:
        ui_dock_quick_hint(UI_HINT_MEMORY);
        break;
    case UI_DOCK_L_COUNTHINT:
        ui_dock_quick_hint(UI_HINT_COUNT);
        break;
    default:
        break;
    }
}

bool ui_dock_left_on(void)
{
    switch ((ui_dock_left_t)s_dock.left) {
    case UI_DOCK_L_MUTE: return s_muted;
    case UI_DOCK_L_MEMORY: return s_dock.hint == UI_HINT_MEMORY;
    case UI_DOCK_L_COUNTHINT: return s_dock.hint == UI_HINT_COUNT;
    default: return false;
    }
}

/* ---- Phone 26: the Dock's keys ---- */

void ui_dock_keys_load(void)
{
    /* today's Dock (the "Security" assignment as far as its functions exist
     * now: Profile B and Erase all come with the host's functions) */
    static const char *defaults[SG_DOCK_KEY_COUNT] = {
        [SG_DOCK_PACKAGE] = "security",
        [SG_DOCK_RIGHT_1] = P4_APP_INCOGNITO_ID "/standby",
        [SG_DOCK_RIGHT_2] = P4_APP_INCOGNITO_ID "/deactivate",
        [SG_DOCK_RIGHT_3] = SG_DOCK_FREE,
        [SG_DOCK_RIGHT_4] = SG_DOCK_FREE,
        [SG_DOCK_LEFT_1] = "host/mute",
        [SG_DOCK_LEFT_2] = P4_APP_INCOGNITO_ID "/memory_hint",
        [SG_DOCK_LEFT_3] = P4_APP_INCOGNITO_ID "/count_hint",
        [SG_DOCK_LEFT_4] = SG_DOCK_FREE,
        [SG_DOCK_DOUBLE_TAP] = NULL,
    };
    defaults[SG_DOCK_DOUBLE_TAP] = s_dock.lock == UI_LOCK_DEACTIVATED ? P4_APP_INCOGNITO_ID "/deactivate"
                                                                      : P4_APP_INCOGNITO_ID "/standby";
    sg_dock_load(defaults);
}

void ui_dock_quick_lock(void)
{
    if (sg_profile_calc_enabled()) ui_lock_now();
}

void ui_dock_double_tap(void)
{
    /* the calculator lock: nothing without it (as before) */
    if (!sg_profile_calc_enabled()) return;
    const char *t = sg_dock_get(SG_DOCK_DOUBLE_TAP);
    const sg_quickfn_t *q = sg_apphost_quickfn(t);
    ESP_LOGI(TAG, "double tap: %s", t);  // log-ok: a token (an App ID and a function name)
    if (q && q->run) q->run(q->ctx);
    else ui_lock_now();
}
