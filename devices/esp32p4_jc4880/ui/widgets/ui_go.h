/**
 * SimpleGo - ui_go.h
 * The GO dock of Main.dc.html and Menu.dc.html: a solid 104 px dock with
 * a 1 px top line, the 72 px GO button centred 18 px above the bottom
 * edge, and the chevrons of the active push directions.
 *
 * Gestures with a backend in this step: tap (GO menu), push down
 * (search), push left (one-time link). Only the left chevrons are shown:
 * push right (scan) waits for the camera step.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef UI_GO_H
#define UI_GO_H

#include <stdbool.h>
#include "lvgl.h"

typedef enum {
    UI_GO_TAP = 0,
    UI_GO_DOWN,
    UI_GO_LEFT,
} ui_go_gesture_t;

typedef void (*ui_go_cb_t)(ui_go_gesture_t g, void *user);

/** The dock at the bottom of parent. open: the menu's GO (stronger glow,
 *  no chevrons). */
lv_obj_t *ui_go_dock(lv_obj_t *parent, bool open, ui_go_cb_t cb, void *user);

/** The sheen around the rim: once, 0.9 s from now, for 2.4 s */
void ui_go_sheen(lv_obj_t *dock);

/** Centre of the GO button on the screen */
#define UI_GO_CX    240
#define UI_GO_CY    (800 - 18 - 36)

#endif /* UI_GO_H */
