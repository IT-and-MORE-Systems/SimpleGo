/**
 * SimpleGo - ui_bubbles.h
 * Phone 24: the conversation's bubbles, template release 1 addendum 2.
 *
 * Messages of one sender less than 5 minutes apart form one block: the
 * messages stacked in it (cells) with a 2 u line between them, the info bar
 * under them (name, time, delivery ticks), an avatar at the outer bottom
 * corner, and on top the shields (the group's reactions, the reply a first
 * message answers). A tap on a cell opens the quick row inside the block
 * (Reply, React, Edit, Delete), a long press the full menu of Phone 23
 * (ui_msg_menu.c), and a swipe to the side answers the message.
 *
 * ui_conv.c builds a group with ui_bub_begin, ui_bub_cell (filled by the
 * caller), ui_bub_reply, ui_bub_react and ui_bub_end; a message sent into
 * the group at the list's end is added with ui_bub_resume + ui_bub_cell +
 * ui_bub_end again.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef UI_BUBBLES_H
#define UI_BUBBLES_H

#include <stdbool.h>
#include <stdint.h>
#include "lvgl.h"

#define UI_BUB_GROUP_MS     300000      /* messages this close (ms) share a block */

typedef struct ui_bub ui_bub_t;

/** What the bar's ticks show of the group's newest message */
typedef enum {
    UI_BUB_ST_NONE = 0,                 /* a received message: no ticks */
    UI_BUB_ST_PENDING,
    UI_BUB_ST_SENT,
    UI_BUB_ST_DELIVERED,
    UI_BUB_ST_FAILED,
} ui_bub_st_t;

/** The block's cells' widths (padding included) are measured by the caller;
 *  the block takes the widest. */
#define UI_BUB_PAD_X        14
#define UI_BUB_PAD_Y        10
#define UI_BUB_TEXT_W       352         /* 380 - 2 * 14 */

/** A group of the list, new (a list child, its width set by ui_bub_end).
 *  name: the sender's name in the bar ("You" for an own group); initial:
 *  whose initial the avatar shows. */
ui_bub_t *ui_bub_begin(lv_obj_t *list, bool out, const char *name, const char *initial);

/** The group at the list's end, to take one more message (NULL if grp is not
 *  a group). Its bar is rebuilt by ui_bub_end. */
ui_bub_t *ui_bub_resume(lv_obj_t *grp);

/** The group's list child */
lv_obj_t *ui_bub_row(const ui_bub_t *g);

/** A new cell for the caller to fill with a text, a chip or a card. w: the
 *  width its content needs, the paddings included. */
lv_obj_t *ui_bub_cell(ui_bub_t *g);
void ui_bub_cell_width(lv_obj_t *cell, int32_t w);

/** The first message answers another one: who and what, and the id the
 *  shield's arrow leads to (a reply starts the block) */
void ui_bub_reply(ui_bub_t *g, const char *who, const char *text, const char *quote_id);

/** The reactions of one message into the group's shield: peer's and own
 *  (each a string of emoji as the history holds them) */
void ui_bub_react(ui_bub_t *g, const char *peer, const char *own);

/** The group is complete: widths, the bar (ts, ticks), the shields, the
 *  avatar, the picture cache. Returns the list child. */
lv_obj_t *ui_bub_end(ui_bub_t *g, int64_t ts, ui_bub_st_t st);

/** The ticks of a group's newest message changed */
void ui_bub_set_status(lv_obj_t *row, ui_bub_st_t st);

/** The group's reactions shield (NULL: none), for its pop-in */
lv_obj_t *ui_bub_shield(lv_obj_t *row);

/** A message's cell leaves its group: false if it is the group's only one
 *  (the caller takes the whole group away) */
bool ui_bub_cell_remove(lv_obj_t *cell);

/** The cell (or a list child that is not a group) scrolls into view, a
 *  short glow on it */
void ui_bub_reveal(lv_obj_t *o);

/** The cell's block (for the picture cache) */
lv_obj_t *ui_bub_block(lv_obj_t *cell);
/** The group (list child) of a cell */
lv_obj_t *ui_bub_group(lv_obj_t *cell);
/** The group (list child) of a cell is the end of the list's groups: its time and sender */
bool ui_bub_is_row(lv_obj_t *obj);
/** The time of a group's newest message (0: none), and whether it is an own group */
int64_t ui_bub_row_ts(lv_obj_t *row, bool *out);
/** The cells of a group in order; n at most max */
int ui_bub_cells(lv_obj_t *row, lv_obj_t **cells, int max);

/** How a cell is shaped (for the lifted picture and its rim of the long
 *  press): corner radii top-left, top-right, bottom-right, bottom-left,
 *  and the block's colour. lift: the object to take the picture of (the
 *  block, when the cell is its only message; else the cell itself, shown
 *  on the block's colour). */
typedef struct {
    int32_t r[4];
    uint32_t ground;
    lv_obj_t *lift;
    bool whole;                         /* lift is the block */
    lv_obj_t *blk;                      /* Phone 24b: the cell's block */
    bool last;                          /* the cell is the block's last: the info bar is under it */
} ui_bub_look_t;
void ui_bub_look(lv_obj_t *cell, ui_bub_look_t *lk);

/** A cell is the one pressed: the quick row, the swipe. */
bool ui_bub_swiping(void);

/** Phone 24b: a long press on cell may open the long press menu (not while
 *  its bubble's menu is open, nor right after a tap on it) */
bool ui_bub_hold_ok(lv_obj_t *cell);

/** The quick row closes (a tap beside it, a scroll, the page goes) */
void ui_bub_quick_close(void);
/** The quick row gone at once (no slide): the cell goes, another one is tapped, a jump follows. */
void ui_bub_quick_close_now(void);
/** Another page, the lock, a new list: everything it held is gone */
void ui_bub_drop(void);

/** The arrow of a reply shield was tapped: the caller scrolls to it */
void ui_bub_on_quote(void (*cb)(lv_obj_t *row, const char *quote_id));

/** Select (ui_msg_menu.c): a cell's rectangle in the screen */
void ui_bub_cell_area(lv_obj_t *cell, lv_area_t *a);

#endif /* UI_BUBBLES_H */
