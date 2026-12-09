/**
 * SimpleGo - ui_keyboard.h
 * The on-screen keyboard of Setup3bPassword.dc.html: 300 px panel, 52 px
 * keys. QWERTZ in German, QWERTY in English; shift (tap: one letter,
 * twice: caps lock), a numbers layer (123) and a symbols layer (#+=),
 * umlauts (the "ä ö ü" key for the next letter), delete (held: repeats),
 * space and an action key named for the context (Join, Done, Send,
 * Continue).
 *
 * Phone 17c: each letter key shows its second character at the top and
 * knows gestures: slide up (the capital), slide down (the second
 * character), hold (the accent row); a slide along space moves the
 * cursor, a slide left from delete takes whole words, space twice after
 * a word is a full stop (see ui_keyboard.c).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef UI_KEYBOARD_H
#define UI_KEYBOARD_H

#include <stdbool.h>
#include "lvgl.h"
#include "ui_strings.h"

typedef void (*ui_kb_action_cb_t)(void *user);

/** A keyboard at the bottom of parent that types into ta. action is the
 *  action key's text; cb runs when it is tapped. auto_cap: shift is on
 *  at the start of the text and of each word (names). */
lv_obj_t *ui_kb_create(lv_obj_t *parent, lv_obj_t *ta, ui_str_t action, bool auto_cap,
                       ui_kb_action_cb_t cb, void *user);

/** Phone 17: a conversation's keyboard (ChatScreen), UI_KB_CHAT_H high
 *  with 48 px keys; its bottom row is 123 , space . return (a new line).
 *  The caller places it. */
lv_obj_t *ui_kb_create_chat(lv_obj_t *parent, lv_obj_t *ta);

/** Point the keyboard at another textarea */
void ui_kb_set_target(lv_obj_t *kb, lv_obj_t *ta);

void ui_kb_set_action_enabled(lv_obj_t *kb, bool on);

/** Test builds: type text into the textarea of the keyboard on screen
 *  (the visible one created last). False if there is none. */
bool ui_kb_type_test(const char *utf8);

/** Test builds: press the visible keyboard's action key */
bool ui_kb_action_test(void);

/** Test builds: compare the visible keyboard's text with expect: -1 the
 *  same, -2 no keyboard, else the first character that differs; *len
 *  its length in characters */
int ui_kb_text_test(const char *expect, uint32_t *len);

/** Test builds: empty the visible keyboard's text */
bool ui_kb_clear_test(void);

/** Test builds: set a gesture threshold (value > 0) and log it; name
 *  NULL logs them all */
bool ui_kb_tune_test(const char *name, int value);

/** Test builds: log where the visible keyboard's keys are: a letter key
 *  by row and place, the others by kind, each with its centre */
bool ui_kb_keys_test(void);

#endif /* UI_KEYBOARD_H */
