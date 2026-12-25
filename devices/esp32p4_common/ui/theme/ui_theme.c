/**
 * SimpleGo - ui_theme.c
 * Building blocks of the SimpleGo design system (see ui_theme.h).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_theme.h"
#include "ui_spring.h"
#include "ui_nav.h"
#include "ui_strings.h"
#include "misc/lv_area_private.h"

#include <string.h>
#include <ctype.h>

lv_obj_t *ui_box(lv_obj_t *parent)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_scrollable(o, false);
    lv_obj_set_clickable(o, false);
    return o;
}

void ui_scroll_ver(lv_obj_t *o)
{
    /* LVGL starts a scroll from the object under the finger and goes up
     * through its parents: a container that is not clickable never gets
     * it where the finger lands on plain text or a gap (the Relays page) */
    lv_obj_set_clickable(o, true);
    lv_obj_set_scrollable(o, true);
    lv_obj_set_scroll_dir(o, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(o, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_scroll_elastic(o, true);
    lv_obj_set_scroll_momentum(o, true);
    ui_nav_pace_scroll(o);
}

static void set_lh(lv_obj_t *l, const lv_font_t *font, int lh)
{
    if (lh <= 0) return;
    int extra = lh - (int)lv_font_get_line_height(font);
    lv_obj_set_style_text_line_space(l, extra, 0);
}

lv_obj_t *ui_label(lv_obj_t *parent, const lv_font_t *font, uint32_t color, int lh, const char *text)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, UI_COL(color), 0);
    set_lh(l, font, lh);
    lv_label_set_text(l, text ? text : "");
    return l;
}

void ui_meta(lv_obj_t *l)
{
    if (!l) return;
    lv_obj_set_style_text_font(l, UI_F_META, 0);
    lv_obj_set_style_text_color(l, UI_COL(UI_C_META), 0);
    set_lh(l, UI_F_META, 19);
}

#define A11Y_MAX 24
static struct {
    const lv_obj_t *obj;
    const char *text;
} s_a11y[A11Y_MAX];

static void a11y_gone(lv_event_t *e)
{
    const lv_obj_t *o = lv_event_get_current_target(e);
    for (int i = 0; i < A11Y_MAX; i++) {
        if (s_a11y[i].obj == o) s_a11y[i].obj = NULL;
    }
}

void ui_a11y_name(lv_obj_t *obj, const char *text)
{
    if (!obj) return;
    int free_i = -1;
    for (int i = 0; i < A11Y_MAX; i++) {
        if (s_a11y[i].obj == obj) {
            s_a11y[i].text = text;
            return;
        }
        if (!s_a11y[i].obj && free_i < 0) free_i = i;
    }
    if (free_i < 0) return;
    s_a11y[free_i].obj = obj;
    s_a11y[free_i].text = text;
    lv_obj_add_event_cb(obj, a11y_gone, LV_EVENT_DELETE, NULL);
}

const char *ui_a11y_name_of(const lv_obj_t *obj)
{
    for (int i = 0; obj && i < A11Y_MAX; i++) {
        if (s_a11y[i].obj == obj) return s_a11y[i].text;
    }
    return NULL;
}

void ui_label_one_line(lv_obj_t *l)
{
    /* LVGL cuts with dots only at a fixed height: one line */
    const lv_font_t *f = lv_obj_get_style_text_font(l, LV_PART_MAIN);
    int32_t h = lv_font_get_line_height(f) + lv_obj_get_style_text_line_space(l, LV_PART_MAIN);
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_height(l, h);
}

/* the lines text takes at width w */
static int32_t lines_at(const char *text, const lv_font_t *f, int32_t ls, int32_t lsp, int32_t w)
{
    lv_point_t sz;
    lv_text_get_size(&sz, text, f, ls, lsp, w, LV_TEXT_FLAG_NONE);
    int32_t lh = lv_font_get_line_height(f) + lsp;
    return lh > 0 ? (sz.y + lsp) / lh : 1;
}

int32_t ui_label_balance(lv_obj_t *l, int32_t max_w)
{
    /* Phone 18: as CSS text-wrap: balance, the narrowest width that keeps
     * the number of lines the label takes at max_w, so the lines come out
     * about equally long and no word stands alone */
    const char *text = lv_label_get_text(l);
    const lv_font_t *f = lv_obj_get_style_text_font(l, LV_PART_MAIN);
    int32_t ls = lv_obj_get_style_text_letter_space(l, LV_PART_MAIN);
    int32_t lsp = lv_obj_get_style_text_line_space(l, LV_PART_MAIN);
    if (!text || !text[0] || !f || max_w <= 0) return max_w;
    int32_t n = lines_at(text, f, ls, lsp, max_w);
    int32_t lo = max_w / 2, hi = max_w;
    if (n <= 1) {
        lv_obj_set_width(l, LV_SIZE_CONTENT);
        lv_obj_set_style_max_width(l, max_w, 0);
        return max_w;
    }
    while (lo < hi) {
        int32_t mid = (lo + hi) / 2;
        if (lines_at(text, f, ls, lsp, mid) > n) lo = mid + 1;
        else hi = mid;
    }
    lv_obj_set_width(l, hi + 2);
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
    return hi + 2;
}

lv_obj_t *ui_label_center(lv_obj_t *parent, const lv_font_t *font, uint32_t color, int lh, int w,
                          const char *text)
{
    lv_obj_t *l = ui_label(parent, font, color, lh, text);
    lv_obj_set_width(l, w);
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    return l;
}

/* LVGL 9.6 draws an overflow-visible object's children only within its
 * extra draw area */
static void overflow_ext(lv_event_t *e)
{
    lv_event_set_ext_draw_size(e, (int32_t)(intptr_t)lv_event_get_user_data(e));
}

void ui_overflow(lv_obj_t *obj, int px)
{
    lv_obj_set_overflow_visible(obj, true);
    if (px <= 0) return;
    lv_obj_add_event_cb(obj, overflow_ext, LV_EVENT_REFR_EXT_DRAW_SIZE, (void *)(intptr_t)px);
    lv_obj_refresh_ext_draw_size(obj);
}

lv_obj_t *ui_icon(lv_obj_t *parent, const lv_image_dsc_t *img, int box)
{
    lv_obj_t *b = ui_box(parent);
    lv_obj_set_size(b, box, box);
    ui_overflow(b, (LV_MAX(img->header.w, img->header.h) - box + 1) / 2 + 1);
    lv_obj_t *i = lv_image_create(b);
    lv_image_set_src(i, img);
    lv_obj_center(i);
    lv_obj_set_clickable(i, false);
    return b;
}

lv_obj_t *ui_setup_glow(lv_obj_t *parent, bool short_box)
{
    lv_obj_t *i = lv_image_create(parent);
    lv_image_set_src(i, short_box ? &ui_img_setup_glow_420 : &ui_img_setup_glow);
    lv_obj_set_style_image_recolor(i, UI_COL(UI_C_ACC), 0);
    lv_obj_set_style_image_recolor_opa(i, LV_OPA_COVER, 0);
    lv_obj_set_pos(i, 0, 0);
    lv_obj_set_ignore_layout(i, true);
    lv_obj_set_clickable(i, false);
    return i;
}

static lv_obj_t *plate_base(lv_obj_t *parent, const char *text, lv_event_cb_t cb, void *user)
{
    lv_obj_t *p = lv_obj_create(parent);
    lv_obj_remove_style_all(p);
    lv_obj_set_scrollable(p, false);
    lv_obj_set_clickable(p, true);
    lv_obj_set_ignore_layout(p, true);
    lv_obj_set_size(p, UI_W - 2 * UI_SPACE_6, 58);
    lv_obj_align(p, LV_ALIGN_BOTTOM_MID, 0, -UI_SPACE_8);
    lv_obj_set_style_radius(p, UI_RADIUS_PILL, 0);
    lv_obj_set_style_text_color(p, UI_COL(UI_C_ON_GOLD), 0);
    /* child 0: the content row (label, and an arrow on setup plates);
     * its text color comes from the plate */
    lv_obj_t *row = ui_box(p);
    lv_obj_set_size(row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, 10, 0);
    lv_obj_center(row);
    lv_obj_t *l = ui_label(row, UI_F_HEAD, UI_C_ON_GOLD, 0, text);
    lv_obj_remove_local_style_prop(l, LV_STYLE_TEXT_COLOR, 0);
    if (cb) lv_obj_add_event_cb(p, cb, LV_EVENT_CLICKED, user);
    return p;
}

/* PushReference: the plate's gold body, pre-rendered and dithered
 * (gen_ui_images.py: left cap, 4 px centre tile, right cap). Drawn under
 * the label; it fades out as the plate's own background fades in, so the
 * disabled look and a sheet's warning plate cover it. */
static void plate_draw(lv_event_t *e)
{
    lv_obj_t *p = lv_event_get_target_obj(e);
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_opa_t opa = LV_OPA_COVER - lv_obj_get_style_bg_opa(p, LV_PART_MAIN);
    if (opa <= LV_OPA_MIN) return;
    /* pressed, the plate shrinks by transform_width/height (no layer) */
    lv_area_t cc;
    lv_obj_get_coords(p, &cc);
    lv_area_increase(&cc, lv_obj_get_style_transform_width(p, LV_PART_MAIN),
                     lv_obj_get_style_transform_height(p, LV_PART_MAIN));
    /* the press spring overshoots by a pixel: the nearer set, centred */
    const lv_image_dsc_t *il, *im, *ir;
    if (lv_area_get_height(&cc) >= 57) {
        il = &ui_img_plate_l, im = &ui_img_plate_mid, ir = &ui_img_plate_r;
    } else {
        il = &ui_img_plate_p_l, im = &ui_img_plate_p_mid, ir = &ui_img_plate_p_r;
    }
    cc.y1 += (lv_area_get_height(&cc) - (int32_t)il->header.h) / 2;
    cc.y2 = cc.y1 + il->header.h - 1;
    const lv_area_t *c = &cc;
    int32_t cap = il->header.w;
    if (lv_area_get_width(c) < 2 * cap) return;

    lv_draw_image_dsc_t d;
    lv_draw_image_dsc_init(&d);
    d.opa = opa;
    lv_area_t a = { c->x1, c->y1, c->x1 + cap - 1, c->y2 };
    d.src = il;
    lv_draw_image(layer, &d, &a);
    a = (lv_area_t){ c->x2 - cap + 1, c->y1, c->x2, c->y2 };
    d.src = ir;
    lv_draw_image(layer, &d, &a);

    /* the centre: one tile repeated (as lv_image's LV_IMAGE_ALIGN_TILE) */
    lv_area_t mid = { c->x1 + cap, c->y1, c->x2 - cap, c->y2 };
    lv_area_t clip_ori = layer->_clip_area;
    if (lv_area_intersect(&layer->_clip_area, &clip_ori, &mid)) {
        int32_t tw = im->header.w;
        int32_t x0 = mid.x1 + ((layer->_clip_area.x1 - mid.x1) / tw) * tw;
        d.src = im;
        d.image_area = (lv_area_t){ x0, c->y1, x0 + tw - 1, c->y2 };
        d.tile = 1;
        lv_area_t to = layer->_clip_area;
        lv_draw_image(layer, &d, &to);
    }
    layer->_clip_area = clip_ori;
}

lv_obj_t *ui_plate(lv_obj_t *parent, const char *text, lv_event_cb_t cb, void *user)
{
    static const lv_style_prop_t fade_props[] = {
        LV_STYLE_BG_OPA, LV_STYLE_BORDER_OPA, LV_STYLE_SHADOW_OPA, LV_STYLE_TEXT_COLOR, 0 };
    static const lv_style_prop_t press_props[] = { LV_STYLE_TRANSFORM_WIDTH, LV_STYLE_TRANSFORM_HEIGHT, 0 };
    static lv_style_transition_dsc_t fade, press;
    static bool init;
    if (!init) {
        /* background, color and shadow: 220 ms ease; the press: the press spring */
        lv_style_transition_dsc_init(&fade, fade_props, lv_anim_path_ease_in_out, ui_ms(220), 0, NULL);
        ui_spring_transition(&press, press_props, UI_SPRING_PRESS);
        init = true;
    }
    lv_obj_t *p = plate_base(parent, text, cb, user);
    lv_obj_add_event_cb(p, plate_draw, LV_EVENT_DRAW_MAIN, NULL);
    lv_obj_set_style_bg_color(p, UI_COL(UI_C_SURFACE), 0);
    lv_obj_set_style_bg_opa(p, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(p, 2, 0);
    lv_obj_set_style_border_color(p, UI_COL(UI_C_BORDER_DISABLED), 0);
    lv_obj_set_style_border_opa(p, LV_OPA_TRANSP, 0);
    /* 0 8px 24px rgba(212,175,55,.22) */
    lv_obj_set_style_shadow_color(p, UI_COL(UI_C_ACC), 0);
    lv_obj_set_style_shadow_opa(p, 56, 0);
    lv_obj_set_style_shadow_width(p, 24, 0);
    lv_obj_set_style_shadow_offset_y(p, 8, 0);
    lv_obj_set_style_transition(p, &press, 0);
    /* pressed: scale(.97), 432 x 58 to 419 x 56. LVGL's transform_scale
     * draws through a layer that darkens the gold shadow below the
     * background; transform_width/height shrink the drawing itself. */
    lv_obj_set_style_transform_width(p, -6, LV_STATE_PRESSED);
    lv_obj_set_style_transform_height(p, -1, LV_STATE_PRESSED);
    lv_obj_set_style_transition(p, &press, LV_STATE_PRESSED);
    /* disabled: #161618, 2px #2A2A2D border, #5C5C62 text, no shadow, no press */
    lv_obj_set_style_bg_opa(p, LV_OPA_COVER, LV_STATE_DISABLED);
    lv_obj_set_style_border_opa(p, LV_OPA_COVER, LV_STATE_DISABLED);
    lv_obj_set_style_shadow_opa(p, LV_OPA_TRANSP, LV_STATE_DISABLED);
    lv_obj_set_style_text_color(p, UI_COL(UI_C_TEXT_DISABLED), LV_STATE_DISABLED);
    lv_obj_set_style_transform_width(p, 0, LV_STATE_DISABLED | LV_STATE_PRESSED);
    lv_obj_set_style_transform_height(p, 0, LV_STATE_DISABLED | LV_STATE_PRESSED);
    lv_obj_set_style_transition(p, &fade, LV_STATE_DISABLED);
    return p;
}

void ui_plate_arrow(lv_obj_t *plate)
{
    /* PushReference: an 18 px arrow after the label, gap 10 */
    lv_obj_t *row = lv_obj_get_child(plate, 0);
    lv_obj_t *a = lv_image_create(row);
    lv_image_set_src(a, lv_obj_has_state(plate, LV_STATE_DISABLED) ? &ui_img_plate_arrow_off : &ui_img_plate_arrow);
}

void ui_plate_set_enabled(lv_obj_t *plate, bool on)
{
    if (on) lv_obj_remove_state(plate, LV_STATE_DISABLED);
    else lv_obj_add_state(plate, LV_STATE_DISABLED);
    lv_obj_t *a = lv_obj_get_child(lv_obj_get_child(plate, 0), 1);
    if (a) lv_image_set_src(a, on ? &ui_img_plate_arrow : &ui_img_plate_arrow_off);
}

void ui_plate_set_text(lv_obj_t *plate, const char *text)
{
    lv_obj_t *l = lv_obj_get_child(lv_obj_get_child(plate, 0), 0);
    if (l) lv_label_set_text(l, text);
}

lv_obj_t *ui_plate_outline(lv_obj_t *parent, const char *text, lv_event_cb_t cb, void *user)
{
    lv_obj_t *p = plate_base(parent, text, cb, user);
    lv_obj_set_style_border_width(p, 2, 0);
    lv_obj_set_style_border_color(p, UI_COL(UI_C_ACC_BORDER), 0);
    lv_obj_set_style_bg_color(p, UI_COL(UI_C_SURFACE), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(p, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_obj_set_style_opa(p, LV_OPA_40, LV_STATE_DISABLED);
    lv_obj_set_style_text_color(p, UI_COL(UI_C_ACC), 0);
    return p;
}

lv_obj_t *ui_step_dots(lv_obj_t *parent, int n, int active)
{
    lv_obj_t *row = ui_box(parent);
    lv_obj_set_ignore_layout(row, true);
    lv_obj_set_size(row, LV_SIZE_CONTENT, 8);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(row, UI_SPACE_2, 0);
    lv_obj_align(row, LV_ALIGN_BOTTOM_MID, 0, -110);
    for (int i = 0; i < n; i++) {
        lv_obj_t *d = ui_box(row);
        lv_obj_set_size(d, i == active ? 24 : 8, 8);
        lv_obj_set_style_radius(d, 4, 0);
        lv_obj_set_style_bg_opa(d, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(d, UI_COL(i == active ? UI_C_ACC : UI_C_ACC_SURFACE), 0);
    }
    return row;
}

/* Phone 17b addendum (Sascha, 2026-12-08): Back is at the top left again
 * in the look of variant D, never the small 22 px chevron of before */
lv_obj_t *ui_back_button(lv_obj_t *parent, lv_event_cb_t cb, void *user)
{
    lv_obj_t *b = lv_image_create(parent);
    lv_image_set_src(b, &ui_img_go_back);
    lv_obj_set_size(b, 60, 60);
    lv_obj_set_clickable(b, true);
    /* a finger needn't hit the chevron: 24 px more on every side (108 x
     * 108; Sascha: Back reacted only to an exact press) */
    lv_obj_set_ext_click_area(b, 24);
    lv_obj_set_style_image_opa(b, LV_OPA_50, LV_STATE_PRESSED);
    if (cb) lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, user);
    return b;
}

lv_obj_t *ui_topbar(lv_obj_t *parent, const char *title, lv_event_cb_t back_cb, void *user)
{
    lv_obj_t *t = ui_box(parent);
    lv_obj_set_size(t, UI_W, UI_TOPBAR_H);
    lv_obj_set_pos(t, 0, 0);
    lv_obj_set_ignore_layout(t, true);
    lv_obj_set_style_bg_color(t, UI_COL(UI_C_BACKGROUND), 0);
    lv_obj_set_style_bg_opa(t, LV_OPA_COVER, 0);
    lv_obj_set_style_border_side(t, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_width(t, 1, 0);
    lv_obj_set_style_border_color(t, UI_COL(UI_C_LINE), 0);
    /* Back's chevron where the old one was (its centre 40 px from the
     * left), vertically centred on the title row */
    lv_obj_t *b = ui_back_button(t, back_cb, user);
    lv_obj_align(b, LV_ALIGN_LEFT_MID, 10, 0);
    lv_obj_t *h = ui_label(t, UI_F_TITLE, UI_C_TEXT, 28, title);
    lv_obj_set_width(h, UI_W - 2 * (UI_SPACE_4 + 48 + UI_SPACE_2));
    ui_label_one_line(h);
    lv_obj_set_style_text_align(h, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(h);
    return t;
}

/* ---- segment control ---- */

static void seg_paint(lv_obj_t *seg)
{
    int sel = (int)(intptr_t)lv_obj_get_user_data(seg);
    uint32_t n = lv_obj_get_child_count(seg);
    for (uint32_t i = 0; i < n; i++) {
        lv_obj_t *b = lv_obj_get_child(seg, i);
        bool on = (int)i == sel;
        lv_obj_set_style_bg_opa(b, on ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        lv_obj_set_style_text_color(lv_obj_get_child(b, 0),
                                    UI_COL(on ? UI_C_ON_GOLD : UI_C_TEXT_SECONDARY_STRONG), 0);
    }
}

static void seg_clicked(lv_event_t *e)
{
    lv_obj_t *b = lv_event_get_current_target(e);
    lv_obj_t *seg = lv_obj_get_parent(b);
    int idx = (int)lv_obj_get_index(b);
    if ((int)(intptr_t)lv_obj_get_user_data(seg) == idx) return;
    lv_obj_set_user_data(seg, (void *)(intptr_t)idx);
    seg_paint(seg);
    lv_obj_send_event(seg, LV_EVENT_VALUE_CHANGED, NULL);
}

lv_obj_t *ui_segment(lv_obj_t *parent, const char *const *labels, int n, int sel, lv_event_cb_t cb, void *user)
{
    lv_obj_t *s = ui_box(parent);
    lv_obj_set_height(s, 44 + 8);
    lv_obj_set_style_pad_all(s, 4, 0);
    lv_obj_set_style_pad_column(s, 4, 0);
    lv_obj_set_style_radius(s, UI_RADIUS_PILL, 0);
    lv_obj_set_style_bg_color(s, UI_COL(UI_C_SURFACE), 0);
    lv_obj_set_style_bg_opa(s, LV_OPA_COVER, 0);
    lv_obj_set_flex_flow(s, LV_FLEX_FLOW_ROW);
    for (int i = 0; i < n; i++) {
        lv_obj_t *b = ui_box(s);
        lv_obj_set_clickable(b, true);
        lv_obj_set_height(b, 44);
        lv_obj_set_flex_grow(b, 1);
        lv_obj_set_style_radius(b, UI_RADIUS_PILL, 0);
        lv_obj_set_style_bg_color(b, UI_COL(UI_C_ACC), 0);
        lv_obj_t *l = ui_label(b, UI_F_LABEL, UI_C_TEXT_SECONDARY_STRONG, 0, labels[i]);
        lv_obj_center(l);
        lv_obj_add_event_cb(b, seg_clicked, LV_EVENT_CLICKED, NULL);
    }
    lv_obj_set_user_data(s, (void *)(intptr_t)sel);
    seg_paint(s);
    if (cb) lv_obj_add_event_cb(s, cb, LV_EVENT_VALUE_CHANGED, user);
    return s;
}

int ui_segment_get(lv_obj_t *seg)
{
    return (int)(intptr_t)lv_obj_get_user_data(seg);
}

void ui_segment_set(lv_obj_t *seg, int sel)
{
    lv_obj_set_user_data(seg, (void *)(intptr_t)sel);
    seg_paint(seg);
}

/* ---- the switch (Settings.dc.html .sw): 52 x 32, knob 26 ---- */

void ui_switch_set(lv_obj_t *sw, bool on)
{
    lv_obj_set_style_bg_color(sw, UI_COL(on ? UI_C_ACC : UI_C_KEY), 0);
    lv_obj_t *k = lv_obj_get_child(sw, 0);
    lv_obj_set_style_bg_color(k, UI_COL(on ? UI_C_ON_GOLD : UI_C_TEXT_SECONDARY), 0);
    lv_obj_align(k, on ? LV_ALIGN_RIGHT_MID : LV_ALIGN_LEFT_MID, on ? -3 : 3, 0);
}

lv_obj_t *ui_switch(lv_obj_t *parent, bool on)
{
    lv_obj_t *sw = ui_box(parent);
    lv_obj_set_size(sw, 52, 32);
    lv_obj_set_style_radius(sw, 16, 0);
    lv_obj_set_style_bg_opa(sw, LV_OPA_COVER, 0);
    lv_obj_t *k = ui_box(sw);
    lv_obj_set_size(k, 26, 26);
    lv_obj_set_style_radius(k, 13, 0);
    lv_obj_set_style_bg_opa(k, LV_OPA_COVER, 0);
    ui_switch_set(sw, on);
    return sw;
}

/* ---- cards ---- */

lv_obj_t *ui_card(lv_obj_t *parent)
{
    lv_obj_t *c = ui_box(parent);
    lv_obj_set_width(c, lv_pct(100));
    lv_obj_set_height(c, LV_SIZE_CONTENT);
    lv_obj_set_style_radius(c, UI_RADIUS_CARD, 0);
    lv_obj_set_style_bg_color(c, UI_COL(UI_C_SURFACE), 0);
    lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
    lv_obj_set_style_clip_corner(c, false, 0);
    lv_obj_set_flex_flow(c, LV_FLEX_FLOW_COLUMN);
    return c;
}

void ui_style_pressable(lv_obj_t *obj, uint32_t pressed_bg)
{
    lv_obj_set_clickable(obj, true);
    lv_obj_set_style_bg_color(obj, UI_COL(pressed_bg), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, LV_STATE_PRESSED);
}

lv_obj_t *ui_card_row(lv_obj_t *card, const lv_image_dsc_t *icon, const char *title, const char *subtitle,
                      bool chevron, lv_obj_t **sub)
{
    bool first = lv_obj_get_child_count(card) == 0;
    lv_obj_t *r = ui_box(card);
    lv_obj_set_width(r, lv_pct(100));
    lv_obj_set_height(r, LV_SIZE_CONTENT);
    lv_obj_set_style_min_height(r, 72, 0);
    lv_obj_set_style_pad_hor(r, UI_SPACE_4, 0);
    lv_obj_set_style_pad_ver(r, UI_SPACE_3, 0);
    lv_obj_set_style_pad_column(r, 14, 0);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    ui_overflow(r, 16);            /* the icon glow */
    if (!first) {
        lv_obj_set_style_border_side(r, LV_BORDER_SIDE_TOP, 0);
        lv_obj_set_style_border_width(r, 1, 0);
        lv_obj_set_style_border_color(r, UI_COL(UI_C_LINE), 0);
    }
    if (icon) ui_icon(r, icon, 44);
    lv_obj_t *col = ui_box(r);
    lv_obj_set_flex_grow(col, 1);
    lv_obj_set_height(col, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col, 3, 0);
    lv_obj_t *t = ui_label(col, UI_F_ROW, UI_C_TEXT, 22, title);
    lv_obj_set_width(t, lv_pct(100));
    ui_label_one_line(t);
    lv_obj_t *s = NULL;
    if (subtitle) {
        s = ui_label(col, UI_F_SUB, UI_C_TEXT_SECONDARY, 19, subtitle);
        lv_obj_set_width(s, lv_pct(100));
        ui_label_one_line(s);
    }
    if (sub) *sub = s;
    if (chevron) {
        lv_obj_t *c = lv_image_create(r);
        lv_image_set_src(c, &ui_img_chevron_row);
    }
    return r;
}

lv_obj_t *ui_cap(lv_obj_t *parent, const char *text)
{
    /* .cap is upper case (text-transform): ASCII and the Latin-1 letters */
    char up[64];
    size_t n = 0;
    for (const unsigned char *c = (const unsigned char *)text; *c && n + 2 < sizeof(up); c++) {
        if (c[0] == 0xC3 && c[1] >= 0xA0 && c[1] <= 0xBE && c[1] != 0xB7) {
            up[n++] = (char)0xC3;
            up[n++] = (char)(c[1] - 0x20);
            c++;
        } else {
            up[n++] = (char)((*c >= 'a' && *c <= 'z') ? *c - 32 : *c);
        }
    }
    up[n] = '\0';
    lv_obj_t *l = ui_label(parent, UI_F_CAP, UI_C_TEXT_SECONDARY, 16, up);
    lv_obj_set_style_text_letter_space(l, 2, 0);       /* 1.6 px, rounded */
    lv_obj_set_style_pad_hor(l, UI_SPACE_1, 0);
    return l;
}

void ui_initial_of(const char *name, char *out, size_t cap)
{
    if (cap < 2) return;
    const unsigned char *s = (const unsigned char *)(name ? name : "");
    while (*s == ' ') s++;
    if (!*s) {
        strncpy(out, "?", cap);
        return;
    }
    if (*s < 0x80) {
        out[0] = (char)toupper(*s);
        out[1] = '\0';
        return;
    }
    /* two-byte Latin-1 range: upper case of à..þ is À..Þ (not ÷, ß stays) */
    if ((s[0] == 0xC3) && s[1] >= 0xA0 && s[1] <= 0xBE && s[1] != 0xB7 && cap >= 3) {
        out[0] = (char)0xC3;
        out[1] = (char)(s[1] - 0x20);
        out[2] = '\0';
        return;
    }
    size_t n = 1;
    while (s[n] && (s[n] & 0xC0) == 0x80 && n < 4) n++;
    if (n >= cap) n = cap - 1;
    memcpy(out, s, n);
    out[n] = '\0';
}

lv_obj_t *ui_initial(lv_obj_t *parent, const char *name, int size, const lv_font_t *font)
{
    lv_obj_t *c = ui_box(parent);
    lv_obj_set_size(c, size, size);
    lv_obj_set_style_radius(c, UI_RADIUS_PILL, 0);
    lv_obj_set_style_bg_color(c, UI_COL(UI_C_ACC_SURFACE), 0);
    lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
    char ini[8];
    ui_initial_of(name, ini, sizeof(ini));
    lv_obj_t *l = ui_label(c, font, UI_C_ACC, 0, ini);
    lv_obj_center(l);
    return c;
}

lv_obj_t *ui_hline(lv_obj_t *parent, int w)
{
    lv_obj_t *l = ui_box(parent);
    lv_obj_set_size(l, w, 1);
    lv_obj_set_style_bg_color(l, UI_COL(UI_C_LINE), 0);
    lv_obj_set_style_bg_opa(l, LV_OPA_COVER, 0);
    return l;
}

/* Template release 1, section 1: a soft line, 1 u,
 * linear-gradient(90deg, transparent, #26262A 20%, #26262A 80%, transparent) */
lv_obj_t *ui_soft_line(lv_obj_t *parent, int32_t x, int32_t y, int32_t w)
{
    /* three parts: fading in over 20 %, solid, fading out over 20 % */
    lv_obj_t *l = ui_box(parent);
    lv_obj_set_size(l, w, 1);
    lv_obj_set_pos(l, x, y);
    lv_obj_set_clickable(l, false);
    int32_t f = w / 5;
    int32_t xs[3] = { 0, f, w - f }, ws[3] = { f, w - 2 * f, f };
    for (int i = 0; i < 3; i++) {
        lv_obj_t *p = ui_box(l);
        lv_obj_set_size(p, ws[i], 1);
        lv_obj_set_pos(p, xs[i], 0);
        lv_obj_set_style_bg_color(p, UI_COL(0x26262A), 0);
        lv_obj_set_style_bg_opa(p, LV_OPA_COVER, 0);
        if (i != 1) {
            lv_obj_set_style_bg_grad_color(p, UI_COL(0x26262A), 0);
            lv_obj_set_style_bg_grad_dir(p, LV_GRAD_DIR_HOR, 0);
            lv_obj_set_style_bg_main_opa(p, i == 0 ? LV_OPA_TRANSP : LV_OPA_COVER, 0);
            lv_obj_set_style_bg_grad_opa(p, i == 0 ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        }
    }
    return l;
}

/* ---- toast ---- */

static lv_obj_t *s_toast;

static void toast_gone(lv_timer_t *t)
{
    (void)t;
    if (s_toast) lv_obj_delete(s_toast);
    s_toast = NULL;
}

void ui_toast_clear(void)
{
    toast_gone(NULL);
}

void ui_toast(const char *text)
{
    static lv_timer_t *timer;
    if (s_toast) lv_obj_delete(s_toast);
    s_toast = ui_box(lv_screen_active());
    lv_obj_set_floating(s_toast, true);
    lv_obj_set_size(s_toast, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_max_width(s_toast, UI_W - 2 * UI_SPACE_6, 0);
    lv_obj_set_style_pad_hor(s_toast, UI_SPACE_5, 0);
    lv_obj_set_style_pad_ver(s_toast, UI_SPACE_3, 0);
    lv_obj_set_style_radius(s_toast, UI_RADIUS_PILL, 0);
    lv_obj_set_style_bg_color(s_toast, UI_COL(UI_C_SURFACE), 0);
    lv_obj_set_style_bg_opa(s_toast, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_toast, 2, 0);
    lv_obj_set_style_border_color(s_toast, UI_COL(UI_C_ACC_BORDER), 0);
    lv_obj_t *l = ui_label(s_toast, UI_F_SUB, UI_C_TEXT, 19, text);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(s_toast, LV_ALIGN_TOP_MID, 0, UI_TOPBAR_H + UI_SPACE_3);
    if (!timer) {
        timer = lv_timer_create(toast_gone, 2500, NULL);
    }
    lv_timer_set_repeat_count(timer, 1);
    lv_timer_reset(timer);
    lv_timer_resume(timer);
    lv_timer_set_auto_delete(timer, false);
}

/* ======================================================================
 * accent swatches (Phone 17: Setup2bColour, SettingsAppearance)
 * ====================================================================*/

static const lv_image_dsc_t *const SWATCH_64[UI_ACCENT_COUNT] = {
    &ui_img_swatch_0_64, &ui_img_swatch_1_64, &ui_img_swatch_2_64, &ui_img_swatch_3_64, &ui_img_swatch_4_64,
    &ui_img_swatch_5_64, &ui_img_swatch_6_64, &ui_img_swatch_7_64, &ui_img_swatch_8_64,
};
static const lv_image_dsc_t *const SWATCH_56[UI_ACCENT_COUNT] = {
    &ui_img_swatch_0_56, &ui_img_swatch_1_56, &ui_img_swatch_2_56, &ui_img_swatch_3_56, &ui_img_swatch_4_56,
    &ui_img_swatch_5_56, &ui_img_swatch_6_56, &ui_img_swatch_7_56, &ui_img_swatch_8_56,
};

/* one swatch's look: chosen (box-shadow 0 0 0 3px #0A0A0B, 0 0 0 6px
 * accent, 0 0 22px accent .45; check; label 600 #F2F2F2) or not */
static void swatch_paint(lv_obj_t *cell, bool on)
{
    lv_obj_t *ring = lv_obj_get_child(cell, 0);
    lv_obj_t *check = lv_obj_get_child(ring, 1);
    lv_obj_t *lbl = lv_obj_get_child(cell, 1);
    lv_obj_set_style_bg_opa(ring, on ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(ring, on ? 3 : 0, 0);
    lv_obj_set_style_border_color(ring, UI_COL(UI_C_ACC), 0);
    lv_obj_set_style_shadow_width(ring, on ? 22 : 0, 0);
    lv_obj_set_style_shadow_color(ring, UI_COL(UI_C_ACC), 0);
    lv_obj_set_style_shadow_opa(ring, on ? 115 : LV_OPA_TRANSP, 0);
    lv_obj_set_hidden(check, !on);
    lv_obj_set_style_text_font(lbl, on ? &ui_font_inter_600_14 : &ui_font_inter_400_14, 0);
    lv_obj_set_style_text_color(lbl, UI_COL(on ? UI_C_TEXT : UI_C_TEXT_SECONDARY), 0);
}

lv_obj_t *ui_accent_grid(lv_obj_t *parent, int px, int row_gap, int sel, lv_event_cb_t cb, void *user)
{
    static const ui_str_t names[UI_ACCENT_COUNT] = {
        S_COL_GOLD, S_COL_AMBER, S_COL_CORAL, S_COL_ROSE, S_COL_VIOLET, S_COL_BLUE, S_COL_TEAL, S_COL_GREEN,
        S_COL_SILVER,
    };
    lv_obj_t *g = ui_box(parent);
    lv_obj_set_size(g, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(g, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_flex_align(g, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(g, row_gap, 0);
    ui_overflow(g, 30);
    for (int i = 0; i < UI_ACCENT_COUNT; i++) {
        lv_obj_t *cell = ui_box(g);
        lv_obj_set_size(cell, lv_pct(33), LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(cell, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(cell, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        /* gap 10 from the swatch; the ring box is 6 px larger on each side */
        lv_obj_set_style_pad_row(cell, 4, 0);
        ui_overflow(cell, 30);
        lv_obj_t *ring = ui_box(cell);
        lv_obj_set_size(ring, px + 12, px + 12);
        lv_obj_set_style_radius(ring, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(ring, UI_COL(UI_C_BACKGROUND), 0);
        lv_obj_set_clickable(ring, true);
        lv_obj_set_ext_click_area(ring, 8);
        lv_obj_set_user_data(ring, (void *)(intptr_t)i);
        if (cb) lv_obj_add_event_cb(ring, cb, LV_EVENT_CLICKED, user);
        lv_obj_t *sw = lv_image_create(ring);
        lv_image_set_src(sw, px >= 64 ? SWATCH_64[i] : SWATCH_56[i]);
        lv_obj_set_clickable(sw, false);
        lv_obj_center(sw);
        lv_obj_t *ck = lv_image_create(ring);
        lv_image_set_src(ck, &ui_img_check_dark_26);
        lv_obj_set_clickable(ck, false);
        lv_obj_center(ck);
        ui_label(cell, &ui_font_inter_400_14, UI_C_TEXT_SECONDARY, 18, ui_str(names[i]));
        swatch_paint(cell, i == sel);
    }
    return g;
}

int ui_accent_grid_index(lv_event_t *e)
{
    return (int)(intptr_t)lv_obj_get_user_data(lv_event_get_current_target(e));
}

void ui_accent_grid_set(lv_obj_t *grid, int sel)
{
    for (int i = 0; i < UI_ACCENT_COUNT && grid; i++) swatch_paint(lv_obj_get_child(grid, i), i == sel);
}

const char *ui_accent_name(int i)
{
    static const ui_str_t names[UI_ACCENT_COUNT] = {
        S_COL_GOLD, S_COL_AMBER, S_COL_CORAL, S_COL_ROSE, S_COL_VIOLET, S_COL_BLUE, S_COL_TEAL, S_COL_GREEN,
        S_COL_SILVER,
    };
    return ui_str(names[i >= 0 && i < UI_ACCENT_COUNT ? i : 0]);
}
