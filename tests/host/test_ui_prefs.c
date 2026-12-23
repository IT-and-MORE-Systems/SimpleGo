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

/* a full record as stored; chosen 0: from before Phone 33 */
static ui_appear_t rec(uint8_t dock, uint8_t chat, uint8_t chosen)
{
    ui_appear_t a = UI_APPEAR_DEFAULT;
    a.accent = 2;
    a.go_field = 1;
    a.by_name = 1;
    a.vault_view = 0x05;
    a.bg.dock = dock;
    a.bg.chat = chat;
    a.chosen = chosen;
    return a;
}

static ui_appear_t decode(const ui_appear_t *in, size_t n)
{
    ui_appear_t out;
    ui_appear_decode(&out, in, n, 5);
    return out;
}

static void appearance(void)
{
    ui_appear_t d;
    ui_appear_decode(&d, NULL, 0, 5);          /* no record yet */
    CHECK(d.bg.dock == UI_BG_OFF && d.bg.chat == UI_BG_OFF);
    CHECK(d.version == UI_APPEAR_VERSION && sizeof(d) == 12);

    /* a sky from before Phone 33 was the default: Off, the rest kept */
    ui_appear_t a = rec(UI_BG_STARS, UI_BG_STARS, 0);
    d = decode(&a, sizeof(a));
    CHECK(d.bg.dock == UI_BG_OFF && d.bg.chat == UI_BG_OFF);
    CHECK(d.accent == 2 && d.go_field == 1 && d.by_name == 1 && d.vault_view == 0x05);

    /* Dock and chats apart; Aurora and Gold dust were chosen by hand */
    a = rec(UI_BG_STARS, UI_BG_AURORA, 0);
    d = decode(&a, sizeof(a));
    CHECK(d.bg.dock == UI_BG_OFF && d.bg.chat == UI_BG_AURORA);
    a = rec(UI_BG_DUST, UI_BG_STARS, 0);
    d = decode(&a, sizeof(a));
    CHECK(d.bg.dock == UI_BG_DUST && d.bg.chat == UI_BG_OFF);

    /* switched on after the update (saved with the mark): it stays */
    a = rec(UI_BG_STARS, UI_BG_STARS, 1);
    d = decode(&a, sizeof(a));
    CHECK(d.bg.dock == UI_BG_STARS && d.bg.chat == UI_BG_STARS);

    /* the other choices of the backgrounds stay */
    a = rec(UI_BG_OFF, UI_BG_STARS, 0);
    a.bg.strength = UI_BG_STRENGTH_FULL;
    a.bg.meteors = 0;
    d = decode(&a, sizeof(a));
    CHECK(d.bg.strength == UI_BG_STRENGTH_FULL && d.bg.meteors == 0);

    /* a record of Phone 17 (version 1, 4 bytes) */
    a = rec(UI_BG_STARS, UI_BG_STARS, 0);
    a.version = 1;
    d = decode(&a, UI_APPEAR_V1_SIZE);
    CHECK(d.accent == 2 && d.go_field == 1 && d.bg.dock == UI_BG_OFF && d.by_name == 0);

    /* not a record of ours: all defaults */
    a = rec(UI_BG_STARS, UI_BG_STARS, 1);
    a.accent = 5;
    d = decode(&a, sizeof(a));
    CHECK(d.accent == 0 && d.bg.dock == UI_BG_OFF);
    a = rec(UI_BG_STARS, UI_BG_STARS, 1);
    d = decode(&a, 11);
    CHECK(d.accent == 0 && d.bg.chat == UI_BG_OFF);
    /* broken backgrounds: the defaults, the rest kept */
    a = rec(9, UI_BG_STARS, 1);
    d = decode(&a, sizeof(a));
    CHECK(d.accent == 2 && d.bg.dock == UI_BG_OFF && d.bg.chat == UI_BG_OFF);
}

int main(void)
{
    autolock();
    appearance();
    printf("%d ok, %d failed\n", s_ok, s_bad);
    return s_bad ? 1 : 0;
}
