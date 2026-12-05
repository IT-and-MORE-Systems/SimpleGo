/**
 * SimpleGo - ui_scan.c
 * Scan.dc.html: scan a code (push GO right, or the menu's scan tile).
 *
 * The P4 has no camera yet, so the page says so and points to the
 * one-time link. It is a GO page: the dock stays, without chevrons, and
 * a tap on GO closes it (ui_go_gesture).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_screens.h"

#define FRAME       300
#define CORNER      52
#define CORNER_W    3
#define CORNER_R    20
#define DOCK_H      104

static void corner(lv_obj_t *frame, lv_align_t align, lv_border_side_t sides)
{
    lv_obj_t *c = ui_box(frame);
    lv_obj_set_size(c, CORNER, CORNER);
    lv_obj_align(c, align, 0, 0);
    lv_obj_set_style_border_width(c, CORNER_W, 0);
    lv_obj_set_style_border_color(c, UI_COL(UI_C_GOLD), 0);
    lv_obj_set_style_border_opa(c, LV_OPA_COVER, 0);
    lv_obj_set_style_border_side(c, sides, 0);
    lv_obj_set_style_radius(c, CORNER_R, 0);
}

static void scan_build(ui_page_t *p)
{
    lv_obj_set_style_bg_color(p->root, UI_COL(UI_C_DIM), 0);
    /* radial-gradient(90% 60% at 50% 45%, #16140D 0%, #050506 70%),
     * pre-rendered and dithered (gen_ui_images.py) */
    lv_obj_t *g = lv_image_create(p->root);
    lv_image_set_src(g, &ui_img_scan_ground);
    lv_obj_set_pos(g, 0, 0);
    lv_obj_set_clickable(g, false);

    lv_obj_t *col = ui_box(p->root);
    lv_obj_set_size(col, UI_W, UI_H - DOCK_H);
    lv_obj_set_pos(col, 0, 0);
    lv_obj_set_style_pad_hor(col, 24, 0);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(col, 28, 0);
    ui_overflow(col, 32);

    lv_obj_t *title = ui_label(col, UI_F_SCREEN, UI_C_TEXT, 30, ui_str(S_SCAN_TITLE));
    lv_obj_set_style_text_align(title, LV_TEXT_ALIGN_CENTER, 0);

    lv_obj_t *frame = ui_box(col);
    lv_obj_set_size(frame, FRAME, FRAME);
    ui_overflow(frame, 16);
    corner(frame, LV_ALIGN_TOP_LEFT, LV_BORDER_SIDE_LEFT | LV_BORDER_SIDE_TOP);
    corner(frame, LV_ALIGN_TOP_RIGHT, LV_BORDER_SIDE_RIGHT | LV_BORDER_SIDE_TOP);
    corner(frame, LV_ALIGN_BOTTOM_LEFT, LV_BORDER_SIDE_LEFT | LV_BORDER_SIDE_BOTTOM);
    corner(frame, LV_ALIGN_BOTTOM_RIGHT, LV_BORDER_SIDE_RIGHT | LV_BORDER_SIDE_BOTTOM);
    lv_obj_t *in = ui_box(frame);
    lv_obj_set_size(in, FRAME, FRAME);
    lv_obj_set_flex_flow(in, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(in, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(in, 16, 0);
    ui_overflow(in, 16);
    ui_icon(in, &ui_img_lr_camera_64, 64);
    ui_label_center(in, &ui_font_sg_600_20, UI_C_TEXT, 26, FRAME, ui_str(S_SCAN_CAMERA));

    lv_obj_t *text = ui_label_center(col, UI_F_BODY_S, UI_C_TEXT_SECONDARY, 21, UI_W - 48, ui_str(S_SCAN_TEXT));

    ui_nav_rise(p, title, 80, UI_RISE_ITEM);
    ui_nav_rise(p, frame, 130, UI_RISE_ITEM);
    ui_nav_rise(p, text, 180, UI_RISE_ITEM);
}

const ui_page_def_t ui_pg_scan = {
    .name = "scan",
    .build = scan_build,
    .go = UI_GO_CLOSE,
};
