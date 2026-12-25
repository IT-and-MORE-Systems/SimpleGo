/**
 * SimpleGo - ui_statusbar.c
 * Phone 19: the connection status bar above the dock (see ui_statusbar.h).
 *
 * A 36 px black strip that slides up from behind the dock while the phone
 * connects: one centred line, each step cross-faded in and shown at least
 * 600 ms, every step in the order it happened (addendum 1: the steps the
 * T-Deck showed, the core's status lines). A breathing gold dot while it works, an
 * amber dot on a problem, a gold tick when it is done, a grey dot for a
 * note (mute); after a tick or a note the bar stays 1.5 s and slides back.
 * Only texts of the step table (ui_status_step) are shown: a status line
 * that is not listed (it could name a contact) never reaches the screen.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_statusbar.h"
#include "ui_go.h"
#include "ui_spring.h"
#include "theme/ui_theme.h"
#include "fonts/ui_fonts.h"
#include "ui_dock.h"
#include "ui_nav.h"
#include "ui_main.h"

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "UI_SBAR";

#define SB_H        36
#define SB_MS       260             /* the slide, cubic-bezier(.32,.72,0,1) */
#define FADE_MS     180             /* the cross-fade of two steps */
#define MIN_MS      600             /* a text stays at least this long */
#define DONE_MS     1500            /* a tick or a note stays, then the bar goes */
#define KEEP_MS     4000            /* a step that waited this long unseen is dropped */
#define STALE_MS    6000            /* GO connected, a working step unchanged: the bar goes */
#define BREATH_MS   1200            /* the dot .35 .. 1.0 .. .35 */
#define TICK_MS     50
#define C_BG        0x000000
#define C_LINE      0x1E1E21
#define C_TEXT      0xC9C9CE
#define C_GOLD      0xD4AF37
#define C_AMBER     0xF2A23A
#define C_AMBER_T   0xF2C88A
#define C_GREY      0x6E6E76

#define RING_N      24              /* core lines not yet read (any task) */
#define RAW_MAX     72
#define FIFO_N      16              /* steps waiting for their 600 ms */
#define TEXT_MAX    96

typedef struct {
    int kind;
    int64_t at;                     /* when it happened */
    char text[TEXT_MAX];
} step_t;

typedef struct {
    lv_obj_t *bar, *dock;
    lv_obj_t *row[2], *dot[2], *tick[2], *text[2];
    int cur;                        /* the row shown */
    step_t now;                     /* the step shown (or the last one) */
    bool has;
    int64_t shown_at;
    step_t fifo[FIFO_N];
    int f_head, f_n;
    char last_raw[RAW_MAX];         /* the core repeats a waiting text */
    bool up;                        /* the bar is up (or going up) */
    int32_t y;                      /* translate: 0 up, SB_H behind the dock */
    lv_point_precise_t tick_pts[3];
} sb_t;

static sb_t s_sb;

/* addendum 1: the note that stays (Tor stopped: offline) and its tap */
static struct {
    bool on;
    step_t st;
    void (*tap)(void);
} s_sticky;

/* the core's lines, written on its tasks, read on the LVGL task */
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static char s_ring[RING_N][RAW_MAX];
static int s_r_head, s_r_n;

static int32_t path_ios(const lv_anim_t *a)
{
    int32_t t = a->duration ? (int32_t)((int64_t)a->act_time * 1024 / a->duration) : 1024;
    t = LV_CLAMP(0, t, 1024);
    int32_t e = ui_bezier(t, 0.32f, 0.72f, 0.0f, 1.0f);
    return a->start_value + (int32_t)((int64_t)(a->end_value - a->start_value) * e / 1024);
}

static void y_exec(void *var, int32_t v)
{
    (void)var;
    s_sb.y = v;
    lv_obj_set_style_translate_y(s_sb.bar, v, 0);
}

static void slid(lv_anim_t *a)
{
    (void)a;
    if (!s_sb.up) {
        lv_obj_set_hidden(s_sb.bar, true);
        ui_conv_status_bar_changed();       /* the field comes back down */
    }
}

static void slide(bool up)
{
    sb_t *s = &s_sb;
    if (up == s->up) return;
    s->up = up;
    ESP_LOGI(TAG, "status bar %s", up ? "up" : "down");     // log-ok: no user data
    if (up) {
        lv_obj_set_hidden(s->bar, false);
        ui_conv_status_bar_changed();       /* the field moves up 36 px */
    }
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, s);
    lv_anim_set_exec_cb(&a, y_exec);
    lv_anim_set_values(&a, s->y, up ? 0 : SB_H);
    lv_anim_set_duration(&a, SB_MS);
    lv_anim_set_path_cb(&a, path_ios);
    lv_anim_set_completed_cb(&a, slid);
    lv_anim_delete(s, y_exec);
    lv_anim_start(&a);
}

static void opa_exec(void *var, int32_t v)
{
    lv_obj_set_style_opa(var, (lv_opa_t)v, 0);
}

static void breath_exec(void *var, int32_t v)
{
    lv_obj_set_style_bg_opa(var, (lv_opa_t)v, 0);
}

static void fade(lv_obj_t *o, int32_t to)
{
    lv_anim_delete(o, opa_exec);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, o);
    lv_anim_set_exec_cb(&a, opa_exec);
    lv_anim_set_values(&a, lv_obj_get_style_opa(o, 0), to);
    lv_anim_set_duration(&a, FADE_MS);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
    lv_anim_start(&a);
}

/* one row: the mark and the text of a step */
static void row_paint(int i, const step_t *st)
{
    sb_t *s = &s_sb;
    lv_obj_t *dot = s->dot[i];
    lv_anim_delete(dot, breath_exec);
    lv_obj_set_hidden(dot, st->kind == UI_STEP_DONE);
    lv_obj_set_hidden(s->tick[i], st->kind != UI_STEP_DONE);
    uint32_t dc = st->kind == UI_STEP_PROBLEM ? C_AMBER : st->kind == UI_STEP_INFO ? C_GREY : C_GOLD;
    lv_obj_set_style_bg_color(dot, lv_color_hex(dc), 0);
    lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
    if (st->kind == UI_STEP_WORKING) {
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, dot);
        lv_anim_set_exec_cb(&a, breath_exec);
        lv_anim_set_values(&a, 89, 255);            /* .35 .. 1.0 */
        lv_anim_set_duration(&a, BREATH_MS / 2);
        lv_anim_set_reverse_duration(&a, BREATH_MS / 2);
        lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
        lv_anim_start(&a);
    }
    lv_obj_set_style_text_color(s->text[i], lv_color_hex(st->kind == UI_STEP_PROBLEM ? C_AMBER_T : C_TEXT), 0);
    lv_label_set_text(s->text[i], st->text);
}

/* the bar may show: switched on, a page with the dock, not on standby, and
 * not while a lock's surface is in front or gives way */
static bool placeable(void)
{
    ui_go_mode_t m = ui_go_mode();
    return ui_dock_status_bar() && (m == UI_GO_HOME || m == UI_GO_CHAT) && !ui_nav_held() &&
           !ui_lock_covers();
}

static void show(const step_t *st, bool cross)
{
    sb_t *s = &s_sb;
    s->now = *st;
    s->has = true;
    s->shown_at = esp_timer_get_time();
    /* only texts of the step table are steps: fixed words, no names */
    ESP_LOGI(TAG, "status step %d: %s", st->kind, st->text);     // log-ok: a fixed text of the step table
    if (!cross) {
        lv_anim_delete(s->row[0], opa_exec);
        lv_anim_delete(s->row[1], opa_exec);
        s->cur = 0;
        row_paint(0, st);
        lv_obj_set_style_opa(s->row[0], LV_OPA_COVER, 0);
        lv_obj_set_style_opa(s->row[1], LV_OPA_TRANSP, 0);
    } else {
        int n = 1 - s->cur;
        row_paint(n, st);
        fade(s->row[s->cur], 0);
        fade(s->row[n], 255);
        s->cur = n;
    }
}

static void fifo_push(const step_t *st)
{
    sb_t *s = &s_sb;
    /* the same text again (the core repeats a waiting line): once */
    const step_t *last = s->f_n ? &s->fifo[(s->f_head + s->f_n - 1) % FIFO_N] : s->has ? &s->now : NULL;
    if (last && last->kind == st->kind && strcmp(last->text, st->text) == 0) return;
    if (s->f_n == FIFO_N) {             /* full: the oldest waiting goes */
        s->f_head = (s->f_head + 1) % FIFO_N;
        s->f_n--;
    }
    s->fifo[(s->f_head + s->f_n) % FIFO_N] = *st;
    s->f_n++;
}

static bool fifo_pop(step_t *st)
{
    sb_t *s = &s_sb;
    if (!s->f_n) return false;
    *st = s->fifo[s->f_head];
    s->f_head = (s->f_head + 1) % FIFO_N;
    s->f_n--;
    return true;
}

/* a line in English (the core's or the device's): a step if it is one */
static void take(const char *en, bool even_muted)
{
    if (ui_dock_muted() && !even_muted) return;     /* mute: no connection steps */
    step_t st;
    if (!ui_status_step(en, st.text, sizeof(st.text), &st.kind)) return;
    st.at = esp_timer_get_time();
    fifo_push(&st);
}

static void tick_cb(lv_timer_t *t)
{
    (void)t;
    sb_t *s = &s_sb;
    /* the core's lines, in their order */
    for (;;) {
        char raw[RAW_MAX];
        bool got = false;
        taskENTER_CRITICAL(&s_mux);
        if (s_r_n) {
            memcpy(raw, s_ring[s_r_head], RAW_MAX);
            s_r_head = (s_r_head + 1) % RING_N;
            s_r_n--;
            got = true;
        }
        taskEXIT_CRITICAL(&s_mux);
        if (!got) break;
        if (strcmp(raw, s->last_raw) == 0) continue;
        memcpy(s->last_raw, raw, RAW_MAX);
        take(raw, false);
    }
    int64_t age = s->has ? (esp_timer_get_time() - s->shown_at) / 1000 : INT32_MAX;
    step_t st;
    if (!placeable()) {
        /* nothing shows (the unlock's slide, a page without the dock): the
         * steps wait in their order; one that waited too long is old news */
        int64_t now_us = esp_timer_get_time();
        while (s->f_n && now_us - s->fifo[s->f_head].at > (int64_t)KEEP_MS * 1000) {
            fifo_pop(&st);
            s->now = st;
            s->has = true;
            s->shown_at = now_us;
        }
        slide(false);
        return;
    }
    if (s->up) {
        if (s->f_n && age >= MIN_MS) {
            fifo_pop(&st);
            show(&st, true);
            return;
        }
        bool ends = s->now.kind == UI_STEP_DONE || s->now.kind == UI_STEP_INFO;
        bool stale = s->now.kind == UI_STEP_WORKING && ui_go_status() == UI_GO_ST_ONLINE && age >= STALE_MS;
        if (!s->f_n && s_sticky.on && !(s->has && strcmp(s->now.text, s_sticky.st.text) == 0)) {
            show(&s_sticky.st, true);       /* back to the note that stays */
            return;
        }
        if (!s->f_n && !s_sticky.on && ((ends && age >= DONE_MS) || stale)) {
            s->has = false;
            slide(false);
        }
        return;
    }
    /* the bar is down */
    if (!s->f_n && s_sticky.on) {
        show(&s_sticky.st, false);
        slide(true);
        return;
    }
    if (fifo_pop(&st)) {
        show(&st, false);
        slide(true);
        return;
    }
    if (s->has && s->now.kind != UI_STEP_DONE && s->now.kind != UI_STEP_INFO
        && !(s->now.kind == UI_STEP_WORKING && ui_go_status() == UI_GO_ST_ONLINE)) {
        /* back on a page with the dock while a step goes on */
        show(&s->now, false);
        slide(true);
    }
}

void ui_statusbar_core(const char *text)
{
    if (!text || !text[0]) return;
    taskENTER_CRITICAL(&s_mux);
    if (s_r_n == RING_N) {
        s_r_head = (s_r_head + 1) % RING_N;
        s_r_n--;
    }
    char *d = s_ring[(s_r_head + s_r_n) % RING_N];
    size_t n = strnlen(text, RAW_MAX - 1);
    memcpy(d, text, n);
    d[n] = 0;
    s_r_n++;
    taskEXIT_CRITICAL(&s_mux);
}

void ui_statusbar_local(const char *en)
{
    if (!s_sb.bar) return;
    take(en, false);
}

void ui_statusbar_mute(bool on)
{
    sb_t *s = &s_sb;
    if (!s->bar) return;
    /* mute on: the note alone, nothing waiting before it */
    if (on) {
        s->f_n = 0;
        s->last_raw[0] = 0;
    }
    take(on ? "Mute on: nothing arrives" : "Mute off", true);
}

static void sticky_tap(lv_event_t *e)
{
    (void)e;
    if (s_sticky.on && s_sticky.tap) s_sticky.tap();
}

void ui_statusbar_sticky(const char *en, void (*tap)(void))
{
    sb_t *s = &s_sb;
    if (!s->bar) return;
    if (!en) {
        s_sticky.on = false;
        s_sticky.tap = NULL;
        lv_obj_remove_flag(s->bar, LV_OBJ_FLAG_CLICKABLE);
        return;
    }
    step_t st;
    if (!ui_status_step(en, st.text, sizeof(st.text), &st.kind)) return;
    st.at = esp_timer_get_time();
    s_sticky.st = st;
    s_sticky.tap = tap;
    s_sticky.on = true;
    lv_obj_add_flag(s->bar, LV_OBJ_FLAG_CLICKABLE);
    fifo_push(&st);
}

void ui_go_status_bar_sync(void)
{
    if (s_sb.bar) tick_cb(NULL);
}

int32_t ui_statusbar_lift(void)
{
    sb_t *s = &s_sb;
    return s->bar && s->up && ui_go_mode() == UI_GO_CHAT ? SB_H : 0;
}

int32_t ui_statusbar_over(void)
{
    sb_t *s = &s_sb;
    return s->bar && s->up ? SB_H : 0;
}

void ui_statusbar_front(void)
{
    sb_t *s = &s_sb;
    if (!s->bar) return;
    lv_obj_move_foreground(s->bar);
    lv_obj_move_foreground(s->dock);
}

static lv_obj_t *mk_row(lv_obj_t *bar, int i)
{
    sb_t *s = &s_sb;
    lv_obj_t *row = ui_box(bar);
    lv_obj_set_size(row, LV_SIZE_CONTENT, SB_H - 1);
    lv_obj_align(row, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, 8, 0);
    lv_obj_t *dot = ui_box(row);
    lv_obj_set_size(dot, 7, 7);
    lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(dot, lv_color_hex(C_GOLD), 0);
    lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
    s->dot[i] = dot;
    /* the tick, 14 px: M2 7.5 L5.5 11 L12 3.5 */
    lv_obj_t *tick = lv_line_create(row);
    lv_line_set_points(tick, s->tick_pts, 3);
    lv_obj_set_size(tick, 14, 14);
    lv_obj_set_style_line_width(tick, 2, 0);
    lv_obj_set_style_line_color(tick, lv_color_hex(C_GOLD), 0);
    lv_obj_set_style_line_rounded(tick, true, 0);
    lv_obj_set_hidden(tick, true);
    s->tick[i] = tick;
    lv_obj_t *t = lv_label_create(row);
    lv_obj_set_style_text_font(t, &ui_font_inter_500_14, 0);
    lv_obj_set_style_text_color(t, lv_color_hex(C_TEXT), 0);
    lv_label_set_text(t, "");
    s->text[i] = t;
    lv_obj_set_style_opa(row, i ? LV_OPA_TRANSP : LV_OPA_COVER, 0);
    return row;
}

void ui_statusbar_init(lv_obj_t *screen, lv_obj_t *dock)
{
    sb_t *s = &s_sb;
    if (s->bar) return;
    s->dock = dock;
    s->tick_pts[0] = (lv_point_precise_t){ 2, 7.5f };
    s->tick_pts[1] = (lv_point_precise_t){ 5.5f, 11 };
    s->tick_pts[2] = (lv_point_precise_t){ 12, 3.5f };
    lv_obj_t *bar = ui_box(screen);
    lv_obj_set_size(bar, UI_W, SB_H);
    lv_obj_set_pos(bar, 0, UI_H - UI_DOCK_H - SB_H);
    lv_obj_set_style_bg_color(bar, lv_color_hex(C_BG), 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    lv_obj_set_style_border_side(bar, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_border_width(bar, 1, 0);
    lv_obj_set_style_border_color(bar, lv_color_hex(C_LINE), 0);
    lv_obj_set_hidden(bar, true);
    lv_obj_remove_flag(bar, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(bar, sticky_tap, LV_EVENT_CLICKED, NULL);
    s->bar = bar;
    s->y = SB_H;
    lv_obj_set_style_translate_y(bar, SB_H, 0);
    s->row[0] = mk_row(bar, 0);
    s->row[1] = mk_row(bar, 1);
    lv_timer_create(tick_cb, TICK_MS, NULL);
    ui_statusbar_front();
}
