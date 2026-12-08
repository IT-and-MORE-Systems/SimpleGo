/**
 * SimpleGo - ui_keyboard.h
 * The on-screen keyboard of Setup3bPassword.dc.html: 300 px panel, 52 px
 * keys. QWERTZ in German, QWERTY in English; shift (tap: one letter,
 * double tap: caps lock), a numbers layer (123) and a symbols layer
 * (#+=), umlauts (the "ä ö ü" key for the next letter, or a long press
 * on a, o, u, s), delete (held: repeats), space and an action key named
 * for the context (Join, Done, Send, Continue).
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

#endif /* UI_KEYBOARD_H */
