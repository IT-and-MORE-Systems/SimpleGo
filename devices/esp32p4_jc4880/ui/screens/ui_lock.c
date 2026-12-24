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
#include "widgets/ui_go.h"
#include "widgets/ui_emoji.h"
#include "widgets/ui_bcache.h"
#include "widgets/ui_clip.h"
#include "sg_profile.h"
#include "simplego_core.h"
#include "p4_board.h"
#include "ui_nav.h"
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
    LK_OFF,         /* no calculator: nothing locks */
    LK_LOCKED,      /* the calculator, the unlock task checks */
    LK_OPENING,     /* a calculation opened the profile, the chats come */
    LK_OPEN,
    LK_CLOSING,     /* the calculator is being drawn */
    LK_CLOSED,      /* the calculator; app_main takes the profile down */
    LK_STANDBY,     /* Phone 19: the calculator over the open profile */
} lk_t;

static calc_t s_calc;
static lv_obj_t *s_root;                /* the calculator, on the top layer */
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
        int rc = standby ? sg_profile_calc_classify(c) : sg_profile_unlock(c);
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
 * and the calculator is drawn now instead of at the next refresh. */
static void calc_show_now(void)
{
    if (!s_root) calc_build();      /* the calculator was switched on while the profile was open */
    ui_go_rest();                   /* a GO tap waiting for a second one is dropped */
    ui_nav_lock_cut();
    calc_rest();
    lv_obj_set_hidden(s_root, false);
    lv_obj_move_foreground(s_root);
    p4_board_frame_mark(s_t0);
    lv_refr_now(NULL);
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
    if (s_state != LK_OPEN || !sg_profile_calc_enabled()) return;
    s_close_switch = false;
    s_t0 = esp_timer_get_time();
    ESP_LOGI(TAG, "lock now: deactivated");
    p4_board_stream_log("before the lock", s_t0);
    s_state = LK_CLOSING;
    ui_accent_gold();
    ui_go_accent();
    calc_show_now();
    ESP_LOGI(TAG, "lock: the calculator handed to the panel %lld us after the lock",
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
    if (s_state != LK_OPEN || !sg_profile_calc_enabled()) return;
    s_t0 = esp_timer_get_time();
    ESP_LOGI(TAG, "lock now: standby");
    s_state = LK_CLOSING;
    ui_clip_wipe();                 /* Phone 18f: the copy does not outlive a Standby */
    /* the pages stay, held: they take the messages but show nothing */
    ui_nav_hold(true);
    ui_bcache_pause(true);          /* Phone 24a: the bubble pictures (plaintext) zeroed, none made meanwhile */
    calc_show_now();
    /* after every lock the vault opens at its home (Sascha 2026-12-11) */
    ui_nav_drop_from(vault_page);
    s_unread = unread_total();
    s_state = LK_STANDBY;
    s_close_switch = false;
    /* Phone 26: the running services hear it (reverse order of activation) */
    p4_apps_lock_state(SG_LOCK_STANDBY);
    paint();
    ESP_LOGI(TAG, "standby: the calculator handed to the panel %lld us after the lock",
             (long long)(esp_timer_get_time() - s_t0));
    task_start();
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
    ESP_LOGI(TAG, "standby: the messenger is in, %lld ms after the calculation was checked",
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
    lv_draw_buf_t *img = ui_nav_snap_obj(s_root);
    lv_obj_set_hidden(s_root, true);
    calc_rest();
    if (!img || !ui_nav_unlock_push(img, standby_opened)) standby_opened();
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
    if (s_state != LK_OPEN || !sg_profile_calc_enabled() || !sg_profile_is_open()) return;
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
