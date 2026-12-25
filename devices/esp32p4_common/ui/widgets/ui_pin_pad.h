/**
 * SimpleGo - ui_pin_pad.h
 * The PIN entry (Phone 37): dots, a line of text and a pad of 3 x 4 round
 * keys with Delete and a gold OK. With a head it is the whole screen of the
 * locked device: the lock in a gold ring, "SimpleGo", "Enter your PIN". It
 * looks like what it is; nothing on it hints at a calculator.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef UI_PIN_PAD_H
#define UI_PIN_PAD_H

#include <stdbool.h>
#include "lvgl.h"

/** OK was tapped with 4 to 12 digits. pin is wiped after the call. */
typedef void (*ui_pin_cb_t)(const char *pin, void *user);

/** Build it into parent (480 x 800). head: the lock, the name; without it
 *  the place above the dots is the caller's (a page with a top bar). */
lv_obj_t *ui_pin_pad(lv_obj_t *parent, bool head, ui_pin_cb_t cb, void *user);
/** The line above the dots; warn: in the warning colour */
void ui_pin_pad_text(lv_obj_t *pad, const char *text, bool warn);
/** The digits go (and are wiped) */
void ui_pin_pad_clear(lv_obj_t *pad);
/** Wrong: the dots shake, then they are empty */
void ui_pin_pad_wrong(lv_obj_t *pad);
/** Takes keys, or not (a check runs, a wait) */
void ui_pin_pad_enable(lv_obj_t *pad, bool on);
/** Tests: digits, 'D' delete, 'C' clear, '=' OK on the newest pad shown */
bool ui_pin_pad_test(const char *keys);

#endif /* UI_PIN_PAD_H */
