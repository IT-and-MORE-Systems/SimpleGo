/**
 * SimpleGo - ui_lock.c
 * The calculator lock (Lock.dc.html): the locked device boots straight
 * into a working calculator. Nothing on it hints at SimpleGo: a wrong
 * calculation just shows its result, nothing is counted, there is no
 * message. Every "=" with a calculation that could open something
 * (digits, sign, digits) hands it to the unlock task, which checks only
 * the latest one; a match opens the profile and app_main goes on.
 *
 * Locking is a restart: the keys are wiped (sg_profile_wipe), the P4
 * restarts, and the next boot zeroes the free RAM before anything else
 * (p4_main.c) and shows the calculator again.
 *
 * Auto-lock: after 15 s, 1, 5 or 15 minutes without a touch (the P4 has no
 * screen-off state, so "Now" is the shortest wait that still lets a page
 * be read).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_screens.h"
#include "widgets/ui_calc_pad.h"
#include "sg_profile.h"
#include "p4_board.h"

#include <string.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_lvgl_port.h"
#include "nvs.h"
#include "sodium.h"

static const char *TAG = "UI_LOCK";

#define NVS_NS          "p4ui"
#define NVS_AUTOLOCK    "autolock"
#define AUTOLOCK_DEFAULT 1              /* 1 minute */
#define UNLOCK_STACK    8192

/* Lock.dc.html: black, padding 40 20 32; the keypad 4 x 80 px keys with
 * 14 px gaps; above it a 6 px spacer, the result (Space Grotesk 400,
 * 64/72) and the expression (34/42, secondary), right-aligned with 8 px
 * more padding, 18 px between the blocks */
#define PAD_X           20
#define PAD_BOTTOM      32
#define KEY_H           80
#define KEY_GAP         14
#define TEXT_X          (PAD_X + 8)
#define TEXT_W          (UI_W - 2 * TEXT_X)

static calc_t s_calc;
static lv_obj_t *s_expr, *s_result;

static SemaphoreHandle_t s_unlocked;
static TaskHandle_t s_task;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static char s_cand[SG_CALC_MAX + 1];    /* the latest candidate, if any */

/* ======================================================================
 * the display
 * ====================================================================*/

void ui_calc_label_fit(lv_obj_t *l, const char *text, int w, const lv_font_t *const *fonts, int n)
{
    int i = 0;
    for (; i < n - 1; i++) {
        lv_point_t sz;
        lv_text_get_size(&sz, text, fonts[i], 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        if (sz.x <= w) break;
    }
    lv_obj_set_style_text_font(l, fonts[i], 0);
    lv_label_set_text(l, text);
}

static void paint(void)
{
    static const lv_font_t *const big[] = { &ui_font_sg_400_64, &ui_font_sg_400_44, &ui_font_sg_400_34 };
    char dec = ui_lang() == UI_LANG_DE ? ',' : '.';
    char buf[160];
    if (s_calc.shown) {
        calc_format_expr_ans(s_calc.done, s_calc.ans, dec, buf, sizeof(buf));
        lv_label_set_text(s_expr, buf);
        if (s_calc.err != CALC_OK) {
            snprintf(buf, sizeof(buf), "%s", ui_str(S_CALC_ERROR));
        } else {
            calc_format_number(s_calc.value, dec, buf, sizeof(buf));
        }
    } else {
        lv_label_set_text(s_expr, "");
        if (s_calc.expr[0]) {
            calc_format_expr_ans(s_calc.expr, s_calc.ans, dec, buf, sizeof(buf));
        } else {
            snprintf(buf, sizeof(buf), "0");
        }
    }
    ui_calc_label_fit(s_result, buf, TEXT_W, big, 3);
    sodium_memzero(buf, sizeof(buf));
}

/* ======================================================================
 * unlocking
 * ====================================================================*/

static void unlock_task(void *arg)
{
    (void)arg;
    char c[SG_CALC_MAX + 1];
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        portENTER_CRITICAL(&s_mux);
        memcpy(c, s_cand, sizeof(c));
        sodium_memzero(s_cand, sizeof(s_cand));
        portEXIT_CRITICAL(&s_mux);
        if (!c[0]) continue;
        int rc = sg_profile_unlock(c);
        sodium_memzero(c, sizeof(c));
        if (rc == 1) {
            ESP_LOGI(TAG, "unlocked");
            xSemaphoreGive(s_unlocked);
            s_task = NULL;
            vTaskDelete(NULL);
        }
        if (rc < 0) ESP_LOGE(TAG, "unlock check failed");
    }
}

static void key_cb(calc_key_t k, void *user)
{
    (void)user;
    if (!calc_key(&s_calc, k)) {
        paint();
        return;
    }
    paint();
    char c[SG_CALC_MAX + 1];
    if (calc_candidate(&s_calc, c, sizeof(c)) && sg_profile_candidate(c) && s_task) {
        /* only the latest calculation is checked: a newer one replaces
         * one that waits */
        portENTER_CRITICAL(&s_mux);
        memcpy(s_cand, c, sizeof(s_cand));
        portEXIT_CRITICAL(&s_mux);
        xTaskNotifyGive(s_task);
    }
    sodium_memzero(c, sizeof(c));
}

static void screen_delete_cb(lv_event_t *e)
{
    (void)e;
    sodium_memzero(&s_calc, sizeof(s_calc));
    s_expr = s_result = NULL;
}

void ui_lock_show(void)
{
    s_unlocked = xSemaphoreCreateBinary();
    lvgl_port_lock(0);
    ui_prefs_load();
    calc_reset(&s_calc);
    lv_obj_t *scr = lv_screen_active();
    lv_obj_clean(scr);
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(scr, false);

    lv_obj_t *root = ui_box(scr);
    lv_obj_set_size(root, UI_W, UI_H);
    lv_obj_add_event_cb(root, screen_delete_cb, LV_EVENT_DELETE, NULL);

    int pad_h = ui_calc_pad_h(KEY_H, KEY_GAP);
    int pad_y = UI_H - PAD_BOTTOM - pad_h;
    lv_obj_t *pad = ui_calc_pad(root, UI_W - 2 * PAD_X, KEY_H, KEY_GAP, key_cb, NULL);
    lv_obj_set_pos(pad, PAD_X, pad_y);

    int res_y = pad_y - 18 - 6 - 18 - 72;
    s_result = ui_label(root, &ui_font_sg_400_64, UI_C_TEXT, 72, "0");
    lv_obj_set_width(s_result, TEXT_W);
    lv_obj_set_style_text_align(s_result, LV_TEXT_ALIGN_RIGHT, 0);
    lv_label_set_long_mode(s_result, LV_LABEL_LONG_MODE_CLIP);
    lv_obj_set_pos(s_result, TEXT_X, res_y);
    s_expr = ui_label(root, &ui_font_sg_400_34, UI_C_TEXT_SECONDARY, 42, "");
    lv_obj_set_width(s_expr, TEXT_W);
    lv_obj_set_style_text_align(s_expr, LV_TEXT_ALIGN_RIGHT, 0);
    lv_label_set_long_mode(s_expr, LV_LABEL_LONG_MODE_CLIP);
    lv_obj_set_pos(s_expr, TEXT_X, res_y - 6 - 42);
    paint();
    /* the calculator is the first thing the panel shows */
    p4_board_reveal();
    lvgl_port_unlock();

    /* the derivation writes flash (an erase): internal RAM stack; below
     * the LVGL task, on the other core */
    xTaskCreatePinnedToCore(unlock_task, "ui_unlock", UNLOCK_STACK, NULL, 3, &s_task, 0);
    ESP_LOGI(TAG, "calculator shown");
}

void ui_lock_wait(void)
{
    xSemaphoreTake(s_unlocked, portMAX_DELAY);
}

/* ======================================================================
 * locking
 * ====================================================================*/

void ui_lock_now(void)
{
    ESP_LOGI(TAG, "lock now");
    /* the chats go first: a black frame, then the keys, then the restart */
    lv_obj_t *veil = lv_obj_create(lv_layer_sys());
    lv_obj_remove_style_all(veil);
    lv_obj_set_size(veil, UI_W, UI_H);
    lv_obj_set_style_bg_color(veil, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(veil, LV_OPA_COVER, 0);
    lv_refr_now(NULL);
    sg_profile_wipe();
    esp_restart();
}

static const uint32_t AUTOLOCK_S[UI_AUTOLOCK_COUNT] = { 15, 60, 300, 900 };
static int s_autolock = AUTOLOCK_DEFAULT;

int ui_autolock(void)
{
    return s_autolock;
}

void ui_autolock_load(void)
{
    nvs_handle_t h;
    uint8_t v = AUTOLOCK_DEFAULT;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, NVS_AUTOLOCK, &v);
        nvs_close(h);
    }
    s_autolock = v < UI_AUTOLOCK_COUNT ? v : AUTOLOCK_DEFAULT;
}

void ui_autolock_set(int i)
{
    if (i < 0 || i >= UI_AUTOLOCK_COUNT) return;
    s_autolock = i;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, NVS_AUTOLOCK, (uint8_t)i);
        nvs_commit(h);
        nvs_close(h);
    }
    ESP_LOGI(TAG, "auto-lock %d stored", i);
}

const char *ui_autolock_text(int i)
{
    static const ui_str_t s[UI_AUTOLOCK_COUNT] = { S_AFTER_NOW, S_AFTER_1, S_AFTER_5, S_AFTER_15 };
    return ui_str(s[i >= 0 && i < UI_AUTOLOCK_COUNT ? i : AUTOLOCK_DEFAULT]);
}

static void autolock_tick(lv_timer_t *t)
{
    (void)t;
    if (!sg_profile_calc_enabled() || !sg_profile_is_open()) return;
    if (lv_display_get_inactive_time(NULL) < AUTOLOCK_S[s_autolock] * 1000u) return;
    ESP_LOGI(TAG, "auto-lock after %u s", (unsigned)AUTOLOCK_S[s_autolock]);
    ui_lock_now();
}

void ui_autolock_start(void)
{
    static lv_timer_t *t;
    /* the wait starts now: a slow unlock does not eat into it */
    lv_display_trigger_activity(NULL);
    if (!t) t = lv_timer_create(autolock_tick, 1000, NULL);
}
