/**
 * SimpleGo - ui_app_preview.h
 * Phone 37, addendum 1: the pictures of an App on its page in the Store.
 *
 * Real screens of this device, JPEG in the image (ui/previews, made by
 * tools/gen_app_previews.py from screenshots; lab content only), one set per
 * language, each at 168 x 280 for the page and at 360 x 600. The page's
 * pictures are decoded when it is built and kept for a moment after it goes,
 * for the page that takes its place (a step rebuilds it).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef UI_APP_PREVIEW_H
#define UI_APP_PREVIEW_H

#include "lvgl.h"
#include "ui_apps.h"

#define UI_PREVIEW_W    168
#define UI_PREVIEW_H    280

/** How many pictures App a has (0: no Preview section; so for an App that is
 *  not in the image) */
int ui_app_preview_count(ui_app_t a);

/** Picture i of App a, UI_PREVIEW_W x UI_PREVIEW_H, in parent; a tap shows
 *  it large, a tap on that closes it. name: what a reader
 *  says. NULL if it cannot be decoded. */
lv_obj_t *ui_app_preview(lv_obj_t *parent, ui_app_t a, int i, const char *name);

#endif /* UI_APP_PREVIEW_H */
