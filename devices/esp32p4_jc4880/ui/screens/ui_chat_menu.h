/**
 * SimpleGo - ui_chat_menu.h
 * Phone 23: the menu of a long press on a chat in the chat list, a sheet
 * that slides up above the Dock (the Dock and GO stay). Registry row
 * ui.chat_item_menu.
 *
 * An entry is here only when the function behind it exists: Add to Space,
 * Mark as unread (or Mark as read, while the chat has unread messages),
 * Contact info, Verify security code, and after a line Clear history and
 * Delete contact. Mute this chat stays out until the Phone has
 * notifications (Phone 23c).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef UI_CHAT_MENU_H
#define UI_CHAT_MENU_H

#include "ui_nav.h"

/** The menu for contact slot over page p (the chat list). Nothing when
 *  one shows already or a transition runs. LVGL task. */
void ui_chat_menu_open(ui_page_t *p, int slot);

/** The menu goes down, if it shows; false when none does */
bool ui_chat_menu_close(void);

/** An open menu is gone without moving: before something else takes the
 *  screen (a GO drag's page, the lock) */
void ui_chat_menu_drop(void);

#endif /* UI_CHAT_MENU_H */
