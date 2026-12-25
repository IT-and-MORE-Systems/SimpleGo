/**
 * SimpleGo - ui_scan.c
 * Scan.dc.html: scan a code (push GO right, or the menu's scan tile).
 *
 * The P4 has no camera yet, so the page says so and points to the
 * one-time link. It is a GO page: the dock stays, without chevrons, and
 * a tap on GO closes it (ui_go_gesture). Back at the top left closes it
 * too (Sascha, after Phone 17b's addendum), in a header with the title
 * as on the one-time link page (Phone 17c).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_screens.h"
#include <math.h>
#include "esp_cache.h"
#include "misc/cache/instance/lv_image_cache.h"    /* lv_image_cache_drop */

#define FRAME       300
#define CORNER      52
#define CORNER_W    3
#define CORNER_R    20
#define DOCK_H      UI_DOCK_H

static lv_obj_t *corner(lv_obj_t *frame, lv_align_t align, lv_border_side_t sides)
{
    lv_obj_t *c = ui_box(frame);
    lv_obj_set_size(c, CORNER, CORNER);
    lv_obj_align(c, align, 0, 0);
    lv_obj_set_style_border_width(c, CORNER_W, 0);
    lv_obj_set_style_border_color(c, UI_COL(UI_C_ACC), 0);
    lv_obj_set_style_border_opa(c, LV_OPA_COVER, 0);
    lv_obj_set_style_border_side(c, sides, 0);
    lv_obj_set_style_radius(c, CORNER_R, 0);
    return c;
}

/* Scan.dc.html's ground: radial-gradient(90% 60% at 50% 45%, #16140D 0%,
 * #050506 70%) over the 480 x 800 artboard, down to the dock. Drawn into
 * PSRAM when the page is built (RGB888; as an image it took 1 MB of flash)
 * and freed when it goes (Phone 17b: kept, its 1 MB stayed taken until a
 * restart). */
#define GROUND_H    (UI_H - DOCK_H)

static lv_draw_buf_t *s_ground;

static void ground_gone(lv_event_t *e)
{
    (void)e;
    if (!s_ground) return;
    lv_image_cache_drop(s_ground);
    lv_draw_buf_destroy(s_ground);
    s_ground = NULL;
}

static const lv_draw_buf_t *ground(void)
{
    if (s_ground) return s_ground;
    lv_draw_buf_t *g = lv_draw_buf_create(UI_W, GROUND_H, LV_COLOR_FORMAT_RGB888, LV_STRIDE_AUTO);
    if (!g) return NULL;
    static const float c0[3] = { 0x0D, 0x14, 0x16 }, c1[3] = { 0x06, 0x05, 0x05 };    /* blue, green, red */
    for (int32_t y = 0; y < GROUND_H; y++) {
        uint8_t *row = g->data + (size_t)y * g->header.stride;
        float dy = ((float)y + 0.5f - 360.0f) / 480.0f;
        for (int32_t x = 0; x < UI_W; x++) {
            float dx = ((float)x + 0.5f - 240.0f) / 432.0f;
            float a = 1.0f - sqrtf(dx * dx + dy * dy) / 0.70f;
            if (a < 0.0f) a = 0.0f;
            for (int k = 0; k < 3; k++) row[x * 3 + k] = (uint8_t)(c1[k] + (c0[k] - c1[k]) * a + 0.5f);
        }
    }
    /* the PPA may draw it */
    esp_cache_msync(g->data, g->data_size, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
    s_ground = g;
    return g;
}

static void back(lv_event_t *e)
{
    (void)e;
    ui_nav_pop();
}

static void scan_build(ui_page_t *p)
{
    lv_obj_set_style_bg_color(p->root, UI_COL(UI_C_DIM), 0);
    lv_obj_t *g = lv_image_create(p->root);
    lv_image_set_src(g, ground());
    lv_obj_set_pos(g, 0, 0);
    lv_obj_set_clickable(g, false);
    lv_obj_add_event_cb(g, ground_gone, LV_EVENT_DELETE, NULL);

    lv_obj_t *col = ui_box(p->root);
    lv_obj_set_size(col, UI_W, UI_H - DOCK_H);
    lv_obj_set_pos(col, 0, 0);
    lv_obj_set_style_pad_hor(col, 24, 0);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(col, 28, 0);
    ui_overflow(col, 32);

    /* Phone 17c (Sascha): the title sits in the header; here, in the old
     * title's slot, a hint in secondary text, one line in both languages.
     * The slot keeps its 30 px, the text at its foot, so the frame stays
     * where it was */
    lv_obj_t *title = ui_label(col, UI_F_SUB, UI_C_TEXT_SECONDARY, 19, ui_str(S_SCAN_HINT));
    lv_obj_set_style_text_align(title, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_pad_top(title, 30 - 19, 0);

    lv_obj_t *frame = ui_box(col);
    lv_obj_set_size(frame, FRAME, FRAME);
    ui_overflow(frame, 16);
    lv_obj_t *c[4] = {
        corner(frame, LV_ALIGN_TOP_LEFT, LV_BORDER_SIDE_LEFT | LV_BORDER_SIDE_TOP),
        corner(frame, LV_ALIGN_TOP_RIGHT, LV_BORDER_SIDE_RIGHT | LV_BORDER_SIDE_TOP),
        corner(frame, LV_ALIGN_BOTTOM_LEFT, LV_BORDER_SIDE_LEFT | LV_BORDER_SIDE_BOTTOM),
        corner(frame, LV_ALIGN_BOTTOM_RIGHT, LV_BORDER_SIDE_RIGHT | LV_BORDER_SIDE_BOTTOM),
    };
    lv_obj_t *in = ui_box(frame);
    lv_obj_set_size(in, FRAME, FRAME);
    lv_obj_set_flex_flow(in, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(in, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(in, 16, 0);
    ui_overflow(in, 16);
    lv_obj_t *icon = ui_icon(in, &ui_img_lr_camera_64, 64);
    lv_obj_t *cam = ui_label_center(in, &ui_font_sg_600_20, UI_C_TEXT, 26, FRAME, ui_str(S_SCAN_CAMERA));

    lv_obj_t *text = ui_label_center(col, UI_F_BODY_S, UI_C_TEXT_SECONDARY, 21, UI_W - 48, ui_str(S_SCAN_TEXT));

    /* Phone 17c (Sascha): the header of the one-time link page, Back at
     * the top left and the title centred ("Scan QR") */
    ui_topbar(p->root, ui_str(S_SCAN_QR), back, NULL);

    ui_nav_rise(p, title, 80, UI_RISE_ITEM);
    /* the frame rises as one, in its parts: as one element it would be a
     * 300 x 300 picture, nearly all of it clear, blended every frame */
    for (int i = 0; i < 4; i++) ui_nav_rise(p, c[i], 130, UI_RISE_ITEM);
    ui_nav_rise(p, icon, 130, UI_RISE_ITEM);
    ui_nav_rise(p, cam, 130, UI_RISE_ITEM);
    ui_nav_rise(p, text, 180, UI_RISE_ITEM);
}

const ui_page_def_t ui_pg_scan = {
    .name = "scan",
    .build = scan_build,
    .go = UI_GO_CLOSE,
};
