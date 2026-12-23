/**
 * SimpleGo - test_ui_prefs.c
 * Phone 33: the meaning of the Phone's stored settings
 * (devices/esp32p4_jc4880/ui/ui_prefs_rules.h).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include <stdio.h>

#include "ui_prefs_rules.h"

static int s_ok, s_bad;

static void check(int cond, const char *what, int line)
{
    if (cond) {
        s_ok++;
        printf("ok   %s\n", what);
        return;
    }
    s_bad++;
    printf("FAILED line %d: %s\n", line, what);
}
#define CHECK(c) check((c), #c, __LINE__)

static void autolock(void)
{
    CHECK(UI_AUTOLOCK_COUNT == 3);
    /* the stored values keep their meaning */
    CHECK(ui_autolock_secs(ui_autolock_from_stored(1)) == 60);
    CHECK(ui_autolock_secs(ui_autolock_from_stored(2)) == 300);
    CHECK(ui_autolock_secs(ui_autolock_from_stored(3)) == 900);
    /* 0 was "Now": 1 minute, as every other value */
    CHECK(ui_autolock_from_stored(0) == 0);
    CHECK(ui_autolock_secs(ui_autolock_from_stored(0)) == 60);
    CHECK(ui_autolock_from_stored(4) == 0);
    CHECK(ui_autolock_from_stored(255) == 0);
    /* what is written is read back, and is never 0 */
    for (int i = 0; i < UI_AUTOLOCK_COUNT; i++) {
        CHECK(ui_autolock_to_stored(i) == i + 1);
        CHECK(ui_autolock_from_stored(ui_autolock_to_stored(i)) == i);
    }
    CHECK(ui_autolock_to_stored(-1) == 1);
    CHECK(ui_autolock_to_stored(3) == 1);
}

int main(void)
{
    autolock();
    printf("%d ok, %d failed\n", s_ok, s_bad);
    return s_bad ? 1 : 0;
}
