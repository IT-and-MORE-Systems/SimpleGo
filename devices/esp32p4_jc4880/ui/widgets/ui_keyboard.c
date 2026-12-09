/**
 * SimpleGo - ui_keyboard.c
 * The on-screen keyboard (see ui_keyboard.h).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_keyboard.h"
#include "theme/ui_theme.h"

#include <string.h>

#define KEY_H       52
#define KEY_H_CHAT  48          /* Phone 17: a conversation's keyboard */
#define KEY_GAP     6
#define KEY_RADIUS  10
#define KEY_PRESSED 0x3A3A40
/* Phone 17c (KbMain): the small grey second character centred at the
 * top of a letter key (12/600, 4 px from the top), the letter centred
 * below it (margin-top 12: 6 px under the key's centre) */
#define SECOND_C    0x8A8A92
#define SECOND_TOP  4
#define SECOND_LH   14
#define LETTER_DY   6

typedef enum { LAYER_LETTERS, LAYER_NUMBERS, LAYER_SYMBOLS } layer_t;

typedef enum {
    K_CHAR = 0, K_SHIFT, K_BKSP, K_NUM, K_ABC, K_SYM, K_UMLAUT, K_SPACE, K_ACTION, K_RETURN,
} key_kind_t;

typedef struct {
    lv_obj_t *ta;
    lv_obj_t *rows;
    lv_obj_t *action_key;
    ui_kb_action_cb_t cb;
    void *user;
    ui_str_t action;
    layer_t layer;
    uint8_t shift;          /* 0 off, 1 next letter, 2 locked */
    bool umlaut;            /* the next a, o, u, s is ä, ö, ü, ß */
    bool auto_cap;
    bool long_done;         /* a long press typed already: skip the click */
    bool action_on;
    bool chat;              /* a conversation's layout: return, no action key */
    uint32_t shift_tap_ms;
} kb_t;

static lv_obj_t *s_last;    /* the keyboard created last (test typing) */

static const char *const EN_ROWS[3] = { "qwertyuiop", "asdfghjkl", "zxcvbnm" };
static const char *const DE_ROWS[3] = { "qwertzuiop", "asdfghjkl", "yxcvbnm" };
/* the second characters by place, the same in both layouts (QWERTZ as
 * drawn): digits on the top row, then @ # € % & - + ( ), then ! ? ; : / ' " */
static const char *const SECOND[3][10] = {
    { "1", "2", "3", "4", "5", "6", "7", "8", "9", "0" },
    { "@", "#", "€", "%", "&", "-", "+", "(", ")" },
    { "!", "?", ";", ":", "/", "'", "\"" },
};
/* numbers and symbols, one UTF-8 character per entry */
static const char *const NUM_R1[] = { "1", "2", "3", "4", "5", "6", "7", "8", "9", "0", NULL };
static const char *const NUM_R2[] = { "-", "/", ":", ";", "(", ")", "€", "&", "@", "\"", NULL };
static const char *const SYM_R1[] = { "[", "]", "{", "}", "#", "^", "+", "=", "_", "~", NULL };
static const char *const SYM_R2[] = { "\\", "|", "<", ">", "$", "£", "`", "§", "°", "·", NULL };
static const char *const PUNCT[] = { ".", ",", "?", "!", "'", "%", "*", NULL };

static void build_rows(lv_obj_t *kb);
static void rebuild_later(lv_obj_t *kb);

static const char *umlaut_of(char c, bool upper)
{
    switch (c) {
    case 'a': return upper ? "Ä" : "ä";
    case 'o': return upper ? "Ö" : "ö";
    case 'u': return upper ? "Ü" : "ü";
    case 's': return "ß";
    default:  return NULL;
    }
}

static bool ta_empty(kb_t *k)
{
    const char *t = lv_textarea_get_text(k->ta);
    return !t || !t[0];
}

static void type_str(kb_t *k, const char *s)
{
    lv_textarea_add_text(k->ta, s);
}

static void after_letter(lv_obj_t *kb, kb_t *k)
{
    bool redraw = false;
    if (k->shift == 1) {
        k->shift = 0;
        redraw = true;
    }
    if (k->umlaut) {
        k->umlaut = false;
        redraw = true;
    }
    if (redraw) rebuild_later(kb);
}

/* The keys are rebuilt after the event that changed them: a key must not
 * be deleted inside its own event. */
static void rebuild_async(void *kb)
{
    build_rows(kb);
}

static void rebuild_later(lv_obj_t *kb)
{
    lv_async_call_cancel(rebuild_async, kb);
    lv_async_call(rebuild_async, kb);
}

static void key_event(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    lv_obj_t *key = lv_event_get_current_target(e);
    lv_obj_t *kb = lv_event_get_user_data(e);
    kb_t *k = lv_obj_get_user_data(kb);
    key_kind_t kind = (key_kind_t)(intptr_t)lv_obj_get_user_data(key);
    /* a letter key's letter is its last child (the second character first) */
    lv_obj_t *lbl = lv_obj_get_child(key, -1);

    if (code == LV_EVENT_LONG_PRESSED) {
        if (kind == K_CHAR && k->layer == LAYER_LETTERS && lbl && lv_obj_check_type(lbl, &lv_label_class)) {
            const char *t = lv_label_get_text(lbl);
            char c = (char)(t[0] | 0x20);
            const char *u = (t[1] == '\0') ? umlaut_of(c, t[0] >= 'A' && t[0] <= 'Z') : NULL;
            if (u) {
                type_str(k, u);
                k->long_done = true;
                after_letter(kb, k);
            }
        }
        return;
    }
    if (code == LV_EVENT_LONG_PRESSED_REPEAT) {
        if (kind == K_BKSP) {
            lv_textarea_delete_char(k->ta);
            k->long_done = true;
        }
        return;
    }
    if (code != LV_EVENT_CLICKED) return;
    if (k->long_done) {
        k->long_done = false;
        return;
    }
    switch (kind) {
    case K_CHAR: {
        const char *t = lv_label_get_text(lbl);
        type_str(k, t);
        if (k->layer == LAYER_LETTERS) after_letter(kb, k);
        break;
    }
    case K_SPACE:
        type_str(k, " ");
        if (k->auto_cap && k->shift == 0) {
            /* a new word of a name starts upper case */
            k->shift = 1;
            rebuild_later(kb);
        }
        break;
    case K_BKSP:
        lv_textarea_delete_char(k->ta);
        if (k->auto_cap && ta_empty(k) && k->shift == 0 && k->layer == LAYER_LETTERS) {
            k->shift = 1;
            rebuild_later(kb);
        }
        break;
    case K_SHIFT: {
        uint32_t now = lv_tick_get();
        if (k->shift == 1 && now - k->shift_tap_ms < 400) k->shift = 2;
        else k->shift = k->shift ? 0 : 1;
        k->shift_tap_ms = now;
        rebuild_later(kb);
        break;
    }
    case K_UMLAUT:
        if (k->layer != LAYER_LETTERS) {
            k->layer = LAYER_LETTERS;
            k->umlaut = true;
        } else {
            k->umlaut = !k->umlaut;
        }
        rebuild_later(kb);
        break;
    case K_NUM:
        k->layer = LAYER_NUMBERS;
        rebuild_later(kb);
        break;
    case K_SYM:
        k->layer = LAYER_SYMBOLS;
        rebuild_later(kb);
        break;
    case K_ABC:
        k->layer = LAYER_LETTERS;
        rebuild_later(kb);
        break;
    case K_ACTION:
        if (k->action_on && k->cb) k->cb(k->user);
        break;
    case K_RETURN:
        type_str(k, "\n");
        break;
    }
}

static int32_t key_h(lv_obj_t *kb)
{
    kb_t *k = lv_obj_get_user_data(kb);
    return k->chat ? KEY_H_CHAT : KEY_H;
}

static lv_obj_t *row_new(lv_obj_t *kb, lv_obj_t *rows)
{
    lv_obj_t *r = ui_box(rows);
    lv_obj_set_size(r, lv_pct(100), key_h(kb));
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(r, KEY_GAP, 0);
    return r;
}

static void spacer(lv_obj_t *kb, lv_obj_t *row, int grow)
{
    lv_obj_t *s = ui_box(row);
    lv_obj_set_height(s, key_h(kb));
    lv_obj_set_flex_grow(s, (uint8_t)grow);
}

/* grow: flex share in tenths (letter key 10, special 15, space 40, action 20) */
static lv_obj_t *key_new(lv_obj_t *kb, lv_obj_t *row, key_kind_t kind, int grow, uint32_t bg)
{
    lv_obj_t *key = ui_box(row);
    lv_obj_set_clickable(key, true);
    lv_obj_set_height(key, key_h(kb));
    lv_obj_set_flex_grow(key, (uint8_t)grow);
    lv_obj_set_style_radius(key, KEY_RADIUS, 0);
    lv_obj_set_style_bg_opa(key, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(key, UI_COL(bg), 0);
    lv_obj_set_style_bg_color(key, UI_COL(bg == UI_C_ACC ? UI_C_ACC_BOTTOM : KEY_PRESSED), LV_STATE_PRESSED);
    lv_obj_set_user_data(key, (void *)(intptr_t)kind);
    lv_obj_add_event_cb(key, key_event, LV_EVENT_CLICKED, kb);
    lv_obj_add_event_cb(key, key_event, LV_EVENT_LONG_PRESSED, kb);
    lv_obj_add_event_cb(key, key_event, LV_EVENT_LONG_PRESSED_REPEAT, kb);
    /* the gap belongs to the keys: a tap between two keys still hits one */
    lv_obj_set_ext_click_area(key, KEY_GAP / 2);
    return key;
}

static void key_text(lv_obj_t *key, const char *t, bool letter, uint32_t color)
{
    lv_obj_t *l = ui_label(key, letter ? UI_F_KEY : UI_F_LABEL, color, 0, t);
    lv_obj_center(l);
}

static void key_icon(lv_obj_t *key, const lv_image_dsc_t *img)
{
    lv_obj_t *i = lv_image_create(key);
    lv_image_set_src(i, img);
    lv_obj_center(i);
}

static void char_keys(lv_obj_t *kb, lv_obj_t *row, const char *const *chars)
{
    for (int i = 0; chars[i]; i++) {
        lv_obj_t *key = key_new(kb, row, K_CHAR, 10, UI_C_KEY);
        key_text(key, chars[i], true, UI_C_TEXT);
    }
}

static void letter_keys(lv_obj_t *kb, kb_t *k, lv_obj_t *row, const char *letters, int r)
{
    bool upper = k->shift != 0;
    int i = 0;
    for (const char *c = letters; *c; c++, i++) {
        char s[4] = { upper ? (char)(*c - 0x20) : *c, 0 };
        const char *u = k->umlaut ? umlaut_of(*c, upper) : NULL;
        lv_obj_t *key = key_new(kb, row, K_CHAR, 10, UI_C_KEY);
        /* the second character first (child 0), the letter (child 1) */
        lv_obj_t *sc = ui_label(key, &ui_font_inter_600_12, SECOND_C, SECOND_LH, SECOND[r][i]);
        lv_obj_align(sc, LV_ALIGN_TOP_MID, 0, SECOND_TOP);
        lv_obj_t *l = ui_label(key, UI_F_KEY, u ? UI_C_ACC : UI_C_TEXT, 0, u ? u : s);
        lv_obj_align(l, LV_ALIGN_CENTER, 0, LETTER_DY);
    }
}

static void build_rows(lv_obj_t *kb)
{
    kb_t *k = lv_obj_get_user_data(kb);
    lv_obj_clean(k->rows);
    const char *const *rows = ui_lang() == UI_LANG_DE ? DE_ROWS : EN_ROWS;
    lv_obj_t *r1 = row_new(kb, k->rows);
    lv_obj_t *r2 = row_new(kb, k->rows);
    lv_obj_t *r3 = row_new(kb, k->rows);
    lv_obj_t *r4 = row_new(kb, k->rows);
    if (k->layer == LAYER_LETTERS) {
        letter_keys(kb, k, r1, rows[0], 0);
        spacer(kb, r2, 5);
        letter_keys(kb, k, r2, rows[1], 1);
        spacer(kb, r2, 5);
        lv_obj_t *sh = key_new(kb, r3, K_SHIFT, 15, k->shift ? UI_C_KEY : UI_C_KEY_SPECIAL);
        key_icon(sh, k->shift ? &ui_img_key_shift_on : &ui_img_key_shift);
        if (k->shift == 2) {
            lv_obj_set_style_border_width(sh, 2, 0);
            lv_obj_set_style_border_color(sh, UI_COL(UI_C_ACC), 0);
        }
        letter_keys(kb, k, r3, rows[2], 2);
    } else {
        char_keys(kb, r1, k->layer == LAYER_NUMBERS ? NUM_R1 : SYM_R1);
        char_keys(kb, r2, k->layer == LAYER_NUMBERS ? NUM_R2 : SYM_R2);
        lv_obj_t *sw = key_new(kb, r3, k->layer == LAYER_NUMBERS ? K_SYM : K_NUM, 15, UI_C_KEY_SPECIAL);
        key_text(sw, k->layer == LAYER_NUMBERS ? "#+=" : "123", false, UI_C_TEXT);
        char_keys(kb, r3, PUNCT);
    }
    lv_obj_t *bk = key_new(kb, r3, K_BKSP, 15, UI_C_KEY_SPECIAL);
    key_icon(bk, &ui_img_key_backspace);

    lv_obj_t *n = key_new(kb, r4, k->layer == LAYER_LETTERS ? K_NUM : K_ABC, 15, UI_C_KEY_SPECIAL);
    key_text(n, k->layer == LAYER_LETTERS ? "123" : "ABC", false, UI_C_TEXT);
    if (k->chat) {
        /* Phone 17 (ChatScreen): 123 , space . return; umlauts by a long
         * press on a, o, u, s */
        key_text(key_new(kb, r4, K_CHAR, 10, UI_C_KEY), ",", true, UI_C_TEXT);
        lv_obj_t *sp = key_new(kb, r4, K_SPACE, 40, UI_C_KEY);
        key_text(sp, ui_str(S_KEY_SPACE), false, UI_C_TEXT);
        key_text(key_new(kb, r4, K_CHAR, 10, UI_C_KEY), ".", true, UI_C_TEXT);
        key_icon(key_new(kb, r4, K_RETURN, 15, UI_C_KEY_SPECIAL), &ui_img_key_return);
        k->action_key = NULL;
        return;
    }
    lv_obj_t *um = key_new(kb, r4, K_UMLAUT, 15, k->umlaut ? UI_C_KEY : UI_C_KEY_SPECIAL);
    key_text(um, "ä ö ü", false, k->umlaut ? UI_C_ACC : UI_C_TEXT);
    if (k->layer != LAYER_LETTERS) {
        /* umlauts belong to the letters: the key takes you back there */
        lv_obj_set_user_data(um, (void *)(intptr_t)K_UMLAUT);
    }
    lv_obj_t *sp = key_new(kb, r4, K_SPACE, 40, UI_C_KEY);
    key_text(sp, ui_str(S_KEY_SPACE), false, UI_C_TEXT);
    lv_obj_t *act = key_new(kb, r4, K_ACTION, 20, UI_C_ACC);
    key_text(act, ui_str(k->action), false, UI_C_ON_GOLD);
    lv_obj_set_style_opa(act, k->action_on ? LV_OPA_COVER : LV_OPA_40, 0);
    k->action_key = act;
}

static void kb_deleted(lv_event_t *e)
{
    lv_obj_t *kb = lv_event_get_current_target(e);
    kb_t *k = lv_obj_get_user_data(kb);
    if (s_last == kb) s_last = NULL;
    lv_async_call_cancel(rebuild_async, kb);
    lv_free(k);
}

static lv_obj_t *kb_new(lv_obj_t *parent, lv_obj_t *ta, ui_str_t action, bool auto_cap,
                        ui_kb_action_cb_t cb, void *user, bool chat)
{
    kb_t *k = lv_malloc_zeroed(sizeof(*k));
    k->ta = ta;
    k->cb = cb;
    k->user = user;
    k->action = action;
    k->auto_cap = auto_cap;
    k->action_on = true;
    k->shift = auto_cap ? 1 : 0;
    k->chat = chat;

    lv_obj_t *kb = ui_box(parent);
    lv_obj_set_clickable(kb, true);
    lv_obj_set_ignore_layout(kb, true);
    lv_obj_set_size(kb, UI_W, chat ? UI_KB_CHAT_H : UI_KB_H);
    lv_obj_align(kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(kb, UI_COL(UI_C_KEYBOARD), 0);
    lv_obj_set_style_bg_opa(kb, LV_OPA_COVER, 0);
    lv_obj_set_style_border_side(kb, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_border_width(kb, 1, 0);
    lv_obj_set_style_border_color(kb, UI_COL(UI_C_LINE), 0);
    /* padding 12px 6px 20px, rows 10 px apart (a conversation's: 12px
     * 6px 14px, rows 8 px apart) */
    lv_obj_set_style_pad_top(kb, 12, 0);
    lv_obj_set_style_pad_bottom(kb, chat ? 14 : 20, 0);
    lv_obj_set_style_pad_hor(kb, 6, 0);
    lv_obj_set_user_data(kb, k);
    k->rows = ui_box(kb);
    lv_obj_set_size(k->rows, lv_pct(100), lv_pct(100));
    lv_obj_set_flex_flow(k->rows, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(k->rows, chat ? 8 : 10, 0);
    lv_obj_add_event_cb(kb, kb_deleted, LV_EVENT_DELETE, NULL);
    build_rows(kb);
    s_last = kb;
    return kb;
}

lv_obj_t *ui_kb_create(lv_obj_t *parent, lv_obj_t *ta, ui_str_t action, bool auto_cap,
                       ui_kb_action_cb_t cb, void *user)
{
    return kb_new(parent, ta, action, auto_cap, cb, user, false);
}

lv_obj_t *ui_kb_create_chat(lv_obj_t *parent, lv_obj_t *ta)
{
    return kb_new(parent, ta, S_KEY_SPACE, false, NULL, NULL, true);
}

void ui_kb_set_target(lv_obj_t *kb, lv_obj_t *ta)
{
    kb_t *k = lv_obj_get_user_data(kb);
    k->ta = ta;
}

void ui_kb_set_action_enabled(lv_obj_t *kb, bool on)
{
    kb_t *k = lv_obj_get_user_data(kb);
    if (k->action_on == on) return;
    k->action_on = on;
    if (k->action_key) lv_obj_set_style_opa(k->action_key, on ? LV_OPA_COVER : LV_OPA_40, 0);
}

static bool visible(lv_obj_t *o)
{
    for (; o; o = lv_obj_get_parent(o)) {
        if (lv_obj_is_hidden(o)) return false;
    }
    return true;
}

bool ui_kb_type_test(const char *utf8)
{
    if (!s_last || !visible(s_last)) return false;
    kb_t *k = lv_obj_get_user_data(s_last);
    lv_textarea_add_text(k->ta, utf8);
    return true;
}

bool ui_kb_action_test(void)
{
    if (!s_last || !visible(s_last)) return false;
    kb_t *k = lv_obj_get_user_data(s_last);
    if (!k->action_on || !k->cb) return false;
    k->cb(k->user);
    return true;
}
