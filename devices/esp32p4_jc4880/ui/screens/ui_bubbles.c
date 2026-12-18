/**
 * SimpleGo - ui_bubbles.c
 * Phone 24: the conversation's bubbles (see ui_bubbles.h).
 *
 * A group is a list child: [reactions shield] [reply shield] block, and the
 * avatar. The block is the one object the picture cache holds (its cells,
 * lines and bar are its children; both its square corner pieces too). The
 * shields and the avatar lie beside it, so the block's pictures need
 * nothing outside the block.
 *
 * Widths are set by hand: the block takes the widest of its cells, the bar
 * and the shields (180 to 380 u), and every part of it that width. The
 * caller measures a cell's content, the text with lv_text_get_size.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_bubbles.h"
#include "ui_screens.h"
#include "ui_msg_menu.h"
#include "ui_home.h"
#include "ui_spring.h"
#include "widgets/ui_bcache.h"
#include "widgets/ui_emoji.h"

#include <stdio.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "ui_main.h"

static const char *TAG = "UI_BUB";

/* test builds: the frames an animation of this file drew (what the screen
 * shows is the measure: report every value below 55) */
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
static struct {
    uint32_t f0;
    int64_t t0;
} s_pr[3];

static void probe_start(int k)
{
    ui_fps_gap_reset();
    s_pr[k].f0 = ui_fps_frames();
    s_pr[k].t0 = esp_timer_get_time();
}

static void probe_end(int k, const char *what)
{
    int64_t ms = (esp_timer_get_time() - s_pr[k].t0) / 1000;
    uint32_t f = ui_fps_frames() - s_pr[k].f0, gap = 0, late = 0;
    ui_fps_gap_get(&gap, &late);
    ESP_LOGI(TAG, "%s: %lu frames in %lld ms (%lld fps), longest gap %lu us, %lu later than 25 ms", what,
             (unsigned long)f, (long long)ms, ms ? (long long)f * 1000 / ms : 0, (unsigned long)gap,
             (unsigned long)late);
}
#else
#define probe_start(k)      ((void)0)
#define probe_end(k, w)     ((void)0)
#endif

#define BLK_MIN         180
#define BLK_MAX         380
#define SIDE            10              /* the avatar's outer edge from the screen's side */
#define AV_SPACE        22              /* the avatar reaches this far out of the block */
#define AV_D            56
#define AV_RING         3
#define GRP_PAD_B       36
#define BAR_H           26
#define LINE_H          2
#define QUICK_H         36
#define R_BLK           14
#define R_SHIELD        10
#define RX_H            28
#define REPLY_PCT       87
#define SWIPE_AT        64              /* past this the composer opens */
#define SWIPE_EDGE      24              /* a swipe from this near the edge is not ours */
#define SPRING_MS       180
#define QUICK_MS        180

#define FLAG_CELL       LV_OBJ_FLAG_USER_1
#define FLAG_QUICK      LV_OBJ_FLAG_USER_2
#define FLAG_BLOCK      LV_OBJ_FLAG_USER_3
#define FLAG_LINE       LV_OBJ_FLAG_USER_4

struct ui_bub {
    bool out;
    lv_obj_t *grp, *blk, *bar_sep, *bar, *name_l, *dot, *time_l, *tick, *rx, *reply, *av, *tail, *top, *arrow;
    char name[40], initial[40];
    uint8_t rx_n[9];                    /* per reaction of the set, the 9th: one outside it */
    char qid[HISTORY_MSG_ID_MAX];
    int n_cells;
    int64_t ts;
    ui_bub_st_t st;
};

/* ---- colours: the gold ones follow the accent ---- */

static uint32_t mixc(uint32_t a, uint32_t b, int pct_a)
{
    lv_color_t m = lv_color_mix(lv_color_hex(a), lv_color_hex(b), (uint8_t)(255 * pct_a / 100));
    return ((uint32_t)m.red << 16) | ((uint32_t)m.green << 8) | m.blue;
}

/* gold family of the template: gold exactly, another accent derived */
static uint32_t tone(uint32_t g)
{
    if (ui_accent() == UI_ACCENT_GOLD) return g;
    switch (g) {
    case 0xD4AF37: return UI_C_ACC;
    case 0xEACB6B: return UI_C_ACC_TOP;
    case 0xFFF3C4: return UI_C_ACC_LIGHT;
    case 0x2A2416: return UI_C_ACC_SURFACE;
    case 0x6B5418: return mixc(UI_C_ACC, 0x0A0A0B, 47);
    case 0x4A3D16: return mixc(UI_C_ACC, 0x0A0A0B, 32);
    case 0x1F1A10: return mixc(UI_C_ACC_SURFACE, 0x0A0A0B, 72);
    case 0xB4A57A: return mixc(UI_C_ACC_LIGHT, 0x0A0A0B, 68);
    case 0x14120C: return mixc(UI_C_ACC_SURFACE, 0x0A0A0B, 55);
    default:       return g;
    }
}

#define C_GROUND(out)   ((out) ? tone(0x2A2416) : 0x1C1C1F)
#define C_LINE(out)     ((out) ? 0x0A0A0B : tone(0xD4AF37))
#define C_NAME(out)     ((out) ? tone(0xEACB6B) : tone(0xD4AF37))
#define C_DOT(out)      ((out) ? tone(0x6B5418) : 0x6E6E76)
#define C_TIME(out)     ((out) ? tone(0xB4A57A) : 0x9C9CA3)
#define C_DIV(out)      ((out) ? tone(0x4A3D16) : 0x2E2E33)
#define C_SHIELD(out)   ((out) ? tone(0x1F1A10) : 0x232326)
#define C_QICON(out)    ((out) ? tone(0xEACB6B) : 0xC9C9CE)
#define C_DELETE        0xE8857B

/* ---- small helpers ---- */

static lv_obj_t *rect(lv_obj_t *parent, int32_t w, int32_t h, uint32_t col, int32_t radius)
{
    lv_obj_t *o = ui_box(parent);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_bg_color(o, UI_COL(col), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    if (radius) lv_obj_set_style_radius(o, radius, 0);
    return o;
}

static int32_t text_w(const char *t, const lv_font_t *f)
{
    lv_point_t sz;
    lv_text_get_size(&sz, t, f, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    return sz.x;
}

static ui_bub_t *of_block(lv_obj_t *blk)
{
    return blk ? lv_obj_get_user_data(blk) : NULL;
}

static ui_bub_t *of_row(lv_obj_t *row)
{
    if (!row) return NULL;
    for (uint32_t i = 0; i < lv_obj_get_child_count(row); i++) {
        lv_obj_t *o = lv_obj_get_child(row, (int32_t)i);
        if (lv_obj_has_flag(o, FLAG_BLOCK)) return of_block(o);
    }
    return NULL;
}

lv_obj_t *ui_bub_block(lv_obj_t *cell)
{
    lv_obj_t *b = cell ? lv_obj_get_parent(cell) : NULL;
    return b && lv_obj_has_flag(b, FLAG_BLOCK) ? b : NULL;
}

lv_obj_t *ui_bub_group(lv_obj_t *cell)
{
    lv_obj_t *b = ui_bub_block(cell);
    return b ? lv_obj_get_parent(b) : NULL;
}

lv_obj_t *ui_bub_row(const ui_bub_t *g)
{
    return g ? g->grp : NULL;
}

bool ui_bub_is_row(lv_obj_t *obj)
{
    return of_row(obj) != NULL;
}

int64_t ui_bub_row_ts(lv_obj_t *row, bool *out)
{
    ui_bub_t *g = of_row(row);
    if (!g) return 0;
    if (out) *out = g->out;
    return g->ts;
}

int ui_bub_cells(lv_obj_t *row, lv_obj_t **cells, int max)
{
    ui_bub_t *g = of_row(row);
    int n = 0;
    if (!g) return 0;
    for (uint32_t i = 0; i < lv_obj_get_child_count(g->blk) && n < max; i++) {
        lv_obj_t *o = lv_obj_get_child(g->blk, (int32_t)i);
        if (lv_obj_has_flag(o, FLAG_CELL)) cells[n++] = o;
    }
    return n;
}

void ui_bub_cell_area(lv_obj_t *cell, lv_area_t *a)
{
    lv_obj_get_coords(cell, a);
}

/* ---- the avatars: drawn once, kept as small pictures ---- */

static lv_draw_buf_t *s_av[2];          /* contact, own */
static char s_av_ini[2][8];
static int s_av_acc[2] = { -1, -1 };

static void av_free(void)
{
    for (int i = 0; i < 2; i++) {
        if (s_av[i]) lv_draw_buf_destroy(s_av[i]);
        s_av[i] = NULL;
        s_av_acc[i] = -1;
    }
}

static const lv_draw_buf_t *av_get(bool own, const char *name)
{
    char ini[8];
    ui_initial_of(name, ini, sizeof(ini));
    int k = own ? 1 : 0;
    if (s_av[k] && s_av_acc[k] == ui_accent() && !strcmp(s_av_ini[k], ini)) return s_av[k];
    if (s_av[k]) lv_draw_buf_destroy(s_av[k]);
    s_av[k] = NULL;
    /* the picture is made from a few objects that are gone again at once */
    lv_obj_t *t = ui_box(lv_layer_top());
    lv_obj_set_size(t, AV_D, AV_D);
    lv_obj_set_pos(t, 0, 0);
    lv_obj_set_style_radius(t, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(t, UI_COL(0x0A0A0B), 0);
    lv_obj_set_style_bg_opa(t, LV_OPA_COVER, 0);
    lv_obj_t *d = ui_box(t);
    lv_obj_set_size(d, AV_D - 2 * AV_RING, AV_D - 2 * AV_RING);
    lv_obj_center(d);
    lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(d, LV_OPA_COVER, 0);
    if (own) {
        /* the GO ground: #2A2416 at the top to #0F0F11 */
        static lv_grad_dsc_t g;
        lv_color_t col[2] = { UI_COL(tone(0x2A2416)), UI_COL(0x0F0F11) };
        lv_opa_t opa[2] = { LV_OPA_COVER, LV_OPA_COVER };
        uint8_t frac[2] = { 0, 178 };
        lv_grad_init_stops(&g, col, opa, frac, 2);
        lv_grad_vertical_init(&g);
        lv_obj_set_style_bg_color(d, UI_COL(tone(0x2A2416)), 0);
        lv_obj_set_style_bg_grad(d, &g, 0);
    } else {
        lv_obj_set_style_bg_color(d, UI_COL(UI_C_ACC_SURFACE), 0);
    }
    lv_obj_t *l = ui_label(d, &ui_font_sg_600_22, own ? tone(0xFFF3C4) : UI_C_ACC, 0, ini);
    lv_obj_center(l);
    lv_obj_update_layout(t);
    s_av[k] = lv_snapshot_take(t, LV_COLOR_FORMAT_ARGB8888);
    lv_obj_delete(t);
    if (s_av[k]) {
        s_av_acc[k] = ui_accent();
        snprintf(s_av_ini[k], sizeof(s_av_ini[k]), "%s", ini);
    }
    return s_av[k];
}

/* ---- the group ---- */

static void blk_gone(lv_event_t *e)
{
    lv_free(lv_event_get_user_data(e));
}

static lv_obj_t *line_new(ui_bub_t *g)
{
    lv_obj_t *l = rect(g->blk, BLK_MIN, LINE_H, C_LINE(g->out), 0);
    lv_obj_add_flag(l, FLAG_LINE);
    return l;
}

ui_bub_t *ui_bub_begin(lv_obj_t *list, bool out, const char *name, const char *initial)
{
    ui_bub_t *g = lv_malloc_zeroed(sizeof(*g));
    if (!g) return NULL;
    g->out = out;
    snprintf(g->name, sizeof(g->name), "%s", name ? name : "");
    snprintf(g->initial, sizeof(g->initial), "%s", initial ? initial : "");
    lv_obj_t *grp = ui_box(list);
    g->grp = grp;
    /* the swipe's arrow lies outside the group, where the group left */
    ui_overflow(grp, 110);
    lv_obj_set_size(grp, BLK_MIN + AV_SPACE, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(grp, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(grp, LV_FLEX_ALIGN_START, out ? LV_FLEX_ALIGN_END : LV_FLEX_ALIGN_START,
                          out ? LV_FLEX_ALIGN_END : LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_bottom(grp, GRP_PAD_B, 0);
    if (out) lv_obj_set_style_pad_right(grp, AV_SPACE, 0);
    else lv_obj_set_style_pad_left(grp, AV_SPACE, 0);
    lv_obj_t *blk = ui_box(grp);
    g->blk = blk;
    lv_obj_add_flag(blk, FLAG_BLOCK);
    lv_obj_set_size(blk, BLK_MIN, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(blk, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_radius(blk, R_BLK, 0);
    lv_obj_set_style_bg_color(blk, UI_COL(C_GROUND(out)), 0);
    lv_obj_set_style_bg_opa(blk, LV_OPA_COVER, 0);
    lv_obj_set_user_data(blk, g);
    lv_obj_add_event_cb(blk, blk_gone, LV_EVENT_DELETE, g);
    return g;
}

ui_bub_t *ui_bub_resume(lv_obj_t *grp)
{
    ui_bub_t *g = of_row(grp);
    if (!g) return NULL;
    g->n_cells = 0;
    for (uint32_t i = 0; i < lv_obj_get_child_count(g->blk); i++)
        if (lv_obj_has_flag(lv_obj_get_child(g->blk, (int32_t)i), FLAG_CELL)) g->n_cells++;
    return g;
}

/* ---- a cell: tap, press and swipe ---- */

static void cell_clicked(lv_event_t *e);
static void q_prep(lv_obj_t *cell);
static void q_prep_expire(void *cell);
static void cell_pressed(lv_event_t *e);
static void cell_pressing(lv_event_t *e);
static void cell_released(lv_event_t *e);

lv_obj_t *ui_bub_cell(ui_bub_t *g)
{
    if (!g) return NULL;
    lv_obj_t *prev_sep = g->bar_sep;
    lv_obj_t *line = NULL;
    if (g->n_cells) {
        line = line_new(g);
        if (prev_sep) lv_obj_move_to_index(line, lv_obj_get_index(prev_sep));
    }
    lv_obj_t *c = ui_box(g->blk);
    lv_obj_add_flag(c, FLAG_CELL);
    lv_obj_set_size(c, BLK_MIN, LV_SIZE_CONTENT);
    lv_obj_set_style_pad_hor(c, UI_BUB_PAD_X, 0);
    lv_obj_set_style_pad_ver(c, UI_BUB_PAD_Y, 0);
    lv_obj_set_flex_flow(c, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_clickable(c, true);
    lv_obj_add_event_cb(c, cell_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(c, cell_pressed, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(c, cell_pressing, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(c, cell_released, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(c, cell_released, LV_EVENT_PRESS_LOST, NULL);
    if (prev_sep) lv_obj_move_to_index(c, lv_obj_get_index(prev_sep));
    lv_obj_set_user_data(c, (void *)(intptr_t)BLK_MIN);
    g->n_cells++;
    return c;
}

void ui_bub_cell_width(lv_obj_t *cell, int32_t w)
{
    lv_obj_set_user_data(cell, (void *)(intptr_t)w);
}

/* ---- the shields ---- */

/* a shield: radius 10 on top, square under (two 10 u pieces); top_sq: the
 * top corner on the avatar side square too */
static lv_obj_t *shield_new(ui_bub_t *g, uint32_t col, int32_t h, lv_obj_t **inner)
{
    /* the shield has no padding of its own: the pieces lie in its corners,
     * the content in a row inside it */
    lv_obj_t *s = rect(g->grp, BLK_MIN, h, col, R_SHIELD);
    for (int i = 0; i < 2; i++) {
        lv_obj_t *p = rect(s, R_SHIELD, R_SHIELD, col, 0);
        lv_obj_set_ignore_layout(p, true);
        lv_obj_align(p, i ? LV_ALIGN_BOTTOM_RIGHT : LV_ALIGN_BOTTOM_LEFT, 0, 0);
    }
    lv_obj_t *in = ui_box(s);
    lv_obj_set_size(in, LV_PCT(100), LV_PCT(100));
    lv_obj_set_flex_flow(in, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(in, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    *inner = in;
    return s;
}

/* the shield's top corner on the avatar side square (another shield lies
 * on it, or the block under a shield) */
static void shield_top_square(ui_bub_t *g, lv_obj_t *s)
{
    lv_obj_t *p = rect(s, R_SHIELD, R_SHIELD, (s == g->reply) ? C_SHIELD(g->out) : C_GROUND(g->out), 0);
    lv_obj_set_ignore_layout(p, true);
    lv_obj_align(p, g->out ? LV_ALIGN_TOP_RIGHT : LV_ALIGN_TOP_LEFT, 0, 0);
}

static void quote_tapped(lv_event_t *e);
static void (*s_quote_cb)(lv_obj_t *row, const char *id);

void ui_bub_on_quote(void (*cb)(lv_obj_t *row, const char *id))
{
    s_quote_cb = cb;
}

void ui_bub_reply(ui_bub_t *g, const char *who, const char *text, const char *quote_id)
{
    if (!g || g->reply) return;
    snprintf(g->qid, sizeof(g->qid), "%s", quote_id ? quote_id : "");
    lv_obj_t *s, *in;
    s = shield_new(g, C_SHIELD(g->out), 30, &in);
    g->reply = s;
    lv_obj_set_style_pad_hor(in, 12, 0);
    lv_obj_set_style_pad_column(in, 8, 0);
    rect(in, 2, 16, tone(0xD4AF37), 1);
    lv_obj_t *wl = ui_label(in, &ui_font_inter_600_12, tone(0xD4AF37), 0, who ? who : "");
    lv_obj_set_style_max_width(wl, 110, 0);
    lv_label_set_long_mode(wl, LV_LABEL_LONG_MODE_DOTS);
    /* the quoted words on one line */
    char one[HISTORY_QUOTE_MAX];
    snprintf(one, sizeof(one), "%s", text ? text : "");
    for (char *p = one; *p; p++)
        if (*p == '\n' || *p == '\r') *p = ' ';
    char *disp = ui_emoji_display_dup(one);
    lv_obj_t *tl = ui_label(in, ui_emoji_font(&ui_font_inter_400_13), 0x9C9CA3, 0, disp ? disp : one);
    if (disp) lv_free(disp);
    lv_obj_set_flex_grow(tl, 1);
    lv_label_set_long_mode(tl, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_height(tl, lv_font_get_line_height(&ui_font_inter_400_13));
    /* the arrow that leads to the quoted message */
    lv_obj_t *ar = lv_image_create(in);
    lv_image_set_src(ar, &ui_img_q_open_12);
    lv_obj_set_style_image_recolor(ar, UI_COL(tone(0xD4AF37)), 0);
    lv_obj_set_style_image_recolor_opa(ar, LV_OPA_COVER, 0);
    lv_obj_set_style_margin_all(ar, -6, 0);
    lv_obj_add_flag(ar, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(ar, 14);
    lv_obj_add_event_cb(ar, quote_tapped, LV_EVENT_CLICKED, g);
    ui_a11y_name(ar, ui_str(S_QUOTE_OPEN));
    lv_obj_move_to_index(s, 0);
}

static void quote_tapped(lv_event_t *e)
{
    ui_bub_t *g = lv_event_get_user_data(e);
    if (g && s_quote_cb) s_quote_cb(g->grp, g->qid);
}

/* index of reaction e of SimpleX's set, 8: not in it */
static int react_of(const char *e, size_t n)
{
    for (int i = 0; i < 8; i++) {
        const char *u = ui_conv_react_utf8((size_t)i);
        if (u && strlen(u) == n && !memcmp(u, e, n)) return i;
    }
    return 8;
}

void ui_bub_react(ui_bub_t *g, const char *peer, const char *own)
{
    if (!g) return;
    for (int pass = 0; pass < 2; pass++) {
        const char *s = pass ? own : peer;
        while (s && *s) {
            while (*s == ' ') s++;
            const char *e = s;
            while (*e && *e != ' ') e++;
            if (e > s) {
                int i = react_of(s, (size_t)(e - s));
                if (g->rx_n[i] < 250) g->rx_n[i]++;
            }
            s = e;
        }
    }
}

static void rx_build(ui_bub_t *g)
{
    int n = 0;
    for (int i = 0; i < 9; i++) n += g->rx_n[i] != 0;
    if (!n) return;
    lv_obj_t *s, *in;
    s = shield_new(g, C_GROUND(g->out), RX_H, &in);
    g->rx = s;
    lv_obj_set_size(s, LV_SIZE_CONTENT, RX_H);
    lv_obj_set_size(in, LV_SIZE_CONTENT, LV_PCT(100));
    lv_obj_set_style_pad_hor(in, 4, 0);
    lv_obj_move_to_index(s, 0);
    int k = 0;
    for (int i = 0; i < 9; i++) {
        if (!g->rx_n[i]) continue;
        if (k++) {
            lv_obj_t *d = rect(in, 1, 12, C_DIV(g->out), 0);
            lv_obj_set_style_margin_hor(d, 3, 0);
        }
        lv_obj_t *it = ui_box(in);
        lv_obj_set_size(it, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(it, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(it, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(it, 3, 0);
        lv_obj_set_style_pad_hor(it, 4, 0);
        lv_obj_t *im = lv_image_create(it);
        lv_image_set_src(im, ui_conv_react_img((size_t)(i < 8 ? i : 0), UI_EMOJI_PX_TEXT));
        char cnt[8];
        snprintf(cnt, sizeof(cnt), "%u", g->rx_n[i]);
        ui_label(it, &ui_font_sg_600_10, tone(0xEACB6B), 0, cnt);
    }
    /* a reply under it: its avatar-side top corner is square */
    if (g->reply) shield_top_square(g, g->reply);
}

/* ---- the bar ---- */

static void bar_paint(ui_bub_t *g)
{
    char tm[16] = "";
    if (g->ts > 0) ui_time_clock(g->ts, tm, sizeof(tm));
    if (g->out) {
        lv_label_set_text(g->time_l, tm);
        bool failed = g->st == UI_BUB_ST_FAILED;
        if (failed) {
            char t2[48];
            snprintf(t2, sizeof(t2), "%s · %s", tm, ui_str(S_ST_FAILED));
            lv_label_set_text(g->time_l, t2);
            lv_obj_set_style_text_color(g->time_l, UI_COL(C_DELETE), 0);
        } else {
            lv_obj_set_style_text_color(g->time_l, UI_COL(C_TIME(true)), 0);
        }
        lv_obj_set_hidden(g->tick, failed || g->st == UI_BUB_ST_NONE);
        bool two = g->st == UI_BUB_ST_DELIVERED;
        lv_image_set_src(g->tick, two ? &ui_img_tick2_14 : &ui_img_tick1_14);
        lv_obj_set_style_image_recolor(g->tick, UI_COL(g->st == UI_BUB_ST_PENDING ? tone(0x6B5418) : tone(0xEACB6B)), 0);
    } else {
        lv_label_set_text(g->time_l, tm);
    }
}

static void bar_build(ui_bub_t *g)
{
    lv_obj_t *sep = line_new(g);
    g->bar_sep = sep;
    lv_obj_t *bar = ui_box(g->blk);
    g->bar = bar;
    lv_obj_set_size(bar, BLK_MIN, BAR_H);
    lv_obj_set_flex_flow(bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(bar, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_left(bar, g->out ? 12 : 40, 0);
    lv_obj_set_style_pad_right(bar, g->out ? 40 : 12, 0);
    const char *nm = g->name;
    if (g->out) {
        /* mirrored: ticks and time at the left, the name next to the avatar */
        g->tick = lv_image_create(bar);
        lv_image_set_src(g->tick, &ui_img_tick1_14);
        lv_obj_set_style_image_recolor_opa(g->tick, LV_OPA_COVER, 0);
        lv_obj_set_style_margin_all(g->tick, -6, 0);
        g->time_l = ui_label(bar, &ui_font_sg_500_11, C_TIME(true), 0, "");
        lv_obj_set_style_margin_left(g->time_l, 5, 0);
        lv_obj_t *fill = ui_box(bar);
        lv_obj_set_size(fill, 1, 1);
        lv_obj_set_flex_grow(fill, 1);
        g->dot = rect(bar, 3, 3, C_DOT(true), LV_RADIUS_CIRCLE);
        lv_obj_set_style_margin_hor(g->dot, 6, 0);
        g->name_l = ui_label(bar, &ui_font_inter_600_12, C_NAME(true), 0, nm);
    } else {
        g->name_l = ui_label(bar, &ui_font_inter_600_12, C_NAME(false), 0, nm);
        lv_obj_set_style_max_width(g->name_l, 200, 0);
        lv_label_set_long_mode(g->name_l, LV_LABEL_LONG_MODE_DOTS);
        g->dot = rect(bar, 3, 3, C_DOT(false), LV_RADIUS_CIRCLE);
        lv_obj_set_style_margin_hor(g->dot, 6, 0);
        lv_obj_t *fill = ui_box(bar);
        lv_obj_set_size(fill, 1, 1);
        lv_obj_set_flex_grow(fill, 1);
        g->time_l = ui_label(bar, &ui_font_sg_500_11, C_TIME(false), 0, "");
    }
}

static int32_t bar_min(const ui_bub_t *g)
{
    int32_t w = 12 + 40 + text_w(g->name, &ui_font_inter_600_12) + 3 + 12 + 8;
    char tm[16] = "";
    if (g->ts > 0) ui_time_clock(g->ts, tm, sizeof(tm));
    w += text_w(tm, &ui_font_sg_500_11);
    if (g->out) {
        w += 14 + 5;
        if (g->st == UI_BUB_ST_FAILED) w += text_w(ui_str(S_ST_FAILED), &ui_font_sg_500_11) + 12;
    }
    return w;
}

/* ---- widths ---- */

static void relayout(ui_bub_t *g)
{
    int32_t bw = BLK_MIN;
    for (uint32_t i = 0; i < lv_obj_get_child_count(g->blk); i++) {
        lv_obj_t *o = lv_obj_get_child(g->blk, (int32_t)i);
        if (lv_obj_has_flag(o, FLAG_CELL)) bw = LV_MAX(bw, (int32_t)(intptr_t)lv_obj_get_user_data(o));
    }
    bw = LV_MAX(bw, bar_min(g));
    bw = LV_MIN(bw, BLK_MAX);
    for (uint32_t i = 0; i < lv_obj_get_child_count(g->blk); i++) {
        lv_obj_t *o = lv_obj_get_child(g->blk, (int32_t)i);
        if (lv_obj_has_flag(o, FLAG_CELL) || lv_obj_has_flag(o, FLAG_LINE) || o == g->bar || lv_obj_has_flag(o, FLAG_QUICK))
            lv_obj_set_width(o, bw);
    }
    lv_obj_set_width(g->blk, bw);
    if (g->reply) lv_obj_set_width(g->reply, bw * REPLY_PCT / 100);
    lv_obj_set_width(g->grp, bw + AV_SPACE);
    lv_obj_set_style_margin_left(g->grp, g->out ? UI_W - SIDE - (bw + AV_SPACE) : SIDE, 0);
}

/* ---- the corner pieces ---- */

static void corners_build(ui_bub_t *g)
{
    if (!g->tail) {
        g->tail = rect(g->blk, R_BLK, R_BLK, C_GROUND(g->out), 0);
        lv_obj_set_ignore_layout(g->tail, true);
        lv_obj_align(g->tail, g->out ? LV_ALIGN_BOTTOM_RIGHT : LV_ALIGN_BOTTOM_LEFT, 0, 0);
    }
    bool shield = g->rx || g->reply;
    if (shield && !g->top) {
        g->top = rect(g->blk, R_BLK, R_BLK, C_GROUND(g->out), 0);
        lv_obj_set_ignore_layout(g->top, true);
        lv_obj_align(g->top, g->out ? LV_ALIGN_TOP_RIGHT : LV_ALIGN_TOP_LEFT, 0, 0);
    }
}

/* ---- the avatar ---- */

static void av_build(ui_bub_t *g)
{
    if (g->av) return;
    const lv_draw_buf_t *b = av_get(g->out, g->initial);
    if (!b) return;
    lv_obj_t *im = lv_image_create(g->grp);
    g->av = im;
    lv_image_set_src(im, b);
    lv_obj_set_ignore_layout(im, true);
    /* 22 u outside the block, 18 u above the group's bottom edge */
    lv_obj_align(im, g->out ? LV_ALIGN_BOTTOM_RIGHT : LV_ALIGN_BOTTOM_LEFT, g->out ? AV_SPACE : -AV_SPACE,
                 GRP_PAD_B - 18);
}

lv_obj_t *ui_bub_end(ui_bub_t *g, int64_t ts, ui_bub_st_t st)
{
    if (!g) return NULL;
    g->ts = ts;
    g->st = st;
    if (!g->bar) {
        rx_build(g);
        bar_build(g);
        corners_build(g);
        /* the pieces come last among the block's children but must not take
         * the bar's place in its flow (they ignore the layout) */
        ui_bcache_attach2(g->blk, g->tail, g->top);
    } else {
        ui_bcache_dirty(g->blk);
    }
    bar_paint(g);
    relayout(g);
    av_build(g);
    lv_obj_t *kind = g->grp;
    (void)kind;
    return g->grp;
}

void ui_bub_set_status(lv_obj_t *row, ui_bub_st_t st)
{
    ui_bub_t *g = of_row(row);
    if (!g || !g->bar) return;
    g->st = st;
    bar_paint(g);
    relayout(g);
    ui_bcache_dirty(g->blk);
}

lv_obj_t *ui_bub_shield(lv_obj_t *row)
{
    ui_bub_t *g = of_row(row);
    return g ? g->rx : NULL;
}

static int32_t q_path(const lv_anim_t *a);
static bool q_is_cell(lv_obj_t *cell);

/* ---- a cell leaves, a cell glows ---- */

typedef struct {
    lv_obj_t *cell, *line;
} gone_t;

static void gone_exec(void *var, int32_t v)
{
    gone_t *x = var;
    if (!lv_obj_is_valid(x->cell)) return;
    int32_t h0 = (int32_t)(intptr_t)lv_obj_get_user_data(x->cell);
    (void)h0;
    lv_obj_set_style_opa(x->cell, (lv_opa_t)(255 * v / 1024), 0);
    lv_obj_set_style_max_height(x->cell, 1 + (lv_obj_get_style_max_height(x->cell, LV_PART_MAIN) - 1) * v / 1024, 0);
}

static void gone_done(lv_anim_t *a)
{
    gone_t *x = a->var;
    lv_obj_t *blk = lv_obj_is_valid(x->cell) ? lv_obj_get_parent(x->cell) : NULL;
    if (lv_obj_is_valid(x->cell)) lv_obj_delete(x->cell);
    if (x->line && lv_obj_is_valid(x->line)) lv_obj_delete(x->line);
    if (blk) {
        ui_bub_t *g = of_block(blk);
        if (g) {
            if (g->n_cells > 0) g->n_cells--;
            relayout(g);
        }
        ui_bcache_hold(blk, false);
        ui_bcache_dirty(blk);
    }
    lv_free(x);
}

bool ui_bub_cell_remove(lv_obj_t *cell)
{
    lv_obj_t *blk = ui_bub_block(cell);
    ui_bub_t *g = of_block(blk);
    if (!g) return false;
    lv_obj_t *all[40];
    int n = ui_bub_cells(g->grp, all, 40);
    if (n < 2) return false;
    if (q_is_cell(cell)) ui_bub_quick_close_now();
    /* the line next to it goes with it: the one before, or for the first cell the one after */
    lv_obj_t *line = NULL;
    int32_t at = lv_obj_get_index(cell);
    lv_obj_t *prev = at > 0 ? lv_obj_get_child(blk, at - 1) : NULL;
    lv_obj_t *next = lv_obj_get_child(blk, at + 1);
    if (prev && lv_obj_has_flag(prev, FLAG_LINE)) line = prev;
    else if (next && lv_obj_has_flag(next, FLAG_LINE)) line = next;
    gone_t *x = lv_malloc_zeroed(sizeof(*x));
    if (!x) return false;
    x->cell = cell;
    x->line = line;
    int32_t h = lv_obj_get_height(cell);
    lv_obj_set_style_max_height(cell, h, 0);
    lv_obj_set_height(cell, LV_SIZE_CONTENT);
    lv_obj_remove_flag(cell, LV_OBJ_FLAG_CLICKABLE);
    ui_bcache_hold(blk, true);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, x);
    lv_anim_set_values(&a, 1024, 0);
    lv_anim_set_duration(&a, ui_ms(SPRING_MS));
    lv_anim_set_exec_cb(&a, gone_exec);
    lv_anim_set_path_cb(&a, q_path);
    lv_anim_set_completed_cb(&a, gone_done);
    lv_anim_start(&a);
    return true;
}

static void glow_exec(void *var, int32_t v)
{
    lv_obj_t *o = var;
    lv_obj_set_style_bg_opa(o, (lv_opa_t)(80 * v / 1024), 0);
}

static void glow_done(lv_anim_t *a)
{
    lv_obj_t *o = a->var;
    if (!lv_obj_is_valid(o)) return;
    lv_obj_t *blk = lv_obj_get_parent(o);
    lv_obj_remove_local_style_prop(o, LV_STYLE_BG_OPA, 0);
    lv_obj_remove_local_style_prop(o, LV_STYLE_BG_COLOR, 0);
    if (blk && ui_bub_block(o)) ui_bcache_hold(blk, false);
}

void ui_bub_reveal(lv_obj_t *o)
{
    lv_obj_t *grp = ui_bub_group(o);
    /* the quoted message to the middle of the list (as far as the list's ends allow) */
    lv_obj_t *list = lv_obj_get_parent(grp ? grp : o);
    lv_area_t la, oa;
    lv_obj_get_coords(list, &la);
    lv_obj_get_coords(o, &oa);
    int32_t dy = (oa.y1 + oa.y2) / 2 - (la.y1 + la.y2) / 2;
    int32_t top = lv_obj_get_scroll_top(list), bot = lv_obj_get_scroll_bottom(list);
    if (dy > bot) dy = bot;                     /* content moves up by dy */
    if (dy < -top) dy = -top;
    if (dy) lv_obj_scroll_by(list, 0, -dy, LV_ANIM_ON);
    if (!grp) return;
    lv_obj_t *blk = lv_obj_get_parent(o);
    ui_bcache_hold(blk, true);
    lv_obj_set_style_bg_color(o, UI_COL(tone(0xEACB6B)), 0);
    lv_obj_set_style_bg_opa(o, 0, 0);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, o);
    lv_anim_set_values(&a, 1024, 0);
    lv_anim_set_delay(&a, 0);
    lv_anim_set_duration(&a, ui_ms(900));
    lv_anim_set_exec_cb(&a, glow_exec);
    lv_anim_set_completed_cb(&a, glow_done);
    lv_anim_start(&a);
}

/* ---- how a cell is shaped, for the long press ---- */

void ui_bub_look(lv_obj_t *cell, ui_bub_look_t *lk)
{
    memset(lk, 0, sizeof(*lk));
    lv_obj_t *blk = ui_bub_block(cell);
    ui_bub_t *g = of_block(blk);
    if (!g) return;
    lk->ground = C_GROUND(g->out);
    int ncells = 0;
    lv_obj_t *first = NULL;
    for (uint32_t i = 0; i < lv_obj_get_child_count(blk); i++) {
        lv_obj_t *o = lv_obj_get_child(blk, (int32_t)i);
        if (!lv_obj_has_flag(o, FLAG_CELL)) continue;
        if (!first) first = o;
        ncells++;
    }
    bool shield = g->rx || g->reply;
    if (ncells == 1) {
        /* the whole block: its radii, the tail's corner square */
        lk->whole = true;
        lk->lift = blk;
        lk->r[0] = (!g->out && shield) ? 0 : R_BLK;
        lk->r[1] = (g->out && shield) ? 0 : R_BLK;
        lk->r[2] = g->out ? 0 : R_BLK;
        lk->r[3] = g->out ? R_BLK : 0;
        return;
    }
    lk->lift = cell;
    if (cell == first) {
        lk->r[0] = (!g->out && shield) ? 0 : R_BLK;
        lk->r[1] = (g->out && shield) ? 0 : R_BLK;
    }
}

/* ======================================================================
 * the quick row
 * ====================================================================*/

static struct {
    lv_obj_t *cell, *qr;
    lv_obj_t *prep, *prep_cell;         /* Phone 24a: the row built at the press, waiting for the tap */
} s_q;

static void q_gone(lv_event_t *e)
{
    lv_obj_t *o = lv_event_get_target_obj(e);
    if (o == s_q.qr) {
        lv_anim_delete(o, NULL);
        s_q.qr = NULL;
        s_q.cell = NULL;
    }
    if (o == s_q.prep) s_q.prep = s_q.prep_cell = NULL;
}

static bool q_is_cell(lv_obj_t *cell)
{
    return s_q.cell == cell;
}

static int32_t bez(int32_t t)
{
    return ui_bezier(t, 0.32f, 0.72f, 0.0f, 1.0f);
}

static void q_height(void *var, int32_t v)
{
    lv_obj_t *qr = var;
    lv_obj_set_height(qr, QUICK_H * v / 1024);
    lv_obj_set_style_opa(qr, (lv_opa_t)(255 * v / 1024), 0);
}

static int32_t q_path(const lv_anim_t *a)
{
    int32_t t = lv_map(a->act_time, 0, a->duration, 0, 1024);
    int32_t e = bez(LV_CLAMP(0, t, 1024));
    return a->start_value + (a->end_value - a->start_value) * e / 1024;
}

static void q_closed(lv_anim_t *a)
{
    probe_end(0, "quick row closes");
    lv_obj_t *qr = a->var;
    lv_obj_t *blk = lv_obj_get_parent(qr);
    if (qr == s_q.qr) {
        s_q.qr = NULL;
        s_q.cell = NULL;
    }
    lv_obj_delete(qr);
    if (blk) ui_bcache_hold(blk, false);
}

static void q_opened(lv_anim_t *a)
{
    probe_end(0, "quick row opens");
    lv_obj_t *qr = a->var;
    lv_obj_t *blk = lv_obj_get_parent(qr);
    if (blk) ui_bcache_hold(blk, false);
}

/* Phone 24a: the row opens and closes in the composer (the PPA moves the
 * picture of the rows below), not by growing in the live list: every frame of
 * the live way drew the rows below again (15-17 ms, 40 fps). The row slides
 * out from under its cell with the rows below it, cubic-bezier(.32,.72,0,1)
 * over QUICK_MS. */
static struct {
    lv_obj_t *qr;
    bool open;
    int32_t yi, h;              /* where the row sits (its top) and its height */
} s_qs;

static void q_slide_change(ui_page_t *p)
{
    (void)p;
    lv_obj_t *qr = s_qs.qr;
    if (!qr) return;
    if (s_qs.open) {
        lv_obj_set_height(qr, QUICK_H);
        lv_obj_remove_local_style_prop(qr, LV_STYLE_OPA, 0);
        lv_obj_update_layout(qr);
    } else {
        s_qs.qr = NULL;
        lv_obj_delete(qr);              /* q_gone clears s_q */
    }
}

/* false: the composer cannot move it now (another transition, the page is
 * not on top): the caller animates it live */
static bool q_slide(lv_obj_t *qr, bool open)
{
    ui_page_t *p = ui_nav_top();
    if (!p || p->def != &ui_pg_conv || ui_nav_busy() || ui_bub_swiping()) return false;
    lv_obj_t *list = ui_conv_list(p);
    if (!list || lv_obj_is_hidden(p->root)) return false;
    lv_obj_update_layout(p->root);
    lv_area_t a;
    lv_obj_get_coords(qr, &a);
    int32_t yi = open ? a.y1 : a.y1, bottom = ui_conv_bottom(p), q = QUICK_H;
    lv_area_t la;
    lv_obj_get_coords(list, &la);
    int32_t top = LV_MAX(la.y1, 0);
    if (yi >= bottom || yi < top) return false;            /* under the dock or above the list: nothing to see */
    s_qs.qr = qr;
    s_qs.open = open;
    s_qs.yi = yi;
    s_qs.h = q;
    ui_band_t b[5];
    memset(b, 0, sizeof(b));
    int n = 0;
    int16_t Y = (int16_t)yi, B = (int16_t)bottom, Q = (int16_t)q;
    int16_t Q1 = (int16_t)LV_MIN(yi + q, bottom);
    b[n++] = (ui_band_t){ .y0 = 0, .y1 = Y, .clip0 = 0, .clip1 = Y, .curve = UI_BAND_PAGE };
    if (open) {
        /* the rows below the row's place slide down by its height; the row itself comes out from under its cell */
        b[n++] = (ui_band_t){ .y0 = Y, .y1 = B, .dy0 = 0, .dy1 = Q, .clip0 = Y, .clip1 = B, .curve = UI_BAND_PAGE };
        /* it fades in over the 180 ms (the template's opacity): darkened towards the ground, going to none */
        b[n++] = (ui_band_t){ .y0 = Y, .y1 = Q1, .dy0 = (int16_t)-Q, .dy1 = 0, .clip0 = Y, .clip1 = Q1,
                              .veil0 = 255, .veil1 = 0, .from_new = true, .curve = UI_BAND_PAGE };
    } else {
        b[n++] = (ui_band_t){ .y0 = Y, .y1 = Q1, .dy0 = 0, .dy1 = (int16_t)-Q, .clip0 = Y, .clip1 = Q1,
                              .veil0 = 0, .veil1 = 255, .curve = UI_BAND_PAGE };
        if (Q1 < B) {
            b[n++] = (ui_band_t){ .y0 = Q1, .y1 = B, .dy0 = 0, .dy1 = (int16_t)-Q, .clip0 = Y, .clip1 = B,
                                  .curve = UI_BAND_PAGE };
        }
        /* what the shorter list shows at its end comes up from below */
        b[n++] = (ui_band_t){ .y0 = (int16_t)(B - Q), .y1 = B, .dy0 = Q, .dy1 = 0, .clip0 = (int16_t)(B - Q), .clip1 = B,
                              .from_new = true, .curve = UI_BAND_PAGE };
    }
    /* the avatar lies over the row's place (its top above the cell's bottom): it moves as a piece of its own */
    lv_obj_t *av = of_block(lv_obj_get_parent(qr)) ? of_block(lv_obj_get_parent(qr))->av : NULL;
    lv_obj_t *els[1] = { av && !lv_obj_is_hidden(av) ? av : NULL };
    uint16_t dl[1] = { (uint16_t)q };
    uint8_t kind[1] = { open ? UI_RISE_SHIFT_DOWN : UI_RISE_SHIFT_UP };
    if (els[0]) lv_obj_set_style_opa(els[0], LV_OPA_TRANSP, 0);     /* not in the old picture */
    ui_home_fps(open ? "quick row opens" : "quick row closes", true);
    if (!ui_nav_slide(p, q_slide_change, b, n, els, dl, kind, els[0] ? 1 : 0, ui_ms(QUICK_MS))) ui_home_fps(NULL, false);
    if (els[0] && lv_obj_is_valid(els[0])) lv_obj_remove_local_style_prop(els[0], LV_STYLE_OPA, 0);
    return true;
}

static void q_anim(lv_obj_t *qr, bool open)
{
    lv_obj_t *blk = lv_obj_get_parent(qr);
    if (blk) ui_bcache_hold(blk, true);
    probe_start(0);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, qr);
    lv_anim_set_values(&a, open ? 0 : 1024, open ? 1024 : 0);
    lv_anim_set_duration(&a, ui_ms(QUICK_MS));
    lv_anim_set_exec_cb(&a, q_height);
    lv_anim_set_path_cb(&a, q_path);
    lv_anim_set_completed_cb(&a, open ? q_opened : q_closed);
    lv_anim_start(&a);
}

void ui_bub_quick_close(void)
{
    lv_obj_t *qr = s_q.qr;
    if (!qr || lv_obj_get_user_data(qr)) return;        /* none, or already closing */
    lv_obj_set_user_data(qr, (void *)1);
    lv_anim_delete(qr, NULL);
    if (!q_slide(qr, false)) q_anim(qr, false);
}

/* gone at once, without the slide (the row's cell goes, an action follows,
 * another cell is tapped, the list scrolls to a message) */
void ui_bub_quick_close_now(void)
{
    lv_obj_t *qr = s_q.qr;
    if (!qr) return;
    lv_obj_t *blk = lv_obj_get_parent(qr);
    lv_anim_delete(qr, NULL);
    s_q.qr = s_q.cell = NULL;
    lv_obj_delete(qr);
    if (blk) ui_bcache_hold(blk, false);
}

static void q_action(lv_event_t *e)
{
    lv_obj_t *cell = s_q.cell;
    int what = (int)(intptr_t)lv_event_get_user_data(e);
    if (!cell) return;
    ui_bub_quick_close_now();
    ui_msg_menu_quick(cell, what);
}

static lv_obj_t *q_button(lv_obj_t *qr, bool out, const lv_image_dsc_t *img, uint32_t col, int what, const char *name)
{
    lv_obj_t *b = ui_box(qr);
    lv_obj_set_height(b, QUICK_H);
    lv_obj_set_flex_grow(b, 1);
    lv_obj_set_flex_flow(b, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(b, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_clickable(b, true);
    lv_obj_add_event_cb(b, q_action, LV_EVENT_CLICKED, (void *)(intptr_t)what);
    lv_obj_t *im = lv_image_create(b);
    lv_image_set_src(im, img);
    lv_obj_set_style_image_recolor(im, UI_COL(col), 0);
    lv_obj_set_style_image_recolor_opa(im, LV_OPA_COVER, 0);
    ui_a11y_name(b, name);
    (void)out;
    return b;
}

/* the row for a cell: its height and opacity 0, laid out, so that a tap only
 * has to animate it (Phone 24a: nothing is built in the first frame) */
static lv_obj_t *q_make(lv_obj_t *cell)
{
    lv_obj_t *blk = ui_bub_block(cell);
    ui_bub_t *g = of_block(blk);
    if (!g) return NULL;
    uint8_t caps = ui_msg_menu_caps(cell);
    if (!caps) return NULL;
    lv_obj_t *qr = rect(blk, lv_obj_get_width(blk), 0, C_SHIELD(g->out), 0);
    lv_obj_add_flag(qr, FLAG_QUICK);
    lv_obj_set_flex_flow(qr, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(qr, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_opa(qr, 0, 0);
    lv_obj_add_event_cb(qr, q_gone, LV_EVENT_DELETE, NULL);
    lv_obj_move_to_index(qr, lv_obj_get_index(cell) + 1);
    int k = 0;
    uint32_t ic = C_QICON(g->out);
    struct {
        uint8_t cap;
        const lv_image_dsc_t *img;
        uint32_t col;
        int what;
        ui_str_t name;
    } it[] = {
        { UI_MQ_CAP_REPLY, &ui_img_q16_reply, ic, UI_MQ_REPLY, S_MENU_REPLY },
        { UI_MQ_CAP_REACT, &ui_img_q16_react, ic, UI_MQ_REACT, S_MENU_REACT },
        { UI_MQ_CAP_EDIT, &ui_img_q16_edit, ic, UI_MQ_EDIT, S_MENU_EDIT },
        { UI_MQ_CAP_DELETE, &ui_img_q16_trash, C_DELETE, UI_MQ_DELETE, S_DELETE },
    };
    for (size_t i = 0; i < sizeof(it) / sizeof(it[0]); i++) {
        if (!(caps & it[i].cap)) continue;
        if (k++) {
            lv_obj_t *d = rect(qr, 1, 16, C_DIV(g->out), 0);
            lv_obj_set_style_margin_hor(d, 0, 0);
        }
        q_button(qr, g->out, it[i].img, it[i].col, it[i].what, ui_str(it[i].name));
    }
    lv_obj_update_layout(qr);
    return qr;
}

static void q_prep_drop(void)
{
    lv_obj_t *o = s_q.prep;
    s_q.prep = s_q.prep_cell = NULL;
    if (o) lv_obj_delete(o);
}

/* the press on a cell: the row is built before the finger lifts */
static void q_prep(lv_obj_t *cell)
{
    if (s_q.prep && s_q.prep_cell == cell) return;
    q_prep_drop();
    if (s_q.qr && s_q.cell == cell) return;
    lv_obj_t *qr = q_make(cell);
    if (!qr) return;
    s_q.prep = qr;
    s_q.prep_cell = cell;
}

static void q_open(lv_obj_t *cell)
{
    lv_obj_t *qr;
    if (s_q.prep && s_q.prep_cell == cell) {
        qr = s_q.prep;
        s_q.prep = s_q.prep_cell = NULL;
    } else {
        qr = q_make(cell);
        if (!qr) return;
    }
    s_q.qr = qr;
    s_q.cell = cell;
    if (!q_slide(qr, true)) q_anim(qr, true);
}

/* a press that did not end in a tap (a scroll, a long press, a swipe): the
 * row built for it goes, once the tap would have come */
static void q_prep_expire(void *cell)
{
    if (s_q.prep && s_q.prep_cell == (lv_obj_t *)cell) q_prep_drop();
}

static void cell_clicked(lv_event_t *e)
{
    lv_obj_t *cell = lv_event_get_current_target_obj(e);
    if (ui_bub_swiping() || lv_event_get_target_obj(e) != cell) return;   /* a link or a secret took it */
    ui_page_t *p = ui_nav_top();
    if (!p || p->def != &ui_pg_conv || ui_nav_busy()) return;
    ui_conv_rest(p);                    /* as a tap beside the bubbles: the keyboard goes */
    if (ui_msg_menu_shows()) return;
    if (s_q.qr && s_q.cell == cell) {
        if (!lv_obj_get_user_data(s_q.qr)) ui_bub_quick_close();
        else q_open(cell);              /* it was closing: it opens again */
        return;
    }
    if (s_q.qr) ui_bub_quick_close_now();
    q_open(cell);
}

void ui_bub_drop(void)
{
    q_prep_drop();
    if (s_q.qr) lv_anim_delete(s_q.qr, NULL);
    s_q.qr = s_q.cell = NULL;
    av_free();
}

/* ======================================================================
 * swipe to reply
 * ====================================================================*/

static struct {
    lv_obj_t *cell, *grp, *arrow, *list;
    lv_point_t p0;
    int state;                          /* 0 idle, 1 deciding, 2 swiping, 3 not ours */
    int32_t dx;                         /* the group's shift now */
    int32_t base_x;                     /* the group's x without it */
    bool crossed;
    bool was_scrollable;
} s_sw;

bool ui_bub_swiping(void)
{
    return s_sw.state == 2 || s_sw.state == 4;
}

static void sw_done(lv_anim_t *a);

static void sw_apply(int32_t dx)
{
    s_sw.dx = dx;
    lv_obj_set_style_translate_x(s_sw.grp, dx, 0);
    int32_t a = LV_ABS(dx);
    lv_obj_t *ar = s_sw.arrow;
    if (!ar) return;
    int32_t op = LV_MIN(255, a * 255 / SWIPE_AT);
    lv_obj_set_style_opa(ar, (lv_opa_t)op, 0);
    int32_t sc = 154 + (256 - 154) * LV_MIN(a, SWIPE_AT) / SWIPE_AT;       /* .6 to 1 */
    lv_image_set_scale(ar, (uint32_t)sc);
    /* the arrow stays where the group left, 28 u from that side of the screen */
    int32_t cx = dx > 0 ? 28 : UI_W - 28;
    lv_area_t ga;
    lv_obj_get_coords(s_sw.grp, &ga);
    int32_t gx = s_sw.base_x;           /* the group's x on the screen at rest */
    lv_area_t ca;
    lv_obj_get_coords(s_sw.cell, &ca);
    lv_obj_set_pos(ar, cx - 18 - gx - dx - lv_obj_get_style_pad_left(s_sw.grp, LV_PART_MAIN),
                   ca.y1 - ga.y1 + lv_area_get_height(&ca) / 2 - 18);
}

static void sw_spring_exec(void *var, int32_t v)
{
    (void)var;
    /* the list may have been built again meanwhile */
    if (!s_sw.grp || !lv_obj_is_valid(s_sw.grp) || !s_sw.cell || !lv_obj_is_valid(s_sw.cell)) {
        lv_anim_delete(&s_sw, sw_spring_exec);
        s_sw.grp = s_sw.cell = s_sw.arrow = NULL;
        s_sw.state = 0;
        return;
    }
    sw_apply(v);
}

static int32_t sw_path(const lv_anim_t *a)
{
    int32_t t = lv_map(a->act_time, 0, a->duration, 0, 1024);
    int32_t e = bez(LV_CLAMP(0, t, 1024));
    return a->start_value + (a->end_value - a->start_value) * e / 1024;
}

static void sw_done(lv_anim_t *a)
{
    (void)a;
    probe_end(2, "swipe springs back");
    if (s_sw.grp && lv_obj_is_valid(s_sw.grp)) lv_obj_remove_local_style_prop(s_sw.grp, LV_STYLE_TRANSLATE_X, 0);
    if (s_sw.arrow && lv_obj_is_valid(s_sw.arrow)) lv_obj_delete(s_sw.arrow);
    s_sw.arrow = NULL;
    s_sw.grp = NULL;
    s_sw.cell = NULL;
    s_sw.state = 0;
}

static void sw_back(void)
{
    probe_end(1, "swipe follows the finger");
    probe_start(2);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, &s_sw);
    lv_anim_set_values(&a, s_sw.dx, 0);
    lv_anim_set_duration(&a, ui_ms(SPRING_MS));
    lv_anim_set_exec_cb(&a, sw_spring_exec);
    lv_anim_set_path_cb(&a, sw_path);
    lv_anim_set_completed_cb(&a, sw_done);
    lv_anim_start(&a);
}

static void sw_list_scroll(bool on)
{
    if (!s_sw.list || !lv_obj_is_valid(s_sw.list)) return;
    if (on) {
        if (s_sw.was_scrollable) lv_obj_add_flag(s_sw.list, LV_OBJ_FLAG_SCROLLABLE);
    } else {
        s_sw.was_scrollable = lv_obj_has_flag(s_sw.list, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_remove_flag(s_sw.list, LV_OBJ_FLAG_SCROLLABLE);
    }
}

static void cell_pressed(lv_event_t *e)
{
    lv_obj_t *cell = lv_event_get_current_target_obj(e);
    lv_indev_t *in = lv_indev_active();
    if (s_sw.state == 2 || !in) return;
    if (s_sw.state == 4) {              /* a press while it springs back: it is back at once */
        lv_anim_delete(&s_sw, sw_spring_exec);
        sw_done(NULL);
    }
    lv_point_t p;
    lv_indev_get_point(in, &p);
    s_sw.state = 3;
    s_sw.cell = cell;
    s_sw.p0 = p;
    ui_page_t *pg = ui_nav_top();
    if (!pg || pg->def != &ui_pg_conv || ui_nav_busy() || ui_msg_menu_shows()) return;
    q_prep(cell);
    /* from the screen's edge: left to the system and other gestures */
    if (p.x < SWIPE_EDGE || p.x > UI_W - SWIPE_EDGE) return;
    if (!(ui_msg_menu_caps(cell) & UI_MQ_CAP_REPLY)) return;
    /* a code block that can scroll sideways keeps the finger's sideways drag */
    for (lv_obj_t *o = lv_event_get_target_obj(e); o && o != cell; o = lv_obj_get_parent(o)) {
        if (lv_obj_has_flag(o, LV_OBJ_FLAG_SCROLLABLE) && (lv_obj_get_scroll_dir(o) & LV_DIR_HOR) &&
            (lv_obj_get_scroll_left(o) > 0 || lv_obj_get_scroll_right(o) > 0))
            return;
    }
    lv_obj_t *grp = ui_bub_group(cell);
    if (!grp) return;
    s_sw.grp = grp;
    s_sw.list = lv_obj_get_parent(grp);
    s_sw.state = 1;
    s_sw.dx = 0;
    s_sw.crossed = false;
}

static void sw_start(void)
{
    probe_start(1);
    s_sw.state = 2;
    sw_list_scroll(false);
    lv_area_t ga;
    lv_obj_get_coords(s_sw.grp, &ga);
    s_sw.base_x = ga.x1;
    lv_obj_t *ar = lv_image_create(s_sw.grp);
    s_sw.arrow = ar;
    lv_image_set_src(ar, &ui_img_sw_reply_24);
    lv_obj_set_style_image_recolor(ar, UI_COL(tone(0xEACB6B)), 0);
    lv_obj_set_style_image_recolor_opa(ar, LV_OPA_COVER, 0);
    lv_obj_set_ignore_layout(ar, true);
    lv_obj_remove_flag(ar, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_opa(ar, 0, 0);
    ui_bub_quick_close();
}

static void cell_pressing(lv_event_t *e)
{
    (void)e;
    if (s_sw.state != 1 && s_sw.state != 2) return;
    lv_indev_t *in = lv_indev_active();
    if (!in) return;
    lv_point_t p;
    lv_indev_get_point(in, &p);
    int32_t dx = p.x - s_sw.p0.x, dy = p.y - s_sw.p0.y;
    if (s_sw.state == 1) {
        /* the direction is decided by the first movement: mostly vertical
         * stays a scroll of the list */
        if (LV_ABS(dx) + LV_ABS(dy) < 8) return;
        if (LV_ABS(dx) * 10 > LV_ABS(dy) * 15) sw_start();
        else {
            s_sw.state = 3;
            return;
        }
    }
    /* the bubble follows the finger; past the threshold it gives */
    int32_t a = LV_ABS(dx), sgn = dx < 0 ? -1 : 1;
    int32_t eff = a <= SWIPE_AT ? a : SWIPE_AT + (a - SWIPE_AT) * 35 / 100;
    eff = LV_MIN(eff, SWIPE_AT + 40);
    s_sw.crossed = a >= SWIPE_AT;
    sw_apply(sgn * eff);
}

static void cell_released(lv_event_t *e)
{
    if (s_q.prep) lv_async_call(q_prep_expire, lv_event_get_current_target_obj(e));
    if (s_sw.state == 1 || s_sw.state == 3) {
        s_sw.state = 0;
        return;
    }
    if (s_sw.state != 2) return;
    if (lv_event_get_code(e) == LV_EVENT_RELEASED && s_sw.crossed) {
        lv_obj_t *cell = s_sw.cell;
        sw_list_scroll(true);
        sw_back();
        s_sw.state = 4;                 /* springing back: no new press takes it */
        ui_msg_menu_quick(cell, UI_MQ_REPLY);
        return;
    }
    sw_list_scroll(true);
    s_sw.state = 4;
    sw_back();
}
