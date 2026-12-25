/**
 * SimpleGo - ui_menu.h
 * Phone 24b: the one component of every context menu. The look is the file
 * menu of a chat (Phone 18): the bottom sheet over the dimmed page with its
 * grabber, a title and a line under it, the entries in rounded cards (a
 * Leuchtring of 34 u with 12 u of air on all four sides, the entry, a line under it, a chevron where it opens
 * something), the danger entry in its own card in #E8857B, and Cancel. It
 * rises and goes down in the composer (ui_nav_sheet). Only the entries
 * differ from menu to menu.
 *
 * An entry runs after the sheet has started down: the menu closes, then
 * cb(user) (what it opens comes in over the plain page).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef UI_MENU_H
#define UI_MENU_H

#include "ui_screens.h"

/** The danger colour of a menu entry's label and ring */
#define UI_MENU_DANGER      0xE8857B

#define UI_MENU_CHEVRON     0x01    /* the entry opens something */
#define UI_MENU_DANGER_ROW  0x02    /* a danger entry (label and ring in the danger colour) */

/** A menu over the page of page_root. title: NULL for none; sub: the line
 *  under it (NULL for none). Closes on a tap on the dim and on Cancel. */
lv_obj_t *ui_menu(lv_obj_t *page_root, const char *title, const char *sub);

/** The next entries go into a new card (a first one is made by the first
 *  entry). */
void ui_menu_group(lv_obj_t *menu);

/** Phone 24b: an empty card of the menu's style for content of its own (the
 *  reactions); entries after it go into a new card */
lv_obj_t *ui_menu_card(lv_obj_t *menu);

/** An entry. sub NULL: a short row (58 u), else about 74 u.
 *  flags: UI_MENU_CHEVRON, UI_MENU_DANGER_ROW. Returns the row. */
lv_obj_t *ui_menu_item(lv_obj_t *menu, const lv_image_dsc_t *icon, const char *title, const char *sub,
                       unsigned flags, ui_sheet_cb_t cb, void *user);

/** cb(user) runs once the menu's way down (and any other motion) has ended */
void ui_menu_after(ui_sheet_cb_t cb, void *user);

/** No Cancel plate (a tap on the dim still closes) */
void ui_menu_no_cancel(lv_obj_t *menu);

#endif /* UI_MENU_H */
