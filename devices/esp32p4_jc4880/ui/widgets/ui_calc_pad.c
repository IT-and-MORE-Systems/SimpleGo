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
        default:
            if (*keys < '0' || *keys > '9') continue;
            k = (calc_key_t)(*keys - '0');
            break;
        }
        p->cb(k, p->user);
    }
    return true;
}
