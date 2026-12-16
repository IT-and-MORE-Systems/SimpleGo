/**
 * SimpleGo - ui_home.h
 * Template release 1: the main screen's frame around the chat list.
 *
 *  - the header bar (section 4): the fold chevron, the title (Messages or
 *    a Space with its colour dot) and, on the right, the connection in two
 *    lines. Pulled down or tapped it opens the section row; while that is
 *    open the chevron is turned, the bar is #121214 and the content below
 *    dims to 50 % black (the Dock does not); a tap on the dimmed content
 *    closes it.
 *
 * One frame, on the chat list's page (ui_chats.c).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef UI_HOME_H
#define UI_HOME_H

#include <stdbool.h>
#include "lvgl.h"

#define UI_HEAD_H       72      /* the header bar */

typedef struct ui_page ui_page_t;

/** The frame on the chat list's page root; returns the content area
 *  (below the header bar, down to the Dock) the list goes into */
lv_obj_t *ui_home_build(ui_page_t *p, lv_obj_t *root);
/** The page goes: the frame's objects go with it */
void ui_home_gone(void);

/** The section row opened or closed (with the stage spring, or at once) */
void ui_home_row_open(bool open, bool anim);
bool ui_home_row_is_open(void);

/** Nothing is open over the list (no row, no level-2 page) */
bool ui_home_at_rest(void);
/** Everything over the list closed at once (GO's tap home) */
void ui_home_reset(void);

/** The connection lines as they are now (once a second, and on changes) */
void ui_home_status_sync(void);

/** The title: Messages (name NULL), or a Space's name after its dot in
 *  accent colour dot (ui_accent_colours) */
void ui_home_title(const char *name, int dot);

#endif /* UI_HOME_H */
