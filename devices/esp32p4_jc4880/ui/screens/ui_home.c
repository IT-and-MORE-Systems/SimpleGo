/**
 * SimpleGo - ui_home.c
 * Template release 1: the main screen's frame around the chat list (see
 * ui_home.h).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_home.h"
#include "ui_screens.h"
#include "ui_spring.h"
#include "widgets/ui_go.h"
#include "simplego_core.h"
#include "sg_transport.h"

#include <stdio.h>
#include <string.h>
#include "esp_log.h"

static const char *TAG = "UI_HOME";

#define HEAD_PAD        24
#define C_HEAD_OPEN     0x121214    /* the bar while the section row is open */
#define C_STATUS        0xC9C9CE
#define C_TOR_DOT       0xC9A5DF
#define C_TOR_GLOW      0x7D4698
#define C_DIRECT_DOT    0xC9C9CE
#define C_WAIT_DOT      0xF2A23A
#define C_OFF_DOT       0x6E6E75
#define PULL_OPEN       14          /* px pulled down that open the row */

typedef struct {
    ui_page_t *page;
    lv_obj_t *head, *fold, *dot_title, *title;
    lv_obj_t *st_dot, *st_line1, *st_line2;
    lv_obj_t *content, *dim;
    int32_t open_t;             /* 0 closed .. 1024 open (the stage spring) */
    bool open;
    bool pulled;                /* this press opened the row by pulling */
    lv_point_t press;
    int status;                 /* what the lines show (-1: nothing yet) */
} home_t;

static home_t s_h;

/* ---- the connection lines ----
 * "Connected over Tor" only while Tor really carries the connection (the
 * core is in TOR_STRICT, its transport is ready and the relay is online);
 * otherwise the line says what is true. */
enum { ST_TOR = 0, ST_DIRECT, ST_TOR_WAIT, ST_WAIT, ST_OFF };

static int status_now(void)
{
    ui_go_status_t g = ui_go_status();
    bool tor = simplego_core_transport_mode() == SG_TRANSPORT_TOR_STRICT;
    if (g == UI_GO_ST_ONLINE) return tor && !smp_relay_transport_not_ready() ? ST_TOR : tor ? ST_TOR_WAIT : ST_DIRECT;
    if (g == UI_GO_ST_CONNECTING) return tor ? ST_TOR_WAIT : ST_WAIT;
    return ST_OFF;
}

void ui_home_status_sync(void)
{
    home_t *h = &s_h;
    if (!h->head) return;
    int st = status_now();
    if (st == h->status) return;
    h->status = st;
    static const ui_str_t text[] = { S_HEAD_TOR, S_HEAD_DIRECT, S_HEAD_TOR_WAIT, S_HEAD_WAIT, S_HEAD_OFFLINE };
    static const uint32_t dot[] = { C_TOR_DOT, C_DIRECT_DOT, C_WAIT_DOT, C_WAIT_DOT, C_OFF_DOT };
    lv_label_set_text(h->st_line1, ui_str(text[st]));
    lv_obj_set_style_bg_color(h->st_dot, UI_COL(dot[st]), 0);
    /* the violet glow only for Tor: 0 0 6 rgba(125,70,152,.9) */
    lv_obj_set_style_shadow_opa(h->st_dot, st == ST_TOR ? 230 : 0, 0);
    ESP_LOGI(TAG, "header: connection line %d", st);  // log-ok: a state number
}

/* ---- the title ---- */

void ui_home_title(const char *name, int dot)
{
    home_t *h = &s_h;
    if (!h->head) return;
    lv_label_set_text(h->title, name ? name : ui_str(S_HOME_MESSAGES));
    lv_obj_set_hidden(h->dot_title, !name || dot < 0);
    if (name && dot >= 0) {
        ui_accent_t a;
        ui_accent_colours(dot, &a);
        lv_obj_set_style_bg_color(h->dot_title, UI_COL(a.base), 0);
    }
}

/* ---- open and closed: one value, the stage spring (260, 1.0) ---- */

static void open_apply(int32_t v)
{
    home_t *h = &s_h;
    h->open_t = v;
    int32_t f = LV_CLAMP(0, v, 1024);
    lv_image_set_rotation(h->fold, (int32_t)(1800 * f / 1024));
    lv_obj_set_style_bg_color(h->head, lv_color_mix(UI_COL(C_HEAD_OPEN), UI_COL(UI_C_BACKGROUND),
                                                    (uint8_t)(255 * f / 1024)), 0);
    lv_obj_set_hidden(h->dim, f <= 0);
    lv_obj_set_style_bg_opa(h->dim, (lv_opa_t)(128 * f / 1024), 0);
}

static void open_exec(void *var, int32_t v)
{
    (void)var;
    open_apply(v);
}

void ui_home_row_open(bool open, bool anim)
{
    home_t *h = &s_h;
    if (!h->head) return;
    h->open = open;
    lv_anim_delete(h, open_exec);
    int32_t to = open ? 1024 : 0;
    if (!anim || h->open_t == to) {
        open_apply(to);
        return;
    }
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, h);
    lv_anim_set_values(&a, h->open_t, to);
    lv_anim_set_exec_cb(&a, open_exec);
    ui_spring_anim(&a, UI_SPRING_STAGE);
    lv_anim_start(&a);
}

bool ui_home_row_is_open(void)
{
    return s_h.open;
}

bool ui_home_at_rest(void)
{
    return !s_h.open;
}

void ui_home_reset(void)
{
    ui_home_row_open(false, false);
}

/* the bar: a tap opens or closes the row, a pull down opens it */
static void head_event(lv_event_t *e)
{
    home_t *h = &s_h;
    lv_event_code_t code = lv_event_get_code(e);
    lv_indev_t *in = lv_indev_active();
    lv_point_t pt = { 0 };
    if (in) lv_indev_get_point(in, &pt);
    if (code == LV_EVENT_PRESSED) {
        h->press = pt;
        h->pulled = false;
    } else if (code == LV_EVENT_PRESSING) {
        if (!h->pulled && !h->open && pt.y - h->press.y > PULL_OPEN) {
            h->pulled = true;
            ui_home_row_open(true, true);
        }
    } else if (code == LV_EVENT_CLICKED) {
        if (h->pulled || ui_nav_busy()) return;
        ui_home_row_open(!h->open, true);
    }
}

static void dim_clicked(lv_event_t *e)
{
    (void)e;
    ui_home_row_open(false, true);
}

/* ---- building ---- */

lv_obj_t *ui_home_build(ui_page_t *p, lv_obj_t *root)
{
    home_t *h = &s_h;
    memset(h, 0, sizeof(*h));
    h->page = p;
    h->status = -1;

    /* the content first: the bar and the dimming lie over it */
    h->content = ui_box(root);
    lv_obj_set_pos(h->content, 0, UI_HEAD_H);
    lv_obj_set_size(h->content, UI_W, UI_H - UI_DOCK_H - UI_HEAD_H);

    h->dim = ui_box(root);
    lv_obj_set_pos(h->dim, 0, UI_HEAD_H);
    lv_obj_set_size(h->dim, UI_W, UI_H - UI_DOCK_H - UI_HEAD_H);
    lv_obj_set_style_bg_color(h->dim, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(h->dim, LV_OPA_TRANSP, 0);
    lv_obj_set_clickable(h->dim, true);
    lv_obj_set_hidden(h->dim, true);
    lv_obj_add_event_cb(h->dim, dim_clicked, LV_EVENT_CLICKED, NULL);

    /* the bar: 72 u, #0A0A0B, padding 0 24, a soft line along its bottom */
    lv_obj_t *b = ui_box(root);
    h->head = b;
    lv_obj_set_size(b, UI_W, UI_HEAD_H);
    lv_obj_set_style_bg_color(b, UI_COL(UI_C_BACKGROUND), 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_clickable(b, true);
    lv_obj_set_gesture_bubble(b, false);
    lv_obj_add_event_cb(b, head_event, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(b, head_event, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(b, head_event, LV_EVENT_CLICKED, NULL);
    ui_a11y_name(b, ui_str(S_HEAD_A11Y));
    ui_soft_line(b, HEAD_PAD, UI_HEAD_H - 1, UI_W - 2 * HEAD_PAD);

    /* left: the fold chevron 22 u, 8 u, the title (SG 600 24/30) */
    lv_obj_t *l = ui_box(b);
    lv_obj_set_size(l, LV_SIZE_CONTENT, UI_HEAD_H);
    lv_obj_set_pos(l, HEAD_PAD - 6, 0);         /* the icon's 6 px glow box */
    lv_obj_set_flex_flow(l, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(l, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(l, 8 - 6, 0);
    lv_obj_set_clickable(l, false);
    h->fold = lv_image_create(l);
    lv_image_set_src(h->fold, &ui_img_fold_22);
    lv_image_set_pivot(h->fold, ui_img_fold_22.header.w / 2, ui_img_fold_22.header.h / 2);
    h->dot_title = ui_box(l);
    lv_obj_set_size(h->dot_title, 8, 8);
    lv_obj_set_style_radius(h->dot_title, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(h->dot_title, LV_OPA_COVER, 0);
    lv_obj_set_style_margin_right(h->dot_title, 6, 0);
    lv_obj_set_hidden(h->dot_title, true);
    h->title = ui_label(l, UI_F_SCREEN, UI_C_TEXT, 30, ui_str(S_HOME_MESSAGES));
    lv_obj_set_style_max_width(h->title, 230, 0);
    ui_label_one_line(h->title);

    /* right: two lines, right-aligned */
    lv_obj_t *r = ui_box(b);
    lv_obj_set_size(r, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_align(r, LV_ALIGN_RIGHT_MID, -HEAD_PAD, 0);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
    lv_obj_set_clickable(r, false);
    ui_overflow(r, 8);
    lv_obj_t *row = ui_box(r);
    lv_obj_set_size(row, LV_SIZE_CONTENT, 16);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, 6, 0);
    ui_overflow(row, 8);
    h->st_dot = ui_box(row);
    lv_obj_set_size(h->st_dot, 7, 7);
    lv_obj_set_style_radius(h->st_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(h->st_dot, LV_OPA_COVER, 0);
    lv_obj_set_style_shadow_width(h->st_dot, 6, 0);
    lv_obj_set_style_shadow_color(h->st_dot, UI_COL(C_TOR_GLOW), 0);
    lv_obj_set_style_shadow_opa(h->st_dot, 0, 0);
    h->st_line1 = ui_label(row, UI_F_CAPTION, C_STATUS, 16, "");
    h->st_line2 = ui_label(r, &ui_font_inter_400_11, UI_C_TEXT_SECONDARY, 14, ui_str(S_HEAD_E2EE));
    ui_home_status_sync();

    open_apply(0);
    return h->content;
}

void ui_home_gone(void)
{
    lv_anim_delete(&s_h, open_exec);
    memset(&s_h, 0, sizeof(s_h));
}
