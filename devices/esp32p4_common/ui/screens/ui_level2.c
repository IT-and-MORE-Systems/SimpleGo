/**
 * SimpleGo - ui_level2.c
 * Template release 1, section 6: the level-2 page frame (ui_level2.h).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_level2.h"
#include "ui_home.h"
#include "ui_screens.h"
#include "ui_spring.h"

#include <stdio.h>
#include <string.h>
#include "esp_log.h"

static const char *TAG = "UI_L2";

#define L2_H            (UI_H - UI_DOCK_H - UI_HEAD_H - 104)    /* 532 */
#define GRID_H          (L2_H - UI_L2_SUM_H - UI_L2_ACT_H)       /* 400 */
#define PAGER_W         24      /* the chevrons beside the pages */
#define DOTS_H          20
#define MAX_CELLS       48
#define C_NUM_UNIT      0xB4B4BB
#define C_TECH          0x6E6E76
#define C_DIVIDER       0x26262A
#define C_ACT_TEXT      0xE8E2CC
#define C_DOT_OFF       0x2A2416
#define C_FREE_TEXT     0x4A4A50

struct ui_l2 {
    lv_obj_t *box, *stash;
    lv_obj_t *sumrow, *grid, *acts, *body;
    lv_obj_t *sum[3];
    lv_obj_t *act[3];
    lv_obj_t *cells[MAX_CELLS];
    int n;
    lv_obj_t *empty;
};

static ui_l2_build_t s_build[UI_SEC_COUNT];

/* the last page built: its numbers and its active rings (the entrance) */
#define FLASH_MAX 16
static struct {
    lv_obj_t *num[3];
    int32_t target[3];
    lv_obj_t *flash[FLASH_MAX];
    int n_flash;
} s_ent;

void ui_l2_register(int sec, ui_l2_build_t build)
{
    if (sec >= 0 && sec < UI_SEC_COUNT) s_build[sec] = build;
}

/* ---- the summary ---- */

void ui_l2_summary(ui_l2_t *l, int i, int32_t number, const char *unit, const char *label)
{
    if (i < 0 || i > 2) return;
    lv_obj_t *c = l->sum[i];
    lv_obj_clean(c);
    lv_obj_t *top = ui_box(c);
    lv_obj_set_size(top, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(top, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(top, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
    lv_obj_set_style_pad_column(top, 3, 0);
    char t[16];
    snprintf(t, sizeof(t), "%ld", (long)number);
    lv_obj_t *num = ui_label(top, UI_F_TITLE, UI_C_TEXT, 26, t);
    if (unit) ui_label(top, UI_F_CAPTION, C_NUM_UNIT, 16, unit);
    ui_label(c, UI_F_CAPTION, UI_C_TEXT_SECONDARY, 16, label);
    s_ent.num[i] = num;
    s_ent.target[i] = number;
}

void ui_l2_summary_color(ui_l2_t *l, int i, uint32_t color)
{
    if (i < 0 || i > 2) return;
    lv_obj_set_style_text_color(l->sum[i], UI_COL(color), 0);
    lv_obj_t *top = lv_obj_get_child(l->sum[i], 0);
    if (top) lv_obj_set_style_text_color(lv_obj_get_child(top, 0), UI_COL(color), 0);
    lv_obj_t *lab = lv_obj_get_child(l->sum[i], 1);
    if (lab) lv_obj_set_style_text_color(lab, UI_COL(color), 0);
}

/* ---- cells ---- */

lv_obj_t *ui_l2_cell(ui_l2_t *l, const ui_l2_cell_t *d)
{
    if (l->n >= MAX_CELLS) return NULL;
    lv_obj_t *c = ui_box(l->stash);
    lv_obj_set_flex_flow(c, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(c, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_left(c, 16, 0);
    lv_obj_set_style_pad_right(c, 14, 0);
    lv_obj_set_style_pad_column(c, 10, 0);
    ui_overflow(c, 20);
    lv_obj_set_clickable(c, true);
    ui_style_pressable(c, 0x141416);
    if (d->clicked) lv_obj_add_event_cb(c, d->clicked, LV_EVENT_SHORT_CLICKED, d->user);
    if (d->long_pressed) lv_obj_add_event_cb(c, d->long_pressed, LV_EVENT_LONG_PRESSED, d->user);
    /* the Leuchtring with its icon */
    lv_obj_t *ring = ui_icon(c, d->ring, 40);
    if (d->active && s_ent.n_flash < FLASH_MAX) s_ent.flash[s_ent.n_flash++] = lv_obj_get_child(ring, 0);
    if (d->icon) {
        lv_obj_t *ic = lv_image_create(ring);
        lv_image_set_src(ic, d->icon);
        lv_obj_center(ic);
    }
    lv_obj_t *col = ui_box(c);
    lv_obj_set_flex_grow(col, 1);
    lv_obj_set_height(col, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_t *nrow = col;
    if (d->dot) {
        nrow = ui_box(col);
        lv_obj_set_size(nrow, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(nrow, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(nrow, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(nrow, 6, 0);
        lv_obj_t *dot = ui_box(nrow);
        lv_obj_set_size(dot, 7, 7);
        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(dot, UI_COL(d->dot_color), 0);
        lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
    }
    lv_obj_t *n = ui_label(nrow, UI_F_LABEL, UI_C_TEXT, 20, d->name);
    if (d->dot) lv_obj_set_flex_grow(n, 1);
    else lv_obj_set_width(n, lv_pct(100));
    ui_label_one_line(n);
    if (d->text) {
        lv_obj_t *t = ui_label(col, UI_F_CAPTION, UI_C_TEXT_SECONDARY, 15, d->text);
        lv_obj_set_width(t, lv_pct(100));
        lv_label_set_long_mode(t, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_style_max_height(t, 32, 0);
    }
    if (d->tech) {
        lv_obj_t *t = ui_label(col, &ui_font_sg_500_11, C_TECH, 14, d->tech);
        lv_obj_set_style_text_letter_space(t, 0, 0);    /* 0.2 u rounds to 0 px */
        lv_obj_set_width(t, lv_pct(100));
        ui_label_one_line(t);
    }
    if (d->status) {
        lv_obj_t *s = ui_label(col, UI_F_CAPTION, d->status_color, 16, d->status);
        lv_obj_set_width(s, lv_pct(100));
        ui_label_one_line(s);
    }
    lv_obj_t *r = ui_box(c);                /* child 2: the element on the right */
    lv_obj_set_size(r, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    l->cells[l->n++] = c;
    return c;
}

lv_obj_t *ui_l2_cell_right(lv_obj_t *cell)
{
    return cell ? lv_obj_get_child(cell, 2) : NULL;
}

void ui_l2_free_slot(ui_l2_t *l, const char *label)
{
    if (l->n >= MAX_CELLS) return;
    lv_obj_t *c = ui_box(l->stash);
    lv_obj_set_flex_flow(c, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(c, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_left(c, 16, 0);
    lv_obj_set_style_pad_column(c, 10, 0);
    ui_icon(c, &ui_img_free_slot_40, 40);
    ui_label(c, UI_F_LABEL, C_FREE_TEXT, 20, label);
    l->cells[l->n++] = c;
}

void ui_l2_empty(ui_l2_t *l, const char *text)
{
    l->empty = ui_label_center(l->stash, UI_F_BODY_S, UI_C_TEXT_SECONDARY, 20, UI_W - 64, text);
}

/* ---- actions ---- */

void ui_l2_action(ui_l2_t *l, int i, const lv_image_dsc_t *icon, const char *label, lv_event_cb_t cb, void *user)
{
    if (i < 0 || i > 2) return;
    lv_obj_t *c = l->act[i];
    lv_obj_clean(c);
    lv_obj_set_flex_flow(c, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(c, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(c, 8 - 6, 0);      /* the icon's 6 px box */
    if (icon) {
        lv_obj_t *ic = lv_image_create(c);
        lv_image_set_src(ic, icon);
    }
    ui_label(c, UI_F_LABEL_S, i == 1 ? UI_C_GOLD_LIGHT : C_ACT_TEXT, 18, label);
    if (cb) {
        lv_obj_set_clickable(c, true);
        ui_style_pressable(c, 0x141416);
        lv_obj_add_event_cb(c, cb, LV_EVENT_CLICKED, user);
    }
}

/* ---- a page of a section (Phone 37) ---- */

void ui_l2_head(ui_l2_t *l, const char *title, const char *sub, lv_event_cb_t back)
{
    lv_obj_clean(l->sumrow);
    memset(l->sum, 0, sizeof(l->sum));
    memset(s_ent.num, 0, sizeof(s_ent.num));
    lv_obj_t *b = ui_back_button(l->sumrow, back, NULL);
    lv_obj_set_pos(b, 2, (UI_L2_SUM_H - 60) / 2);
    lv_obj_t *col = ui_box(l->sumrow);
    lv_obj_set_size(col, UI_W - 60 - 16, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_align(col, LV_ALIGN_LEFT_MID, 60, 0);
    lv_obj_set_clickable(col, false);
    lv_obj_t *t = ui_label(col, &ui_font_sg_600_22, UI_C_TEXT, 26, title);
    lv_obj_set_width(t, lv_pct(100));
    ui_label_one_line(t);
    t = ui_label(col, UI_F_SMALL, UI_C_TEXT_SECONDARY, 17, sub);
    lv_obj_set_width(t, lv_pct(100));
    ui_label_one_line(t);
}

void ui_l2_note(ui_l2_t *l, const char *text)
{
    lv_obj_clean(l->acts);
    memset(l->act, 0, sizeof(l->act));
    lv_obj_center(ui_label_center(l->acts, UI_F_SMALL, UI_C_TEXT_SECONDARY, 18, UI_W - 32, text));
}

lv_obj_t *ui_l2_body(ui_l2_t *l)
{
    if (l->body) return l->body;
    lv_obj_set_hidden(l->grid, true);
    lv_obj_set_hidden(l->acts, true);
    lv_obj_t *b = ui_box(l->box);
    lv_obj_set_pos(b, 0, UI_L2_SUM_H);
    lv_obj_set_size(b, UI_W, GRID_H + UI_L2_ACT_H);
    lv_obj_set_style_pad_top(b, 14, 0);
    lv_obj_set_style_pad_hor(b, 20, 0);
    lv_obj_set_style_pad_bottom(b, 18, 0);
    lv_obj_set_flex_flow(b, LV_FLEX_FLOW_COLUMN);
    ui_scroll_ver(b);
    l->body = b;
    return b;
}

lv_obj_t *ui_l2_middle(ui_l2_t *l)
{
    lv_obj_t *b = ui_box(l->stash);
    lv_obj_set_size(b, UI_W - 2 * 44, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(b, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(b, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(b, 10, 0);
    ui_overflow(b, 24);
    l->empty = b;
    return b;
}

/* ---- the frame ---- */

static lv_obj_t *divider(lv_obj_t *parent, int32_t x, int32_t h)
{
    lv_obj_t *d = ui_box(parent);
    lv_obj_set_size(d, 1, h - 28);
    lv_obj_set_pos(d, x, 14);
    lv_obj_set_style_bg_color(d, UI_COL(C_DIVIDER), 0);
    lv_obj_set_style_bg_opa(d, LV_OPA_COVER, 0);
    return d;
}

static lv_obj_t *third(lv_obj_t *row, int i, int32_t h)
{
    lv_obj_t *c = ui_box(row);
    lv_obj_set_size(c, UI_W / 3, h);
    lv_obj_set_pos(c, i * UI_W / 3, 0);
    if (i > 0) divider(row, i * UI_W / 3, h);
    return c;
}

/* the pager's dots and chevrons */
typedef struct {
    lv_obj_t *pages, *dots[MAX_CELLS / UI_L2_PER_PAGE + 1];
    int n;
} pager_t;

static void dots_paint(pager_t *pg)
{
    int32_t w = lv_obj_get_width(pg->pages);
    int k = w > 0 ? (int)((lv_obj_get_scroll_x(pg->pages) + w / 2) / w) : 0;
    for (int i = 0; i < pg->n; i++) {
        bool on = i == k;
        lv_obj_set_width(pg->dots[i], on ? 24 : 8);
        lv_obj_set_style_bg_color(pg->dots[i], UI_COL(on ? UI_C_ACC : C_DOT_OFF), 0);
    }
}

static void pages_scrolled(lv_event_t *e)
{
    dots_paint(lv_event_get_user_data(e));
}

static void pager_deleted(lv_event_t *e)
{
    lv_free(lv_event_get_user_data(e));
}

static void chev_clicked(lv_event_t *e)
{
    lv_obj_t *t = lv_event_get_current_target(e);
    pager_t *pg = lv_event_get_user_data(e);
    int dir = (int)(intptr_t)lv_obj_get_user_data(t);
    int32_t w = lv_obj_get_width(pg->pages);
    int k = (int)((lv_obj_get_scroll_x(pg->pages) + w / 2) / w) + dir;
    k = LV_CLAMP(0, k, pg->n - 1);
    lv_obj_scroll_to_x(pg->pages, k * w, LV_ANIM_ON);
}

/* a row container of up to two cells, w wide, h high */
static lv_obj_t *grid_row(lv_obj_t *parent, lv_obj_t **cells, int n, int32_t w, int32_t h)
{
    lv_obj_t *r = ui_box(parent);
    lv_obj_set_size(r, w, h);
    ui_overflow(r, 20);
    for (int i = 0; i < n; i++) {
        lv_obj_set_parent(cells[i], r);
        lv_obj_set_size(cells[i], w / 2, h);
        lv_obj_set_pos(cells[i], i * (w / 2), 0);
    }
    return r;
}

int ui_l2_build(int sec, lv_obj_t *box, lv_obj_t **els, uint8_t *kinds, uint16_t *delays, int n_els)
{
    ui_l2_t l;
    memset(&l, 0, sizeof(l));
    memset(&s_ent, 0, sizeof(s_ent));
    l.box = box;
    lv_obj_clean(box);
    lv_obj_set_style_bg_color(box, UI_COL(UI_C_BACKGROUND), 0);
    lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
    /* the parts, in the order of the page */
    lv_obj_t *sum = ui_box(box);
    l.sumrow = sum;
    lv_obj_set_size(sum, UI_W, UI_L2_SUM_H);
    for (int i = 0; i < 3; i++) {
        l.sum[i] = third(sum, i, UI_L2_SUM_H);
        lv_obj_set_flex_flow(l.sum[i], LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(l.sum[i], LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    }
    lv_obj_t *sep = ui_hline(box, UI_W);
    lv_obj_set_pos(sep, 0, UI_L2_SUM_H - 1);
    lv_obj_t *grid = ui_box(box);
    l.grid = grid;
    lv_obj_set_pos(grid, 0, UI_L2_SUM_H);
    lv_obj_set_size(grid, UI_W, GRID_H);
    lv_obj_t *acts = ui_box(box);
    l.acts = acts;
    lv_obj_set_pos(acts, 0, UI_L2_SUM_H + GRID_H);
    lv_obj_set_size(acts, UI_W, UI_L2_ACT_H);
    for (int i = 0; i < 3; i++) l.act[i] = third(acts, i, UI_L2_ACT_H);
    lv_obj_t *sep2 = ui_hline(box, UI_W);
    lv_obj_set_pos(sep2, 0, UI_L2_SUM_H + GRID_H);
    l.stash = ui_box(box);
    lv_obj_set_hidden(l.stash, true);

    if (sec >= 0 && sec < UI_SEC_COUNT && s_build[sec]) s_build[sec](&l);

    if (l.body) lv_obj_set_hidden(sep2, true);
    int ne = 0;
    if (ne < n_els) {
        els[ne] = sum;
        kinds[ne] = UI_RISE_DROP10;
        delays[ne++] = 200;
    }
    if (l.body) {
        if (ne < n_els) {
            els[ne] = l.body;
            kinds[ne] = UI_RISE_UP14;
            delays[ne++] = 260;
        }
    } else if (l.n == 0 && l.empty) {
        lv_obj_set_parent(l.empty, grid);
        lv_obj_center(l.empty);
    } else if (l.n <= UI_L2_PER_PAGE) {
        int32_t rh = GRID_H / UI_L2_ROWS;
        for (int r = 0; r * 2 < l.n; r++) {
            lv_obj_t *row = grid_row(grid, &l.cells[r * 2], LV_MIN(2, l.n - r * 2), UI_W, rh);
            lv_obj_set_pos(row, 0, r * rh);
            if (r > 0) ui_soft_line(row, 24, 0, UI_W - 48);
            if (ne < n_els - 1) {
                els[ne] = row;
                kinds[ne] = UI_RISE_UP14;
                delays[ne++] = (uint16_t)(260 + 60 * r);
            }
        }
    } else {
        /* pages of eight with the chevrons beside them and dots below */
        pager_t *pg = lv_malloc_zeroed(sizeof(*pg));
        int pages = (l.n + UI_L2_PER_PAGE - 1) / UI_L2_PER_PAGE;
        int32_t pw = UI_W - 2 * PAGER_W, ph = GRID_H - DOTS_H, rh = ph / UI_L2_ROWS;
        lv_obj_t *pgs = ui_box(grid);
        lv_obj_set_pos(pgs, PAGER_W, 0);
        lv_obj_set_size(pgs, pw, ph);
        lv_obj_set_scroll_dir(pgs, LV_DIR_HOR);
        lv_obj_set_scroll_snap_x(pgs, LV_SCROLL_SNAP_START);
        lv_obj_set_scrollbar_mode(pgs, LV_SCROLLBAR_MODE_OFF);
        lv_obj_set_scrollable(pgs, true);
        lv_obj_set_clickable(pgs, true);
        lv_obj_set_flex_flow(pgs, LV_FLEX_FLOW_ROW);
        for (int p = 0; p < pages; p++) {
            lv_obj_t *page = ui_box(pgs);
            lv_obj_set_size(page, pw, ph);
            lv_obj_set_scroll_snap_x(page, LV_SCROLL_SNAP_START);
            for (int r = 0; r < UI_L2_ROWS; r++) {
                int first = p * UI_L2_PER_PAGE + r * 2;
                if (first >= l.n) break;
                lv_obj_t *row = grid_row(page, &l.cells[first], LV_MIN(2, l.n - first), pw, rh);
                lv_obj_set_pos(row, 0, r * rh);
                if (r > 0) ui_soft_line(row, 12, 0, pw - 24);
                if (p == 0 && ne < n_els - 1) {
                    els[ne] = row;
                    kinds[ne] = UI_RISE_UP14;
                    delays[ne++] = (uint16_t)(260 + 60 * r);
                }
            }
        }
        if (pg) {
            pg->pages = pgs;
            pg->n = LV_MIN(pages, (int)(sizeof(pg->dots) / sizeof(pg->dots[0])));
            lv_obj_t *dots = ui_box(grid);
            lv_obj_set_size(dots, UI_W, DOTS_H);
            lv_obj_set_pos(dots, 0, ph);
            lv_obj_set_flex_flow(dots, LV_FLEX_FLOW_ROW);
            lv_obj_set_flex_align(dots, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
            lv_obj_set_style_pad_column(dots, 6, 0);
            for (int i = 0; i < pg->n; i++) {
                pg->dots[i] = ui_box(dots);
                lv_obj_set_size(pg->dots[i], 8, 8);
                lv_obj_set_style_radius(pg->dots[i], 4, 0);
                lv_obj_set_style_bg_opa(pg->dots[i], LV_OPA_COVER, 0);
            }
            static const lv_image_dsc_t *const chev[2] = { &ui_img_go_chev_l, &ui_img_go_chev_r };
            for (int s = 0; s < 2; s++) {
                lv_obj_t *t = ui_box(grid);
                lv_obj_set_size(t, PAGER_W, ph);
                lv_obj_set_pos(t, s ? UI_W - PAGER_W : 0, 0);
                lv_obj_set_clickable(t, true);
                lv_obj_set_user_data(t, (void *)(intptr_t)(s ? 1 : -1));
                lv_obj_add_event_cb(t, chev_clicked, LV_EVENT_CLICKED, pg);
                lv_obj_t *ci = lv_image_create(t);
                lv_image_set_src(ci, chev[s]);
                lv_obj_center(ci);
            }
            lv_obj_add_event_cb(pgs, pages_scrolled, LV_EVENT_SCROLL, pg);
            lv_obj_add_event_cb(pgs, pager_deleted, LV_EVENT_DELETE, pg);
            dots_paint(pg);
        }
    }
    if (ne < n_els && !l.body) {
        els[ne] = acts;
        kinds[ne] = UI_RISE_UP10;
        delays[ne++] = (uint16_t)(320 + 60 * UI_L2_ROWS);
    }
    lv_obj_delete(l.stash);
    ESP_LOGI(TAG, "level-2 page %d: %d cell(s)", sec, l.n);  // log-ok: counts
    return ne;
}

/* ---- the entrance's live part ---- */

static void count_exec(void *var, int32_t v)
{
    char t[16];
    snprintf(t, sizeof(t), "%ld", (long)v);
    lv_label_set_text(var, t);
}

static void flash_exec(void *var, int32_t v)
{
    /* up to .45 white over the ring and back */
    int32_t o = v < 512 ? v : 1024 - v;
    lv_obj_set_style_image_recolor_opa(var, (lv_opa_t)(115 * o / 512), 0);
}

void ui_l2_entrance(lv_obj_t *box)
{
    (void)box;
    for (int i = 0; i < 3; i++) {
        if (!s_ent.num[i] || !lv_obj_is_valid(s_ent.num[i]) || s_ent.target[i] <= 0) continue;
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, s_ent.num[i]);
        lv_anim_set_values(&a, 0, s_ent.target[i]);
        lv_anim_set_duration(&a, ui_ms(700));
        lv_anim_set_exec_cb(&a, count_exec);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
        lv_anim_start(&a);
    }
    for (int i = 0; i < s_ent.n_flash; i++) {
        lv_obj_t *img = s_ent.flash[i];
        if (!img || !lv_obj_is_valid(img)) continue;
        lv_obj_set_style_image_recolor(img, lv_color_white(), 0);
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, img);
        lv_anim_set_values(&a, 0, 1024);
        lv_anim_set_duration(&a, ui_ms(480));
        lv_anim_set_exec_cb(&a, flash_exec);
        lv_anim_start(&a);
    }
}
