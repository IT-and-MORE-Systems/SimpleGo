/**
 * SimpleGo - ui_go.h
 * The GO dock: one dock for every page that shows GO (the chats, the GO
 * menu, a conversation, the scan screen), above the pages, so GO stays where it is while
 * the pages move under it.
 *
 * A solid 92 px dock with a 1 px top line, the 66 px GO button 13 px from
 * its top and three chevrons on each side, all on one centre line 46 px
 * from the top (template release 1, section 3; MASTER-VORGABE ui.dock). The motion
 * is that of GoReference-approved-390x844.dc.html:
 *  - press: scale 0.94 with the press spring
 *  - drag: 10 px before it counts, then the axis locks. Sideways the button
 *    stretches into a pill (rubber band), "GO" moves against the drag,
 *    shrinks, fades and blurs, and the action label wipes in from the far
 *    end ("Scan code" right, "Create link" left). Down, "GO" sinks and the
 *    search icon appears.
 *  - release: down past 32 px opens search, sideways past 70 px scan or
 *    the one-time link; else the pill snaps back with the go spring.
 *  - tap: the GO menu (it closes the menu when it is open, and the scan
 *    screen), 280 ms after the tap
 *    if no second tap came. A second tap within 280 ms is the double tap
 *    (the calculator lock: lock now), at once and with nothing moved
 *    before it.
 *  - hold: pressed without a drag is UI_GO_HOLD at once; the release
 *    after it is no tap. 420 ms in a conversation (Phone 17), 2 s on a
 *    page with go_hold (Phone 19e: the chat list).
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
    UI_GO_HOLD,         /* held without a drag (conversation 420 ms, chat list 2 s) */
} ui_go_gesture_t;

typedef enum {
    UI_GO_OFF = 0,      /* no dock (every page without GO) */
    UI_GO_HOME,         /* chats and menu: every gesture, chevrons */
    UI_GO_CLOSE,        /* a GO page (scan): a tap closes it */
    UI_GO_CHAT,         /* a conversation: every gesture, chevrons, the hold */
} ui_go_mode_t;

/** Phone 17b: the connection GO shows at rest (MainConnecting,
 *  MainOffline): connected as always; connecting: the rim pulses
 *  (1.6 s, ease-in-out, 45 % to full with a growing glow) and a pulse
 *  line stands for "GO" (Phone 19f: while Tor connects, a turning globe,
 *  ui_go_set_tor); offline: grey, no glow. GO works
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
    UI_GO_LOOK_CANCEL,  /* Phone 24b: a menu is open: a red X (a tap closes it) */
} ui_go_look_t;

/** A gesture; x, y: where its wave and circle start (screen) */
typedef void (*ui_go_cb_t)(ui_go_gesture_t g, int x, int y);

/** Create the dock on the screen (once, after the page layer) */
void ui_go_init(lv_obj_t *screen, ui_go_cb_t cb);

/** Show the dock for a page of this kind (UI_GO_OFF hides it) */
void ui_go_set_mode(ui_go_mode_t m);

/** GO's look while the menu is open (Menu.dc.html), cross-faded */
void ui_go_set_open(bool open);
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
/** Phone 19f: what connects is Tor: the globe instead of the pulse line */
void ui_go_set_tor(bool on);

/** The sheen around the rim: once, 0.9 s from now, for 2.4 s */
void ui_go_sheen(void);

/** Centre of the GO button on the screen */
#define UI_GO_CX    240
#define UI_GO_CY    (800 - 92 + 46)
/** Where the scan and link waves start: GoReference's 330 and 60 on the
 *  390 px artboard, 135 px from the centre */
#define UI_GO_SIDE  135

/* ---- Phone 19: the Dock's side handles (ui_dockbar.c) ---- */

/** Made with the dock: the handles, their panels, under GO's layer mid */
void ui_dockbar_init(lv_obj_t *dock, lv_obj_t *mid);
/** The dock shows for a page of kind m: the handles with HOME and CHAT */
void ui_dockbar_mode(ui_go_mode_t m);
/* the handles slide in from the screen's edges, t ms of the slide already
 * gone; in_off: how far out they are then; handle: side 0 left, 1 right;
 * settle: at rest at once */
void ui_dockbar_slide_in(int32_t t);
int32_t ui_dockbar_in_off(int32_t t);
lv_obj_t *ui_dockbar_handle(int side);
void ui_dockbar_settle(void);
/** The Dock is open (or moving) */
bool ui_dockbar_open(void);
/** Closed at once, the help gone (a lock, a page change) */
void ui_dockbar_shut(void);
/** The handles and tiles as the settings are now (ui_dock.h) */
void ui_go_handles_sync(void);
/** The status bar as Settings > GO says (on or off) */
void ui_go_status_bar_sync(void);
/** Template release 1, addendum 1: the handle of the side GO opens into
 *  (dir 1 right, -1 left) slides out by px; the other side's is in */
void ui_dockbar_go_push(int dir, int32_t px);

/* ---- template release 1, addendum 1: GO opens sideways (ui_go_open.c) ---- */
/** The open GO's picture in GO's layer, under the pill at (go_x, go_y) */
void ui_go_open_init(lv_obj_t *layer, int32_t go_x, int32_t go_y);
/** Drawn open towards dir by len u (0: gone), armed or not, at scale (256 = 1) */
void ui_go_open_set(int dir, float len, bool armed, int32_t scale);
/* the finger lifted: the time to the spring back's first frame is logged */
void ui_go_open_released(void);
bool ui_go_open_shown(void);
float ui_go_open_len(void);
/** Phone 22a, tests: the areas LVGL draws in the next frames while GO is open, logged */
void ui_go_open_log(int frames);
/** Tests: the open GO's picture logged (place, a few pixels) */
void ui_go_open_report(void);

#endif /* UI_GO_H */
