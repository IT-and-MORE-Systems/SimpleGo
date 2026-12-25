/**
 * SimpleGo - ui_lock.c
 * The lock. It belongs to the host (Phone 37); what stands in front of the
 * device is one of three (sg_profile_lock_kind):
 *  - the PIN entry (widgets/ui_pin_pad.h), the host's own optional lock;
 *  - the calculator, while the App Incognito is active;
 *  - neither: Lock now, the double tap and the Dock's functions make the
 *    screen dark, and a touch opens it again without a question.
 * Standby and Deactivated (below) mean the same for all three. A boot
 * without a PIN and without the calculator opens the profile at once.
 *
 * The calculator (Lock.dc.html): the locked device boots straight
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
 * Unlock: the calculator flies apart in light (Phone 37, ui_opening.h), the
 * PIN entry only gives way (the chats come in from the right over it).
 *
 * Phone 19: two locks. Deactivated is the lock above (network off, keys
 * wiped). Standby shows the same calculator over the open profile: the
 * messenger stays connected and keeps receiving, its pages are held
 * (ui_nav_hold: hidden, nothing moves), and the calculator may show the
 * chosen hint while messages wait (an "M", or "( 3" in the place of the
 * open-parenthesis count). The check task then asks which entry the
 * calculation opens: the open profile's opens the messenger at once,
 * another one (the emergency calculation) turns standby into the
 * Deactivated lock and is checked again there, as if typed then. The
 * calculator is the scientific one (P19-1..3): DEG, the input line, the
 * result, the function keys, then the keypad.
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
#include "widgets/ui_pin_pad.h"
#include "widgets/ui_go.h"
#include "widgets/ui_emoji.h"
#include "widgets/ui_bcache.h"
#include "widgets/ui_clip.h"
#include "sg_profile.h"
#include "simplego_core.h"
#include "p4_board.h"
#include "ui_nav.h"
#include "ui_opening.h"
#include "ui_prefs_rules.h"
#include "ui_dock.h"
#include "ui_apps.h"
#include "p4_apps.h"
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
/* Phone 19y: an unlock (Argon2id) uses 7,892 bytes here; sized for that
 * plus 25 % */
#define UNLOCK_STACK    10240

/* Phone 19 (P19-1-CalcM.png): black; 16 px sides; the keypad 4 x 60 px
 * keys with 10 px gaps from y 440; the function keys from y 218; the
 * result (Inter 400, 58) and the input line (Inter 400, 28, #9C9CA3)
 * right-aligned at 24 px from the edge; the indicators (Inter 600, 13):
 * the hint or the memory and parenthesis marks at the left, DEG / RAD
 * (#8A8A92) at the right */
#define PAD_X           16
#define PAD_Y           440
#define KEY_H           60
#define KEY_GAP         10
#define SCI_Y           218
#define TEXT_X          24
#define TEXT_W          (UI_W - 2 * TEXT_X)
#define IND_Y           85
#define EXPR_Y          103
#define RES_Y           139
#define C_EXPR          0x9C9CA3
#define C_IND           0xC9C9CE
#define C_MODE          0x8A8A92

/* where the lock is */
typedef enum {
    LK_OFF,         /* the boot, no profile open yet */
    LK_LOCKED,      /* the lock shows, the unlock task checks */
    LK_OPENING,     /* the profile opens, the chats come */
    LK_OPEN,
    LK_CLOSING,     /* the lock is being drawn */
    LK_CLOSED,      /* the lock shows; app_main takes the profile down */
    LK_STANDBY,     /* Phone 19: the lock over the open profile */
} lk_t;

static calc_t s_calc;
static lv_obj_t *s_root;                /* the calculator, on the top layer */
static lv_obj_t *s_padbox;              /* its keypad */
static lv_obj_t *s_pin, *s_dark;        /* Phone 37: the PIN entry, the dark screen */
static lv_timer_t *s_pin_t;             /* the PIN entry's wait */
static bool s_woken;                    /* the dark screen was touched */
static sg_lock_kind_t s_kind;           /* what the present lock shows */
static lv_obj_t *s_expr, *s_result;
static lv_obj_t *s_ind, *s_mode, *s_sci;   /* Phone 19 */
static int s_unread;                    /* messages waiting (standby) */
static volatile lk_t s_state = LK_OFF;
static int64_t s_t0;                    /* the unlock's or the lock's start */
/* Phone 26: the profile closes for another one (the emergency calculation
 * on standby), not a plain Deactivated lock */
static volatile bool s_close_switch;
static int64_t s_lock_tap;              /* the last Deactivated lock's start */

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

/* a line in the largest font that fits, else the smallest with its start
 * cut ("…") until it fits */
static void text_fit(lv_obj_t *l, char *buf, const lv_font_t *const *f, int n)
{
    lv_point_t sz;
    lv_text_get_size(&sz, buf, f[n - 1], 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    if (sz.x > TEXT_W) {
        char t[168];
        const char *c = buf;
        do {
            c++;
            while ((*c & 0xC0) == 0x80) c++;        /* a whole UTF-8 character */
            snprintf(t, sizeof(t), "\xE2\x80\xA6%s", c);
            lv_text_get_size(&sz, t, f[n - 1], 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        } while (sz.x > TEXT_W && *c);
        size_t len = strnlen(t, 159);
        while (len && (t[len] & 0xC0) == 0x80) len--;   /* a whole UTF-8 character */
        memcpy(buf, t, len);
        buf[len] = 0;
        sodium_memzero(t, sizeof(t));
    }
    ui_calc_label_fit(l, buf, TEXT_W, f, n);
}

/* the marks above the input: left the hint on standby, else the memory
 * (M) and the parentheses still open ("( 2"); right DEG or RAD */
static void marks_paint(void)
{
    if (!s_ind) return;
    char t[24] = "";
    bool standby = s_state == LK_STANDBY;
    ui_hint_t h = standby && s_unread > 0 ? ui_dock_hint() : UI_HINT_NONE;
    bool m = s_calc.mem != 0 || h == UI_HINT_MEMORY;
    int open = h == UI_HINT_COUNT ? (s_unread > 99 ? 99 : s_unread) : calc_open_parens(&s_calc);
    if (m && open) snprintf(t, sizeof(t), "M   ( %d", open);
    else if (m) snprintf(t, sizeof(t), "M");
    else if (open) snprintf(t, sizeof(t), "( %d", open);
    lv_label_set_text(s_ind, t);
    lv_label_set_text(s_mode, s_calc.rad ? "RAD" : "DEG");
    ui_calc_sci_state(s_sci, s_calc.second, s_calc.rad);
}

static void paint(void)
{
    static const lv_font_t *const big[] = { &ui_font_inter_400_58, &ui_font_inter_400_44, &ui_font_inter_400_34 };
    char dec = ui_lang() == UI_LANG_DE ? ',' : '.';
    char buf[160];
    marks_paint();
    if (s_calc.shown) {
        static const lv_font_t *const small[] = { &ui_font_inter_400_28, &ui_font_inter_400_22 };
        calc_format_input(&s_calc, s_calc.done, dec, buf, sizeof(buf));
        text_fit(s_expr, buf, small, 2);
        if (s_calc.err != CALC_OK) {
            snprintf(buf, sizeof(buf), "%s", ui_str(S_CALC_ERROR));
        } else {
            calc_format_number(s_calc.value, dec, buf, sizeof(buf));
        }
    } else {
        lv_label_set_text(s_expr, "");
        if (s_calc.expr[0]) {
            calc_format_input(&s_calc, s_calc.expr, dec, buf, sizeof(buf));
        } else {
            snprintf(buf, sizeof(buf), "0");
        }
    }
    text_fit(s_result, buf, big, 3);
    sodium_memzero(buf, sizeof(buf));
}

/* ======================================================================
 * unlocking
 * ====================================================================*/

static void standby_open_async(void *arg);
static void standby_close_async(void *arg);
static void pin_result_async(void *arg);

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
        /* Phone 19: on standby the profile is open: which entry is it? */
        bool standby = s_state == LK_STANDBY;
        bool pin = sg_profile_lock_kind() == SG_LOCK_KIND_PIN;
        int rc = standby ? (pin ? sg_profile_check(c) : sg_profile_calc_classify(c)) : sg_profile_unlock(c);
        if (pin && rc != 1 && rc != SG_PROFILE_NOMEM) {
            /* wrong, or it has to wait: the entry says so */
            lvgl_port_lock(0);
            lv_async_call(pin_result_async, (void *)(intptr_t)rc);
            lvgl_port_unlock();
        }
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
        if (standby && rc == 2) {
            /* another entry (the emergency calculation): the Deactivated
             * lock, and the calculation checked again there */
            ESP_LOGI(TAG, "standby: another entry, the full lock first");
            portENTER_CRITICAL(&s_mux);
            if (!s_cand[0]) memcpy(s_cand, c, sizeof(c));
            portEXIT_CRITICAL(&s_mux);
            sodium_memzero(c, sizeof(c));
            s_task = NULL;
            lvgl_port_lock(0);
            lv_async_call(standby_close_async, NULL);
            lvgl_port_unlock();
            ui_stack_wipe();
            vTaskDelete(NULL);
        }
        sodium_memzero(c, sizeof(c));
        if (rc == 1 && standby) {
            s_t0 = t;
            ESP_LOGI(TAG, "standby: opened, %lld ms for the check", (long long)((esp_timer_get_time() - t) / 1000));
            s_state = LK_OPENING;
            s_task = NULL;
            lvgl_port_lock(0);
            lv_async_call(standby_open_async, NULL);
            lvgl_port_unlock();
            ui_stack_wipe();
            vTaskDelete(NULL);
        }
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
    bool locked = s_state == LK_LOCKED || s_state == LK_CLOSED || s_state == LK_STANDBY;
    locked = locked && s_kind == SG_LOCK_KIND_CALC;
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

/* ---- the PIN entry ---- */

static lv_obj_t *pin_pad(void)
{
    return s_pin ? lv_obj_get_child(s_pin, 0) : NULL;
}

/* the line above the dots: what to do, or how long the next try waits */
static void pin_tick(lv_timer_t *t)
{
    (void)t;
    /* while the core starts again after a lock its count is not to be read */
    if (!s_pin || (s_state != LK_LOCKED && s_state != LK_STANDBY)) return;
    uint32_t ms = sg_profile_pin_wait_ms();
    if (ms > 0) {
        char x[64];
        unsigned secs = (unsigned)((ms + 999) / 1000);
        snprintf(x, sizeof(x), ui_str(S_PIN_WAIT), secs / 60, secs % 60);
        ui_pin_pad_text(pin_pad(), x, true);
        ui_pin_pad_enable(pin_pad(), false);
        lv_timer_set_user_data(s_pin_t, (void *)1);
    } else if (lv_timer_get_user_data(s_pin_t)) {
        lv_timer_set_user_data(s_pin_t, NULL);
        ui_pin_pad_text(pin_pad(), ui_str(S_PIN_ENTER), false);
        ui_pin_pad_enable(pin_pad(), true);
    }
}

static void pin_result_async(void *arg)
{
    int rc = (int)(intptr_t)arg;
    if (!s_pin) return;
    if (rc == 0) {
        ESP_LOGI(TAG, "PIN: wrong");
        ui_pin_pad_text(pin_pad(), ui_str(S_PIN_WRONG), true);
        ui_pin_pad_wrong(pin_pad());
    } else {
        ui_pin_pad_clear(pin_pad());
        if (rc != SG_PROFILE_WAIT) ui_pin_pad_text(pin_pad(), ui_str(S_CC_FAILED), true);
    }
    ui_pin_pad_enable(pin_pad(), true);
    pin_tick(NULL);
}

static void pin_ok(const char *pin, void *user)
{
    (void)user;
    if (s_state != LK_LOCKED && s_state != LK_CLOSED && s_state != LK_STANDBY) return;
    ui_pin_pad_enable(pin_pad(), false);        /* until the check says something */
    portENTER_CRITICAL(&s_mux);
    memcpy(s_cand, pin, strlen(pin) + 1);
    TaskHandle_t t = s_task;
    portEXIT_CRITICAL(&s_mux);
    if (t) xTaskNotifyGive(t);
}

static void pin_drop(void)
{
    if (s_pin_t) lv_timer_delete(s_pin_t);
    if (s_pin) lv_obj_delete(s_pin);
    s_pin_t = NULL;
    s_pin = NULL;
}

static void pin_build(void)
{
    pin_drop();
    s_pin = ui_box(lv_layer_top());
    lv_obj_set_size(s_pin, UI_W, UI_H);
    lv_obj_set_style_bg_color(s_pin, UI_COL(UI_C_BACKGROUND), 0);
    lv_obj_set_style_bg_opa(s_pin, LV_OPA_COVER, 0);
    lv_obj_set_clickable(s_pin, true);      /* no touch goes through */
    ui_pin_pad(s_pin, true, pin_ok, NULL);
    ui_pin_pad_text(pin_pad(), ui_str(S_PIN_ENTER), false);
    s_pin_t = lv_timer_create(pin_tick, 250, NULL);
}

/* ---- the dark screen ---- */

static void dark_touched(lv_event_t *e)
{
    (void)e;
    if (s_woken) return;
    s_woken = true;
    s_t0 = esp_timer_get_time();
    ESP_LOGI(TAG, "dark screen: touched");
    if (s_state == LK_STANDBY) {
        s_state = LK_OPENING;
        lv_async_call(standby_open_async, NULL);
    } else if (s_state == LK_LOCKED) {
        s_state = LK_OPENING;
        xSemaphoreGive(s_unlocked);
    }
    /* still closing: ui_lock_rearm sees it */
}

static void dark_build(void)
{
    if (s_dark) lv_obj_delete(s_dark);
    s_woken = false;
    s_dark = ui_box(lv_layer_top());
    lv_obj_set_size(s_dark, UI_W, UI_H);
    lv_obj_set_style_bg_color(s_dark, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_dark, LV_OPA_COVER, 0);
    lv_obj_set_clickable(s_dark, true);
    lv_obj_add_event_cb(s_dark, dark_touched, LV_EVENT_CLICKED, NULL);
}

static void screen_delete_cb(lv_event_t *e)
{
    (void)e;
    sodium_memzero(&s_calc, sizeof(s_calc));
    s_root = s_expr = s_result = s_ind = s_mode = s_sci = NULL;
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

    lv_obj_t *pad = ui_calc_pad(s_root, UI_W - 2 * PAD_X, KEY_H, KEY_GAP, key_cb, NULL);
    lv_obj_set_pos(pad, PAD_X, PAD_Y);
    s_padbox = pad;
    s_sci = ui_calc_sci(s_root, UI_W - 2 * PAD_X, key_cb, NULL);
    lv_obj_set_pos(s_sci, PAD_X, SCI_Y);

    s_ind = ui_label(s_root, &ui_font_inter_600_13, C_IND, 16, "");
    lv_obj_set_pos(s_ind, TEXT_X - 2, IND_Y);
    s_mode = ui_label(s_root, &ui_font_inter_600_13, C_MODE, 16, "DEG");
    lv_obj_set_style_text_letter_space(s_mode, 1, 0);
    lv_obj_set_width(s_mode, 120);
    lv_obj_set_style_text_align(s_mode, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_pos(s_mode, UI_W - TEXT_X - 120, IND_Y);

    s_result = ui_label(s_root, &ui_font_inter_400_58, UI_C_TEXT, 70, "0");
    lv_obj_set_width(s_result, TEXT_W);
    lv_obj_set_style_text_align(s_result, LV_TEXT_ALIGN_RIGHT, 0);
    lv_label_set_long_mode(s_result, LV_LABEL_LONG_MODE_CLIP);
    lv_obj_set_pos(s_result, TEXT_X, RES_Y);
    s_expr = ui_label(s_root, &ui_font_inter_400_28, C_EXPR, 34, "");
    lv_obj_set_width(s_expr, TEXT_W);
    lv_obj_set_style_text_align(s_expr, LV_TEXT_ALIGN_RIGHT, 0);
    lv_label_set_long_mode(s_expr, LV_LABEL_LONG_MODE_CLIP);
    lv_obj_set_pos(s_expr, TEXT_X, EXPR_Y);
    paint();
}

/* what the lock shows, on top of everything */
static void surface_build(void)
{
    if (s_kind == SG_LOCK_KIND_CALC) {
        if (!s_root) calc_build();      /* the calculator was switched on while the profile was open */
        calc_rest();
        lv_obj_set_hidden(s_root, false);
        lv_obj_move_foreground(s_root);
    } else if (s_kind == SG_LOCK_KIND_PIN) {
        pin_build();
    } else {
        dark_build();
    }
}

/* it goes (the calculator stays built, at rest) */
static void surface_drop(void)
{
    if (s_root) {
        lv_obj_set_hidden(s_root, true);
        calc_rest();
    }
    pin_drop();
    if (s_dark) {
        lv_obj_delete(s_dark);
        s_dark = NULL;
        p4_backlight_set(ui_brightness());
    }
}

static lv_obj_t *surface(void)
{
    return s_kind == SG_LOCK_KIND_CALC ? s_root : s_kind == SG_LOCK_KIND_PIN ? s_pin : NULL;
}

/* what flies apart: the keys, the display's lines, the "=" key last */
static int calc_parts(ui_open_part_t *q, int max)
{
    int n = 0;
    lv_obj_t *const text[] = { s_ind, s_mode, s_expr, s_result };
    lv_obj_t *eq = NULL;
    lv_obj_update_layout(s_root);
    for (size_t i = 0; i < sizeof(text) / sizeof(text[0]) && n < max; i++) {
        if (!lv_label_get_text(text[i])[0]) continue;
        lv_obj_get_coords(text[i], &q[n].a);
        q[n++].text = true;
    }
    lv_obj_t *const box[] = { s_sci, s_padbox };
    for (int b = 0; b < 2; b++) {
        uint32_t k = lv_obj_get_child_count(box[b]);
        for (uint32_t i = 0; i < k && n < max - 1; i++) {
            lv_obj_t *o = lv_obj_get_child(box[b], (int32_t)i);
            if (b == 1 && i == k - 1) {
                eq = o;                 /* the pad's last key */
                continue;
            }
            lv_obj_get_coords(o, &q[n].a);
            q[n++].text = false;
        }
    }
    if (!eq) return 0;
    lv_obj_get_coords(eq, &q[n].a);
    q[n++].text = false;
    return n;
}

/* the lock gives way: the calculator with the grand opening, the PIN entry
 * quickly; what lies in img is taken. False: nothing to move. */
static bool give_way(void (*done)(void))
{
    lv_obj_t *o = surface();
    lv_draw_buf_t *img = o ? ui_nav_snap_obj(o) : NULL;
    static ui_open_part_t q[UI_OPEN_PARTS_MAX];
    int n = img && s_kind == SG_LOCK_KIND_CALC ? calc_parts(q, UI_OPEN_PARTS_MAX) : 0;
    surface_drop();
    if (!img) return false;
    return n ? ui_nav_unlock_open(img, q, n, done) : ui_nav_unlock_push(img, done);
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
    s_kind = sg_profile_lock_kind();
    surface_build();
    /* the lock is the first thing the panel shows */
    p4_board_reveal();
    lvgl_port_unlock();
    s_state = LK_LOCKED;
    task_start();
    ESP_LOGI(TAG, "%s shown", s_kind == SG_LOCK_KIND_CALC ? "calculator" : "PIN entry");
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
        ESP_LOGI(TAG, "unlock: the chats are in, %lld ms after the lock was answered",
                 (long long)((esp_timer_get_time() - s_t0) / 1000));
        p4_board_stream_log("during the unlock", s_t0);
    }
    s_t0 = 0;
}

void ui_lock_opened(void)
{
    sems();
    lvgl_port_lock(0);
    /* usable from here on, also while the lock still gives way */
    if (s_state != LK_OPENING || !give_way(opened_done)) {
        surface_drop();
        opened_done();
    } else {
        ESP_LOGI(TAG, "unlock: the lock gives way after %lld ms", (long long)((esp_timer_get_time() - s_t0) / 1000));
    }
    lvgl_port_unlock();
}

void ui_lock_rearm(void)
{
    if (s_kind == SG_LOCK_KIND_NONE) {
        lvgl_port_lock(0);
        bool woken = s_woken;           /* touched while the profile was taken down */
        s_state = woken ? LK_OPENING : LK_LOCKED;
        lvgl_port_unlock();
        if (woken) xSemaphoreGive(s_unlocked);
        return;
    }
    s_state = LK_LOCKED;
    task_start();
}

int64_t ui_lock_started_us(void)
{
    return s_lock_tap;
}

bool ui_lock_closing_is_switch(void)
{
    return s_close_switch;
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
 * and the calculator (or the PIN entry, or the dark screen) is drawn now
 * instead of at the next refresh. */
static void show_now(void)
{
    s_kind = sg_profile_lock_kind();
    ui_go_rest();                   /* a GO tap waiting for a second one is dropped */
    ui_nav_lock_cut();
    surface_build();
    p4_board_frame_mark(s_t0);
    lv_refr_now(NULL);
    if (s_kind == SG_LOCK_KIND_NONE) p4_backlight_set(0);
}

/* the Deactivated lock from the calculator on the screen: the core is told
 * to stop, app_main goes on from ui_lock_wait_closed */
static void close_now(void)
{
    /* gold again before the profile goes (the pages are hidden; their
     * recoloured images go with them in the teardown) */
    ui_accent_gold();
    ui_go_accent();
    s_state = LK_CLOSED;
    s_lock_tap = s_t0 ? s_t0 : esp_timer_get_time();
    simplego_core_request_stop();
    xSemaphoreGive(s_closed);
}

void ui_lock_deactivate(void)
{
    if (s_state != LK_OPEN) return;
    s_close_switch = false;
    s_t0 = esp_timer_get_time();
    ESP_LOGI(TAG, "lock now: deactivated");
    p4_board_stream_log("before the lock", s_t0);
    s_state = LK_CLOSING;
    ui_accent_gold();
    ui_go_accent();
    show_now();
    ESP_LOGI(TAG, "lock: handed to the panel %lld us after the lock",
             (long long)(esp_timer_get_time() - s_t0));
    close_now();
}

/* the vault's pages below its home (an area, a folder, a file) */
static bool vault_page(const ui_page_def_t *d)
{
    return d == &ui_pg_vault_area || d == &ui_pg_vault_folder || d == &ui_pg_vault_text ||
           d == &ui_pg_vault_select || d == &ui_pg_vault_move || d == &ui_pg_vault_name ||
           d == &ui_pg_file_detail || d == &ui_pg_note || d == &ui_pg_note_edit;
}

static int unread_total(void)
{
    int n = 0;
    for (int i = 0; i < SG_MAX_CONTACTS; i++) {
        sg_chat_summary_t cs;
        if (sg_chat_summary(i, &cs)) n += cs.unread;
    }
    return n;
}

void ui_lock_standby(void)
{
    if (s_state != LK_OPEN) return;
    s_t0 = esp_timer_get_time();
    ESP_LOGI(TAG, "lock now: standby");
    s_state = LK_CLOSING;
    ui_clip_wipe();                 /* Phone 18f: the copy does not outlive a Standby */
    /* the pages stay, held: they take the messages but show nothing */
    ui_nav_hold(true);
    ui_bcache_pause(true);          /* Phone 24a: the bubble pictures (plaintext) zeroed, none made meanwhile */
    show_now();
    /* after every lock the vault opens at its home (Sascha 2026-12-11) */
    ui_nav_drop_from(vault_page);
    s_unread = unread_total();
    s_state = LK_STANDBY;
    s_close_switch = false;
    /* Phone 26: the running services hear it (reverse order of activation) */
    p4_apps_lock_state(SG_LOCK_STANDBY);
    if (s_kind == SG_LOCK_KIND_CALC) paint();
    ESP_LOGI(TAG, "standby: handed to the panel %lld us after the lock",
             (long long)(esp_timer_get_time() - s_t0));
    if (s_kind != SG_LOCK_KIND_NONE) task_start();
}

void ui_lock_now(void)
{
    if (ui_dock_lock_kind() == UI_LOCK_DEACTIVATED) ui_lock_deactivate();
    else ui_lock_standby();
}

bool ui_lock_is_open(void)
{
    return s_state == LK_OPEN;
}

bool ui_lock_covers(void)
{
    return s_state != LK_OFF && s_state != LK_OPEN;
}

bool ui_lock_standby_on(void)
{
    return s_state == LK_STANDBY;
}

/* standby: the hint follows the messages that wait */
void ui_lock_event(const sg_event_t *e)
{
    if (s_state != LK_STANDBY) return;
    if (e->type != SG_EVT_MESSAGE && e->type != SG_EVT_CHATS_CHANGED && e->type != SG_EVT_HISTORY_BATCH) return;
    int n = unread_total();
    if (n == s_unread) return;
    s_unread = n;
    marks_paint();
}

static void standby_opened(void)
{
    s_state = LK_OPEN;
    lv_display_trigger_activity(NULL);  /* the auto-lock wait starts now */
    ESP_LOGI(TAG, "standby: the messenger is in, %lld ms after the lock was answered",
             (long long)((esp_timer_get_time() - s_t0) / 1000));
    s_t0 = 0;
}

/* the open profile's calculation: the messenger at once, over the
 * calculator as after an unlock */
static void standby_open_async(void *arg)
{
    (void)arg;
    ESP_LOGI(TAG, "standby: open after %lld ms", (long long)((esp_timer_get_time() - s_t0) / 1000));
    ui_nav_hold(false);
    ui_bcache_pause(false);
    s_unread = 0;
    if (!give_way(standby_opened)) standby_opened();
}

/* another entry's calculation on standby: the Deactivated lock */
static void standby_close_async(void *arg)
{
    (void)arg;
    if (s_state != LK_STANDBY) return;
    s_t0 = esp_timer_get_time();
    s_state = LK_CLOSING;
    s_close_switch = true;
    s_unread = 0;
    marks_paint();
    close_now();
}

/* the LVGL task's part of the teardown (app_main waits) */
static void wipe_async(void *arg)
{
    int64_t t = esp_timer_get_time();
    ui_bcache_view(NULL);           /* Phone 19i: the bubble pictures (plaintext) zeroed */
    ui_bcache_pause(false);         /* Phone 24a: a Standby that ends in a teardown */
    ui_nav_wipe();
    ui_emoji_profile_close();       /* Recent stored; the images derived for texts freed */
    ui_clip_wipe();                 /* Phone 19j: the copied address */
    ui_send_wipe();                 /* Phone 18f: the files being chosen */
    ui_toast_clear();
    ui_calc_pages_wipe();
    ui_settings_wipe();
    ui_apps_wipe();                 /* the Apps page's cell states */
    ui_security_wipe();             /* Phone 19e: a new identity's watcher */
    ui_files_wipe();                /* Phone 18: the picture the viewer showed */
    ui_reader_wipe();               /* Phone 24d: the long message read in full */
    ui_fileserver_wipe();           /* the file the warning was about */
    ui_vault_files_wipe();          /* the vault pages' selection and names */
    ui_dock_mute_forget();          /* Phone 19: the phone connects again after the unlock */
    ui_torstart_wipe();             /* Phone 19d: the Tor start screen's state and images */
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

/* the choice, 0: 1 min (ui_prefs_rules.h) */
static int s_autolock;

int ui_autolock(void)
{
    return s_autolock;
}

void ui_autolock_load(void)
{
    nvs_handle_t h;
    uint8_t v = ui_autolock_to_stored(0);
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, NVS_AUTOLOCK, &v);
        nvs_close(h);
    }
    s_autolock = ui_autolock_from_stored(v);
}

void ui_autolock_set(int i)
{
    if (i < 0 || i >= UI_AUTOLOCK_COUNT) return;
    s_autolock = i;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, NVS_AUTOLOCK, ui_autolock_to_stored(i));
        nvs_commit(h);
        nvs_close(h);
    }
    ESP_LOGI(TAG, "auto-lock %d stored", i);
}

const char *ui_autolock_text(int i)
{
    static const ui_str_t s[UI_AUTOLOCK_COUNT] = { S_AFTER_1, S_AFTER_5, S_AFTER_15 };
    return ui_str(s[i >= 0 && i < UI_AUTOLOCK_COUNT ? i : 0]);
}

static void autolock_tick(lv_timer_t *t)
{
    (void)t;
    if (s_state != LK_OPEN || sg_profile_lock_kind() == SG_LOCK_KIND_NONE || !sg_profile_is_open()) return;
    uint32_t secs = ui_autolock_secs(s_autolock);
    if (lv_display_get_inactive_time(NULL) < secs * 1000u) return;
    ESP_LOGI(TAG, "auto-lock after %u s", (unsigned)secs);
    ui_lock_now();
}

void ui_autolock_start(void)
{
    static lv_timer_t *t;
    /* the wait starts now: a slow unlock does not eat into it */
    lv_display_trigger_activity(NULL);
    if (!t) t = lv_timer_create(autolock_tick, 1000, NULL);
}
