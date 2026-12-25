/**
 * SimpleGo - ui_restart.c
 * Phone 26 (Sascha 2026-12-20): a restart stops Tor first (ui_main.h
 * ui_restart).
 *
 * Tor's stop ends its files on the card cleanly and wipes its region, so a
 * restart waits until Tor has really stopped, with "Stopping Tor…" on the
 * screen; then the chip restarts. Without Tor running it restarts at once.
 * Phone 30 (archive 0.161.0): a stop never waits for a save (a cut save
 * leaves the last complete directory), so this takes 1 to 3 s; the limit is
 * far above that because a restart before the wipe would leave Tor's memory
 * as it was. The lock never waits like this.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_main.h"
#include "ui_strings.h"
#include "theme/ui_theme.h"
#include "screens/ui_screens.h"
#include "p4_tor.h"

#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "UI_RESTART";

#define RESTART_TOR_MS 10000u

static void restart_task(void *arg)
{
    (void)arg;
    int64_t t0 = esp_timer_get_time();
    bool ok = p4_tor_stop_wait_ms(RESTART_TOR_MS);
    ESP_LOGW(TAG, "restart: Tor %s after %lld ms; restarting", ok ? "stopped" : "has NOT stopped",
             (long long)((esp_timer_get_time() - t0) / 1000));
    vTaskDelay(pdMS_TO_TICKS(100));     /* the log out */
    esp_restart();
}

void ui_restart(void)
{
    static bool asked;
    if (asked) return;
    asked = true;
    if (p4_tor_stopped()) {
        ESP_LOGW(TAG, "restart: Tor is not running; restarting now");
        esp_restart();
    }
    /* "Stopping Tor…" over everything, nothing to tap */
    lv_obj_t *o = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, UI_W, UI_H);
    lv_obj_set_style_bg_color(o, UI_COL(UI_C_BACKGROUND), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_clickable(o, true);
    lv_obj_t *sp = lv_spinner_create(o);
    lv_obj_set_size(sp, 48, 48);
    lv_spinner_set_anim_params(sp, 1000, 270);
    lv_obj_set_style_arc_width(sp, 4, LV_PART_MAIN);
    lv_obj_set_style_arc_color(sp, UI_COL(0x2A2A2E), LV_PART_MAIN);
    lv_obj_set_style_arc_width(sp, 4, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(sp, UI_COL(0xD4AF37), LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(sp, true, LV_PART_INDICATOR);
    lv_obj_align(sp, LV_ALIGN_CENTER, 0, -24);
    lv_obj_t *l = ui_label(o, UI_F_BODY, UI_C_TEXT, 22, ui_str(S_TOR_STOPPING_SCREEN));
    lv_obj_align(l, LV_ALIGN_CENTER, 0, 30);
    ESP_LOGW(TAG, "restart: Tor runs; waiting for its stop (\"Stopping Tor…\" on the screen)");
    if (xTaskCreatePinnedToCore(restart_task, "restart", 4096, NULL, 4, NULL, tskNO_AFFINITY) != pdPASS) esp_restart();
}
