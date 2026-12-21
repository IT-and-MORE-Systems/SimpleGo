/**
 * SimpleGo - ui_bg.h
 * Phone 17b: the living backgrounds (starry sky, aurora, gold dust) of the
 * dock, the conversations and the previews of Settings > Backgrounds.
 *
 * Each background is its own layer: an RGB888 picture of its area, drawn
 * by the CPU about 30 times a second and put on the frame by the PPA
 * (LVGL's image blit). Only the layer's own area is drawn again; while a
 * transition, a scroll or another effect runs at 60 fps, while the screen
 * is locked and while the area is hidden, nothing runs.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "lvgl.h"

typedef enum {
    UI_BG_STARS = 0,            /* the website's night sky (default) */
    UI_BG_AURORA,
    UI_BG_DUST,                 /* gold dust */
    UI_BG_OFF,
    UI_BG_KINDS
} ui_bg_kind_t;

typedef enum {
    UI_BG_STRENGTH_SUBTLE = 0,  /* about 55 % (ConvSkyChat), the default */
    UI_BG_STRENGTH_MEDIUM,
    UI_BG_STRENGTH_FULL,
} ui_bg_strength_t;

typedef enum {
    UI_BG_METEOR_RARE = 0,      /* every 20 to 40 s (default) */
    UI_BG_METEOR_SOMETIMES,     /* 8 to 16 s */
    UI_BG_METEOR_OFTEN,         /* 3 to 6 s */
} ui_bg_often_t;

typedef enum {
    UI_BG_METEOR_WHITE = 0,
    UI_BG_METEOR_GOLD,
    UI_BG_METEOR_BOTH,          /* 40 % gold, as on the website (default) */
} ui_bg_colour_t;

/** The choice of the open profile (stored with the accent, ui_main.c) */
typedef struct {
    uint8_t dock;               /* ui_bg_kind_t */
    uint8_t chat;               /* ui_bg_kind_t */
    uint8_t strength;           /* ui_bg_strength_t, the chats only */
    uint8_t meteors;            /* 1: shooting stars on */
    uint8_t often;              /* ui_bg_often_t */
    uint8_t colour;             /* ui_bg_colour_t */
} ui_bg_prefs_t;

/** The dock's layer after the dock was made or the choice changed */
void ui_bg_dock_sync(void);

/** A conversation's layer: behind the messages, at (0, y) of parent, as
 *  wide as the screen and h high; it is drawn again only where clip (the
 *  message list) is, so a keyboard or the field over it costs nothing */
lv_obj_t *ui_bg_chat(lv_obj_t *parent, int32_t y, int32_t h, lv_obj_t *clip);

/** A preview of Settings > Backgrounds: kind at full strength, w x h, with
 *  the corners rounded (radius) against the page's ground */
lv_obj_t *ui_bg_preview(lv_obj_t *parent, ui_bg_kind_t kind, int32_t w, int32_t h, int32_t radius);

/** A layer may have become visible (a page shown, the dock back): the
 *  frames start again (they stop on their own while nothing shows) */
void ui_bg_kick(void);

/** A chat's light moves on between the pictures it shows: its picture as
 *  it is now goes on the screen with the next frame (before a snapshot:
 *  the transition starts from the picture the screen shows) */
void ui_bg_settle(void);

/** Test builds (Phone 18 addendum 3): the backgrounds' time holds (the
 *  frames of a transition can be compared pixel by pixel), the handling of
 *  a chat's picture ahead of the screen on or off, and its counts */
void ui_bg_freeze(bool on);
void ui_bg_ahead_fix(bool on);
/** Phone 19h, tests: a layer without corners drawn in strips (on, the
 *  default) or as one picture by LVGL as before (off, for a comparison) */
void ui_bg_strips(bool on);
void ui_bg_ahead_report(bool reset);
/** Phone 19w, tests: 1 the base kept as before (Phone 19v) and every row
 *  part made again compared with it, 0 the base made again where needed
 *  (the default), 2 the comparison's counts */
void ui_bg_check(int mode);
/** Phone 19w, tests: the shared motions as at ms after the start, held */
void ui_bg_time(uint32_t ms);
/** Phone 19w, tests: the time a whole chat layer takes to make (logged) */
void ui_bg_cost(void);
#include "sdkconfig.h"
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
/** Phone 24f, tests: the strips' unit's work since the reset (logged) */
void ui_bg_timing(bool reset);
#endif

/** Test builds: the measurement over ms milliseconds (frame and layer
 *  times, the CPU share), logged */
void ui_bg_measure(uint32_t ms);
