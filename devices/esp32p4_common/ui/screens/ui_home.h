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

/* the section row's tiles (section 5, the Phone's three) */
enum { UI_SEC_VAULT = 0, UI_SEC_APPS, UI_SEC_SPACES, UI_SEC_COUNT };

typedef struct ui_page ui_page_t;

/** The frame on the chat list's page root; returns the content area
 *  (below the header bar, down to the Dock) the list goes into */
lv_obj_t *ui_home_build(ui_page_t *p, lv_obj_t *root);
/** The page goes: the frame's objects go with it */
void ui_home_gone(void);

/** The section row opened or closed (with the stage spring, or at once) */
void ui_home_row_open(bool open, bool anim);
bool ui_home_row_is_open(void);

/** A section's tile was tapped: its level-2 page opens (or closes) */
void ui_home_section(int sec);
/** The tiles' look: sec's open (gold, the others step back); -1 none */
void ui_home_section_mark(int sec);
int ui_home_section_active(void);

/** From any page: back to the chat list, the row open and sec's page
 *  shown (the GO menu's Vault) */
void ui_home_open_section(int sec);

/** Phone 37: the open section shows another page of its own (its builder
 *  knows which): sideways, dir 1 forward, -1 back; 0 at once */
void ui_home_section_turn(int dir);
/** The chat list shows again (its page's shown): a pending section opens */
void ui_home_shown(void);

/** A Space (i) or Everything (-1) as the main view: the title, the
 *  list, the row and an open page closed; a panel slide */
void ui_home_show_space(int i);

/** Nothing is open over the list (no row, no level-2 page) */
bool ui_home_at_rest(void);
/** Everything over the list closed at once (GO's tap home) */
void ui_home_reset(void);

/** A motion of the frame runs (every frame) or ended (its frame rate logged) */
void ui_home_fps(const char *what, bool on);

/** An App changed (activated, deactivated, removed): the section row's
 *  tiles and an open Apps page follow */
void ui_home_apps_changed(void);

/** The connection lines as they are now (once a second, and on changes) */
void ui_home_status_sync(void);

/** The title: Messages (name NULL), or a Space's name after its dot in
 *  accent colour dot (ui_accent_colours) */
void ui_home_title(const char *name, int dot);

#endif /* UI_HOME_H */
