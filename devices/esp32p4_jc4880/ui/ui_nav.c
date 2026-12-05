/**
 * SimpleGo - ui_nav.c
 * The page stack and its snapshot transitions (see ui_nav.h).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_nav.h"
#include "ui_main.h"
#include "theme/ui_theme.h"
#include "misc/cache/instance/lv_image_cache.h"    /* lv_image_cache_drop */

#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "UI_NAV";

#define STACK_MAX       10
#define PUSH_MS         560     /* design rule: page change */
#define SHEET_MS        420     /* GO menu, search, link */
#define PUSH_PARALLAX   3       /* the old page moves a third */
#define PUSH_DIM_OPA    90      /* darkening of the old page at the end */

/* GO button: 72 px circle, centred, 18 px above the bottom edge */
#define GO_X            ((UI_W - 72) / 2)
#define GO_Y            (UI_H - 18 - 72)

static lv_obj_t *s_screen;
static lv_obj_t *s_pages;               /* parent of every page root */
static ui_page_t *s_stack[STACK_MAX];  /* heap pages: callbacks keep their pointer */
static int s_depth;

/* the running transition */
static struct {
    bool on;
    ui_tr_t tr;
    bool reverse;                       /* closing: progress runs 1 -> 0 */
    lv_draw_buf_t *buf_under, *buf_over;
    lv_obj_t *layer, *under, *dim, *clip, *over, *fixed;
    ui_page_t *show;                    /* shown at the end */
    int64_t t0;
    uint32_t frames0;
} s_tr;

static uint32_t s_last_frames, s_last_ms;

/* ---- pages ---- */

static void page_build(ui_page_t *p)
{
    if (p->ctx && p->def->ctx_size) memset(p->ctx, 0, p->def->ctx_size);
    p->def->build(p);
    p->dirty = false;
}

static void page_clean(ui_page_t *p)
{
    if (p->def->destroy) p->def->destroy(p);
    lv_obj_clean(p->root);
}

static ui_page_t *page_new(const ui_page_def_t *def, intptr_t arg, ui_tr_t tr)
{
    if (s_depth >= STACK_MAX) {
        ESP_LOGE(TAG, "page stack full");
        return NULL;
    }
    ui_page_t *p = lv_malloc_zeroed(sizeof(*p));
    if (!p) return NULL;
    s_stack[s_depth++] = p;
    p->def = def;
    p->arg = arg;
    p->came_by = tr;
    if (def->ctx_size) p->ctx = lv_malloc_zeroed(def->ctx_size);
    p->root = ui_box(s_pages);
    lv_obj_set_size(p->root, UI_W, UI_H);
    lv_obj_set_style_bg_color(p->root, UI_COL(UI_C_BACKGROUND), 0);
    lv_obj_set_style_bg_opa(p->root, LV_OPA_COVER, 0);
    lv_obj_set_hidden(p->root, true);
    page_build(p);
    ESP_LOGI(TAG, "open %s (depth %d)", def->name, s_depth);
    return p;
}

static void page_free(ui_page_t *p)
{
    if (p->def->destroy) p->def->destroy(p);
    lv_obj_delete(p->root);
    if (p->ctx) lv_free(p->ctx);
    lv_free(p);
}

ui_page_t *ui_nav_top(void)
{
    return s_depth ? s_stack[s_depth - 1] : NULL;
}

ui_page_t *ui_nav_find(const ui_page_def_t *def)
{
    for (int i = s_depth - 1; i >= 0; i--) {
        if (s_stack[i]->def == def) return s_stack[i];
    }
    return NULL;
}

bool ui_nav_busy(void)
{
    return s_tr.on;
}

/* ---- transitions ---- */

static void frame_cb(lv_event_t *e)
{
    (void)e;
    ui_fps_frame();
}

static void tr_apply(int32_t v)
{
    /* v: 0 (start of opening) .. 1024 (opened) */
    switch (s_tr.tr) {
    case UI_TR_PUSH: {
        int32_t x_over = UI_W - (UI_W * v) / 1024;
        int32_t x_under = -(UI_W / PUSH_PARALLAX) * v / 1024;
        lv_obj_set_x(s_tr.over, x_over);
        lv_obj_set_x(s_tr.under, x_under);
        lv_obj_set_x(s_tr.dim, x_under);
        lv_obj_set_width(s_tr.dim, LV_MAX(0, x_over - x_under));
        lv_obj_set_style_bg_opa(s_tr.dim, (lv_opa_t)(PUSH_DIM_OPA * v / 1024), 0);
        break;
    }
    case UI_TR_SHEET: {
        int32_t h = UI_H - UI_DOCK_H;
        lv_obj_set_y(s_tr.over, h - (h * v) / 1024);
        break;
    }
    case UI_TR_REVEAL: {
        /* a rectangle grows out of the GO button to the full screen */
        int32_t x = GO_X - (GO_X * v) / 1024;
        int32_t y = GO_Y - (GO_Y * v) / 1024;
        int32_t w = 72 + ((UI_W - 72) * v) / 1024;
        int32_t h = 72 + ((UI_H - 72) * v) / 1024;
        lv_obj_set_pos(s_tr.clip, x, y);
        lv_obj_set_size(s_tr.clip, w, h);
        lv_obj_set_pos(s_tr.over, -x, -y);
        lv_obj_set_style_opa(s_tr.over, (lv_opa_t)LV_MIN(255, 80 + (175 * v) / 400), 0);
        break;
    }
    default:
        break;
    }
}

static void tr_exec(lv_anim_t *a, int32_t v)
{
    (void)a;
    tr_apply(s_tr.reverse ? 1024 - v : v);
}

static void drop_buf(lv_draw_buf_t **b)
{
    if (*b) {
        lv_image_cache_drop(*b);
        lv_draw_buf_destroy(*b);
        *b = NULL;
    }
}

static void tr_done(lv_anim_t *a)
{
    (void)a;
    lv_obj_delete(s_tr.layer);
    drop_buf(&s_tr.buf_under);
    drop_buf(&s_tr.buf_over);
    uint32_t ms = (uint32_t)((esp_timer_get_time() - s_tr.t0) / 1000);
    s_last_frames = ui_fps_frames() - s_tr.frames0;
    s_last_ms = ms;
    ESP_LOGI(TAG, "transition %d%s: %lu frames in %lu ms (%lu fps)", s_tr.tr, s_tr.reverse ? " back" : "",
             (unsigned long)s_last_frames, (unsigned long)ms,
             (unsigned long)(ms ? s_last_frames * 1000 / ms : 0));
    ui_page_t *show = s_tr.show;
    s_tr.on = false;
    for (int i = 0; i < s_depth; i++) {
        lv_obj_set_hidden(s_stack[i]->root, true);
    }
    if (show) {
        lv_obj_set_hidden(show->root, false);
        if (show->def->shown) show->def->shown(show);
    }
}

static lv_obj_t *img_of(lv_obj_t *parent, lv_draw_buf_t *buf)
{
    lv_obj_t *i = lv_image_create(parent);
    lv_image_set_src(i, buf);
    lv_obj_set_clickable(i, false);
    lv_obj_set_pos(i, 0, 0);
    return i;
}

static lv_draw_buf_t *snap(ui_page_t *p)
{
    lv_obj_set_hidden(p->root, false);
    lv_obj_update_layout(p->root);
    lv_draw_buf_t *b = lv_snapshot_take(p->root, LV_COLOR_FORMAT_RGB565);
    lv_obj_set_hidden(p->root, true);
    return b;
}

/* under: the page that stays below; over: the page that moves (the new
 * page when opening, the leaving page when closing). */
static void tr_start(ui_tr_t tr, bool reverse, ui_page_t *under, ui_page_t *over, ui_page_t *show)
{
    for (int i = 0; i < s_depth; i++) lv_obj_set_hidden(s_stack[i]->root, true);
    if (tr == UI_TR_NONE || !under || !over) {
        if (show) {
            lv_obj_set_hidden(show->root, false);
            if (show->def->shown) show->def->shown(show);
        }
        return;
    }
    int64_t t_snap = esp_timer_get_time();
    s_tr.buf_under = snap(under);
    s_tr.buf_over = snap(over);
    if (!s_tr.buf_under || !s_tr.buf_over) {
        ESP_LOGW(TAG, "snapshot failed: no transition");
        drop_buf(&s_tr.buf_under);
        drop_buf(&s_tr.buf_over);
        tr_start(UI_TR_NONE, reverse, NULL, NULL, show);
        return;
    }
    int snap_ms = (int)((esp_timer_get_time() - t_snap) / 1000);

    s_tr.on = true;
    s_tr.tr = tr;
    s_tr.reverse = reverse;
    s_tr.show = show;
    /* the layer takes every touch while it runs */
    s_tr.layer = ui_box(s_screen);
    lv_obj_set_size(s_tr.layer, UI_W, UI_H);
    lv_obj_set_clickable(s_tr.layer, true);
    lv_obj_set_style_bg_color(s_tr.layer, UI_COL(UI_C_BACKGROUND), 0);
    lv_obj_set_style_bg_opa(s_tr.layer, LV_OPA_COVER, 0);
    s_tr.under = img_of(s_tr.layer, s_tr.buf_under);
    s_tr.dim = ui_box(s_tr.layer);
    lv_obj_set_size(s_tr.dim, 0, UI_H);
    lv_obj_set_style_bg_color(s_tr.dim, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_tr.dim, LV_OPA_TRANSP, 0);
    s_tr.clip = NULL;
    s_tr.fixed = NULL;
    uint32_t ms = SHEET_MS;
    if (tr == UI_TR_PUSH) {
        s_tr.over = img_of(s_tr.layer, s_tr.buf_over);
        ms = PUSH_MS;
    } else if (tr == UI_TR_SHEET) {
        /* the page above the dock moves; the dock of the menu stays */
        s_tr.clip = ui_box(s_tr.layer);
        lv_obj_set_size(s_tr.clip, UI_W, UI_H - UI_DOCK_H);
        s_tr.over = img_of(s_tr.clip, s_tr.buf_over);
        if (!reverse) {
            s_tr.fixed = ui_box(s_tr.layer);
            lv_obj_set_pos(s_tr.fixed, 0, UI_H - UI_DOCK_H);
            lv_obj_set_size(s_tr.fixed, UI_W, UI_DOCK_H);
            lv_obj_t *i = img_of(s_tr.fixed, s_tr.buf_over);
            lv_obj_set_pos(i, 0, -(UI_H - UI_DOCK_H));
        }
    } else {
        s_tr.clip = ui_box(s_tr.layer);
        s_tr.over = img_of(s_tr.clip, s_tr.buf_over);
    }
    tr_apply(reverse ? 1024 : 0);

    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, &s_tr);
    lv_anim_set_values(&a, 0, 1024);
    lv_anim_set_duration(&a, ms);
    lv_anim_set_custom_exec_cb(&a, tr_exec);
    lv_anim_set_path_cb(&a, lv_anim_path_custom_bezier3);
    /* cubic-bezier(.32,.72,0,1) */
    lv_anim_set_bezier3_param(&a, LV_BEZIER_VAL_FLOAT(0.32), LV_BEZIER_VAL_FLOAT(0.72),
                              LV_BEZIER_VAL_FLOAT(0), LV_BEZIER_VAL_FLOAT(1));
    lv_anim_set_completed_cb(&a, tr_done);
    s_tr.frames0 = ui_fps_frames();
    s_tr.t0 = esp_timer_get_time();
    lv_anim_start(&a);
    ESP_LOGI(TAG, "transition %d%s: snapshots %d ms", tr, reverse ? " back" : "", snap_ms);
}

/* ---- stack operations ---- */

ui_page_t *ui_nav_push(const ui_page_def_t *def, intptr_t arg, ui_tr_t tr)
{
    if (s_tr.on) return NULL;
    ui_page_t *old = ui_nav_top();
    ui_page_t *p = page_new(def, arg, tr);
    if (!p) return NULL;
    tr_start(old ? tr : UI_TR_NONE, false, old, p, p);
    return p;
}

static void show_dirty(ui_page_t *p)
{
    if (p && p->dirty) {
        page_clean(p);
        page_build(p);
    }
}

void ui_nav_pop(void)
{
    if (s_tr.on || s_depth < 2) return;
    ui_page_t *top = s_stack[s_depth - 1];
    ui_page_t *below = s_stack[s_depth - 2];
    show_dirty(below);
    ESP_LOGI(TAG, "close %s", top->def->name);
    ui_tr_t tr = top->came_by;
    if (tr != UI_TR_NONE) {
        /* snapshots first, then the page goes */
        tr_start(tr, true, below, top, below);
    } else {
        tr_start(UI_TR_NONE, true, NULL, NULL, below);
    }
    page_free(top);
    s_stack[--s_depth] = NULL;
}

void ui_nav_pop_to(const ui_page_def_t *def)
{
    if (s_tr.on) return;
    int target = -1;
    for (int i = s_depth - 1; i >= 0; i--) {
        if (s_stack[i]->def == def) {
            target = i;
            break;
        }
    }
    if (target < 0) {
        ui_nav_reset(def, 0, UI_TR_NONE);
        return;
    }
    if (target == s_depth - 1) return;
    /* drop the pages between without a transition */
    while (s_depth - 2 > target) {
        page_free(s_stack[s_depth - 2]);
        s_stack[s_depth - 2] = s_stack[s_depth - 1];
        s_stack[--s_depth] = NULL;
    }
    ui_nav_pop();
}

void ui_nav_reset(const ui_page_def_t *def, intptr_t arg, ui_tr_t tr)
{
    if (s_tr.on) return;
    ui_page_t *old = ui_nav_top();
    ui_page_t *p = page_new(def, arg, UI_TR_NONE);
    if (!p) {
        /* stack full: free it and try again */
        while (s_depth > 0) {
            page_free(s_stack[--s_depth]);
            s_stack[s_depth] = NULL;
        }
        p = page_new(def, arg, UI_TR_NONE);
        if (p) tr_start(UI_TR_NONE, false, NULL, NULL, p);
        return;
    }
    tr_start(old ? tr : UI_TR_NONE, false, old, p, p);
    /* the old pages are in the snapshot: free them */
    int n = s_depth - 1;
    for (int i = 0; i < n; i++) {
        page_free(s_stack[i]);
        s_stack[i] = NULL;
    }
    s_stack[0] = p;
    if (n) s_stack[n] = NULL;
    s_depth = 1;
}

void ui_nav_replace(const ui_page_def_t *def, intptr_t arg, ui_tr_t tr)
{
    if (s_tr.on) return;
    ui_page_t *old = ui_nav_top();
    ui_page_t *p = page_new(def, arg, tr);
    if (!p) return;
    tr_start(old ? tr : UI_TR_NONE, false, old, p, p);
    if (old) {
        page_free(old);
        s_stack[s_depth - 2] = p;
        s_stack[--s_depth] = NULL;
    }
}

void ui_nav_rebuild(ui_page_t *p)
{
    if (!p) return;
    page_clean(p);
    page_build(p);
}

void ui_nav_rebuild_all(void)
{
    for (int i = 0; i < s_depth; i++) s_stack[i]->dirty = true;
    ui_page_t *top = ui_nav_top();
    if (top) show_dirty(top);
}

void ui_nav_event(const sg_event_t *e)
{
    for (int i = s_depth - 1; i >= 0; i--) {
        ui_page_t *p = s_stack[i];
        if (p->def->event) p->def->event(p, e);
    }
}

void ui_nav_back(void)
{
    ui_page_t *top = ui_nav_top();
    if (!top || s_tr.on) return;
    if (top->def->back && top->def->back(top)) return;
    ui_nav_pop();
}

void ui_nav_last_fps(uint32_t *frames, uint32_t *ms)
{
    *frames = s_last_frames;
    *ms = s_last_ms;
}

static void tick_cb(lv_timer_t *t)
{
    (void)t;
    ui_page_t *top = ui_nav_top();
    if (top && !s_tr.on && top->def->tick) top->def->tick(top);
}

void ui_nav_init(lv_obj_t *screen)
{
    s_screen = screen;
    s_pages = ui_box(screen);
    lv_obj_set_size(s_pages, UI_W, UI_H);
    lv_timer_create(tick_cb, 1000, NULL);
    lv_display_add_event_cb(lv_display_get_default(), frame_cb, LV_EVENT_REFR_READY, NULL);
}
