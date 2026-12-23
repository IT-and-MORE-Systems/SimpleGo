/**
 * SimpleGo - ui_prefs_rules.h
 * Phone 33: what a stored setting of the Phone means: the automatic lock.
 * Pure functions without LVGL or storage; the
 * host tests reach them (tests/host/test_ui_prefs.c).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#pragma once

#include <stdint.h>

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
