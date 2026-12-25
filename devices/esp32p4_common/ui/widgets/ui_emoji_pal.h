/**
 * SimpleGo - ui_emoji_pal.h
 * The emoji palette of a conversation (Phone 17, ConvMainEmoji and
 * ConvEmoji): sections with gold titles in eight columns (34 px emoji,
 * 48 px rows), the tab row of eight categories below (44 px circles with
 * 26 px icons, the active one ringed in the accent colour). A tab jumps
 * to its section. Recent comes first; the alternative layout shows it
 * above the sections when the palette opens, the main layout opens on
 * the first section.
 *
 * The cells are drawn by the palette itself (only those in view, from
 * images derived ahead of time; ui_emoji.h): no object per emoji.
 *
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef UI_EMOJI_PAL_H
#define UI_EMOJI_PAL_H

#include <stdbool.h>
#include <stdint.h>
#include "lvgl.h"

typedef void (*ui_epal_pick_cb_t)(uint16_t idx, void *user);

/** The main layout's palette: a panel of w x h (480 x 248) */
lv_obj_t *ui_epal_create(lv_obj_t *parent, int w, int h, ui_epal_pick_cb_t cb, void *user);

/** The alternative layout's: the top of the pill, w x h, no background */
lv_obj_t *ui_epal_create_alt(lv_obj_t *parent, int w, int h, ui_epal_pick_cb_t cb, void *user);

/** Before the palette shows (before its movement): Recent as it is now,
 *  the images in view derived */
void ui_epal_prepare(lv_obj_t *pal);

/** Phone 17b: the palette is hidden: its images are zeroed and freed once
 *  nothing moves (ui_epal_prepare makes the ones in view again) */
void ui_epal_hidden(lv_obj_t *pal);

#endif /* UI_EMOJI_PAL_H */
