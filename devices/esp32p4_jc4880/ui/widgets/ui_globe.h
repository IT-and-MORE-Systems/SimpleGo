/**
 * SimpleGo - ui_globe.h
 * The turning violet globe GO shows while Tor connects (Sascha's
 * "SimpleGo Atlas 17"): a 46 x 46 picture of a globe of radius 22.8 px,
 * one turn in 12 s, computed on the device. The picture and its tables
 * (about 100 KB of PSRAM) exist only while it shows.
 *
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef UI_GLOBE_H
#define UI_GLOBE_H

#include <stdbool.h>
#include <stdint.h>
#include "lvgl.h"

#define UI_GLOBE_SIZE   46

/** A hidden image object for the globe on parent. LVGL task. */
lv_obj_t *ui_globe_create(lv_obj_t *parent);
/** Show it (its picture is made) or hide it (the picture is freed).
 *  false: not shown, no memory */
bool ui_globe_show(lv_obj_t *globe, bool on);
/** The globe ms after it started to turn (only while shown) */
void ui_globe_turn(lv_obj_t *globe, int64_t ms);

#endif /* UI_GLOBE_H */
