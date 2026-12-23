/**
 * SimpleGo - ui_bg_kinds.h
 * Phone 17b: the choices of the living backgrounds (the record of
 * Settings > Backgrounds). Plain types without LVGL: the host tests reach
 * them (ui_prefs_rules.h).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#pragma once

#include <stdint.h>

/** Phone 33: the plain ground of the Dock (and of the field's bar that
 *  stands in its place); MainSky's dock */
#define UI_BG_DOCK_GROUND   0x06070A

typedef enum {
    UI_BG_STARS = 0,            /* the website's night sky */
    UI_BG_AURORA,
    UI_BG_DUST,                 /* gold dust */
    UI_BG_OFF,                  /* the default since Phone 33 */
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
