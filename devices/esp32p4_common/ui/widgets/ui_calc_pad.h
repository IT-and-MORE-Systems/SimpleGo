/**
 * SimpleGo - ui_calc_pad.h
 * The calculator keypad (Lock, Setup4bConfirm, EmergencyCode,
 * ChangeCalculationReference): 4 x 5 pill keys
 *
 *   C   ( )  %   ÷
 *   7   8    9   ×
 *   4   5    6   −
 *   1   2    3   +
 *   0   ,    ⌫   =
 *
 * function keys #2A2A2D, digits #1C1C1F, operators #2A2416 with gold
 * signs, "=" gold with a dark sign; Inter 500 28 px. The decimal key shows
 * the language's separator.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef UI_CALC_PAD_H
#define UI_CALC_PAD_H

#include <stdbool.h>
#include "lvgl.h"
#include "ui_calc_engine.h"

typedef void (*ui_calc_pad_cb_t)(calc_key_t key, void *user);

/** A keypad w px wide, keys key_h high with gap px between them (also
 *  between the rows); its height is 5 * key_h + 4 * gap. */
lv_obj_t *ui_calc_pad(lv_obj_t *parent, int w, int key_h, int gap, ui_calc_pad_cb_t cb, void *user);

/** The pad's height for key_h and gap */
static inline int ui_calc_pad_h(int key_h, int gap)
{
    return 5 * key_h + 4 * gap;
}

/** Phone 19: the scientific function keys (2nd ... ±), w px wide; the
 *  same callback as a pad. Their height: */
lv_obj_t *ui_calc_sci(lv_obj_t *parent, int w, ui_calc_pad_cb_t cb, void *user);
static inline int ui_calc_sci_h(void)
{
    return 4 * 42 + 3 * 8 + 4;
}
/** The labels for 2nd (its inverses) and the angle mode */
void ui_calc_sci_state(lv_obj_t *sci, bool second, bool rad);

/** Test builds: keys typed on the newest keypad that is on screen, as
 *  characters (digits . + - * / % ( C D(elete) =). Under the LVGL lock. */
bool ui_calc_pad_test(const char *keys);

#endif /* UI_CALC_PAD_H */
