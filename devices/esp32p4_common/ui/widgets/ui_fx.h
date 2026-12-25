/**
 * SimpleGo - ui_fx.h
 * The reaction effects of the conversation (ConversationReference).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef UI_FX_H
#define UI_FX_H

#include <stdbool.h>
#include "lvgl.h"

/* the effects, in the order of SimpleX's reaction set */
typedef enum {
    UI_FX_UP = 0,
    UI_FX_DOWN,
    UI_FX_SMILE,
    UI_FX_LAUGH,
    UI_FX_SAD,
    UI_FX_HEART,
    UI_FX_LAUNCH,
    UI_FX_CHECK,
    UI_FX_COUNT,
} ui_fx_t;

/** Play an effect over parent (above its children, clipped to it): out
 *  is true for a reaction on an own message (the bursts start right).
 *  A new effect ends the one that runs. */
void ui_fx_play(lv_obj_t *parent, ui_fx_t fx, bool out);

#endif /* UI_FX_H */
