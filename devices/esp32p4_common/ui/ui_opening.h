/**
 * SimpleGo - ui_opening.h
 * The grand opening (Phone 37, the drawing "Start of the app"): the right
 * calculation charges the "=" key with light; from it a circle with a
 * burning edge opens and lets the messenger be seen behind it; the keys fly
 * outward, the nearest first, turning and shrinking; sparks. Only for the
 * calculator, only on the way out of it.
 *
 * Every frame is written by the CPU straight into the frame buffer (both
 * cores, in strips of rows). A buffer keeps what it showed three frames
 * before, so only what changed since then is written.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef UI_OPENING_H
#define UI_OPENING_H

#include <stdbool.h>
#include <stdint.h>
#include "lvgl.h"

/** Something of the calculator that moves: a key, or a line of its display */
typedef struct {
    lv_area_t a;                /* on the screen */
    bool text;                  /* it fades upward instead of flying */
} ui_open_part_t;

#define UI_OPEN_PARTS_MAX 48

/** under: the calculator's picture, over: the messenger's (RGB888, the
 *  screen's size, both kept by the caller until ui_opening_end). parts: what
 *  moves; the last one is the "=" key. False: no memory. With the LVGL lock. */
bool ui_opening_begin(const lv_draw_buf_t *under, const lv_draw_buf_t *over, const ui_open_part_t *parts, int n);
/** The whole length in ms */
uint32_t ui_opening_ms(void);
/** The frame at ms, into a frame buffer (RGB888, the screen's size) */
void ui_opening_frame(uint8_t *fb, uint32_t stride, int32_t ms);
void ui_opening_end(void);

#endif /* UI_OPENING_H */
