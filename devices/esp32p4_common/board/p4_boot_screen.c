/**
 * SimpleGo - p4_boot_screen.c
 * Boot screen of the ESP32-P4 board: the SimpleGo mark in gold, centred
 * on black. No text, no other UI (the SimpleGo Phone UI is designed in
 * Claude Design first and comes in a later step).
 *
 * The mark is media/simplego-mark-gold.svg (viewBox 400 x 400), drawn
 * with LVGL circles at the same geometry, so it needs no image asset:
 *   gold disc r 200 at (200,200) with a black disc r 185 on it (a ring
 *   15 wide), three gold dots r 33 at (117.5,142.5), (282.5,142.5) and
 *   (200,277.5), colour #d4af37.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "p4_boot_screen.h"
#include "esp_lvgl_port.h"
#include "lvgl.h"

#define MARK_GOLD      0xD4AF37
#define MARK_SIZE      240                       /* px, the SVG's 400 units */
#define SVG(v)         ((int)((v) * MARK_SIZE / 400.0f + 0.5f))
#define SVG_OFS(v)     ((int)(((v) - 200.0f) * MARK_SIZE / 400.0f + ((v) >= 200.0f ? 0.5f : -0.5f)))

static lv_obj_t *circle(lv_obj_t *parent, int diameter, lv_color_t fill)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, diameter, diameter);
    lv_obj_set_style_radius(o, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, fill, 0);
    lv_obj_set_scrollable(o, false);
    lv_obj_set_clickable(o, false);
    return o;
}

static void dot(lv_obj_t *mark, float cx, float cy)
{
    lv_obj_t *d = circle(mark, SVG(2 * 33), lv_color_hex(MARK_GOLD));
    lv_obj_align(d, LV_ALIGN_CENTER, SVG_OFS(cx), SVG_OFS(cy));
}

void p4_boot_screen_show(void)
{
    lvgl_port_lock(0);
    lv_obj_t *scr = lv_screen_active();
    lv_obj_clean(scr);
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(scr, false);

    /* ring: black disc with a gold border of 15 units */
    lv_obj_t *mark = circle(scr, MARK_SIZE, lv_color_black());
    lv_obj_set_style_border_color(mark, lv_color_hex(MARK_GOLD), 0);
    lv_obj_set_style_border_width(mark, SVG(200 - 185), 0);
    lv_obj_set_style_border_opa(mark, LV_OPA_COVER, 0);
    lv_obj_center(mark);

    dot(mark, 117.5f, 142.5f);
    dot(mark, 282.5f, 142.5f);
    dot(mark, 200.0f, 277.5f);
    lvgl_port_unlock();
}
