/**
 * SimpleGo - ui_rich.h
 * Phone 19j: a message's SimpleX formatting, drawn.
 *
 * The message is parsed (components/sg_markdown) and laid out once, when
 * its bubble is built. The object draws its own text, chips, bars and
 * table lines; a code block or a table wider than the bubble scrolls
 * sideways inside it. Secrets are drawn as a dotted bar until tapped.
 *
 * The parsed text is decrypted content: it lives only in PSRAM with the
 * object and is zeroed when the object is deleted. Nothing is logged.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "lvgl.h"

typedef struct {
    int32_t max_w;              /* the widest the object may be */
    bool own;                   /* on the accent bubble (else the received one) */
    uint32_t fg;                /* the message's text colour */
    lv_obj_t *cached;           /* the bubble whose pictures go on a change, or NULL */
    uint32_t revealed;          /* secrets shown from the start, one bit each */
    uint32_t key;               /* the message, for on_reveal */
    void (*on_reveal)(uint32_t key, uint32_t revealed, void *user);
    void (*on_link)(const char *url, void *user);
    void *user;
    uint32_t show_max;          /* Phone 24d: bytes of the text shown; 0: a bubble's 512 */
} ui_rich_cfg_t;

/**
 * The formatted message as a child of parent, sized to its content.
 * NULL: text has no formatting (show it as a plain label), or there was no
 * memory; failed then says which.
 */
lv_obj_t *ui_rich_create(lv_obj_t *parent, const char *text, const ui_rich_cfg_t *cfg, bool *failed);

/** Phone 24d: the object shows less than its text (cut at show_max) */
bool ui_rich_cut(lv_obj_t *o);

#include "sdkconfig.h"
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
/** Phone 24e, tests: "old" draws one task per fragment again, "new" the
 *  groups; then (and for "stat") the draw calls, labels, rectangles and
 *  the time in the draw calls since the last report are logged. */
void ui_rich_test(const char *what);
#endif
