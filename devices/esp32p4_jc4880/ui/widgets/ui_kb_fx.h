/**
 * SimpleGo - ui_kb_fx.h
 * The keyboard's two movements (Phone 17c), as pieces of the frame
 * composer (ui_nav_piece):
 *
 *  the turn (KbFlip): a slide up or down on a letter key turns the key
 *    over around its horizontal axis (perspective 2.4 x its height, as
 *    the design's 240 px for a 100 px key): up, its top tips back and the
 *    new face (the capital) comes over the top; down, the other way (the
 *    grey second character). The new face is in the accent's gradient,
 *    lifted 6 px (up) or lowered 6 px (down) with a soft shadow. The turn
 *    takes about 120 ms on the item spring (150 / 0.86, its curve pressed
 *    into 120 ms). When the finger goes, the face settles and fades into
 *    the key as it is then (120 ms, the same spring).
 *  the accent row (KbAccents): holding a letter key brings the row of its
 *    accents up over the key: 44 x 52 cells, 2 px apart, padding 4,
 *    radius 14, #2E2E33, shadow 0 10 30 rgba(0,0,0,.6); centred over the
 *    key and clamped to the screen's edges (6 px). The chosen cell is in
 *    the accent with dark text. It comes in from 8 px lower and fades in
 *    (the item spring, 120 ms).
 *
 * The real key is hidden while its piece shows. Everything here runs on
 * the LVGL task. Nothing typed is logged.
 *
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef UI_KB_FX_H
#define UI_KB_FX_H

#include <stdbool.h>
#include "lvgl.h"

/** key turns over (up: the capital; down: the second character); face is
 *  the new face's text. The front face is the key as it looks now (its
 *  last child is the letter, the one before it the second character). */
bool ui_kb_fx_turn(lv_obj_t *key, bool up, const char *face);

/** The finger went: the face settles into the key as it looks now (its
 *  labels may have changed) */
void ui_kb_fx_turn_release(void);

/** The accent row over key: n characters (UTF-8, at most 8), sel the
 *  chosen one (-1: none) */
bool ui_kb_fx_row(lv_obj_t *key, const char *const *chars, int n, int sel);

/** The cell of the row at screen point p, or -1 when p is outside it
 *  (release there cancels) */
int ui_kb_fx_row_hit(const lv_point_t *p);

/** The chosen cell (-1: none) */
void ui_kb_fx_row_sel(int sel);

/** Whatever shows goes now (the key shows again) */
void ui_kb_fx_end(void);

#endif /* UI_KB_FX_H */
