/**
 * SimpleGo - ui_prefs_rules.h
 * Phone 33: what two stored settings of the Phone mean: the automatic lock
 * and the appearance record. Pure functions without LVGL or storage; the
 * host tests reach them (tests/host/test_ui_prefs.c).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "widgets/ui_bg_kinds.h"

/* ---- the automatic lock ----
 * The choices are 1, 5 and 15 minutes without touch. Lock now and the
 * double tap on GO lock at once; there is no "Now" choice any more. The
 * stored values keep their meaning (an older image reads them): 1, 2 and 3.
 * 0 was "Now" (15 s); it, and any other value, counts as 1 minute. */

#define UI_AUTOLOCK_COUNT   3

/** The choice (0: 1 min, 1: 5 min, 2: 15 min) a stored value means */
static inline int ui_autolock_from_stored(uint8_t v)
{
    return v >= 1 && v <= UI_AUTOLOCK_COUNT ? v - 1 : 0;
}

/** The value stored for a choice */
static inline uint8_t ui_autolock_to_stored(int i)
{
    return (uint8_t)((i >= 0 && i < UI_AUTOLOCK_COUNT ? i : 0) + 1);
}

/** The wait of a choice, in seconds */
static inline uint32_t ui_autolock_secs(int i)
{
    static const uint32_t s[UI_AUTOLOCK_COUNT] = { 60, 300, 900 };
    return s[i >= 0 && i < UI_AUTOLOCK_COUNT ? i : 0];
}

/* ---- the appearance record ----
 * A record of the open profile (sealed, wiped with it). Version and size
 * stay, so an older image still reads accent and sorting. */

#define UI_APPEAR_VERSION   2           /* 2: Phone 17b, the backgrounds */
#define UI_APPEAR_V1_SIZE   4

typedef struct {
    uint8_t version;
    uint8_t accent;             /* 0 gold .. UI_ACCENT_COUNT-1 */
    uint8_t go_field;           /* 1: GO in the conversation's field */
    uint8_t by_name;            /* 1: the chat list's Contacts by name (A-Z);
                                 * 0 (older records too): by the last message */
    ui_bg_prefs_t bg;           /* version 2 */
    uint8_t vault_view;         /* Phone 18 addendum 3: bit (1 << area) set: the area
                                 * shows the other view than its default (0 in
                                 * older records: the defaults) */
    uint8_t chosen;             /* Phone 33: 1 in every record saved since; 0 in
                                 * older ones, whose starry sky was only the
                                 * default of then (it counts as Off) */
} ui_appear_t;

_Static_assert(sizeof(ui_appear_t) == 12, "the appearance record keeps its size");

/* Phone 17b: Subtle, shooting stars rare, white and gold; Phone 33: the Dock
 * and the chats plain */
#define UI_BG_DEFAULT   { UI_BG_OFF, UI_BG_OFF, UI_BG_STRENGTH_SUBTLE, 1, UI_BG_METEOR_RARE, UI_BG_METEOR_BOTH }
#define UI_APPEAR_DEFAULT { UI_APPEAR_VERSION, 0, 0, 0, UI_BG_DEFAULT, 0, 0 }

static inline bool ui_bg_valid(const ui_bg_prefs_t *b)
{
    return b->dock < UI_BG_KINDS && b->chat < UI_BG_KINDS && b->strength <= UI_BG_STRENGTH_FULL &&
           b->meteors <= 1 && b->often <= UI_BG_METEOR_OFTEN && b->colour <= UI_BG_METEOR_BOTH;
}

/** What a stored record of n bytes means, into *out: the defaults where it
 *  says nothing, and all defaults if it is none (accents: the accent count).
 *  Nothing is written because a record was read. */
static inline void ui_appear_decode(ui_appear_t *out, const void *rec, size_t n, int accents)
{
    *out = (ui_appear_t)UI_APPEAR_DEFAULT;
    ui_appear_t a;
    if (!rec || n > sizeof(a)) return;
    memset(&a, 0, sizeof(a));
    memcpy(&a, rec, n);
    bool v1 = a.version == 1 && n == UI_APPEAR_V1_SIZE;
    bool v2 = a.version == UI_APPEAR_VERSION && n == sizeof(a);
    if (!(v1 || v2) || a.accent >= accents) return;
    /* a record of Phone 17 (version 1) keeps its accent and GO's place, the
     * backgrounds as by default */
    out->accent = a.accent;
    out->go_field = a.go_field ? 1 : 0;
    if (!v2) return;
    out->by_name = a.by_name == 1 ? 1 : 0;
    out->vault_view = a.vault_view & 0x7F;
    out->chosen = a.chosen ? 1 : 0;
    if (!ui_bg_valid(&a.bg)) return;
    out->bg = a.bg;
    if (!a.chosen) {
        /* the sky was the default: not a choice. Aurora and Gold dust were
         * chosen by hand and stay */
        if (out->bg.dock == UI_BG_STARS) out->bg.dock = UI_BG_OFF;
        if (out->bg.chat == UI_BG_STARS) out->bg.chat = UI_BG_OFF;
    }
}
