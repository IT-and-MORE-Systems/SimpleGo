/**
 * SimpleGo - ui_keyboard.c
 * The on-screen keyboard (see ui_keyboard.h).
 *
 * Phone 17c: the letter keys know gestures. The keyboard follows the
 * finger itself (pressed, pressing, released) instead of LVGL's clicks:
 *
 *   tap                  the letter (upper case after Shift)
 *   slide up             the capital; the key turns over upwards
 *   slide down           its grey second character; the key turns over
 *                        downwards
 *   hold                 the accent row (ui_kb_fx); slide to one, let go
 *   slide on space       the cursor, one character per step
 *   slide left on delete whole words, more the further; let go deletes,
 *                        back cancels
 *   Shift twice          caps lock until Shift is tapped again
 *   space twice          after a word: a full stop and a space
 *
 * A slide counts from SLIDE_PX of vertical travel inside the first
 * SLIDE_MS, mainly vertical; anything else is a tap. The character of a
 * slide goes in when the finger goes (a slide up held still brings the
 * accent row in capitals), so a slide types exactly one character.
 *
 * Nothing typed is logged. Test builds log the gestures' kinds and
 * timings, never a key or a character.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_keyboard.h"
#include "ui_kb_fx.h"
#include "theme/ui_theme.h"
#include "sdkconfig.h"
#include "esp_log.h"
#include "misc/lv_area_private.h"   /* lv_area_is_point_on */
#include "misc/lv_text_private.h"   /* the UTF-8 helpers */

#include <stdio.h>
#include <stdlib.h>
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

static const char *TAG = "UI_KB";

/* the gestures' thresholds (test builds can change them: ui_kb_tune_test) */
static struct {
    int32_t slide_px;       /* a slide: this much vertical travel ... */
    int32_t slide_ms;       /* ... inside this time from the press */
    int32_t hold_ms;        /* held still this long: the accent row */
    int32_t still_ms;       /* a slide up held still this long: the capitals' row */
    int32_t still_px;       /*   (still: moving less than this) */
    int32_t sel_px;         /* the row's choice follows the finger after this */
    int32_t cursor_px;      /* space: one character per this many px */
    int32_t word_px;        /* delete: the first word after this many px left */
    int32_t word_step_px;   /*   and one more per this many */
    int32_t shift_ms;       /* Shift twice inside this: caps lock */
    int32_t space_ms;       /* space twice inside this: a full stop */
    int32_t jump_px;        /* one step of the finger this long: a new key */
} s_t = { 18, 250, 350, 200, 10, 6, 12, 16, 36, 300, 400, 40 };

typedef enum { LAYER_LETTERS, LAYER_NUMBERS, LAYER_SYMBOLS } layer_t;

typedef enum {
    K_CHAR = 0, K_SHIFT, K_BKSP, K_NUM, K_ABC, K_SYM, K_UMLAUT, K_SPACE, K_ACTION, K_RETURN,
} key_kind_t;

/* what the finger does on the keyboard now */
typedef enum {
    G_NONE = 0,
    G_LETTER,               /* on a letter key: a tap so far */
    G_SLID,                 /* a slide (up or down), the key turning */
    G_ROW,                  /* the accent row */
    G_SPACE,                /* on space: a tap so far */
    G_CURSOR,               /* sliding along space */
    G_BKSP,                 /* on delete: a tap so far */
    G_WORDS,                /* sliding left from delete */
    G_REPEAT,               /* delete held: repeating */
} g_phase_t;

typedef struct {
    g_phase_t ph;
    lv_obj_t *key;
    lv_point_t p0, last, still_p;
    uint32_t t0, t_slide, still_t;
    bool up;
    bool far;               /* went SLIDE_PX from the press: not a hold */
    /* the accent row */
    int acc;                /* index into ACC */
    bool caps;
    int sel;
    bool sel_moves;
    lv_point_t row_p;
    /* space and delete */
    int32_t steps;
    uint32_t words, sel_chars;
} gest_t;

typedef struct {
    lv_obj_t *ta;
    lv_obj_t *rows;
    lv_obj_t *action_key;
    lv_obj_t *shift_key;
    lv_obj_t *umlaut_key;
    ui_kb_action_cb_t cb;
    void *user;
    ui_str_t action;
    layer_t layer;
    uint8_t shift;          /* 0 off, 1 next letter, 2 locked */
    bool umlaut;            /* the next a, o, u, s is ä, ö, ü, ß */
    bool auto_cap;
    bool action_on;
    bool chat;              /* a conversation's layout: return, no action key */
    uint32_t shift_tap_ms;
    uint32_t space_ms;      /* the last space typed by a tap (0: none since) */
    gest_t g;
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

/* the accent rows; de: the German one, chosen when the row comes (-1: the
 * one under the finger). ß stays ß in capitals. */
typedef struct {
    char c;
    int8_t de;
    const char *lo[8];
    const char *up[8];
} acc_t;

static const acc_t ACC[] = {
    { 'a', 3, { "à", "á", "â", "ä", "æ", "ã", "å", "ā" }, { "À", "Á", "Â", "Ä", "Æ", "Ã", "Å", "Ā" } },
    { 'e', -1, { "è", "é", "ê", "ë", "ē", "ė", "ę" }, { "È", "É", "Ê", "Ë", "Ē", "Ė", "Ę" } },
    { 'i', -1, { "ì", "í", "î", "ï", "ī", "į" }, { "Ì", "Í", "Î", "Ï", "Ī", "Į" } },
    { 'o', 3, { "ò", "ó", "ô", "ö", "õ", "ø", "ō", "œ" }, { "Ò", "Ó", "Ô", "Ö", "Õ", "Ø", "Ō", "Œ" } },
    { 'u', 3, { "ù", "ú", "û", "ü", "ū" }, { "Ù", "Ú", "Û", "Ü", "Ū" } },
    { 's', 0, { "ß", "ś", "š" }, { "ß", "Ś", "Š" } },
    { 'c', -1, { "ç", "ć", "č" }, { "Ç", "Ć", "Č" } },
    { 'n', -1, { "ñ", "ń" }, { "Ñ", "Ń" } },
    { 'y', -1, { "ÿ" }, { "Ÿ" } },
    { 'z', -1, { "ž", "ź", "ż" }, { "Ž", "Ź", "Ż" } },
    { 'l', -1, { "ł" }, { "Ł" } },
};
#define ACC_N ((int)(sizeof(ACC) / sizeof(ACC[0])))

static void build_rows(lv_obj_t *kb);
static void rebuild_later(lv_obj_t *kb);

#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
/* test builds: the gesture's kind and timing; never a key or a character */
#define GLOG(fmt, ...) ESP_LOGI(TAG, "gesture " fmt, ##__VA_ARGS__)  // log-ok: gesture kinds and timings only
#else
#define GLOG(fmt, ...) do { if (0) printf(fmt, ##__VA_ARGS__); } while (0)    /* checked, never built in */
#endif

/* ---- keys ---- */

/* a key's user data: its kind, and for a letter key its letter (lower
 * case) and place (row, index) */
#define KEY_DATA(kind, ch, r, i) ((void *)(intptr_t)((kind) | ((uint32_t)(uint8_t)(ch) << 8) | ((r) << 16) | ((i) << 20)))

static key_kind_t kind_of(lv_obj_t *key)
{
    return (key_kind_t)((intptr_t)lv_obj_get_user_data(key) & 0xFF);
}

static char letter_of(lv_obj_t *key)
{
    return (char)(((intptr_t)lv_obj_get_user_data(key) >> 8) & 0xFF);
}

static const char *second_of(lv_obj_t *key)
{
    intptr_t d = (intptr_t)lv_obj_get_user_data(key);
    return SECOND[(d >> 16) & 0x3][(d >> 20) & 0xF];
}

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

/* the letter key c types (and shows) now */
static const char *letter_text(kb_t *k, char c, bool upper, char buf[2])
{
    const char *u = k->umlaut ? umlaut_of(c, upper) : NULL;
    if (u) return u;
    buf[0] = upper ? (char)(c - 0x20) : c;
    buf[1] = '\0';
    return buf;
}

static int acc_of(char c)
{
    for (int i = 0; i < ACC_N; i++) {
        if (ACC[i].c == c) return i;
    }
    return -1;
}

static int acc_count(int a)
{
    int n = 0;
    while (n < 8 && ACC[a].lo[n]) n++;
    return n;
}

/* ---- typing ---- */

static bool ta_empty(kb_t *k)
{
    const char *t = lv_textarea_get_text(k->ta);
    return !t || !t[0];
}

static void type_str(kb_t *k, const char *s)
{
    lv_textarea_add_text(k->ta, s);
}

/* the look of the keys that follow the state, in place (a key keeps its
 * object: its turn may still be showing) */
static void relabel(lv_obj_t *kb)
{
    kb_t *k = lv_obj_get_user_data(kb);
    if (k->layer != LAYER_LETTERS) return;
    bool upper = k->shift != 0;
    for (uint32_t r = 0; r < lv_obj_get_child_count(k->rows); r++) {
        lv_obj_t *row = lv_obj_get_child(k->rows, (int32_t)r);
        for (uint32_t i = 0; i < lv_obj_get_child_count(row); i++) {
            lv_obj_t *key = lv_obj_get_child(row, (int32_t)i);
            if (kind_of(key) != K_CHAR || !letter_of(key)) continue;
            char c = letter_of(key), buf[2];
            const char *u = k->umlaut ? umlaut_of(c, upper) : NULL;
            lv_obj_t *l = lv_obj_get_child(key, -1);
            lv_label_set_text(l, letter_text(k, c, upper, buf));
            lv_obj_set_style_text_color(l, UI_COL(u ? UI_C_ACC : UI_C_TEXT), 0);
        }
    }
    if (k->shift_key) {
        /* off: dark; on: lit; caps lock: filled in the accent */
        lv_obj_t *sh = k->shift_key;
        uint32_t bg = k->shift == 2 ? UI_C_ACC : k->shift ? UI_C_KEY : UI_C_KEY_SPECIAL;
        lv_obj_set_style_bg_color(sh, UI_COL(bg), 0);
        lv_obj_set_style_bg_color(sh, UI_COL(k->shift == 2 ? UI_C_ACC_BOTTOM : KEY_PRESSED), LV_STATE_PRESSED);
        lv_obj_t *ic = lv_obj_get_child(sh, 0);
        lv_image_set_src(ic, k->shift ? &ui_img_key_shift_on : &ui_img_key_shift);
        lv_obj_set_style_image_recolor(ic, UI_COL(UI_C_ON_GOLD), 0);
        lv_obj_set_style_image_recolor_opa(ic, k->shift == 2 ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    }
    if (k->umlaut_key) {
        lv_obj_set_style_bg_color(k->umlaut_key, UI_COL(k->umlaut ? UI_C_KEY : UI_C_KEY_SPECIAL), 0);
        lv_obj_set_style_text_color(lv_obj_get_child(k->umlaut_key, 0), UI_COL(k->umlaut ? UI_C_ACC : UI_C_TEXT), 0);
    }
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
    k->space_ms = 0;
    if (redraw) relabel(kb);
}

/* a tap on a letter key */
static void type_letter(lv_obj_t *kb, kb_t *k, lv_obj_t *key)
{
    char buf[2];
    type_str(k, letter_text(k, letter_of(key), k->shift != 0, buf));
    after_letter(kb, k);
}

/* the cursor's byte in the text, and the character before byte b */
static uint32_t prev_char(const char *t, uint32_t b)
{
    if (b == 0) return 0;
    b--;
    while (b > 0 && ((uint8_t)t[b] & 0xC0) == 0x80) b--;
    return b;
}

static bool is_space(char c)
{
    return c == ' ' || c == '\n';
}

/* the characters before the cursor that n words take (a word and the
 * spaces after it) */
static uint32_t words_back(kb_t *k, uint32_t n)
{
    const char *t = lv_textarea_get_text(k->ta);
    uint32_t cur = lv_textarea_get_cursor_pos(k->ta);
    uint32_t b = lv_text_encoded_get_byte_id(t, cur);
    uint32_t chars = 0;
    for (uint32_t w = 0; w < n && b > 0; w++) {
        while (b > 0) {
            uint32_t p = prev_char(t, b);
            if (!is_space(t[p])) break;
            b = p;
            chars++;
        }
        while (b > 0) {
            uint32_t p = prev_char(t, b);
            if (is_space(t[p])) break;
            b = p;
            chars++;
        }
    }
    return chars;
}

static void show_selection(kb_t *k, uint32_t chars)
{
    lv_obj_t *l = lv_textarea_get_label(k->ta);
    if (!chars) {
        lv_label_set_text_selection_start(l, LV_LABEL_TEXT_SELECTION_OFF);
        lv_label_set_text_selection_end(l, LV_LABEL_TEXT_SELECTION_OFF);
        return;
    }
    uint32_t cur = lv_textarea_get_cursor_pos(k->ta);
    lv_obj_set_style_bg_color(l, UI_COL(UI_C_ACC), LV_PART_SELECTED);
    lv_obj_set_style_text_color(l, UI_COL(UI_C_ON_GOLD), LV_PART_SELECTED);
    lv_label_set_text_selection_start(l, cur - chars);
    lv_label_set_text_selection_end(l, cur);
}

static void type_space(lv_obj_t *kb, kb_t *k)
{
    uint32_t now = lv_tick_get();
    const char *t = lv_textarea_get_text(k->ta);
    uint32_t b = lv_text_encoded_get_byte_id(t, lv_textarea_get_cursor_pos(k->ta));
    /* space twice after a word: a full stop and a space */
    if (k->space_ms && now - k->space_ms < (uint32_t)s_t.space_ms && b >= 2 && t[b - 1] == ' ') {
        uint32_t p = prev_char(t, b - 1);
        char c = t[p];
        bool word = ((uint8_t)c & 0x80) || (c >= '0' && c <= '9') || ((c | 0x20) >= 'a' && (c | 0x20) <= 'z');
        if (word) {
            lv_textarea_delete_char(k->ta);
            type_str(k, ". ");
            GLOG("double space after %lu ms", (unsigned long)(now - k->space_ms));
            k->space_ms = 0;
            return;
        }
    }
    type_str(k, " ");
    k->space_ms = now;
    if (k->auto_cap && k->shift == 0) {
        /* a new word of a name starts upper case */
        k->shift = 1;
        relabel(kb);
    }
}

static void type_bksp(lv_obj_t *kb, kb_t *k)
{
    lv_textarea_delete_char(k->ta);
    k->space_ms = 0;
    if (k->auto_cap && ta_empty(k) && k->shift == 0 && k->layer == LAYER_LETTERS) {
        k->shift = 1;
        relabel(kb);
    }
}

/* ---- the gestures ---- */

static int32_t dist(const lv_point_t *a, const lv_point_t *b)
{
    return LV_MAX(LV_ABS(a->x - b->x), LV_ABS(a->y - b->y));
}

/* the letter key under p (the gap belongs to the keys), or NULL */
static lv_obj_t *letter_key_at(kb_t *k, const lv_point_t *p)
{
    for (uint32_t r = 0; r < lv_obj_get_child_count(k->rows); r++) {
        lv_obj_t *row = lv_obj_get_child(k->rows, (int32_t)r);
        for (uint32_t i = 0; i < lv_obj_get_child_count(row); i++) {
            lv_obj_t *key = lv_obj_get_child(row, (int32_t)i);
            if (kind_of(key) != K_CHAR || !letter_of(key)) continue;
            lv_area_t a;
            lv_obj_get_coords(key, &a);
            lv_area_increase(&a, KEY_GAP / 2, KEY_GAP / 2);
            if (lv_area_is_point_on(&a, p, 0)) return key;
        }
    }
    return NULL;
}

static void g_start(kb_t *k, g_phase_t ph, lv_obj_t *key, const lv_point_t *p)
{
    memset(&k->g, 0, sizeof(k->g));
    k->g.ph = ph;
    k->g.key = key;
    k->g.p0 = k->g.last = k->g.still_p = *p;
    k->g.t0 = k->g.still_t = lv_tick_get();
}

static void row_open(kb_t *k, bool caps, const lv_point_t *p)
{
    gest_t *g = &k->g;
    int a = acc_of(letter_of(g->key));
    if (a < 0) return;
    int n = acc_count(a);
    ui_kb_fx_end();
    if (!ui_kb_fx_row(g->key, caps ? ACC[a].up : ACC[a].lo, n, -1)) return;
    int sel = ACC[a].de >= 0 ? ACC[a].de : ui_kb_fx_row_hit(p);
    ui_kb_fx_row_sel(sel);
    g->ph = G_ROW;
    g->acc = a;
    g->caps = caps;
    g->sel = sel;
    g->sel_moves = false;
    g->row_p = *p;
    GLOG("accent row after %lu ms", (unsigned long)(lv_tick_get() - g->t0));
}

static void g_pressing(lv_obj_t *kb, kb_t *k, const lv_point_t *p)
{
    gest_t *g = &k->g;
    uint32_t now = lv_tick_get();
    uint32_t dt = now - g->t0;
    int32_t dx = p->x - g->p0.x, dy = p->y - g->p0.y;

    /* the finger jumped (a second finger, a touch the panel did not see
     * lifted): the first key was a tap, the new one starts */
    if (g->ph == G_LETTER && dist(p, &g->last) > s_t.jump_px) {
        lv_obj_t *nk = letter_key_at(k, p);
        type_letter(kb, k, g->key);
        GLOG("jump after %lu ms: a tap and a new key", (unsigned long)dt);
        if (nk) g_start(k, G_LETTER, nk, p);
        else g->ph = G_NONE;
        return;
    }
    g->last = *p;
    if (dist(p, &g->still_p) > s_t.still_px) {
        g->still_p = *p;
        g->still_t = now;
    }

    switch (g->ph) {
    case G_LETTER:
        if (LV_ABS(dx) >= s_t.slide_px || LV_ABS(dy) >= s_t.slide_px) g->far = true;
        if ((int32_t)dt <= s_t.slide_ms && LV_ABS(dy) >= s_t.slide_px && 2 * LV_ABS(dy) > 3 * LV_ABS(dx)) {
            char buf[2];
            g->up = dy < 0;
            const char *face = g->up ? letter_text(k, letter_of(g->key), true, buf) : second_of(g->key);
            ui_kb_fx_turn(g->key, g->up, face);
            g->ph = G_SLID;
            g->t_slide = now;
            GLOG("slide %s after %lu ms", g->up ? "up" : "down", (unsigned long)dt);
        } else if ((int32_t)dt >= s_t.hold_ms && !g->far) {
            row_open(k, k->shift != 0, p);
        }
        break;
    case G_SLID:
        /* a slide up held still: the capitals' accent row */
        if (g->up && (int32_t)(now - g->still_t) >= s_t.still_ms && (int32_t)dt >= s_t.hold_ms &&
            acc_of(letter_of(g->key)) >= 0) {
            row_open(k, true, p);
        }
        break;
    case G_ROW: {
        if (!g->sel_moves && dist(p, &g->row_p) >= s_t.sel_px) g->sel_moves = true;
        if (g->sel_moves) {
            g->sel = ui_kb_fx_row_hit(p);
            ui_kb_fx_row_sel(g->sel);
        }
        break;
    }
    case G_SPACE:
    case G_CURSOR: {
        if (g->ph == G_SPACE && LV_ABS(dx) < s_t.cursor_px) break;
        g->ph = G_CURSOR;
        int32_t to = dx / s_t.cursor_px;
        while (g->steps < to) {
            lv_textarea_cursor_right(k->ta);
            g->steps++;
        }
        while (g->steps > to) {
            lv_textarea_cursor_left(k->ta);
            g->steps--;
        }
        break;
    }
    case G_BKSP:
    case G_WORDS: {
        uint32_t n = dx <= -s_t.word_px ? 1 + (uint32_t)((-dx - s_t.word_px) / s_t.word_step_px) : 0;
        if (g->ph == G_BKSP && !n) break;
        g->ph = G_WORDS;
        if (n == g->words) break;
        g->words = n;
        g->sel_chars = words_back(k, n);
        show_selection(k, g->sel_chars);
        break;
    }
    default:
        break;
    }
}

static void g_release(lv_obj_t *kb, kb_t *k)
{
    gest_t *g = &k->g;
    uint32_t dt = lv_tick_get() - g->t0;
    switch (g->ph) {
    case G_LETTER:
        ui_kb_fx_end();
        type_letter(kb, k, g->key);
        GLOG("tap, %lu ms", (unsigned long)dt);
        break;
    case G_SLID:
        if (g->up) {
            char buf[2];
            type_str(k, letter_text(k, letter_of(g->key), true, buf));
            after_letter(kb, k);
        } else {
            type_str(k, second_of(g->key));
            k->space_ms = 0;
        }
        /* the face settles into the key as it looks now */
        ui_kb_fx_turn_release();
        GLOG("slide %s, %lu ms", g->up ? "up" : "down", (unsigned long)dt);
        break;
    case G_ROW: {
        int sel = g->sel;
        ui_kb_fx_end();
        if (sel >= 0 && sel < acc_count(g->acc)) {
            type_str(k, g->caps ? ACC[g->acc].up[sel] : ACC[g->acc].lo[sel]);
            after_letter(kb, k);
            GLOG("accent chosen, %lu ms", (unsigned long)dt);
        } else {
            GLOG("accent row cancelled, %lu ms", (unsigned long)dt);
        }
        break;
    }
    case G_SPACE:
        type_space(kb, k);
        GLOG("space, %lu ms", (unsigned long)dt);
        break;
    case G_CURSOR:
        GLOG("cursor %ld steps, %lu ms", (long)g->steps, (unsigned long)dt);
        break;
    case G_BKSP:
        type_bksp(kb, k);
        GLOG("delete, %lu ms", (unsigned long)dt);
        break;
    case G_WORDS:
        show_selection(k, 0);
        for (uint32_t i = 0; i < g->sel_chars; i++) lv_textarea_delete_char(k->ta);
        if (g->sel_chars) {
            k->space_ms = 0;
            if (k->auto_cap && ta_empty(k) && k->shift == 0) {
                k->shift = 1;
                relabel(kb);
            }
        }
        GLOG("%s %lu words, %lu ms", g->sel_chars ? "deleted" : "cancelled", (unsigned long)g->words,
             (unsigned long)dt);
        break;
    case G_REPEAT:
        GLOG("delete held, %lu ms", (unsigned long)dt);
        break;
    default:
        break;
    }
    g->ph = G_NONE;
    g->key = NULL;
}

static void g_lost(kb_t *k)
{
    if (k->g.ph == G_WORDS) show_selection(k, 0);
    if (k->g.ph == G_SLID) ui_kb_fx_turn_release();
    else if (k->g.ph != G_NONE) ui_kb_fx_end();
    k->g.ph = G_NONE;
    k->g.key = NULL;
}

/* letter keys, space and delete: the finger, step by step */
static void gesture_event(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    lv_obj_t *key = lv_event_get_current_target(e);
    lv_obj_t *kb = lv_event_get_user_data(e);
    kb_t *k = lv_obj_get_user_data(kb);
    lv_indev_t *in = lv_indev_active();
    lv_point_t p = { 0, 0 };
    if (in) lv_indev_get_point(in, &p);

    switch (code) {
    case LV_EVENT_PRESSED: {
        key_kind_t kind = kind_of(key);
        g_start(k, kind == K_SPACE ? G_SPACE : kind == K_BKSP ? G_BKSP : G_LETTER, key, &p);
        break;
    }
    case LV_EVENT_PRESSING:
        if (k->g.ph != G_NONE) g_pressing(kb, k, &p);
        break;
    case LV_EVENT_LONG_PRESSED_REPEAT:
        /* delete held without a slide: one character at a time */
        if (k->g.ph == G_BKSP || k->g.ph == G_REPEAT) {
            k->g.ph = G_REPEAT;
            type_bksp(kb, k);
        }
        break;
    case LV_EVENT_RELEASED:
        if (k->g.ph != G_NONE) g_release(kb, k);
        break;
    case LV_EVENT_PRESS_LOST:
        g_lost(k);
        break;
    default:
        break;
    }
}

/* ---- the other keys: a click ---- */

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
    lv_obj_t *key = lv_event_get_current_target(e);
    lv_obj_t *kb = lv_event_get_user_data(e);
    kb_t *k = lv_obj_get_user_data(kb);

    switch (kind_of(key)) {
    case K_CHAR:
        type_str(k, lv_label_get_text(lv_obj_get_child(key, -1)));
        k->space_ms = 0;
        break;
    case K_SHIFT: {
        uint32_t now = lv_tick_get();
        if (k->shift == 2) {
            k->shift = 0;
        } else if (k->shift == 1 && k->shift_tap_ms && now - k->shift_tap_ms < (uint32_t)s_t.shift_ms) {
            k->shift = 2;
            GLOG("caps lock after %lu ms", (unsigned long)(now - k->shift_tap_ms));
        } else {
            k->shift = k->shift ? 0 : 1;
        }
        k->shift_tap_ms = k->shift == 1 ? now : 0;
        relabel(kb);
        break;
    }
    case K_UMLAUT:
        if (k->layer != LAYER_LETTERS) {
            k->layer = LAYER_LETTERS;
            k->umlaut = true;
            rebuild_later(kb);
        } else {
            k->umlaut = !k->umlaut;
            relabel(kb);
        }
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
        k->space_ms = 0;
        break;
    default:
        break;
    }
}

/* ---- building ---- */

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
static lv_obj_t *key_new(lv_obj_t *kb, lv_obj_t *row, void *data, int grow, uint32_t bg)
{
    lv_obj_t *key = ui_box(row);
    lv_obj_set_clickable(key, true);
    /* the finger stays with its key, and a slide never scrolls what is behind */
    lv_obj_set_press_lock(key, true);
    lv_obj_set_scroll_chain_hor(key, false);
    lv_obj_set_scroll_chain_ver(key, false);
    lv_obj_set_height(key, key_h(kb));
    lv_obj_set_flex_grow(key, (uint8_t)grow);
    lv_obj_set_style_radius(key, KEY_RADIUS, 0);
    lv_obj_set_style_bg_opa(key, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(key, UI_COL(bg), 0);
    lv_obj_set_style_bg_color(key, UI_COL(bg == UI_C_ACC ? UI_C_ACC_BOTTOM : KEY_PRESSED), LV_STATE_PRESSED);
    lv_obj_set_user_data(key, data);
    key_kind_t kind = kind_of(key);
    bool gestures = (kind == K_CHAR && letter_of(key)) || kind == K_SPACE || kind == K_BKSP;
    if (gestures) {
        lv_obj_add_event_cb(key, gesture_event, LV_EVENT_PRESSED, kb);
        lv_obj_add_event_cb(key, gesture_event, LV_EVENT_PRESSING, kb);
        lv_obj_add_event_cb(key, gesture_event, LV_EVENT_RELEASED, kb);
        lv_obj_add_event_cb(key, gesture_event, LV_EVENT_PRESS_LOST, kb);
        if (kind == K_BKSP) lv_obj_add_event_cb(key, gesture_event, LV_EVENT_LONG_PRESSED_REPEAT, kb);
    } else {
        lv_obj_add_event_cb(key, key_event, LV_EVENT_CLICKED, kb);
    }
    /* the gap belongs to the keys: a tap between two keys still hits one */
    lv_obj_set_ext_click_area(key, KEY_GAP / 2);
    return key;
}

#define PLAIN(kind) KEY_DATA(kind, 0, 0, 0)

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
        lv_obj_t *key = key_new(kb, row, PLAIN(K_CHAR), 10, UI_C_KEY);
        key_text(key, chars[i], true, UI_C_TEXT);
    }
}

static void letter_keys(lv_obj_t *kb, kb_t *k, lv_obj_t *row, const char *letters, int r)
{
    bool upper = k->shift != 0;
    int i = 0;
    for (const char *c = letters; *c; c++, i++) {
        char buf[2];
        bool um = k->umlaut && umlaut_of(*c, upper);
        lv_obj_t *key = key_new(kb, row, KEY_DATA(K_CHAR, *c, r, i), 10, UI_C_KEY);
        /* the second character first (child 0), the letter (child 1) */
        lv_obj_t *sc = ui_label(key, &ui_font_inter_600_12, SECOND_C, SECOND_LH, SECOND[r][i]);
        lv_obj_align(sc, LV_ALIGN_TOP_MID, 0, SECOND_TOP);
        lv_obj_t *l = ui_label(key, UI_F_KEY, um ? UI_C_ACC : UI_C_TEXT, 0, letter_text(k, *c, upper, buf));
        lv_obj_align(l, LV_ALIGN_CENTER, 0, LETTER_DY);
    }
}

static void build_rows(lv_obj_t *kb)
{
    kb_t *k = lv_obj_get_user_data(kb);
    ui_kb_fx_end();
    memset(&k->g, 0, sizeof(k->g));
    lv_obj_clean(k->rows);
    k->shift_key = NULL;
    k->umlaut_key = NULL;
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
        k->shift_key = key_new(kb, r3, PLAIN(K_SHIFT), 15, UI_C_KEY_SPECIAL);
        key_icon(k->shift_key, &ui_img_key_shift);
        letter_keys(kb, k, r3, rows[2], 2);
    } else {
        char_keys(kb, r1, k->layer == LAYER_NUMBERS ? NUM_R1 : SYM_R1);
        char_keys(kb, r2, k->layer == LAYER_NUMBERS ? NUM_R2 : SYM_R2);
        lv_obj_t *sw = key_new(kb, r3, PLAIN(k->layer == LAYER_NUMBERS ? K_SYM : K_NUM), 15, UI_C_KEY_SPECIAL);
        key_text(sw, k->layer == LAYER_NUMBERS ? "#+=" : "123", false, UI_C_TEXT);
        char_keys(kb, r3, PUNCT);
    }
    lv_obj_t *bk = key_new(kb, r3, PLAIN(K_BKSP), 15, UI_C_KEY_SPECIAL);
    key_icon(bk, &ui_img_key_backspace);

    lv_obj_t *n = key_new(kb, r4, PLAIN(k->layer == LAYER_LETTERS ? K_NUM : K_ABC), 15, UI_C_KEY_SPECIAL);
    key_text(n, k->layer == LAYER_LETTERS ? "123" : "ABC", false, UI_C_TEXT);
    if (k->chat) {
        /* Phone 17 (ChatScreen): 123 , space . return; umlauts and
         * accents by holding a letter (Phone 17c) */
        key_text(key_new(kb, r4, PLAIN(K_CHAR), 10, UI_C_KEY), ",", true, UI_C_TEXT);
        lv_obj_t *sp = key_new(kb, r4, PLAIN(K_SPACE), 40, UI_C_KEY);
        key_text(sp, ui_str(S_KEY_SPACE), false, UI_C_TEXT);
        key_text(key_new(kb, r4, PLAIN(K_CHAR), 10, UI_C_KEY), ".", true, UI_C_TEXT);
        key_icon(key_new(kb, r4, PLAIN(K_RETURN), 15, UI_C_KEY_SPECIAL), &ui_img_key_return);
        k->action_key = NULL;
        relabel(kb);
        return;
    }
    /* umlauts belong to the letters: from another layer the key takes
     * you back there */
    k->umlaut_key = key_new(kb, r4, PLAIN(K_UMLAUT), 15, UI_C_KEY_SPECIAL);
    key_text(k->umlaut_key, "ä ö ü", false, UI_C_TEXT);
    lv_obj_t *sp = key_new(kb, r4, PLAIN(K_SPACE), 40, UI_C_KEY);
    key_text(sp, ui_str(S_KEY_SPACE), false, UI_C_TEXT);
    lv_obj_t *act = key_new(kb, r4, PLAIN(K_ACTION), 20, UI_C_ACC);
    key_text(act, ui_str(k->action), false, UI_C_ON_GOLD);
    lv_obj_set_style_opa(act, k->action_on ? LV_OPA_COVER : LV_OPA_40, 0);
    k->action_key = act;
    relabel(kb);
}

static void kb_deleted(lv_event_t *e)
{
    lv_obj_t *kb = lv_event_get_current_target(e);
    kb_t *k = lv_obj_get_user_data(kb);
    if (s_last == kb) s_last = NULL;
    lv_async_call_cancel(rebuild_async, kb);
    if (k->g.ph != G_NONE) ui_kb_fx_end();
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
    if (k->g.ph == G_WORDS) show_selection(k, 0);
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

int ui_kb_text_test(const char *expect, uint32_t *len)
{
    if (!s_last || !visible(s_last)) return -2;
    kb_t *k = lv_obj_get_user_data(s_last);
    const char *t = lv_textarea_get_text(k->ta);
    if (len) *len = lv_text_get_encoded_length(t);
    /* the first character that differs (characters, not bytes), -1: same */
    uint32_t i = 0;
    while (t[i] && expect[i] && t[i] == expect[i]) i++;
    if (!t[i] && !expect[i]) return -1;
    while (i > 0 && ((uint8_t)t[i] & 0xC0) == 0x80) i--;
    return (int)lv_text_encoded_get_char_id(t, i);
}

bool ui_kb_clear_test(void)
{
    if (!s_last || !visible(s_last)) return false;
    kb_t *k = lv_obj_get_user_data(s_last);
    lv_textarea_set_text(k->ta, "");
    return true;
}

bool ui_kb_tune_test(const char *name, int value)
{
    static const struct { const char *n; int32_t *v; } T[] = {
        { "slide_px", &s_t.slide_px },   { "slide_ms", &s_t.slide_ms },   { "hold_ms", &s_t.hold_ms },
        { "still_ms", &s_t.still_ms },   { "still_px", &s_t.still_px },   { "sel_px", &s_t.sel_px },
        { "cursor_px", &s_t.cursor_px }, { "word_px", &s_t.word_px },     { "word_step_px", &s_t.word_step_px },
        { "shift_ms", &s_t.shift_ms },   { "space_ms", &s_t.space_ms },   { "jump_px", &s_t.jump_px },
    };
    for (size_t i = 0; i < sizeof(T) / sizeof(T[0]); i++) {
        if (!name) {
            ESP_LOGI(TAG, "tune %s %ld", T[i].n, (long)*T[i].v);  // log-ok: a threshold
        } else if (!strcmp(name, T[i].n)) {
            if (value > 0) *T[i].v = value;
            ESP_LOGI(TAG, "tune %s %ld", T[i].n, (long)*T[i].v);  // log-ok: a threshold
            return true;
        }
    }
    return !name;
}

bool ui_kb_keys_test(void)
{
    static const char *const KIND[] = { "char", "shift", "delete", "123", "abc", "sym", "umlaut", "space",
                                        "action", "return" };
    if (!s_last || !visible(s_last)) return false;
    kb_t *k = lv_obj_get_user_data(s_last);
    lv_obj_update_layout(s_last);
    for (uint32_t r = 0; r < lv_obj_get_child_count(k->rows); r++) {
        lv_obj_t *row = lv_obj_get_child(k->rows, (int32_t)r);
        int place = 0;
        for (uint32_t i = 0; i < lv_obj_get_child_count(row); i++) {
            lv_obj_t *key = lv_obj_get_child(row, (int32_t)i);
            if (!lv_obj_is_clickable(key)) continue;
            lv_area_t a;
            lv_obj_get_coords(key, &a);
            intptr_t d = (intptr_t)lv_obj_get_user_data(key);
            key_kind_t kind = kind_of(key);
            /* the layout, not anything typed */
            ESP_LOGI(TAG, "key %s %lu %d %ld %ld %ld %ld", (kind == K_CHAR && letter_of(key)) ? "letter" : KIND[kind],  // log-ok: key layout
                     (unsigned long)r, (kind == K_CHAR && letter_of(key)) ? (int)((d >> 20) & 0xF) : place,
                     (long)((a.x1 + a.x2) / 2), (long)((a.y1 + a.y2) / 2), (long)lv_area_get_width(&a),
                     (long)lv_area_get_height(&a));
            place++;
        }
    }
    return true;
}
