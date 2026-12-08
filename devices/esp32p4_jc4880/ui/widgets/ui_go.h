/**
 * SimpleGo - ui_go.h
 * The GO dock: one dock for every page that shows GO (Phone 17b: every
 * page with a way back), above the pages, so GO stays where it is while
 * the pages move under it.
 *
 * A solid 104 px dock with a 1 px top line, the 72 px GO button centred
 * 18 px above the bottom edge and three chevrons on each side. The motion
 * is that of GoReference-approved-390x844.dc.html:
 *  - press: scale 0.94 with the press spring
 *  - drag: 10 px before it counts, then the axis locks. Sideways the button
 *    stretches into a pill (rubber band), "GO" moves against the drag,
 *    shrinks, fades and blurs, and the action label wipes in from the far
 *    end ("Scan code" right, "Create link" left). Down, "GO" sinks and the
 *    search icon appears.
 *  - release: down past 32 px opens search, sideways past 70 px scan or
 *    the one-time link; else the pill snaps back with the go spring.
 *  - tap: the GO menu (Phone 17b: on every page with GO; it closes the
 *    menu when it is open), 280 ms after the tap
 *    if no second tap came. A second tap within 280 ms is the double tap
 *    (the calculator lock: lock now), at once and with nothing moved
 *    before it.
 *  - hold (Phone 17, a conversation only): 420 ms pressed without a drag
 *    is UI_GO_HOLD at once; the release after it is no tap.
 * Phone 17b: Back sits bottom left in the dock (a glowing chevron, no
 * surface, 60 x 60 tap area) on every page with a way back; its tap is
 * ui_nav_back(). It fades in and out with the chevrons.
 *
 * In a conversation (Phone 17) GO has four looks: at rest, gold with
 * "GO" dark while the field has text (ConvMainTyping), gold with the
 * smiley while the emoji palette is open (ConvMainEmoji), and lit and
 * scaled to 1.06 while the attachment tiles are open (ConvMainTray).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef UI_GO_H
#define UI_GO_H

#include <stdbool.h>
#include "lvgl.h"

typedef enum {
    UI_GO_TAP = 0,
    UI_GO_DOWN,
    UI_GO_LEFT,
    UI_GO_RIGHT,
    UI_GO_DOUBLE,       /* a second tap within 280 ms */
    UI_GO_HOLD,         /* held 420 ms without a drag (UI_GO_CHAT) */
} ui_go_gesture_t;

typedef enum {
    UI_GO_OFF = 0,      /* no dock */
    UI_GO_HOME,         /* every page with GO: every gesture, chevrons */
    UI_GO_BACK,         /* Phone 17b, the setup: the dock with Back only, no GO */
    UI_GO_CHAT,         /* a conversation: every gesture, chevrons, the hold */
    UI_GO_KIND = 0x0F,  /* the kind of a mode */
    UI_GO_WITH_BACK = 0x10,     /* flag: Back shows (the page has a way back) */
} ui_go_mode_t;

/** Phone 17b: the connection GO shows at rest (MainConnecting,
 *  MainOffline): connected as always; connecting: the rim pulses
 *  (1.6 s, ease-in-out, 45 % to full with a growing glow) and a turning
 *  arc (1.1 s a turn) stands for "GO"; offline: grey, no glow. GO works
 *  in every state. The other looks (a conversation's field) stay. */
typedef enum {
    UI_GO_ST_ONLINE = 0,
    UI_GO_ST_CONNECTING,
    UI_GO_ST_OFFLINE,
} ui_go_status_t;

typedef enum {
    UI_GO_LOOK_REST = 0,
    UI_GO_LOOK_GOLD,    /* text in the field */
    UI_GO_LOOK_SMILEY,  /* the emoji palette open */
    UI_GO_LOOK_LIT,     /* the attachment tiles open */
} ui_go_look_t;

/** A gesture; x, y: where its wave and circle start (screen) */
typedef void (*ui_go_cb_t)(ui_go_gesture_t g, int x, int y);

/** Create the dock on the screen (once, after the page layer) */
void ui_go_init(lv_obj_t *screen, ui_go_cb_t cb);

/** Show the dock for a page of this kind (UI_GO_OFF hides it), with
 *  Back if m has UI_GO_WITH_BACK */
void ui_go_set_mode(ui_go_mode_t m);

/** GO's look while the menu is open (Menu.dc.html), cross-faded */
void ui_go_set_open(bool open);
/** The dock's mode (with its UI_GO_WITH_BACK flag) */
ui_go_mode_t ui_go_mode(void);

/** The dock object (to draw it into a page snapshot) */
lv_obj_t *ui_go_dock(void);

/** The dock above everything else on the screen */
void ui_go_front(void);

/** The glow in the accent in use (it changed) */
void ui_go_accent(void);

/** The pill back at rest at once, nothing pressed */
void ui_go_rest(void);

/** GO's look (a conversation); the scale of the lit look follows with
 *  the press spring while the dock shows, else at once */
void ui_go_set_look(ui_go_look_t look);
ui_go_look_t ui_go_look(void);

/** At rest, with the chevrons of a page of kind m and its look at once
 *  (for a page snapshot that shows the dock); the dock's own kind is not
 *  changed */
void ui_go_pose(ui_go_mode_t m, ui_go_look_t look);

/** The connection GO shows (at once; the pulse runs while the dock shows) */
void ui_go_set_status(ui_go_status_t st);
ui_go_status_t ui_go_status(void);

/** The sheen around the rim: once, 0.9 s from now, for 2.4 s */
void ui_go_sheen(void);

/** Centre of the GO button on the screen */
#define UI_GO_CX    240
#define UI_GO_CY    (800 - 18 - 36)
/** Where the scan and link waves start: GoReference's 330 and 60 on the
 *  390 px artboard, 135 px from the centre */
#define UI_GO_SIDE  135

#endif /* UI_GO_H */
