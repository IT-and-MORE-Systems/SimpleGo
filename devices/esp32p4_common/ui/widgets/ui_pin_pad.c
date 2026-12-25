/**
 * SimpleGo - ui_pin_pad.c
 * The PIN entry (ui_pin_pad.h)
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_pin_pad.h"
#include "theme/ui_theme.h"
#include "ui_strings.h"
#include "ui_spring.h"
#include "sg_profile.h"

#include <string.h>
#include "sodium.h"

#define KEY         88
#define GAP_X       24
#define GAP_Y       14
#define PAD_W       (3 * KEY + 2 * GAP_X)
#define PAD_Y       (UI_H - 32 - (4 * KEY + 3 * GAP_Y))
#define DOT         14
#define DOTS_Y      (PAD_Y - 56)
#define TEXT_Y      (DOTS_Y - 42)

#define C_DIGIT     0x1C1C1F
#define C_DIGIT_P   0x313136
#define C_DEL_P     0x1C1C1F
#define C_DOT_OFF   0x3A3A40
#define C_WRONG     0xE8857B

enum { K_DEL = 10, K_OK = 11 };

typedef struct {
    ui_pin_cb_t cb;
    void *user;
    char pin[SG_PIN_MAX + 1];
    int n;
    bool off;
    lv_obj_t *text, *dots, *dot[SG_PIN_MAX], *ok, *keys;
} pad_t;

#define PADS_MAX 4
static lv_obj_t *s_pads[PADS_MAX];      /* newest last (tests) */
static int s_npads;

static void paint(pad_t *p)
{
    int shown = p->n ? p->n : SG_PIN_MIN;   /* four empty ones, then one per digit */
    for (int i = 0; i < SG_PIN_MAX; i++) {
        bool on = i < p->n;
        lv_obj_set_hidden(p->dot[i], i >= shown);
        lv_obj_set_style_bg_opa(p->dot[i], on ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_color(p->dot[i], UI_COL(on ? UI_C_ACC : C_DOT_OFF), 0);
    }
    lv_obj_set_style_opa(p->ok, !p->off && p->n >= SG_PIN_MIN ? LV_OPA_COVER : LV_OPA_40, 0);
}

static void wipe(pad_t *p)
{
    sodium_memzero(p->pin, sizeof(p->pin));
    p->n = 0;
}

static void shake_cb(void *var, int32_t v)
{
    static const int8_t k[] = { 0, -10, 9, -6, 4, 0 };
    int i = v / 84, f = v % 84;
    lv_obj_set_style_translate_x(var, i >= 5 ? 0 : k[i] + (k[i + 1] - k[i]) * f / 84, 0);
}

static void shake_done(lv_anim_t *a)
{
    ui_pin_pad_clear(lv_obj_get_parent((lv_obj_t *)a->var));
}

static void key_do(lv_obj_t *pad, int k)
{
    pad_t *p = lv_obj_get_user_data(pad);
    if (!p || p->off) return;
    /* a key ends the shake of a wrong entry: it starts the next one */
    if (lv_anim_get(p->dots, shake_cb)) {
        lv_anim_delete(p->dots, shake_cb);
        lv_obj_set_style_translate_x(p->dots, 0, 0);
        wipe(p);
    }
    if (k == K_OK) {
        if (p->n < SG_PIN_MIN || !p->cb) return;
        char t[SG_PIN_MAX + 1];
        memcpy(t, p->pin, sizeof(t));
        p->cb(t, p->user);              /* may delete the pad */
        sodium_memzero(t, sizeof(t));
        return;
    }
    if (k == K_DEL) {
        if (p->n > 0) p->pin[--p->n] = '\0';
    } else if (p->n < SG_PIN_MAX) {
        p->pin[p->n++] = (char)('0' + k);
        p->pin[p->n] = '\0';
    }
    paint(p);
}

static void key_cb(lv_event_t *e)
{
    lv_obj_t *b = lv_event_get_current_target(e);
    key_do(lv_obj_get_parent(lv_obj_get_parent(b)), (int)(intptr_t)lv_obj_get_user_data(b));
}

/* held: all digits go */
static void del_long(lv_event_t *e)
{
    lv_obj_t *b = lv_event_get_current_target(e);
    lv_obj_t *pad = lv_obj_get_parent(lv_obj_get_parent(b));
    pad_t *p = lv_obj_get_user_data(pad);
    if (p && !p->off) ui_pin_pad_clear(pad);
}

static void deleted(lv_event_t *e)
{
    lv_obj_t *pad = lv_event_get_current_target(e);
    pad_t *p = lv_obj_get_user_data(pad);
    for (int i = 0; i < s_npads; i++) {
        if (s_pads[i] != pad) continue;
        memmove(&s_pads[i], &s_pads[i + 1], sizeof(s_pads[0]) * (size_t)(s_npads - i - 1));
        s_npads--;
        break;
    }
    if (p) {
        lv_anim_delete(p->dots, shake_cb);
        sodium_memzero(p, sizeof(*p));
        lv_free(p);
    }
    lv_obj_set_user_data(pad, NULL);
}

lv_obj_t *ui_pin_pad(lv_obj_t *parent, bool head, ui_pin_cb_t cb, void *user)
{
    lv_obj_t *pad = ui_box(parent);
    lv_obj_set_size(pad, UI_W, UI_H);
    pad_t *p = lv_malloc_zeroed(sizeof(*p));
    if (!p) return pad;
    p->cb = cb;
    p->user = user;
    lv_obj_set_user_data(pad, p);
    lv_obj_add_event_cb(pad, deleted, LV_EVENT_DELETE, NULL);
    if (head) {
        lv_obj_t *ic = ui_icon(pad, &ui_img_lr_lock_84, 84);
        lv_obj_align(ic, LV_ALIGN_TOP_MID, 0, 48);
        lv_obj_t *t = ui_label_center(pad, UI_F_DISPLAY, UI_C_TEXT, 36, UI_W - 48, "SimpleGo");
        lv_obj_set_pos(t, 24, 156);
    }
    p->text = ui_label_center(pad, UI_F_BODY, UI_C_TEXT_SECONDARY, 23, UI_W - 48, "");
    lv_obj_set_pos(p->text, 24, TEXT_Y);
    p->dots = ui_box(pad);
    lv_obj_set_size(p->dots, UI_W, DOT);
    lv_obj_set_pos(p->dots, 0, DOTS_Y);
    lv_obj_set_flex_flow(p->dots, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(p->dots, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(p->dots, 14, 0);
    for (int i = 0; i < SG_PIN_MAX; i++) {
        lv_obj_t *d = ui_box(p->dots);
        lv_obj_set_size(d, DOT, DOT);
        lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(d, UI_COL(UI_C_ACC), 0);
        lv_obj_set_style_border_width(d, 2, 0);
        p->dot[i] = d;
    }
    p->keys = ui_box(pad);
    lv_obj_set_size(p->keys, PAD_W, 4 * KEY + 3 * GAP_Y);
    lv_obj_set_pos(p->keys, (UI_W - PAD_W) / 2, PAD_Y);
    ui_overflow(p->keys, 20);
    static const int8_t KEYS[12] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, K_DEL, 0, K_OK };
    for (int i = 0; i < 12; i++) {
        int k = KEYS[i];
        lv_obj_t *b = ui_box(p->keys);
        lv_obj_set_size(b, KEY, KEY);
        lv_obj_set_pos(b, (i % 3) * (KEY + GAP_X), (i / 3) * (KEY + GAP_Y));
        lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(b, UI_COL(k == K_OK ? UI_C_ACC_TOP : k == K_DEL ? UI_C_BACKGROUND : C_DIGIT), 0);
        if (k == K_OK) {
            /* the gold plate: top, 55 % accent, bottom */
            lv_obj_set_style_bg_grad_color(b, UI_COL(UI_C_ACC), 0);
            lv_obj_set_style_bg_grad_dir(b, LV_GRAD_DIR_VER, 0);
        }
        ui_style_pressable(b, k == K_OK ? UI_C_ACC_TOP : k == K_DEL ? C_DEL_P : C_DIGIT_P);
        lv_obj_set_user_data(b, (void *)(intptr_t)k);
        lv_obj_set_clickable(b, true);
        lv_obj_add_event_cb(b, key_cb, LV_EVENT_CLICKED, NULL);
        if (k == K_DEL) {
            lv_obj_add_event_cb(b, del_long, LV_EVENT_LONG_PRESSED, NULL);
            lv_obj_t *im = lv_image_create(b);
            lv_image_set_src(im, &ui_img_calc_del);
            lv_obj_center(im);
        } else if (k == K_OK) {
            p->ok = b;
            lv_obj_center(ui_label(b, UI_F_TITLE, UI_C_ON_GOLD, 0, "OK"));
        } else {
            char t[2] = { (char)('0' + k), '\0' };
            lv_obj_center(ui_label(b, &ui_font_inter_500_28, UI_C_TEXT, 0, t));
        }
    }
    if (s_npads == PADS_MAX) {
        memmove(&s_pads[0], &s_pads[1], sizeof(s_pads[0]) * (PADS_MAX - 1));
        s_npads--;
    }
    s_pads[s_npads++] = pad;
    paint(p);
    return pad;
}

void ui_pin_pad_text(lv_obj_t *pad, const char *text, bool warn)
{
    pad_t *p = pad ? lv_obj_get_user_data(pad) : NULL;
    if (!p) return;
    if (strcmp(lv_label_get_text(p->text), text) != 0) lv_label_set_text(p->text, text);
    lv_obj_set_style_text_color(p->text, UI_COL(warn ? C_WRONG : UI_C_TEXT_SECONDARY), 0);
}

void ui_pin_pad_clear(lv_obj_t *pad)
{
    pad_t *p = pad ? lv_obj_get_user_data(pad) : NULL;
    if (!p) return;
    wipe(p);
    paint(p);
}

void ui_pin_pad_wrong(lv_obj_t *pad)
{
    pad_t *p = pad ? lv_obj_get_user_data(pad) : NULL;
    if (!p) return;
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, p->dots);
    lv_anim_set_exec_cb(&a, shake_cb);
    lv_anim_set_values(&a, 0, 420);
    lv_anim_set_duration(&a, ui_ms(420));
    lv_anim_set_completed_cb(&a, shake_done);
    lv_anim_start(&a);
}

void ui_pin_pad_enable(lv_obj_t *pad, bool on)
{
    pad_t *p = pad ? lv_obj_get_user_data(pad) : NULL;
    if (!p || p->off == !on) return;
    p->off = !on;
    lv_obj_set_style_opa(p->keys, on ? LV_OPA_COVER : LV_OPA_60, 0);
    paint(p);
}

bool ui_pin_pad_test(const char *keys)
{
    lv_obj_t *pad = NULL;
    for (int i = s_npads - 1; i >= 0 && !pad; i--) {
        if (lv_obj_is_visible(s_pads[i])) pad = s_pads[i];
    }
    if (!pad) return false;
    for (; *keys; keys++) {
        if (*keys >= '0' && *keys <= '9') key_do(pad, *keys - '0');
        else if (*keys == 'D') key_do(pad, K_DEL);
        else if (*keys == 'C') ui_pin_pad_clear(pad);
        else if (*keys == '=') {
            key_do(pad, K_OK);
            return true;                /* the pad may be gone */
        } else return false;
    }
    return true;
}
