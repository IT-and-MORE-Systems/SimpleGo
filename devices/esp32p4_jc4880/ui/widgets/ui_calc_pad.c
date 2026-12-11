/**
 * SimpleGo - ui_calc_pad.c
 * The calculator keypad (ui_calc_pad.h)
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_calc_pad.h"
#include "theme/ui_theme.h"
#include "ui_strings.h"

#include <stdint.h>
#include <string.h>

#define C_FN        0x2A2A2D
#define C_FN_P      0x3C3C40
#define C_DIGIT     0x1C1C1F
#define C_DIGIT_P   0x313136
#define C_OP        UI_C_ACC_SURFACE           /* #2A2416 */
#define C_OP_P      UI_C_ACC_BORDER     /* #3A321C */

typedef struct {
    ui_calc_pad_cb_t cb;
    void *user;
} pad_t;

/* the pads alive, newest last (tests: the newest one on the screen; the
 * calculator lock's pad lives on under the pages) */
#define PADS_MAX 6
static lv_obj_t *s_pads[PADS_MAX];
static int s_npads;

static const calc_key_t KEYS[20] = {
    CALC_CLEAR, CALC_PAREN, CALC_PCT, CALC_DIV,
    CALC_K7, CALC_K8, CALC_K9, CALC_MUL,
    CALC_K4, CALC_K5, CALC_K6, CALC_SUB,
    CALC_K1, CALC_K2, CALC_K3, CALC_ADD,
    CALC_K0, CALC_DOT, CALC_DEL, CALC_EQ,
};

static void key_cb(lv_event_t *e)
{
    lv_obj_t *k = lv_event_get_target(e);
    lv_obj_t *pad = lv_obj_get_parent(k);
    pad_t *p = lv_obj_get_user_data(pad);
    calc_key_t key = (calc_key_t)(intptr_t)lv_obj_get_user_data(k);
    if (p && p->cb) p->cb(key, p->user);
}

static void pad_delete_cb(lv_event_t *e)
{
    lv_obj_t *pad = lv_event_get_target(e);
    pad_t *p = lv_obj_get_user_data(pad);
    for (int i = 0; i < s_npads; i++) {
        if (s_pads[i] != pad) continue;
        memmove(&s_pads[i], &s_pads[i + 1], sizeof(s_pads[0]) * (size_t)(s_npads - i - 1));
        s_npads--;
        break;
    }
    lv_free(p);
}

static const char *key_text(calc_key_t k)
{
    switch (k) {
    case CALC_CLEAR: return "C";
    case CALC_PAREN: return "( )";
    case CALC_PCT: return "%";
    case CALC_DIV: return "\xC3\xB7";
    case CALC_MUL: return "\xC3\x97";
    case CALC_SUB: return "\xE2\x88\x92";
    case CALC_ADD: return "+";
    case CALC_DOT: return ui_lang() == UI_LANG_DE ? "," : ".";
    case CALC_EQ: return "=";
    case CALC_DEL: return NULL;
    default: break;
    }
    static char d[2];
    d[0] = (char)('0' + (int)k);
    d[1] = '\0';
    return d;
}

lv_obj_t *ui_calc_pad(lv_obj_t *parent, int w, int key_h, int gap, ui_calc_pad_cb_t cb, void *user)
{
    lv_obj_t *pad = ui_box(parent);
    lv_obj_set_size(pad, w, ui_calc_pad_h(key_h, gap));
    pad_t *p = lv_malloc_zeroed(sizeof(pad_t));
    if (p) {
        p->cb = cb;
        p->user = user;
    }
    lv_obj_set_user_data(pad, p);
    lv_obj_add_event_cb(pad, pad_delete_cb, LV_EVENT_DELETE, NULL);

    for (int i = 0; i < 20; i++) {
        int col = i % 4, row = i / 4;
        calc_key_t k = KEYS[i];
        int x0 = (col * (w + gap) + 2) / 4;          /* (w - 3 gap) / 4 per key, rounded */
        int x1 = ((col + 1) * (w + gap) + 2) / 4 - gap;
        lv_obj_t *b = ui_box(pad);
        lv_obj_set_pos(b, x0, row * (key_h + gap));
        lv_obj_set_size(b, x1 - x0, key_h);
        lv_obj_set_style_radius(b, key_h / 2, 0);
        lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
        uint32_t bg, bg_p, fg = UI_C_TEXT;
        if (k == CALC_EQ) {
            bg = UI_C_ACC;
            bg_p = UI_C_ACC_TOP;
            fg = UI_C_ON_GOLD;
        } else if (k == CALC_ADD || k == CALC_SUB || k == CALC_MUL || k == CALC_DIV) {
            bg = C_OP;
            bg_p = C_OP_P;
            fg = UI_C_ACC;
        } else if (k == CALC_CLEAR || k == CALC_PAREN || k == CALC_PCT) {
            bg = C_FN;
            bg_p = C_FN_P;
        } else {
            bg = C_DIGIT;
            bg_p = C_DIGIT_P;
        }
        lv_obj_set_style_bg_color(b, UI_COL(bg), 0);
        ui_style_pressable(b, bg_p);
        lv_obj_set_user_data(b, (void *)(intptr_t)k);
        lv_obj_add_event_cb(b, key_cb, LV_EVENT_CLICKED, NULL);
        const char *t = key_text(k);
        if (t) {
            lv_obj_t *l = ui_label(b, &ui_font_inter_500_28, fg, 0, t);
            lv_obj_center(l);
        } else {
            lv_obj_t *im = lv_image_create(b);
            lv_image_set_src(im, &ui_img_calc_del);
            lv_obj_center(im);
        }
    }
    if (s_npads == PADS_MAX) {
        memmove(&s_pads[0], &s_pads[1], sizeof(s_pads[0]) * (PADS_MAX - 1));
        s_npads--;
    }
    s_pads[s_npads++] = pad;
    return pad;
}

/* ======================================================================
 * Phone 19: the scientific function keys (P19-1-CalcM.png): four rows of
 * five, 42 px high, the memory row 4 px further down with gold labels
 * ====================================================================*/

#define SCI_H       42
#define SCI_GAP     8
#define SCI_MEM_GAP 12
#define C_SCI       0x141416
#define C_SCI_P     0x2A2A2E
#define C_SCI_TEXT  0xC9C9CE
#define C_SCI_MEM   0xB8A56A

static const calc_key_t SCI[20] = {
    CALC_2ND, CALC_DEG, CALC_SIN, CALC_COS, CALC_TAN,
    CALC_POW, CALC_LG, CALC_LN, CALC_OPEN, CALC_CLOSE,
    CALC_SQRT, CALC_SQR, CALC_PI, CALC_E, CALC_INV,
    CALC_MC, CALC_MR, CALC_MPLUS, CALC_MMINUS, CALC_NEG,
};

typedef struct {
    pad_t pad;                  /* first: the key callback reads it */
    lv_obj_t *key[20], *label[20];
    bool second, rad;
} sci_t;

static const char *sci_text(calc_key_t k, bool second, bool rad)
{
    switch (k) {
    case CALC_2ND: return "2nd";
    case CALC_DEG: return rad ? "rad" : "deg";
    case CALC_SIN: return second ? "sin\xE2\x81\xBB\xC2\xB9" : "sin";
    case CALC_COS: return second ? "cos\xE2\x81\xBB\xC2\xB9" : "cos";
    case CALC_TAN: return second ? "tan\xE2\x81\xBB\xC2\xB9" : "tan";
    case CALC_POW: return "x\xCA\xB8";                        /* xʸ */
    case CALC_LG: return second ? "10\xCB\xA3" : "lg";        /* 10ˣ */
    case CALC_LN: return second ? "e\xCB\xA3" : "ln";         /* eˣ */
    case CALC_OPEN: return "(";
    case CALC_CLOSE: return ")";
    case CALC_SQRT: return second ? "\xC2\xB3\xE2\x88\x9Ax" : "\xE2\x88\x9Ax";   /* ³√x, √x */
    case CALC_SQR: return second ? "x\xC2\xB3" : "x\xC2\xB2";
    case CALC_PI: return "\xCF\x80";
    case CALC_E: return "e";
    case CALC_INV: return "1/x";
    case CALC_MC: return "MC";
    case CALC_MR: return "MR";
    case CALC_MPLUS: return "M+";
    case CALC_MMINUS: return "M\xE2\x88\x92";
    case CALC_NEG: return "\xC2\xB1";
    default: return "";
    }
}

static void sci_delete_cb(lv_event_t *e)
{
    lv_free(lv_obj_get_user_data(lv_event_get_target(e)));
}

static void sci_paint(sci_t *s)
{
    for (int i = 0; i < 20; i++) {
        lv_label_set_text(s->label[i], sci_text(SCI[i], s->second, s->rad));
        lv_obj_center(s->label[i]);
    }
    /* 2nd while it holds: gold */
    lv_obj_set_style_bg_color(s->key[0], UI_COL(s->second ? C_OP : C_SCI), 0);
    lv_obj_set_style_text_color(s->label[0], UI_COL(s->second ? UI_C_ACC : C_SCI_TEXT), 0);
}

lv_obj_t *ui_calc_sci(lv_obj_t *parent, int w, ui_calc_pad_cb_t cb, void *user)
{
    lv_obj_t *box = ui_box(parent);
    lv_obj_set_size(box, w, ui_calc_sci_h());
    sci_t *s = lv_malloc_zeroed(sizeof(sci_t));
    if (s) {
        s->pad.cb = cb;
        s->pad.user = user;
    }
    lv_obj_set_user_data(box, s);
    lv_obj_add_event_cb(box, sci_delete_cb, LV_EVENT_DELETE, NULL);
    for (int i = 0; i < 20; i++) {
        int col = i % 5, row = i / 5;
        int x0 = (col * (w + SCI_GAP) + 2) / 5;
        int x1 = ((col + 1) * (w + SCI_GAP) + 2) / 5 - SCI_GAP;
        int y = row * (SCI_H + SCI_GAP) + (row == 3 ? SCI_MEM_GAP - SCI_GAP : 0);
        lv_obj_t *b = ui_box(box);
        lv_obj_set_pos(b, x0, y);
        lv_obj_set_size(b, x1 - x0, SCI_H);
        lv_obj_set_style_radius(b, SCI_H / 2, 0);
        lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(b, UI_COL(C_SCI), 0);
        ui_style_pressable(b, C_SCI_P);
        lv_obj_set_user_data(b, (void *)(intptr_t)SCI[i]);
        lv_obj_add_event_cb(b, key_cb, LV_EVENT_CLICKED, NULL);
        lv_obj_t *l = ui_label(b, &ui_font_inter_500_17, row == 3 ? C_SCI_MEM : C_SCI_TEXT, 0, "");
        if (s) {
            s->key[i] = b;
            s->label[i] = l;
        }
    }
    if (s) sci_paint(s);
    return box;
}

void ui_calc_sci_state(lv_obj_t *sci, bool second, bool rad)
{
    sci_t *s = sci ? lv_obj_get_user_data(sci) : NULL;
    if (!s || (s->second == second && s->rad == rad)) return;
    s->second = second;
    s->rad = rad;
    sci_paint(s);
}

bool ui_calc_pad_test(const char *keys)
{
    lv_obj_t *pad = NULL;
    for (int i = s_npads - 1; i >= 0 && !pad; i--) {
        if (lv_obj_is_visible(s_pads[i])) pad = s_pads[i];
    }
    if (!pad) return false;
    pad_t *p = lv_obj_get_user_data(pad);
    if (!p || !p->cb) return false;
    for (; *keys; keys++) {
        calc_key_t k;
        switch (*keys) {
        case '.': case ',': k = CALC_DOT; break;
        case '+': k = CALC_ADD; break;
        case '-': k = CALC_SUB; break;
        case '*': k = CALC_MUL; break;
        case '/': k = CALC_DIV; break;
        case '%': k = CALC_PCT; break;
        case '(': case ')': k = CALC_PAREN; break;
        case 'C': k = CALC_CLEAR; break;
        case 'D': k = CALC_DEL; break;
        case '=': k = CALC_EQ; break;
        /* Phone 19: the scientific keys, as test_calc names them */
        case 'S': k = CALC_SIN; break;
        case 'O': k = CALC_COS; break;
        case 'T': k = CALC_TAN; break;
        case '^': k = CALC_POW; break;
        case 'L': k = CALC_LG; break;
        case 'N': k = CALC_LN; break;
        case '[': k = CALC_OPEN; break;
        case ']': k = CALC_CLOSE; break;
        case 'R': k = CALC_SQRT; break;
        case 'Q': k = CALC_SQR; break;
        case 'P': k = CALC_PI; break;
        case 'E': k = CALC_E; break;
        case 'I': k = CALC_INV; break;
        case 'Z': k = CALC_2ND; break;
        case 'G': k = CALC_DEG; break;
        case 'm': k = CALC_MC; break;
        case 'r': k = CALC_MR; break;
        case 'p': k = CALC_MPLUS; break;
        case 'n': k = CALC_MMINUS; break;
        case '~': k = CALC_NEG; break;
        default:
            if (*keys < '0' || *keys > '9') continue;
            k = (calc_key_t)(*keys - '0');
            break;
        }
        p->cb(k, p->user);
    }
    return true;
}
