/**
 * SimpleGo - ui_bcache.h
 * Phone 19i: a conversation's message bubbles as finished pictures.
 *
 * While a conversation is open, the bubbles in and near the visible part of
 * its list are kept as pictures in PSRAM (RGB888, in tiles of rows), drawn
 * once by LVGL off screen. A frame then copies their pixels instead of
 * drawing the rounded, gradient background, the text, the emoji and the
 * time again. The rounded corners are still drawn by LVGL over the sky, so
 * the frame is byte for byte the frame LVGL draws without the pictures.
 *
 * The pictures are decrypted content: they live only in PSRAM, never on
 * storage, and every byte is zeroed when it is freed (a bubble changes,
 * leaves the nearby range, its conversation closes, the lock, the Tor start
 * screen).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include "lvgl.h"

/* bubble: a message's bubble (rounded, radius = its corner squares);
 * corner: the small corner piece drawn over one of its corners, or NULL */
void ui_bcache_attach(lv_obj_t *bubble, lv_obj_t *corner);

/* Phone 24: a block with up to two corner pieces (the tail's, and the
 * top one a shield sits on) */
void ui_bcache_attach2(lv_obj_t *bubble, lv_obj_t *corner, lv_obj_t *corner2);

/* what the bubble shows changed (a tick, a status): its pictures go */
void ui_bcache_dirty(lv_obj_t *bubble);

/* the bubble was built anew with another corner piece (its pictures go) */
void ui_bcache_set_corner(lv_obj_t *bubble, lv_obj_t *corner);

/* held: the bubble changes on its own (a download's progress, a picture
 * still decoding) and is drawn by LVGL until released */
void ui_bcache_hold(lv_obj_t *bubble, bool held);

/* the scrolling list whose bubbles are kept (a conversation is open), or
 * NULL (it closed: every picture freed) */
void ui_bcache_view(lv_obj_t *list);

/* every picture freed and zeroed (the lock, the Tor start screen) */
void ui_bcache_free_all(void);

/** Phone 24a: Standby. paused: every picture is freed and zeroed and none is
 *  made while it lasts; not paused: they are made again as the list shows
 *  them (the conversation stays as it is). */
void ui_bcache_pause(bool paused);

/* Phone 24f: the conversation's sky, as it is drawn on layer, asks which
 * inner rows of bubbles will be copied from their pictures in this pass
 * (the same layer, at full opacity, every tile there): up to max areas
 * into out, each overwritten whole by its bubble's copy, so the sky leaves
 * them out. sky: the sky's object (a sibling of the list). */
int ui_bcache_cover(lv_layer_t *layer, lv_obj_t *sky, lv_area_t *out, int max);
/* Phone 24f: plain: whether an image source is a narrow part of the sky
 * (an opaque RGB888 picture the copy units copy as it is); under: the sky
 * drawn on layer in area (a bubble foretold but not drawn from its
 * pictures) */
void ui_bcache_sky(bool (*plain)(const void *src), void (*under)(lv_layer_t *layer, const lv_area_t *area));

/* tests: pictures used or not (A/B frame checks), and what is held */
void ui_bcache_enable(bool on);
void ui_bcache_report(void);
#include "sdkconfig.h"
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
void ui_bcache_test(const char *s);     /* Phone 24e: "cap KB KEEPKB", "tall PX" */
void ui_bcache_timing(bool reset);      /* Phone 24f: the copy units' work since the reset (logged) */
#endif
size_t ui_bcache_bytes(void);
