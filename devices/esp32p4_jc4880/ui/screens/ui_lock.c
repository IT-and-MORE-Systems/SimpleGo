/**
 * SimpleGo - ui_lock.c
 * The calculator lock (Lock.dc.html): the locked device boots straight
 * into a working calculator. Nothing on it hints at SimpleGo: a wrong
 * calculation just shows its result, nothing is counted, there is no
 * message. Every "=" with a calculation that could open something
 * (digits, sign, digits) hands it to the unlock task, which checks only
 * the latest one; a match opens the profile and app_main goes on.
 *
 * Phone 15b: locking is not a restart. The calculator is one object tree
 * on the top layer, built once and hidden while a profile is open. Lock
 * (Phone 15c: at once, no motion): a running transition ends, the pages
 * hide, the calculator shows and is drawn on the spot, the core is told
 * to stop, and app_main takes the rest down in place:
 * the UI here (ui_lock_teardown), the core with its keys (simplego_core_reset),
 * all free RAM zeroed; then the core starts again, locked (ui_lock_rearm).
 * Unlock: the chats come in from the right over the calculator.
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
#include "widgets/ui_go.h"
#include "widgets/ui_emoji.h"
#include "sg_profile.h"
#include "simplego_core.h"
#include "p4_board.h"
#include "ui_nav.h"
#include "misc/cache/instance/lv_image_cache.h"
#include "misc/cache/instance/lv_image_header_cache.h"

#include <string.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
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

/* where the lock is */
typedef enum {
    LK_OFF,         /* no calculator: nothing locks */
    LK_LOCKED,      /* the calculator, the unlock task checks */
    LK_OPENING,     /* a calculation opened the profile, the chats come */
    LK_OPEN,
    LK_CLOSING,     /* the calculator is being drawn */
    LK_CLOSED,      /* the calculator; app_main takes the profile down */
} lk_t;

static calc_t s_calc;
static lv_obj_t *s_root;                /* the calculator, on the top layer */
static lv_obj_t *s_expr, *s_result;
static volatile lk_t s_state = LK_OFF;
static int64_t s_t0;                    /* the unlock's or the lock's start */

static SemaphoreHandle_t s_unlocked, s_closed;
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
    /* a calculation typed while the core started again is checked at once */
    TickType_t wait = 0;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, wait);
        wait = portMAX_DELAY;
        portENTER_CRITICAL(&s_mux);
        memcpy(c, s_cand, sizeof(c));
        sodium_memzero(s_cand, sizeof(s_cand));
        portEXIT_CRITICAL(&s_mux);
        if (!c[0]) continue;
        int64_t t = esp_timer_get_time();
        int rc = sg_profile_unlock(c);
        if (rc == SG_PROFILE_NOMEM) {
            /* not checked (no memory for Argon2id, which cleared the
             * shared block): never a wrong calculation, so the same one
             * again in a second, unless another was typed meanwhile */
            ESP_LOGE(TAG, "unlock: MEMORY FAULT, the calculation was not checked; again in 1 s");
            portENTER_CRITICAL(&s_mux);
            if (!s_cand[0]) memcpy(s_cand, c, sizeof(c));
            portEXIT_CRITICAL(&s_mux);
            wait = pdMS_TO_TICKS(1000);
        }
        sodium_memzero(c, sizeof(c));
        if (rc == 1) {
            s_t0 = t;
            ESP_LOGI(TAG, "unlocked: %lld ms for the check", (long long)((esp_timer_get_time() - t) / 1000));
            s_state = LK_OPENING;
            s_task = NULL;
            xSemaphoreGive(s_unlocked);
            ui_stack_wipe();
            vTaskDelete(NULL);
        }
        if (rc == -1) ESP_LOGE(TAG, "unlock check failed");
    }
}

static void task_start(void)
{
    /* the derivation writes flash (an erase): internal RAM stack; below
     * the LVGL task, on the other core */
    TaskHandle_t t = NULL;
    xTaskCreatePinnedToCore(unlock_task, "ui_unlock", UNLOCK_STACK, NULL, 3, &t, 0);
    s_task = t;
    xTaskNotifyGive(t);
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
    bool locked = s_state == LK_LOCKED || s_state == LK_CLOSED;
    if (locked && calc_candidate(&s_calc, c, sizeof(c)) && sg_profile_candidate(c)) {
        /* only the latest calculation is checked: a newer one replaces
         * one that waits (or one typed before the task started again) */
        portENTER_CRITICAL(&s_mux);
        memcpy(s_cand, c, sizeof(s_cand));
        TaskHandle_t t = s_task;
        portEXIT_CRITICAL(&s_mux);
        if (t) xTaskNotifyGive(t);
    }
    sodium_memzero(c, sizeof(c));
}

static void screen_delete_cb(lv_event_t *e)
{
    (void)e;
    sodium_memzero(&s_calc, sizeof(s_calc));
    s_root = s_expr = s_result = NULL;
}

/* the calculator at "0": what it last showed is gone */
static void calc_rest(void)
{
    calc_reset(&s_calc);
    if (s_root) paint();
}

/* the calculator on the top layer, above the pages, the GO dock and toasts */
static void calc_build(void)
{
    if (s_root) return;
    calc_reset(&s_calc);
    s_root = ui_box(lv_layer_top());
    lv_obj_set_size(s_root, UI_W, UI_H);
    lv_obj_set_style_bg_color(s_root, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_root, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(s_root, false);
    /* every touch: none goes through to the pages or the dock below */
    lv_obj_set_clickable(s_root, true);
    lv_obj_add_event_cb(s_root, screen_delete_cb, LV_EVENT_DELETE, NULL);

    int pad_h = ui_calc_pad_h(KEY_H, KEY_GAP);
    int pad_y = UI_H - PAD_BOTTOM - pad_h;
    lv_obj_t *pad = ui_calc_pad(s_root, UI_W - 2 * PAD_X, KEY_H, KEY_GAP, key_cb, NULL);
    lv_obj_set_pos(pad, PAD_X, pad_y);

    int res_y = pad_y - 18 - 6 - 18 - 72;
    s_result = ui_label(s_root, &ui_font_sg_400_64, UI_C_TEXT, 72, "0");
    lv_obj_set_width(s_result, TEXT_W);
    lv_obj_set_style_text_align(s_result, LV_TEXT_ALIGN_RIGHT, 0);
    lv_label_set_long_mode(s_result, LV_LABEL_LONG_MODE_CLIP);
    lv_obj_set_pos(s_result, TEXT_X, res_y);
    s_expr = ui_label(s_root, &ui_font_sg_400_34, UI_C_TEXT_SECONDARY, 42, "");
    lv_obj_set_width(s_expr, TEXT_W);
    lv_obj_set_style_text_align(s_expr, LV_TEXT_ALIGN_RIGHT, 0);
    lv_label_set_long_mode(s_expr, LV_LABEL_LONG_MODE_CLIP);
    lv_obj_set_pos(s_expr, TEXT_X, res_y - 6 - 42);
    paint();
}

static void sems(void)
{
    if (!s_unlocked) s_unlocked = xSemaphoreCreateBinary();
    if (!s_closed) s_closed = xSemaphoreCreateBinary();
}

void ui_lock_show(void)
{
    sems();
    lvgl_port_lock(0);
    ui_prefs_load();
    lv_obj_t *scr = lv_screen_active();
    lv_obj_clean(scr);                  /* the boot screen, if any */
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(scr, false);
    calc_build();
    /* the calculator is the first thing the panel shows */
    p4_board_reveal();
    lvgl_port_unlock();
    s_state = LK_LOCKED;
    task_start();
    ESP_LOGI(TAG, "calculator shown");
}

void ui_lock_wait(void)
{
    xSemaphoreTake(s_unlocked, portMAX_DELAY);
}

static void opened_done(void)
{
    s_state = LK_OPEN;
    lv_display_trigger_activity(NULL);  /* the auto-lock wait starts now */
    if (s_t0) {
        ESP_LOGI(TAG, "unlock: the chats are in, %lld ms after the calculation was typed",
                 (long long)((esp_timer_get_time() - s_t0) / 1000));
        p4_board_stream_log("during the unlock", s_t0);
    }
    s_t0 = 0;
}

void ui_lock_opened(void)
{
    sems();
    lvgl_port_lock(0);
    if (s_root) {
        /* the calculator as it is, below the incoming chats; then at
         * rest and hidden */
        lv_draw_buf_t *img = ui_nav_snap_obj(s_root);
        lv_obj_set_hidden(s_root, true);
        calc_rest();
        if (img) {
            ESP_LOGI(TAG, "unlock push after %lld ms", (long long)((esp_timer_get_time() - s_t0) / 1000));
            ui_nav_unlock_push(img, opened_done);
        } else {
            opened_done();
        }
    } else {
        opened_done();
    }
    lvgl_port_unlock();
}

void ui_lock_rearm(void)
{
    s_state = LK_LOCKED;
    task_start();
}

void ui_lock_wait_closed(void)
{
    sems();
    xSemaphoreTake(s_closed, portMAX_DELAY);
}

/* ======================================================================
 * locking
 * ====================================================================*/

/* Phone 15c: the calculator at once, without any motion. Whatever runs
 * (a page push, the menu's stage, rows) ends where it is, the pages hide,
 * and the calculator is drawn now instead of at the next refresh; the
 * core is told to stop, app_main goes on from ui_lock_wait_closed. */
void ui_lock_now(void)
{
    if (s_state != LK_OPEN || !sg_profile_calc_enabled()) return;
    s_t0 = esp_timer_get_time();
    ESP_LOGI(TAG, "lock now");
    p4_board_stream_log("before the lock", s_t0);
    s_state = LK_CLOSING;
    /* gold again before the calculator is drawn (the pages are hidden;
     * their recoloured images go with them in the teardown) */
    ui_accent_gold();
    ui_go_accent();
    if (!s_root) calc_build();      /* the calculator was switched on while the profile was open */
    ui_go_rest();                   /* a GO tap waiting for a second one is dropped */
    ui_nav_lock_cut();
    calc_rest();
    lv_obj_set_hidden(s_root, false);
    lv_obj_move_foreground(s_root);
    p4_board_frame_mark(s_t0);
    lv_refr_now(NULL);
    s_state = LK_CLOSED;
    ESP_LOGI(TAG, "lock: the calculator handed to the panel %lld us after the lock",
             (long long)(esp_timer_get_time() - s_t0));
    simplego_core_request_stop();
    xSemaphoreGive(s_closed);
}

/* the LVGL task's part of the teardown (app_main waits) */
static void wipe_async(void *arg)
{
    int64_t t = esp_timer_get_time();
    ui_nav_wipe();
    ui_emoji_profile_close();       /* Recent stored; the images derived for texts freed */
    ui_toast_clear();
    ui_calc_pages_wipe();
    ui_settings_wipe();
    ui_files_wipe();                /* Phone 18: the picture the viewer showed */
    ui_fileserver_wipe();           /* the file the warning was about */
    ui_vault_files_wipe();          /* the vault pages' selection and names */
    ui_accent_release();
    lv_image_cache_drop(NULL);
    lv_image_header_cache_drop(NULL);
    /* each of the three frame buffers drawn whole once more: none keeps
     * a page */
    for (int i = 0; i < 3; i++) {
        lv_obj_invalidate(lv_screen_active());
        lv_obj_invalidate(lv_layer_top());
        lv_refr_now(NULL);
    }
    ui_stack_wipe();
    ESP_LOGI(TAG, "UI wiped in %lld ms", (long long)((esp_timer_get_time() - t) / 1000));
    xSemaphoreGive((SemaphoreHandle_t)arg);
}

void ui_lock_teardown(void)
{
    /* every job queued for a page ends first (its done step needs the pages) */
    ui_work_quiesce();
    SemaphoreHandle_t done = xSemaphoreCreateBinary();
    lvgl_port_lock(0);
    lv_async_call(wipe_async, done);
    lvgl_port_unlock();
    xSemaphoreTake(done, portMAX_DELAY);
    vSemaphoreDelete(done);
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
    if (s_state != LK_OPEN || !sg_profile_calc_enabled() || !sg_profile_is_open()) return;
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
