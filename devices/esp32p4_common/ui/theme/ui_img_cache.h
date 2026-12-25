/**
 * SimpleGo - ui_img_cache.h
 * The UI images on demand (Phone 19f): the packed images (raw deflate in
 * the app image) and the accent images are unpacked into PSRAM when LVGL
 * draws them and freed when nothing on the screen shows them
 * (ui_img_unpack.c).
 *
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef UI_IMG_CACHE_H
#define UI_IMG_CACHE_H

#include <stdbool.h>
#include <stdint.h>

/** After LVGL is up (LVGL locked): the decoder that unpacks on demand and
 *  the timer that frees what is no longer shown */
void ui_images_start(void);

/** The colour map of the accent images, Q12 (rows r g b); NULL: gold as
 *  drawn. Costs nothing here: an image takes it when it is next drawn. */
void ui_images_recolour(const int32_t (*m)[3]);

/** Free every unpacked image that is not on the screen (LVGL task, or with
 *  the LVGL lock) */
void ui_images_trim(void);

/** The same from another task: takes the LVGL lock, gives up after
 *  timeout_ms (the timer frees them soon anyway) */
void ui_images_trim_from_task(uint32_t timeout_ms);

/** Free every unpacked image that is not being drawn (the pages are gone) */
void ui_images_drop_all(void);

/** Unpacked now (images and KB) and unpacked since the start */
void ui_images_stats(unsigned *count, unsigned *kb, unsigned *made);

#endif /* UI_IMG_CACHE_H */
