/**
 * SimpleGo - ui_nav.h
 * The page stack of the P4 UI and its transitions.
 *
 * A page is a full-screen object built by its definition. Pages under the
 * top stay alive (hidden), so going back is instant. Transitions run on
 * snapshots of the pages (lv_snapshot, RGB888 in PSRAM) and of the
 * elements that move on their own (ARGB8888); while one runs, LVGL draws
 * whole frames (full refresh, the two frame buffers swap) instead of
 * copying the changed areas from one buffer into the other.
 *
 * The motion is that of the approved prototypes (phone-13-design):
 *  UI_TR_PUSH    PushReference: the new page comes in from the right in
 *                560 ms, cubic-bezier(.32,.72,0,1), with a shadow on its
 *                left edge, out from under a #0A0A0B veil (.92 -> 0); the
 *                old page moves to -30 % and darkens under the same veil
 *                in 380 ms, cubic-bezier(.2,.8,.2,1). Back is the exact
 *                reverse. A continue plate that both pages have stays in
 *                place; only its label changes.
 *  UI_TR_STAGE   GoReference, the GO menu: the page moves up out of the
 *                screen while the menu comes up from below, both with the
 *                stage spring; the menu's elements rise in after it.
 *  UI_TR_REVEAL  GoReference, search, link and scan: a circle grows from
 *                the point GO was released at (620 ms,
 *                cubic-bezier(.65,0,.15,1)) with the wave of the release
 *                over it; the page's elements rise in. Back: the circle
 *                shrinks to the point (420 ms, cubic-bezier(.4,0,.6,1)).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef UI_NAV_H
#define UI_NAV_H

#include <stdbool.h>
#include <stdint.h>
#include "lvgl.h"
#include "ui_opening.h"
#include "simplego_core.h"
#include "widgets/ui_go.h"

typedef enum {
    UI_TR_NONE = 0,
    UI_TR_PUSH,
    UI_TR_STAGE,
    UI_TR_REVEAL,
    UI_TR_ROWS,                 /* internal: a list's rows come in (ui_nav_rows) */
    UI_TR_FADE,                 /* internal: the accent colour changes (ui_nav_fade) */
    UI_TR_SLIDE,                /* internal: part of a page moves (ui_nav_slide) */
    UI_TR_COVER,                /* Phone 18 addendum, UnknownServerFull: the page slides up
                                 * from the bottom over the old one (560 ms,
                                 * cubic-bezier(.32,.72,0,1)), which dims to 55 % and moves
                                 * back (up) a little; its rows rise in (UI_RISE_ITEM).
                                 * Back slides it down again. */
    UI_TR_BOARD,                /* Phone 19e, the security centre: one board with the page under
                                 * it: the content above the dock moves up and the new page comes
                                 * up directly below it, with the stage spring; the dock stays.
                                 * Back is the same way down. */
    UI_TR_OPEN,             /* internal, Phone 37: the calculator's grand opening */
    UI_TR_PUSH_LEFT,            /* UI_TR_PUSH mirrored: the new page comes in from the left
                                 * (a tile of the left column), back leaves to the left */
} ui_tr_t;

typedef struct ui_page ui_page_t;

typedef struct {
    const char *name;
    /** Create the content in p->root (p->ctx is zeroed, p->arg set). */
    void (*build)(ui_page_t *p);
    /** Before the content is deleted (also before a rebuild): stop timers,
     *  free what build allocated outside LVGL. Optional. */
    void (*destroy)(ui_page_t *p);
    /** The page is on top again (after its transition). Optional. */
    void (*shown)(ui_page_t *p);
    /** A core event, for every page in the stack (top first). Optional. */
    void (*event)(ui_page_t *p, const sg_event_t *e);
    /** Once a second while on top. Optional. */
    void (*tick)(ui_page_t *p);
    /** The hardware-less back gesture: true if the page handled it. */
    bool (*back)(ui_page_t *p);
    uint16_t ctx_size;
    /** The GO dock with this page (UI_GO_OFF: none) */
    ui_go_mode_t go;
    /** GO shows its open look while this page is shown (the menu) */
    bool go_open;
    /** A push to this page waits until the page calls ui_nav_ready (its
     *  content comes from the core), at most UI_NAV_WAIT_MS */
    bool wait_ready;
    /** Phone 19e: GO held 2 s on this page is UI_GO_HOLD (the chat list:
     *  the security centre) */
    bool go_hold;
} ui_page_def_t;

#define UI_NAV_WAIT_MS  250

/* elements that rise in with a STAGE or REVEAL transition, or fly in
 * with a PUSH (the message kinds) */
#define UI_RISE_MAX     16

typedef enum {
    UI_RISE_ITEM = 0,           /* translateY(16px) -> 0, item spring; opacity 240 ms */
    UI_RISE_HINT,               /* opacity only: in 300 ms after 300 ms, out in 120 ms */
    UI_RISE_MSG,                /* ConversationReference: translateY(28px) scale(.94)
                                 * -> none, msg spring, about the bottom left;
                                 * opacity 200 ms ease */
    UI_RISE_FADE,               /* opacity only: 200 ms ease (the date line) */
    UI_RISE_MSG_OUT,            /* UI_RISE_MSG about the bottom right (own message) */
    /* template release 1, a level-2 page's entrance (ui_nav_slide only):
     * as UI_RISE_ITEM there, from -10 u, +14 u or +10 u */
    UI_RISE_DROP10,
    UI_RISE_UP14,
    UI_RISE_UP10,
    /* Phone 24a (ui_nav_slide only): a piece that moves with a band, so that the
     * band's edge does not cut it (an avatar beside a row that opens): its
     * delay is a distance in px, not a time. It is drawn at its place after
     * change(), that many px above (SHIFT_DOWN: it comes down) or below
     * (SHIFT_UP: it goes up) at the start, with the page curve over the
     * slide's ms; opaque throughout. */
    UI_RISE_SHIFT_DOWN,
    UI_RISE_SHIFT_UP,
} ui_rise_kind_t;

typedef struct {
    lv_obj_t *obj;
    uint16_t delay;             /* ms, at normal speed */
    uint8_t kind;
} ui_rise_t;

struct ui_page {
    const ui_page_def_t *def;
    lv_obj_t *root;
    void *ctx;
    intptr_t arg;
    ui_tr_t came_by;            /* how it was opened: back is the reverse */
    bool dirty;                 /* rebuild before it is shown again */
    int16_t ox, oy;             /* REVEAL: where its circle started */
    lv_obj_t *plate;            /* the continue plate, if it has one */
    ui_rise_t rise[UI_RISE_MAX];
    uint8_t n_rise;
    lv_obj_t *rows_box;         /* its list (ui_nav_rows), if it has one */
    /* Phone 17: the dock with this page (def->go, unless its build sets
     * another: a conversation in the alternative layout has none) and
     * GO's look with it (a conversation's field) */
    ui_go_mode_t go;
    ui_go_look_t go_look;
    /* sheets showing over it (ui_nav_sheet): they cover its dock too, go
     * is UI_GO_OFF meanwhile and go_under the page's own */
    uint8_t sheets;
    ui_go_mode_t go_under;
};

void ui_nav_init(lv_obj_t *screen);

/** Phone 15b: the list of page p. When p appears by a transition, the
 *  children of box that are in view come in one after the other, 40 ms
 *  apart: from the right, the left, the right ... (item spring from 60 px,
 *  a 200 ms fade, at most 400 ms each). In a push they start 200 ms in,
 *  after the other transitions when they end. The page stays live under
 *  them: a touch ends them at once and goes through. */
void ui_nav_rows(ui_page_t *p, lv_obj_t *box);

/** The rows come in now (content that just appeared: a new list mode,
 *  search results, a sheet): the children of box, NULL for p's list.
 *  Only for the top page, and not while a transition runs. */
void ui_nav_rows_play(ui_page_t *p, lv_obj_t *box);

/** p's rows are still coming in (in a transition or after it): its list
 *  is shown from images until they are in */
bool ui_nav_rows_running(const ui_page_t *p);

/** Open a page on top */
ui_page_t *ui_nav_push(const ui_page_def_t *def, intptr_t arg, ui_tr_t tr);

/** Where the next UI_TR_REVEAL starts (screen); else the GO button */
void ui_nav_origin(int x, int y);

/** Close the top page (the reverse of how it opened) */
void ui_nav_pop(void);

/** Close pages down to the first page of def (pushed once if missing) */
void ui_nav_pop_to(const ui_page_def_t *def);

/** Replace the whole stack by one page */
void ui_nav_reset(const ui_page_def_t *def, intptr_t arg, ui_tr_t tr);

/** Replace the top page */
void ui_nav_replace(const ui_page_def_t *def, intptr_t arg, ui_tr_t tr);

/** From build: obj rises in with the page's STAGE or REVEAL transition,
 *  delay ms after it starts (the reference's delays) */
void ui_nav_rise(ui_page_t *p, lv_obj_t *obj, uint16_t delay, ui_rise_kind_t kind);

/** Forget the page's rising elements (before it registers new ones) */
void ui_nav_rise_clear(ui_page_t *p);
/** obj is about to be deleted: it leaves p's rising elements (Phone 18s:
 *  a row that left the chat stayed listed, and the next rebuild of the
 *  list read the freed object). */
void ui_nav_rise_forget(ui_page_t *p, lv_obj_t *obj);

/** A wait_ready page has its content: the push that waits for it starts */
void ui_nav_ready(ui_page_t *p);

/** From build: the page's continue plate (stays in place in a push
 *  between two pages that have one) */
void ui_nav_plate(ui_page_t *p, lv_obj_t *plate);

ui_page_t *ui_nav_top(void);
/** The page in the stack whose root is root, or NULL */
ui_page_t *ui_nav_page_of(const lv_obj_t *root);
ui_page_t *ui_nav_find(const ui_page_def_t *def);
bool ui_nav_busy(void);

/** Phone 17b: nothing runs at 60 fps (no transition, scroll or effect):
 *  the living backgrounds draw only then */
bool ui_nav_calm(void);

/** Rebuild the top page now and every other page when it shows again
 *  (language change). */
void ui_nav_rebuild_all(void);

/** Every page below the top made from def is rebuilt when it shows
 *  again (a setting that changes its layout) */
void ui_nav_rebuild_kind(const ui_page_def_t *def);

/** Rebuild every page below the top one when it shows again (the time
 *  zone changed: the times they show) */
void ui_nav_rebuild_below(void);

/** The accent colour changes (Phone 17): the screen as it is now (the top
 *  page and the dock) is kept, change() runs (it puts the new colours in
 *  place), every page is rebuilt (the top one now), and the old picture
 *  fades out over the new one (400 ms, CSS ease) in the composer. A press
 *  ends the fade at once. Without a page or a PPA: change() and the
 *  rebuild only. LVGL task. */
void ui_nav_fade(void (*change)(void));

/* ---- Phone 17: part of the top page moves (a conversation's field) ---- */

#define UI_BAND_MAX     10      /* Phone 24b: the bubble's menu with the chat moving takes 9 */
#define UI_SLIDE_EL_MAX 8

/** A band of rows that moves: rows [y0, y1) of the page as it was (old)
 *  or as change() laid it out (new), drawn at row + dy with dy going from
 *  dy0 to dy1, only into the screen rows [clip0, clip1), darkened towards
 *  UI_C_DIM by veil (0..255, veil0 to veil1). Bands are drawn in order;
 *  together they cover every row the dock does not. */
typedef struct {
    int16_t y0, y1;
    int16_t dy0, dy1;
    int16_t clip0, clip1;
    uint8_t veil0, veil1;
    bool from_new;
    uint8_t curve;              /* UI_BAND_SLIDE, UI_BAND_MSG, UI_BAND_OUT, UI_BAND_ITEM */
    /* Phone 18 addendum 3: rows [y0, y1) of the slide's layer as it was
     * (ui_nav_slide_layer): its own pixels only, blended over what the
     * bands before drew (the new picture, taken without the layer: the
     * background behind it stays where it is); from_new and veil unused */
    bool layer;
    /* Phone 18s: with layer, only the layer's rows [y0, y1) at dy over
     * what the bands before drew (no background of its own: several such
     * bands can move over one background band), faded by veil (255: gone) */
    bool over;
    /* template release 1: the band also moves sideways, dx0 to dx1 (a
     * level-2 page's panel slide) */
    int16_t dx0, dx1;
    /* Phone 22a: rows [y0, y1) of the old picture with the same rows of the
     * new one blended over them by the band's progress (clamped to 0..1):
     * what changes only in colour over the motion; dy, veil, from_new
     * unused. Phone 24b: it may move (dy), and the new rows may lie
     * elsewhere in the new picture: rows [y0 + fade_ny, y1 + fade_ny) of it
     * (the list scrolled by the change) */
    bool fade;
    int16_t fade_ny;
} ui_band_t;

#define UI_BAND_SLIDE   0       /* cubic-bezier(.22,.72,.25,1) over the slide's ms */
#define UI_BAND_MSG     1       /* the message spring (220 / 0.78) */
#define UI_BAND_OUT     2       /* ease-out over the slide's ms (a sheet's dim) */
#define UI_BAND_ITEM    3       /* the item spring (150 / 0.86): a row that goes */
#define UI_BAND_STAGE   4       /* the stage spring (260 / 1.0): the section row (template release 1) */
#define UI_BAND_PAGE    5       /* cubic-bezier(.32,.72,0,1) over the slide's ms: a level-2 page */

/** Part of the top page p moves (the keyboard, the emoji palette and the
 *  attachment tiles of a conversation, a message coming in): the page as
 *  it is now is kept, change(p) lays it out anew, and the frames are
 *  composed from bands of the two pictures over ms (each band with its
 *  curve), the dock live above them. els (transparent in the new
 *  picture; read after change(), a NULL one is skipped) come in after
 *  it, each delays[i] ms from the start: by default translateY(9px) and
 *  opacity 0 to none in 400 ms, cubic-bezier(.22,.72,.25,1); with
 *  kinds[i] UI_RISE_MSG or UI_RISE_MSG_OUT as a message (translateY(28px)
 *  scale(.94) about its bottom corner to none with the message spring,
 *  opacity in 200 ms). kinds may be NULL. The page stays live under the
 *  composition: a press ends it at once and goes through. False when it
 *  does not move (another transition runs, p is not on top, no memory):
 *  change() has run all the same. LVGL task. */
bool ui_nav_slide(ui_page_t *p, void (*change)(ui_page_t *p), const ui_band_t *bands, int n,
                  lv_obj_t *const *els, const uint16_t *delays, const uint8_t *kinds, int n_els, uint32_t ms);

/** The next ui_nav_slide's layer (Phone 18 addendum 3): obj (a
 *  conversation's message list) is taken as it is, its own pixels only
 *  (ARGB, transparent around them), before change(); the new picture is
 *  taken without it (its opacity 0 then), so bands with .layer move the
 *  rows over a background that holds still. obj must live through
 *  change(). Without memory for it the bands with .layer copy the old
 *  picture instead (as before). */
void ui_nav_slide_layer(lv_obj_t *obj);

/** Phone 22a: for the next ui_nav_slide, what LVGL draws live over every
 *  composed frame, in the frame's own layer (after the PPA is done with
 *  it), with k the progress of the slide's .fade band (0..1024, a spring
 *  may overshoot). The page is transparent while it slides: cb draws with
 *  its own opacity. */
typedef void (*ui_slide_live_cb_t)(lv_layer_t *layer, int32_t k);
void ui_nav_slide_live(ui_slide_live_cb_t cb);

/** Test builds: every frame of a slide with a layer compared with the
 *  picture before it, pixel by pixel, outside the rows (where they were
 *  and where they are) and the rising elements' paths; the counts logged
 *  when it ends. And the layer's use (off: its bands copy the old picture,
 *  as before addendum 3). */
void ui_nav_check_frames(bool on);
void ui_nav_layer_use(bool on);
/** Phone 22a, tests: a slide with the dock still (on, the default) or
 *  drawn live every frame (off, as before); and the check of the still
 *  dock's rows in every frame against the frame before the slide and,
 *  after it, against the dock drawn live (counts logged). */
void ui_nav_still_use(bool on);
void ui_nav_still_check(bool on);

/** For a test: the transition running (ui_tr_t), -1 none */
int ui_nav_tr_now(void);

/** A sheet over the top page p moves in the composer (ms: its rise).
 *  in: the backdrop bd (laid out with the panel pn at rest) shows: the
 *  page dims to UI_C_DIM_OPA, pn rises from below the screen with its
 *  shadow (ease-out), its parts (n, children of pn, in order) come in
 *  meanwhile from the right and the left in turn, 40 ms apart (the item
 *  spring from 60 px, a 200 ms fade). out: bd is hidden at once (the
 *  caller deletes it), pn goes down with its parts and the dim fades.
 *  The page is live under the composition: a press ends it at once and
 *  goes through. False when it does not move (bd shown or hidden all
 *  the same). LVGL task. */
bool ui_nav_sheet(ui_page_t *p, lv_obj_t *bd, lv_obj_t *pn, lv_obj_t *const *parts, int n, bool in, uint32_t ms);

/** Phone 24b: ui_nav_sheet with layers that stay where they are and fade
 *  in (out) with the dim (fades, children of bd: the lifted message, the
 *  reaction bar), and a hole: page rows (screen coordinates) that show
 *  undimmed from the page's own picture (a live lift). */
bool ui_nav_sheet_ex(ui_page_t *p, lv_obj_t *bd, lv_obj_t *pn, lv_obj_t *const *parts, int n, lv_obj_t *const *fades,
                     int nf, const lv_area_t *hole, bool dm, bool in, uint32_t ms);

/** Phone 24b: dm: a menu that rises out of the dock (its top line) and ends
 *  above it; the dock stays and GO shows a red X meanwhile */
/** Tests: wait until the PPA has composed the frame being made */
void ui_nav_ppa_wait(void);

/** Phone 24b: the next ui_nav_sheet_ex moves the chat list by dy (its
 *  screen rows y0..y1) in the same motion: scrolled between the page's two
 *  pictures; the hole moves with it */
void ui_nav_sheet_scroll(lv_obj_t *list, int32_t dy, int32_t y0, int32_t y1);
/** The top row of p's dock (UI_H if it has none showing) */
int32_t ui_nav_dock_top(ui_page_t *p);

/** A sheet that showed over p is gone without going down (deleted with
 *  its page's content): p's dock is back (dm: GO is GO again) */
void ui_nav_sheet_gone(ui_page_t *p, bool dm);

/* ---- Phone 17c: a small piece over the live screen (a key's turn) ---- */

typedef enum {
    UI_PIECE_MOVE = 0,          /* drawn again at the next frame */
    UI_PIECE_STILL,             /* stays as drawn until ui_nav_piece_poke */
    UI_PIECE_END,               /* gone (its end callback runs) */
} ui_piece_st_t;

/* or'ed into MOVE or STILL: the picture is as it was (only its look,
 * ui_nav_piece_look, changed) */
#define UI_PIECE_SAME   0x10

/** Draw the piece's picture for time v (ms since it started, slow motion
 *  included) into px (ARGB8888, w x h, stride w * 4, cleared by the
 *  callback itself; with UI_PIECE_SAME it is left as it was). */
typedef ui_piece_st_t (*ui_piece_draw_cb_t)(uint8_t *px, int32_t w, int32_t h, int32_t v, void *user);
typedef void (*ui_piece_end_cb_t)(void *user);

/** A small picture over everything (the dock too) in the screen area a,
 *  drawn by draw once per panel frame at the panel's rate while it moves:
 *  the screen stays as LVGL draws it, only a's rectangle is drawn again
 *  per frame (the motion of a key's turn is a perspective warp the PPA
 *  cannot do: its owner works it out on the CPU, a few thousand pixels).
 *  One piece at a time: a new one ends the one before. A press anywhere
 *  ends a moving piece at once unless keep is set (the key it belongs
 *  to is still under the finger); end runs whenever it goes. The picture
 *  is zeroed when it goes (it can show what was typed). name is a fixed
 *  string for the log line with its frame rate. LVGL task. */
bool ui_nav_piece(const char *name, const lv_area_t *a, bool keep, ui_piece_draw_cb_t draw,
                  ui_piece_end_cb_t end, void *user);

/** The piece draws again (its picture changed, or it moves again) */
void ui_nav_piece_poke(void);

/** The piece's picture shown dy px lower and at opa (from its draw
 *  callback: a move LVGL draws, the picture unchanged) */
void ui_nav_piece_look(int32_t dy, lv_opa_t opa);

/** A press ends the piece from now on (keep off) */
void ui_nav_piece_release(void);

/** End the piece now (its end callback runs), if user owns it (NULL: any) */
void ui_nav_piece_stop(void *user);

/** Rebuild one page now (its data changed) */
void ui_nav_rebuild(ui_page_t *p);

/** Hand a core event to the pages */
void ui_nav_event(const sg_event_t *e);

/** Back: the top page's back handler, else pop if it is not the root */
void ui_nav_back(void);

/** Frame rate of the last transition (frames, ms) */
void ui_nav_last_fps(uint32_t *frames, uint32_t *ms);

/* ---- the calculator lock (ui_lock.c) ---- */

/** An object (the calculator) as an RGB888 image of the screen, for the
 *  unlock push; hidden objects too. NULL if out of memory. */
lv_draw_buf_t *ui_nav_snap_obj(lv_obj_t *obj);

/** Zero and free an image of ui_nav_snap_obj. */
void ui_nav_snap_free(lv_draw_buf_t **b);

/** Lock (Phone 15c): no motion. A running transition or rows end where
 *  they are and every page is hidden, for the calculator above them. */
void ui_nav_lock_cut(void);

/** Phone 19, standby: while held, the pages take their events but stay
 *  hidden and nothing moves (no transition, rows or piece) */
void ui_nav_hold(bool on);
bool ui_nav_held(void);

/** Every page from the first one match() names upwards is closed at once
 *  (never the first page of the stack) */
void ui_nav_drop_from(bool (*match)(const ui_page_def_t *def));

/** Unlock: the push forwards. The top page comes in from the right over
 *  calc (taken: zeroed and freed when done); done() after its last frame.
 *  If it cannot start, calc goes at once and the page shows as it is. */
bool ui_nav_unlock_push(lv_draw_buf_t *calc, void (*done)(void));

/** The same with the grand opening in place of the push: parts are what
 *  flies apart, the "=" key last (read before it returns). */
bool ui_nav_unlock_open(lv_draw_buf_t *calc, const ui_open_part_t *parts, int n, void (*done)(void));

/** After a lock: every page destroyed and freed, a running transition
 *  ended, the dock off, the buffers kept between transitions zeroed. */
void ui_nav_wipe(void);

/** An animation outside a transition that changes every frame (the
 *  reaction effects): while on, each frame starts as soon as the last one
 *  is handed to the panel. Counted: each on needs its off. */
void ui_nav_every_frame(bool on);

/** A scrollable object (ui_scroll_ver): while it scrolls, by the finger,
 *  its throw or an animation, frames follow each other at the vsync and
 *  the touch is read once per frame */
void ui_nav_pace_scroll(lv_obj_t *o);

#endif /* UI_NAV_H */
