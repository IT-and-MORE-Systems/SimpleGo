/**
 * SimpleGo - ui_msg_menu.h
 * Phone 23: the menu of a long press on a text message, and the
 * selection of several messages it opens. Registry row ui.message_menu.
 *
 * The message stays where it is, lifted out of the dimmed chat with a
 * 1 u gold rim; its actions come up under or over it. An entry is here
 * only when the function behind it exists: Reply, Copy, Edit (an own
 * message in its 24 hours), Forward, Info, Select, and Delete (for me, or
 * for everyone where SimpleX allows it); over them the bar of SimpleX's
 * eight reactions (Phone 23b). A file's long press is ui_files.c's sheet.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef UI_MSG_MENU_H
#define UI_MSG_MENU_H

#include "ui_nav.h"
#include "simplego_core.h"

/** The bubble b of message m of contact slot answers a long press. Its
 *  text is copied and wiped when b is deleted. */
void ui_msg_menu_attach(lv_obj_t *b, int slot, const history_message_t *m);

/** The same for an own message just sent: it has no id until the history
 *  is loaded again, so no Delete yet */
void ui_msg_menu_attach_new(lv_obj_t *b, int slot, const char *text, int64_t ts);

/** Phone 24b: the file message of bubble cell b (its record h): reactions
 *  only (the cell keeps the file's own tap and long press) */
void ui_msg_menu_attach_file(lv_obj_t *b, int slot, const history_message_t *h);

/** Phone 24d: the bubble b (attached) shows only the start of its text: a
 *  tap opens the whole of it (ui_msg_menu_read) */
void ui_msg_menu_set_cut(lv_obj_t *b);

/** Phone 24d: a tap on bubble b: when it shows only the start of its text,
 *  the whole text opens (ui_reader_open) and true; false otherwise (no menu
 *  or selection may be up) */
bool ui_msg_menu_read(lv_obj_t *b);

/** Phone 24b: the eight reactions as the top card of menu (a ui_menu), for
 *  the message of cell; a tap closes the menu, then puts or takes back the
 *  reaction. Nothing when the message takes none. */
void ui_msg_menu_react_card(lv_obj_t *menu, lv_obj_t *cell);
/** The device's own reaction i (0..7) is on the message of cell */
bool ui_msg_menu_react_mine(lv_obj_t *cell, int i);
/** Put or take back the device's reaction i on the message of cell (the bubble's menu) */
void ui_msg_menu_react(lv_obj_t *cell, int i);

/** Back, or a GO tap: the menu or the selection goes away; false when
 *  neither shows */
bool ui_msg_menu_escape(void);

/** The menu and the selection are gone without moving (the page goes, or
 *  something else takes the screen) */
void ui_msg_menu_drop(void);

/** The menu or the selection shows */
bool ui_msg_menu_shows(void);

/** The conversation built its rows again: the selection marks them again */
void ui_msg_menu_rendered(ui_page_t *p);

/* ---- what the conversation (ui_conv.c) does for the menu ---- */

/** The message list */
lv_obj_t *ui_conv_list(ui_page_t *p);
/** The page's lower edge: the Dock's top, or the screen's */
int32_t ui_conv_bottom(ui_page_t *p);
/** The keyboard, the palette or the tiles go down */
void ui_conv_rest(ui_page_t *p);
/** The row of message id leaves the list */
void ui_conv_remove_msg(ui_page_t *p, const char *id);

/* Phone 23b */
/** The field answers message id (text: its words; mine: the device's) */
void ui_conv_reply(ui_page_t *p, const char *id, const char *text, bool mine);
/** The field edits the device's message id (text: its words) */
void ui_conv_edit(ui_page_t *p, const char *id, const char *text);
/** A number for an action (sg_msg_*) whose failure the chat shows */
uint32_t ui_conv_act_seq(ui_page_t *p);
/** SimpleX's i-th reaction (0..7): its Fluent image at px, its UTF-8 */
const lv_image_dsc_t *ui_conv_react_img(size_t i, int px);
const char *ui_conv_react_utf8(size_t i);

/** Phone 23b (ui_forward.c): the page "Forward to": text goes to the
 *  contact tapped, marked forwarded; from: the chat it comes from */
void ui_forward_open(int from, const char *text);

/* ---- Phone 24: what the quick row and the swipe do with a message ---- */
#define UI_MQ_CAP_REPLY     0x01
#define UI_MQ_CAP_REACT     0x02
#define UI_MQ_CAP_EDIT      0x04
#define UI_MQ_CAP_DELETE    0x08
#define UI_MQ_REPLY         1
#define UI_MQ_REACT         2
#define UI_MQ_EDIT          3
#define UI_MQ_DELETE        4

/** What the core and the time allow for the message of cell (a UI_MQ_CAP_ mask) */
uint8_t ui_msg_menu_caps(lv_obj_t *cell);
/** The action of the quick row or the swipe on the message of cell: Reply
 *  puts the shield in the field, React opens the reaction bar over the lifted
 *  message, Edit puts the text in the field, Delete asks first */
void ui_msg_menu_quick(lv_obj_t *cell, int what);

#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
/** Tests: a long press on the k-th message with a menu from the bottom
 *  (1: the newest); false when there is none */
bool ui_msg_menu_test(int k);
/** Tests (Phone 24): the quick row's action what (UI_MQ_*) on the k-th message from the bottom */
bool ui_msg_menu_test_quick(int k, int what);
/** Tests (Phone 23b): on "Forward to", as a tap on contact slot's row
 *  (the tests never tap the list of names) */
bool ui_forward_test(int slot);
#endif

#endif /* UI_MSG_MENU_H */
