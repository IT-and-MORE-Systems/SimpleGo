/**
 * SimpleGo - ui_join.h
 * Join screen: enter a SimpleX short link, see whose it is, join it
 *
 * Copyright (c) 2025-2026 Sascha Dämgen, IT and More Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#ifndef UI_JOIN_H
#define UI_JOIN_H

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

lv_obj_t *ui_join_create(void);

/** Null the screen's pointers before it is deleted. */
void ui_join_cleanup(void);

/** Link data fetched: name of the profile, type 'i' (one-time) or 'a'. */
void ui_join_show_preview(const char *name, char type);

/** Fetching or joining failed. */
void ui_join_show_error(const char *msg);

/** Confirmation or contact request sent. */
void ui_join_show_done(const char *msg);

/** Enter a link as if typed and fetch it: a link tapped in a received
 *  message, or one from the serial console in test builds. */
void ui_join_paste(const char *link);

/** Test builds: press JOIN on the preview. */
void ui_join_confirm(void);

#ifdef __cplusplus
}
#endif

#endif /* UI_JOIN_H */
