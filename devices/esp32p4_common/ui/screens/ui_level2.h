/**
 * SimpleGo - ui_level2.h
 * Template release 1, section 6: the level-2 page, one frame for every
 * section (Vault, Apps, Spaces on the Phone).
 *
 * From under the section row down to the Dock, over the conversations:
 *  1. the summary row, 72 u: three equal cells with dividers (number in
 *     Space Grotesk 600 22/26 u, unit 12 u #B4B4BB, label 12/16 u
 *     #9C9CA3); the numbers count up in 700 ms;
 *  2. the cell grid, 2 columns x 4 rows down to the actions row; each cell
 *     a Leuchtring of 40 u, 10 u, the name (Inter 600 15/20 u), the
 *     technical line (Space Grotesk 500 11/14 u #6E6E76, spacing 0.2 u),
 *     the status (12/16 u) and an element on the right; padding 0 14 0 16;
 *  3. from the 9th item on, pages: the Dock's chevrons on both sides
 *     (24 u) and dots below (8 u, the active one 24 u wide #D4AF37, the
 *     others #2A2416), swiped with scroll snap;
 *  4. the actions row, 60 u: three equal cells, an 18 u icon #EACB6B and
 *     a label (Inter 600 14 u #E8E2CC; the middle one, the primary,
 *     #FFF3C4). No cards, no glowing buttons.
 * It opens by sliding down (560 ms, cubic-bezier(.32,.72,0,1)), closes by
 * sliding up (420 ms), and between sections slides sideways like panels
 * (560 ms, the order Vault, Apps, Spaces). Opening (not sliding in from
 * the side) the summary cells come in from -10 u, the grid's rows from
 * +14 u, 60 ms apart, the actions from +10 u, and each active ring
 * flashes once.
 *
 * Phone 37: a page of a section may have a head (Back, a title, a line)
 * in place of the summary, a line in place of the actions (the Store), or
 * a scrolling column in place of the grid and the actions (an App's page).
 *
 * A section registers its builder; the builder fills the page with the
 * calls below (ui_home.c owns the page and its motion).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef UI_LEVEL2_H
#define UI_LEVEL2_H

#include <stdbool.h>
#include <stdint.h>
#include "lvgl.h"

#define UI_L2_SUM_H     72
#define UI_L2_ACT_H     60
#define UI_L2_COLS      2
#define UI_L2_ROWS      4
#define UI_L2_PER_PAGE  (UI_L2_COLS * UI_L2_ROWS)

typedef struct ui_l2 ui_l2_t;

/** A section's page: fill l (called when the page opens or is rebuilt) */
typedef void (*ui_l2_build_t)(ui_l2_t *l);
void ui_l2_register(int sec, ui_l2_build_t build);

/** One cell of the grid */
typedef struct {
    const lv_image_dsc_t *ring;     /* the 40 u ring (ui_img_ring40_*) */
    const lv_image_dsc_t *icon;     /* its 18 u icon (with a 6 u glow box) */
    const char *name;
    bool dot;                       /* a 7 u dot in dot_color before the name (a Space's accent) */
    uint32_t dot_color;
    const char *tech;               /* the technical line, NULL: none */
    const char *status;             /* NULL: none */
    const char *text;               /* up to two lines instead of tech and status (the Store) */
    uint32_t status_color;
    bool active;                    /* the ring flashes once on the entrance */
    lv_event_cb_t clicked;          /* a tap on the cell (its left part) */
    lv_event_cb_t long_pressed;     /* a long press: the context functions */
    void *user;
} ui_l2_cell_t;

/** The summary's cell i (0..2): number (counts up), its unit (may be
 *  NULL) and label */
void ui_l2_summary(ui_l2_t *l, int i, int32_t number, const char *unit, const char *label);
/** The summary cell i's number and label in color (the Vault's "With
 *  location" in red) */
void ui_l2_summary_color(ui_l2_t *l, int i, uint32_t color);
/** A cell of the grid; returns it. The element on the right goes into
 *  ui_l2_cell_right(cell). */
lv_obj_t *ui_l2_cell(ui_l2_t *l, const ui_l2_cell_t *c);
lv_obj_t *ui_l2_cell_right(lv_obj_t *cell);
/** The actions row's cell i (0..2; 1 is the primary) */
void ui_l2_action(ui_l2_t *l, int i, const lv_image_dsc_t *icon, const char *label, lv_event_cb_t cb, void *user);
/** A dashed free slot after the cells (the Vault's) */
void ui_l2_free_slot(ui_l2_t *l, const char *label);
/** A line in place of the grid when it has no cells */
void ui_l2_empty(ui_l2_t *l, const char *text);

/** In place of the summary: Back (cb), the title and a line below it */
void ui_l2_head(ui_l2_t *l, const char *title, const char *sub, lv_event_cb_t back);
/** In place of the actions: a line of text */
void ui_l2_note(ui_l2_t *l, const char *text);
/** In place of the grid and the actions: a column that scrolls (padding 14
 *  20 18) */
lv_obj_t *ui_l2_body(ui_l2_t *l);
/** In place of the cells: a centred column over the actions (no App yet) */
lv_obj_t *ui_l2_middle(ui_l2_t *l);

/* ---- ui_home.c ---- */

/** Build section sec's page into box (a fresh, laid out, empty box of the
 *  level-2 page's size); the parts that come in on the entrance are
 *  returned in els (up to n), their kinds in kinds */
int ui_l2_build(int sec, lv_obj_t *box, lv_obj_t **els, uint8_t *kinds, uint16_t *delays, int n);
/** The entrance's live part, after the slide: the numbers count up and
 *  the active rings flash */
void ui_l2_entrance(lv_obj_t *box);

#endif /* UI_LEVEL2_H */
