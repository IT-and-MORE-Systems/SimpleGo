/**
 * SimpleGo - ui_calc_pages.c
 * The pages of the calculator lock and the emergency calculation:
 *
 *  Setup4Lock           setup step 4: as a calculator or without protection
 *  code entry           Setup4bConfirm (step 5), EmergencyCode, and the same
 *                       page from the tokens for switching the calculator on
 *                       (choose, confirm) and off (the current code first)
 *  change calculation   ChangeCalculationReference: intro, then the black
 *                       calculator in three steps (current code, new one,
 *                       confirm) and the done pane
 *  SettingsLock         the switch; with the calculator on also change,
 *                       emergency calculation, auto-lock and Lock now
 *  EmergencyIntro, EmergencyMode
 *
 * Every calculation is typed on the calculator keypad (ui_calc_pad) and
 * normalised by the calculator's own rules (calc_candidate), so what is
 * typed here is exactly what opens the lock screen. The key store calls
 * (sg_profile.h) derive a key, about half a second: they run on the UI
 * worker task; a page that is gone when one returns ignores the result.
 * Calculations are wiped from memory as soon as they are used.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_screens.h"
#include "widgets/ui_calc_pad.h"
#include "sg_profile.h"

#include <string.h>
#include <stdio.h>
#include "esp_log.h"
#include "nvs.h"
#include "sodium.h"

static const char *TAG = "UI_CALC";

#define NVS_NS          "p4ui"
#define NVS_LOCKSET     "lockset"       /* setup step 4 was answered */
#define SETUP_STEPS     6       /* Phone 17: the colour after the name */
#define STRONG_DIGITS   6               /* below: the short-code warning */
#define FLASH_MS        900

#define C_WEAK          UI_C_WARNING
#define C_MID           UI_C_ACC_TOP
#define C_OFF_BAR       0x2A2A2D
#define C_EMPTY         0x5C5C62
#define C_CHIP          0x1A160C
#define C_FLASH         0xF7E7A6

/* the emergency calculation between its code page and its mode page */
static char s_emg_calc[SG_CALC_MAX + 1];

static uint32_t s_serial;

void ui_calc_pages_wipe(void)
{
    sodium_memzero(s_emg_calc, sizeof(s_emg_calc));
}

/* ======================================================================
 * shared
 * ====================================================================*/

/* every page here starts its context with its serial */
typedef struct {
    uint32_t serial;
} serial_ctx_t;

typedef enum {
    OP_CHECK = 0,           /* sg_profile_check */
    OP_CLASSIFY,            /* sg_profile_calc_classify */
    OP_SET,                 /* sg_profile_calc_set */
    OP_OFF,                 /* sg_profile_calc_off(erase) */
    OP_EMG_SET,             /* sg_profile_emergency_set(calc, erase) */
    OP_EMG_MODE,            /* sg_profile_emergency_set_mode(erase) */
} op_t;

typedef void (*job_cb_t)(ui_page_t *p, op_t op, int rc);

typedef struct {
    op_t op;
    int rc;
    bool erase;
    uint32_t serial;
    const ui_page_def_t *def;
    job_cb_t cb;
    char calc[SG_CALC_MAX + 1];
} job_t;

static void job_run(void *arg)
{
    job_t *j = arg;
    switch (j->op) {
    case OP_CHECK: j->rc = sg_profile_check(j->calc); break;
    case OP_CLASSIFY: j->rc = sg_profile_calc_classify(j->calc); break;
    case OP_SET: j->rc = sg_profile_calc_set(j->calc); break;
    case OP_OFF: j->rc = sg_profile_calc_off(j->erase); break;
    case OP_EMG_SET: j->rc = sg_profile_emergency_set(j->calc, j->erase); break;
    case OP_EMG_MODE: j->rc = sg_profile_emergency_set_mode(j->erase); break;
    }
    sodium_memzero(j->calc, sizeof(j->calc));
}

static void job_done(void *arg)
{
    job_t *j = arg;
    ui_page_t *p = ui_nav_find(j->def);
    if (p && p->ctx && ((serial_ctx_t *)p->ctx)->serial == j->serial) j->cb(p, j->op, j->rc);
    sodium_memzero(j, sizeof(*j));
    lv_free(j);
}

static bool job_start(ui_page_t *p, op_t op, const char *calc, bool erase, job_cb_t cb)
{
    job_t *j = lv_malloc_zeroed(sizeof(*j));
    if (!j) return false;
    j->op = op;
    j->erase = erase;
    j->serial = ((serial_ctx_t *)p->ctx)->serial;
    j->def = p->def;
    j->cb = cb;
    if (calc) snprintf(j->calc, sizeof(j->calc), "%s", calc);
    if (!ui_work(job_run, job_done, j)) {
        sodium_memzero(j, sizeof(*j));
        lv_free(j);
        return false;
    }
    return true;
}

/* the calculation the keys typed so far would give on "=" (the
 * calculator's normalisation), or false */
static bool typed_candidate(const calc_t *c, char out[SG_CALC_MAX + 1])
{
    calc_t t = *c;
    bool ok = calc_key(&t, CALC_EQ) && calc_candidate(&t, out, SG_CALC_MAX + 1) && sg_profile_candidate(out);
    sodium_memzero(&t, sizeof(t));
    if (!ok) sodium_memzero(out, SG_CALC_MAX + 1);
    return ok;
}

/* digits of the shorter number of what is typed (the strength meter) */
static int typed_digits(const calc_t *c)
{
    char k[SG_CALC_MAX + 1];
    int n = typed_candidate(c, k) ? sg_profile_calc_digits(k) : 0;
    sodium_memzero(k, sizeof(k));
    return n;
}

static void code_text(const calc_t *c, char *out, size_t cap, bool *empty)
{
    char dec = ui_lang() == UI_LANG_DE ? ',' : '.';
    *empty = c->expr[0] == '\0';
    if (*empty) snprintf(out, cap, "0");
    else calc_format_expr(c->expr, dec, out, cap);
}

/* the display's shake (ChangeCalculationReference: 420 ms, -10 9 -6 4) */
static void shake_cb(void *var, int32_t v)
{
    static const int8_t k[] = { 0, -10, 9, -6, 4, 0 };
    int i = v / 84, f = v % 84;
    if (i >= 5) {
        lv_obj_set_style_translate_x(var, 0, 0);
        return;
    }
    lv_obj_set_style_translate_x(var, k[i] + (k[i + 1] - k[i]) * f / 84, 0);
}

static void shake(lv_obj_t *o)
{
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, o);
    lv_anim_set_exec_cb(&a, shake_cb);
    lv_anim_set_values(&a, 0, 420);
    lv_anim_set_duration(&a, ui_ms(420));
    lv_anim_start(&a);
}

/* A choice card (Setup4Lock, EmergencyMode): Leuchtring 46, title, a sub
 * text that wraps; selected: 2 px gold border and a 4 px gold ring */
static lv_obj_t *choice_card(lv_obj_t *parent, const lv_image_dsc_t *icon, const char *title, const char *sub,
                             uint32_t sub_color, lv_event_cb_t cb, void *user)
{
    lv_obj_t *r = ui_box(parent);
    lv_obj_set_size(r, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_style_pad_ver(r, 16, 0);
    lv_obj_set_style_pad_hor(r, 14, 0);
    lv_obj_set_style_radius(r, 20, 0);
    lv_obj_set_style_bg_color(r, UI_COL(UI_C_SURFACE), 0);
    lv_obj_set_style_bg_opa(r, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(r, 2, 0);
    lv_obj_set_style_border_color(r, UI_COL(UI_C_KEY), 0);
    lv_obj_set_style_outline_color(r, UI_COL(UI_C_ACC), 0);
    lv_obj_set_style_outline_opa(r, 31, 0);       /* rgba(212,175,55,.12) */
    lv_obj_set_style_outline_width(r, 0, 0);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(r, 14, 0);
    ui_overflow(r, 16);
    ui_icon(r, icon, 46);
    lv_obj_t *col = ui_box(r);
    lv_obj_set_flex_grow(col, 1);
    lv_obj_set_height(col, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col, 3, 0);
    lv_obj_t *t = ui_label(col, UI_F_ROW, UI_C_TEXT, 22, title);
    lv_obj_set_width(t, lv_pct(100));
    lv_obj_t *s = ui_label(col, UI_F_SUB, sub_color, 19, sub);
    lv_obj_set_width(s, lv_pct(100));
    lv_label_set_long_mode(s, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_clickable(r, true);
    lv_obj_add_event_cb(r, cb, LV_EVENT_CLICKED, user);
    return r;
}

static void choice_paint(lv_obj_t *card, bool on)
{
    lv_obj_set_style_border_color(card, UI_COL(on ? UI_C_ACC : UI_C_KEY), 0);
    lv_obj_set_style_outline_width(card, on ? 4 : 0, 0);
}

/* ======================================================================
 * setup step 4: Setup4Lock
 * ====================================================================*/

bool ui_setup_lock_pending(void)
{
    if (sg_profile_calc_enabled()) return false;
    nvs_handle_t h;
    uint8_t v = 0;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, NVS_LOCKSET, &v);
        nvs_close(h);
    }
    return v == 0;
}

static void setup_lock_finish(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, NVS_LOCKSET, 1);
        nvs_commit(h);
        nvs_close(h);
    }
    ESP_LOGI(TAG, "setup: lock chosen");
    ui_setup_done();
}

typedef struct {
    uint32_t serial;
    int sel;                    /* 0 calculator, 1 without protection */
    lv_obj_t *card[2];
} choice_ctx_t;

static void lockchoice_pick(lv_event_t *e)
{
    lv_obj_t *card = lv_event_get_current_target(e);
    ui_page_t *p = lv_event_get_user_data(e);
    choice_ctx_t *c = p->ctx;
    c->sel = card == c->card[1] ? 1 : 0;
    choice_paint(c->card[0], c->sel == 0);
    choice_paint(c->card[1], c->sel == 1);
}

static void lockchoice_next(lv_event_t *e)
{
    ui_page_t *p = lv_event_get_user_data(e);
    choice_ctx_t *c = p->ctx;
    if (c->sel == 1) {
        setup_lock_finish();
    } else {
        ui_nav_push(&ui_pg_code, UI_CODE_SETUP, UI_TR_PUSH);
    }
}

static void lockchoice_build(ui_page_t *p)
{
    choice_ctx_t *c = p->ctx;
    c->serial = ++s_serial;
    ui_setup_glow(p->root, false);
    lv_obj_t *col = ui_box(p->root);
    lv_obj_set_size(col, UI_W, UI_H);
    /* padding 0 24px 170px, centred, gap 20 */
    lv_obj_set_style_pad_hor(col, 24, 0);
    lv_obj_set_style_pad_bottom(col, 170, 0);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(col, 20, 0);
    ui_overflow(col, 16);
    ui_icon(col, &ui_img_lr_calc_72, 72);
    ui_label_center(col, UI_F_DISPLAY, UI_C_TEXT, 36, UI_W - 48, ui_str(S_LOCK_TITLE));
    ui_label_center(col, UI_F_BODY, UI_C_TEXT_SECONDARY, 23, UI_W - 48, ui_str(S_LOCK_TEXT));
    lv_obj_t *grp = ui_box(col);
    lv_obj_set_size(grp, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(grp, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(grp, 12, 0);
    lv_obj_set_style_pad_top(grp, 4, 0);
    ui_overflow(grp, 16);
    c->card[0] = choice_card(grp, &ui_img_lr_calc_46, ui_str(S_LOCK_CALC), ui_str(S_LOCK_CALC_SUB),
                             UI_C_TEXT_SECONDARY, lockchoice_pick, p);
    c->card[1] = choice_card(grp, &ui_img_lr_lock_open_46, ui_str(S_LOCK_NONE), ui_str(S_LOCK_NONE_SUB),
                             UI_C_WARNING, lockchoice_pick, p);
    choice_paint(c->card[0], c->sel == 0);
    choice_paint(c->card[1], c->sel == 1);
    ui_step_dots(p->root, SETUP_STEPS, 4);
    lv_obj_t *plate = ui_plate(p->root, ui_str(S_CONTINUE), lockchoice_next, p);
    ui_plate_arrow(plate);
    ui_nav_plate(p, plate);
}

static bool lockchoice_back(ui_page_t *p)
{
    (void)p;
    return true;            /* the network is joined: no way back */
}

const ui_page_def_t ui_pg_lockchoice = {
    .name = "lockchoice",
    .build = lockchoice_build,
    .back = lockchoice_back,
    .ctx_size = sizeof(choice_ctx_t),
};

/* ======================================================================
 * code entry: Setup4bConfirm, EmergencyCode, switching on and off
 * ====================================================================*/

typedef enum { PH_CURRENT = 0, PH_CHOOSE, PH_CONFIRM, PH_CONFIRMED } phase_t;

typedef struct {
    uint32_t serial;
    calc_t c;
    char chosen[SG_CALC_MAX + 1];
    int mode;
    phase_t phase;
    bool busy, msg;
    lv_obj_t *title, *text, *disp, *plate, *sheet;
} code_ctx_t;

static void code_paint(ui_page_t *p)
{
    code_ctx_t *c = p->ctx;
    static const lv_font_t *const fonts[] = { &ui_font_sg_400_44, &ui_font_sg_400_34 };
    char buf[160];
    bool empty;
    code_text(&c->c, buf, sizeof(buf), &empty);
    ui_calc_label_fit(c->disp, buf, UI_W - 64, fonts, 2);
    lv_obj_set_style_text_color(c->disp, UI_COL(empty ? C_EMPTY : UI_C_TEXT), 0);
    sodium_memzero(buf, sizeof(buf));
}

static void code_texts(ui_page_t *p)
{
    code_ctx_t *c = p->ctx;
    ui_str_t t, x;
    switch (c->phase) {
    case PH_CURRENT:
        t = S_CC_R1;
        x = S_CC_R1B;
        break;
    case PH_CHOOSE:
        t = c->mode == UI_CODE_EMG ? S_EMG_CHOOSE : S_CALC_CHOOSE;
        x = c->mode == UI_CODE_EMG ? S_EMG_CHOOSE_TEXT : S_CALC_CHOOSE_TEXT;
        break;
    default:
        t = S_CALC_CONFIRM;
        x = c->phase == PH_CONFIRMED ? S_CC_OK : S_CALC_CONFIRM_TEXT;
        break;
    }
    lv_label_set_text(c->title, ui_str(t));
    lv_label_set_text(c->text, ui_str(x));
    lv_obj_set_style_text_color(c->text, UI_COL(c->phase == PH_CONFIRMED ? UI_C_ACC : UI_C_TEXT_SECONDARY), 0);
    c->msg = false;
}

static void code_msg(ui_page_t *p, ui_str_t s)
{
    code_ctx_t *c = p->ctx;
    lv_label_set_text(c->text, ui_str(s));
    lv_obj_set_style_text_color(c->text, UI_COL(UI_C_WARNING), 0);
    c->msg = true;
    shake(c->disp);
}

static void code_clear(ui_page_t *p)
{
    code_ctx_t *c = p->ctx;
    calc_reset(&c->c);
    code_paint(p);
}

static void code_to_confirm(ui_page_t *p)
{
    code_ctx_t *c = p->ctx;
    c->phase = PH_CONFIRM;
    code_texts(p);
    code_clear(p);
}

/* the weak-code sheet: a longer one, or this one anyway */
static void weak_longer(void *user)
{
    ui_page_t *p = user;
    code_ctx_t *c = p->ctx;
    c->sheet = NULL;
    sodium_memzero(c->chosen, sizeof(c->chosen));
    code_clear(p);
}

static void weak_anyway(void *user)
{
    ui_page_t *p = user;
    code_ctx_t *c = p->ctx;
    c->sheet = NULL;
    code_to_confirm(p);
}

static lv_obj_t *weak_sheet(ui_page_t *p, ui_sheet_cb_t longer, ui_sheet_cb_t anyway)
{
    lv_obj_t *s = ui_sheet(p->root, &ui_img_lr_shield_44, ui_str(S_CC_WT), ui_str(S_CC_WP), ui_str(S_CC_WA), false,
                           longer, p);
    ui_sheet_option(s, ui_str(S_CC_WB), UI_SHEET_TEXT, anyway, p);
    ui_sheet_hide_cancel(s);
    return s;
}

static void code_saved(ui_page_t *p)
{
    code_ctx_t *c = p->ctx;
    ui_page_t *sl = ui_nav_find(&ui_pg_set_lock);
    if (sl) sl->dirty = true;
    ui_page_t *st = ui_nav_find(&ui_pg_settings);
    if (st) st->dirty = true;
    switch (c->mode) {
    case UI_CODE_SETUP:
        setup_lock_finish();
        ui_toast(ui_str(S_CALC_ON_DONE));
        break;
    case UI_CODE_ON:
        ui_toast(ui_str(S_CALC_ON_DONE));
        ui_nav_pop_to(&ui_pg_set_lock);
        break;
    default:
        ui_toast(ui_str(S_CALC_OFF_DONE));
        ui_nav_pop_to(&ui_pg_set_lock);
        break;
    }
}

static void code_off_sheet(ui_page_t *p);

static void code_job(ui_page_t *p, op_t op, int rc)
{
    code_ctx_t *c = p->ctx;
    c->busy = false;
    code_texts(p);                      /* "One moment" goes */
    if (rc < 0) {
        ESP_LOGE(TAG, "key store call %d failed", (int)op);
        code_msg(p, S_CC_FAILED);
        if (c->phase == PH_CONFIRMED) {
            c->phase = PH_CONFIRM;
            if (c->plate) ui_plate_set_enabled(c->plate, false);
        }
        code_clear(p);
        return;
    }
    switch (op) {
    case OP_CHECK:                      /* switching off: the current code */
        if (rc == 1) {
            code_clear(p);
            code_off_sheet(p);
        } else {
            code_msg(p, S_CC_WRONG);
            code_clear(p);
        }
        break;
    case OP_CLASSIFY:                   /* a new calculation */
        if (rc == 1) {
            code_msg(p, S_CC_SAME);
            sodium_memzero(c->chosen, sizeof(c->chosen));
            code_clear(p);
        } else if (rc == 2) {
            code_msg(p, S_CC_TAKEN);
            sodium_memzero(c->chosen, sizeof(c->chosen));
            code_clear(p);
        } else if (sg_profile_calc_digits(c->chosen) < STRONG_DIGITS) {
            c->sheet = weak_sheet(p, weak_longer, weak_anyway);
        } else {
            code_to_confirm(p);
        }
        break;
    case OP_SET:
    case OP_OFF:
        sodium_memzero(c->chosen, sizeof(c->chosen));
        code_saved(p);
        break;
    default:
        break;
    }
}

static void code_equals(ui_page_t *p)
{
    code_ctx_t *c = p->ctx;
    char k[SG_CALC_MAX + 1];
    if (!typed_candidate(&c->c, k)) {
        code_msg(p, S_CC_INVALID);
        return;
    }
    switch (c->phase) {
    case PH_CURRENT:
        c->busy = job_start(p, OP_CHECK, k, false, code_job);
        if (c->busy) lv_label_set_text(c->text, ui_str(S_ONE_MOMENT));
        break;
    case PH_CHOOSE:
        memcpy(c->chosen, k, sizeof(c->chosen));
        c->busy = job_start(p, OP_CLASSIFY, k, false, code_job);
        if (c->busy) lv_label_set_text(c->text, ui_str(S_ONE_MOMENT));
        break;
    case PH_CONFIRM:
        if (strcmp(k, c->chosen) != 0) {
            code_msg(p, S_CC_BAD);
            code_clear(p);
            break;
        }
        if (c->mode == UI_CODE_EMG) {
            memcpy(s_emg_calc, c->chosen, sizeof(s_emg_calc));
            sodium_memzero(c->chosen, sizeof(c->chosen));
            code_clear(p);
            c->phase = PH_CHOOSE;
            code_texts(p);
            ui_nav_push(&ui_pg_emg_mode, 0, UI_TR_PUSH);
        } else if (c->mode == UI_CODE_SETUP) {
            c->phase = PH_CONFIRMED;
            code_texts(p);
            code_clear(p);              /* the code does not stay on screen */
            ui_plate_set_enabled(c->plate, true);
        } else {
            c->busy = job_start(p, OP_SET, c->chosen, false, code_job);
            if (c->busy) lv_label_set_text(c->text, ui_str(S_ONE_MOMENT));
        }
        break;
    default:
        break;
    }
    sodium_memzero(k, sizeof(k));
}

static void code_key(calc_key_t k, void *user)
{
    ui_page_t *p = user;
    code_ctx_t *c = p->ctx;
    if (c->busy || c->sheet || c->phase == PH_CONFIRMED) return;
    if (k == CALC_EQ) {
        code_equals(p);
        return;
    }
    if (c->msg) code_texts(p);
    calc_key(&c->c, k);
    code_paint(p);
}

static void code_plate(lv_event_t *e)
{
    ui_page_t *p = lv_event_get_user_data(e);
    code_ctx_t *c = p->ctx;
    if (c->busy || c->phase != PH_CONFIRMED) return;
    c->busy = job_start(p, OP_SET, c->chosen, false, code_job);
    if (c->busy) ui_plate_set_enabled(c->plate, false);
}

static void code_build(ui_page_t *p)
{
    code_ctx_t *c = p->ctx;
    c->serial = ++s_serial;
    c->mode = (int)p->arg;
    c->phase = c->mode == UI_CODE_OFF ? PH_CURRENT : PH_CHOOSE;
    calc_reset(&c->c);
    bool setup = c->mode == UI_CODE_SETUP;
    int y, pad_y;
    const lv_font_t *tf;
    int tlh;
    /* Phone 17b: above the dock (Back only in the setup); the setup's
     * keys 50 px high, for the plate and the dots between them and the dock */
    int key_h = setup ? 50 : 58;
    if (setup) {
        /* Setup4bConfirm: padding 40 24, title 26/32, gap 10 */
        p->go = UI_GO_BACK;
        ui_setup_glow(p->root, false);
        y = 40;
        tf = UI_F_DISPLAY_S;
        tlh = 32;
        pad_y = UI_H - UI_PLATE_DOCK_B - 58 - 22 - 8 - 12 - ui_calc_pad_h(key_h, 10);
    } else {
        /* EmergencyCode: top bar, padding 24 24 16, title 24/30 */
        p->go = UI_GO_HOME;
        ui_topbar(p->root, ui_str(c->mode == UI_CODE_EMG ? S_EMERGENCY : S_CALCULATOR));
        y = UI_TOPBAR_H + 24;
        tf = UI_F_SCREEN;
        tlh = 30;
        pad_y = UI_H - UI_DOCK_H - 16 - ui_calc_pad_h(key_h, 10);
    }
    lv_obj_t *head = ui_box(p->root);
    lv_obj_set_size(head, UI_W - 48, LV_SIZE_CONTENT);
    lv_obj_set_pos(head, 24, y);
    lv_obj_set_flex_flow(head, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(head, 14, 0);
    c->title = ui_label_center(head, tf, UI_C_TEXT, tlh, UI_W - 48, "");
    c->text = ui_label_center(head, UI_F_BODY_S, UI_C_TEXT_SECONDARY, 21, UI_W - 48, "");
    c->disp = ui_label(p->root, &ui_font_sg_400_44, UI_C_TEXT, 52, "0");
    lv_obj_set_width(c->disp, UI_W - 64);
    lv_obj_set_style_text_align(c->disp, LV_TEXT_ALIGN_RIGHT, 0);
    lv_label_set_long_mode(c->disp, LV_LABEL_LONG_MODE_CLIP);
    lv_obj_set_pos(c->disp, 32, pad_y - 14 - 52);
    lv_obj_t *pad = ui_calc_pad(p->root, UI_W - 48, key_h, 10, code_key, p);
    lv_obj_set_pos(pad, 24, pad_y);
    if (setup) {
        lv_obj_t *dots = ui_step_dots(p->root, SETUP_STEPS, 5);
        lv_obj_align(dots, LV_ALIGN_BOTTOM_MID, 0, -(UI_PLATE_DOCK_B + 58 + 22));
        c->plate = ui_plate(p->root, ui_str(S_CONTINUE), code_plate, p);
        ui_above_dock(c->plate, LV_ALIGN_BOTTOM_MID, 0);
        ui_plate_arrow(c->plate);
        ui_plate_set_enabled(c->plate, false);
        ui_nav_plate(p, c->plate);
    }
    code_texts(p);
    code_paint(p);
}

static void code_destroy(ui_page_t *p)
{
    code_ctx_t *c = p->ctx;
    sodium_memzero(&c->c, sizeof(c->c));
    sodium_memzero(c->chosen, sizeof(c->chosen));
}

static bool code_back(ui_page_t *p)
{
    code_ctx_t *c = p->ctx;
    if (c->busy) return true;
    if (c->phase == PH_CONFIRM || c->phase == PH_CONFIRMED) {
        /* back to choosing */
        sodium_memzero(c->chosen, sizeof(c->chosen));
        if (c->plate) ui_plate_set_enabled(c->plate, false);
        c->phase = PH_CHOOSE;
        code_texts(p);
        code_clear(p);
        return true;
    }
    return false;
}

const ui_page_def_t ui_pg_code = {
    .name = "code",
    .build = code_build,
    .destroy = code_destroy,
    .back = code_back,
    .ctx_size = sizeof(code_ctx_t),
};

/* switching off, once the current code is confirmed */
static void off_keep(void *user)
{
    ui_page_t *p = user;
    code_ctx_t *c = p->ctx;
    c->busy = job_start(p, OP_OFF, NULL, false, code_job);
}

static void off_erase(void *user)
{
    ui_page_t *p = user;
    code_ctx_t *c = p->ctx;
    c->busy = job_start(p, OP_OFF, NULL, true, code_job);
}

/* a Cancel leaves the page as it is: the code is typed again */
static void code_off_sheet(ui_page_t *p)
{
    lv_obj_t *s;
    if (sg_profile_emergency_is_set()) {
        s = ui_sheet(p->root, &ui_img_lr_lock_open_46, ui_str(S_OFF_TITLE), ui_str(S_OFF_TEXT_EMG),
                     ui_str(S_OFF_KEEP), false, off_keep, p);
        ui_sheet_option(s, ui_str(S_OFF_ERASE), UI_SHEET_DANGER, off_erase, p);
    } else {
        s = ui_sheet(p->root, &ui_img_lr_lock_open_46, ui_str(S_OFF_TITLE), ui_str(S_OFF_TEXT), ui_str(S_OFF),
                     true, off_keep, p);
    }
    (void)s;
}

/* ======================================================================
 * change calculation: ChangeCalculationReference
 * ====================================================================*/

static void ccintro_open(lv_event_t *e)
{
    lv_obj_t *plate = lv_event_get_current_target(e);
    lv_area_t a;
    lv_obj_get_coords(plate, &a);
    ui_nav_origin((a.x1 + a.x2) / 2, (a.y1 + a.y2) / 2);
    ui_nav_push(&ui_pg_cc, 0, UI_TR_REVEAL);
}

/* a numbered row of the intro card */
static void step_row(lv_obj_t *card, int n, ui_str_t title, ui_str_t sub)
{
    if (n > 1) {
        lv_obj_t *l = ui_box(card);
        lv_obj_set_size(l, lv_pct(100), 1);
        lv_obj_set_style_margin_left(l, 70, 0);
        lv_obj_set_style_bg_color(l, UI_COL(UI_C_TILE_BORDER), 0);
        lv_obj_set_style_bg_opa(l, LV_OPA_COVER, 0);
    }
    lv_obj_t *r = ui_box(card);
    lv_obj_set_size(r, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_style_pad_ver(r, 12, 0);
    lv_obj_set_style_pad_hor(r, 14, 0);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(r, 14, 0);
    ui_overflow(r, 16);
    lv_obj_t *ic = ui_icon(r, &ui_img_lr_blank_40, 40);
    char num[4];
    snprintf(num, sizeof(num), "%d", n);
    lv_obj_t *nl = ui_label(ic, &ui_font_sg_600_18, UI_C_ACC_LIGHT, 0, num);
    lv_obj_center(nl);
    lv_obj_t *col = ui_box(r);
    lv_obj_set_flex_grow(col, 1);
    lv_obj_set_height(col, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col, 2, 0);
    lv_obj_t *t = ui_label(col, UI_F_ROW, UI_C_TEXT, 21, ui_str(title));
    lv_obj_set_width(t, lv_pct(100));
    lv_obj_t *s = ui_label(col, UI_F_SMALL, UI_C_TEXT_SECONDARY, 18, ui_str(sub));
    lv_obj_set_width(s, lv_pct(100));
    lv_label_set_long_mode(s, LV_LABEL_LONG_MODE_WRAP);
}

static void ccintro_build(ui_page_t *p)
{
    ui_setup_glow(p->root, false);
    lv_obj_t *col = ui_box(p->root);
    lv_obj_set_size(col, UI_W, UI_H - UI_DOCK_H);
    /* padding 40 24, the plate below, centred, gap 20 */
    lv_obj_set_style_pad_top(col, 40, 0);
    lv_obj_set_style_pad_hor(col, 24, 0);
    lv_obj_set_style_pad_bottom(col, UI_PLATE_BAND, 0);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(col, 20, 0);
    ui_overflow(col, 16);
    lv_obj_move_background(col);
    ui_icon(col, &ui_img_lr_key_72, 72);
    ui_label_center(col, UI_F_DISPLAY_S, UI_C_TEXT, 34, UI_W - 48, ui_str(S_CC_TITLE));
    ui_label_center(col, UI_F_BODY_S, UI_C_TEXT_SECONDARY, 22, UI_W - 48, ui_str(S_CC_INTRO));
    lv_obj_t *card = ui_card(col);
    lv_obj_set_style_radius(card, 18, 0);
    step_row(card, 1, S_CC_R1, S_CC_R1B);
    step_row(card, 2, S_CC_R2, S_CC_R2B);
    step_row(card, 3, S_CALC_CONFIRM, S_CALC_CONFIRM_TEXT);
    lv_obj_t *plate = ui_plate(p->root, ui_str(S_CC_OPEN), ccintro_open, p);
    ui_above_dock(plate, LV_ALIGN_BOTTOM_MID, 0);
    ui_nav_plate(p, plate);
}

const ui_page_def_t ui_pg_cc_intro = {
    .name = "cc_intro",
    .go = UI_GO_HOME,
    .build = ccintro_build,
};

typedef struct {
    uint32_t serial;
    calc_t c;
    char cur[SG_CALC_MAX + 1], chosen[SG_CALC_MAX + 1];
    int step;                   /* 1..3, 4 done */
    bool busy, msg, flash;
    lv_obj_t *calc, *done;
    lv_obj_t *step_lbl, *seg[3], *title, *hint, *disp, *chip, *chip_lbl, *meter, *bar[3], *str_lbl, *sheet;
    lv_timer_t *timer;
} cc_ctx_t;

static void cc_meter(ui_page_t *p)
{
    cc_ctx_t *c = p->ctx;
    bool show = c->step == 2 && !c->flash;
    if (!show) {
        lv_obj_set_hidden(c->meter, true);
        return;
    }
    lv_obj_set_hidden(c->meter, false);
    int d = typed_digits(&c->c);
    int st = d == 0 ? 0 : d >= STRONG_DIGITS ? 3 : d >= 4 ? 2 : 1;
    const uint32_t col[] = { C_EMPTY, C_WEAK, C_MID, UI_C_ACC };
    static const ui_str_t txt[] = { S_CC_WEAK, S_CC_WEAK, S_CC_MID, S_CC_STRONG };
    for (int i = 0; i < 3; i++) {
        lv_obj_set_style_bg_color(c->bar[i], UI_COL(st > i ? col[st] : C_OFF_BAR), 0);
    }
    lv_label_set_text(c->str_lbl, st ? ui_str(txt[st]) : "");
    lv_obj_set_style_text_color(c->str_lbl, UI_COL(col[st]), 0);
}

static void cc_paint(ui_page_t *p)
{
    cc_ctx_t *c = p->ctx;
    static const lv_font_t *const fonts[] = { &ui_font_sg_400_64, &ui_font_sg_400_44, &ui_font_sg_400_34 };
    char buf[160];
    bool empty;
    code_text(&c->c, buf, sizeof(buf), &empty);
    ui_calc_label_fit(c->disp, buf, UI_W - 48, fonts, 3);
    lv_obj_set_style_text_color(c->disp, UI_COL(c->flash ? C_FLASH : empty ? C_EMPTY : UI_C_TEXT), 0);
    sodium_memzero(buf, sizeof(buf));
    cc_meter(p);
}

static void cc_texts(ui_page_t *p)
{
    cc_ctx_t *c = p->ctx;
    static const ui_str_t titles[] = { S_CC_Y1, S_CC_Y2, S_CC_Y3 };
    static const ui_str_t hints[] = { S_CC_H1, S_CC_H2, S_CC_H3 };
    int s = c->step < 1 ? 1 : c->step > 3 ? 3 : c->step;
    char t[160];
    snprintf(t, sizeof(t), ui_str(S_CC_STEP), s, 3);
    lv_label_set_text(c->step_lbl, t);
    for (int i = 0; i < 3; i++) {
        bool on = i < s;
        lv_obj_set_style_bg_color(c->seg[i], UI_COL(on ? UI_C_ACC : C_OFF_BAR), 0);
        lv_obj_set_style_shadow_opa(c->seg[i], on ? 153 : 0, 0);
    }
    lv_label_set_text(c->title, ui_str(titles[s - 1]));
    if (s == 3) snprintf(t, sizeof(t), "%s\n%s", ui_str(S_CC_H3), ui_str(S_CC_HIDE));
    else snprintf(t, sizeof(t), "%s", ui_str(hints[s - 1]));
    lv_label_set_text(c->hint, t);
    lv_obj_set_style_text_color(c->hint, UI_COL(UI_C_TEXT_SECONDARY), 0);
    c->msg = false;
}

static void cc_msg(ui_page_t *p, ui_str_t s)
{
    cc_ctx_t *c = p->ctx;
    lv_label_set_text(c->hint, ui_str(s));
    lv_obj_set_style_text_color(c->hint, UI_COL(UI_C_WARNING), 0);
    c->msg = true;
    shake(c->disp);
}

static void cc_clear(ui_page_t *p)
{
    cc_ctx_t *c = p->ctx;
    calc_reset(&c->c);
    cc_paint(p);
}

static void cc_done_show(ui_page_t *p);

static void cc_flash_end(lv_timer_t *t)
{
    ui_page_t *p = lv_timer_get_user_data(t);
    cc_ctx_t *c = p->ctx;
    c->timer = NULL;
    c->flash = false;
    lv_obj_set_hidden(c->chip, true);
    c->step++;
    cc_texts(p);
    cc_clear(p);
}

static void cc_flash(ui_page_t *p, ui_str_t s)
{
    cc_ctx_t *c = p->ctx;
    c->flash = true;
    lv_label_set_text(c->chip_lbl, ui_str(s));
    lv_obj_set_hidden(c->chip, false);
    cc_paint(p);
    c->timer = lv_timer_create(cc_flash_end, ui_ms(FLASH_MS), p);
    lv_timer_set_repeat_count(c->timer, 1);
}

static void cc_weak_longer(void *user)
{
    ui_page_t *p = user;
    cc_ctx_t *c = p->ctx;
    c->sheet = NULL;
    sodium_memzero(c->chosen, sizeof(c->chosen));
    cc_clear(p);
}

static void cc_weak_anyway(void *user)
{
    ui_page_t *p = user;
    cc_ctx_t *c = p->ctx;
    c->sheet = NULL;
    cc_flash(p, S_CC_SET);
}

static void cc_job(ui_page_t *p, op_t op, int rc)
{
    cc_ctx_t *c = p->ctx;
    c->busy = false;
    cc_texts(p);                        /* "One moment" goes */
    if (rc < 0) {
        ESP_LOGE(TAG, "key store call %d failed", (int)op);
        cc_msg(p, S_CC_FAILED);
        cc_clear(p);
        return;
    }
    switch (op) {
    case OP_CHECK:
        if (rc == 1) {
            cc_flash(p, S_CC_OK);
        } else {
            sodium_memzero(c->cur, sizeof(c->cur));
            cc_msg(p, S_CC_WRONG);
            cc_clear(p);
        }
        break;
    case OP_CLASSIFY:
        if (rc == 1 || rc == 2) {
            sodium_memzero(c->chosen, sizeof(c->chosen));
            cc_msg(p, rc == 1 ? S_CC_SAME : S_CC_TAKEN);
            cc_clear(p);
        } else if (sg_profile_calc_digits(c->chosen) < STRONG_DIGITS) {
            c->sheet = weak_sheet(p, cc_weak_longer, cc_weak_anyway);
        } else {
            cc_flash(p, S_CC_SET);
        }
        break;
    case OP_SET:
        sodium_memzero(c->cur, sizeof(c->cur));
        sodium_memzero(c->chosen, sizeof(c->chosen));
        ESP_LOGI(TAG, "calculation changed");
        cc_done_show(p);
        break;
    default:
        break;
    }
}

static void cc_key(calc_key_t k, void *user)
{
    ui_page_t *p = user;
    cc_ctx_t *c = p->ctx;
    if (c->busy || c->flash || c->sheet || c->step > 3) return;
    if (k != CALC_EQ) {
        if (c->msg) cc_texts(p);
        calc_key(&c->c, k);
        cc_paint(p);
        return;
    }
    char t[SG_CALC_MAX + 1];
    if (!typed_candidate(&c->c, t)) {
        cc_msg(p, S_CC_INVALID);
        return;
    }
    if (c->step == 1) {
        memcpy(c->cur, t, sizeof(c->cur));
        c->busy = job_start(p, OP_CHECK, t, false, cc_job);
    } else if (c->step == 2) {
        memcpy(c->chosen, t, sizeof(c->chosen));
        c->busy = job_start(p, OP_CLASSIFY, t, false, cc_job);
    } else if (strcmp(t, c->chosen) != 0) {
        cc_msg(p, S_CC_BAD);
        cc_clear(p);
    } else {
        c->busy = job_start(p, OP_SET, c->chosen, false, cc_job);
    }
    if (c->busy) {
        lv_label_set_text(c->hint, ui_str(S_ONE_MOMENT));
        lv_obj_set_style_text_color(c->hint, UI_COL(UI_C_TEXT_SECONDARY), 0);
    }
    sodium_memzero(t, sizeof(t));
}

static void cc_finish(lv_event_t *e)
{
    (void)e;
    ui_page_t *sl = ui_nav_find(&ui_pg_set_lock);
    if (sl) sl->dirty = true;
    ui_nav_pop_to(&ui_pg_set_lock);
}

static void cc_done_show(ui_page_t *p)
{
    cc_ctx_t *c = p->ctx;
    c->step = 4;
    sodium_memzero(&c->c, sizeof(c->c));
    lv_obj_set_hidden(c->calc, true);
    lv_obj_set_hidden(c->done, false);
}

static void cc_build(ui_page_t *p)
{
    cc_ctx_t *c = p->ctx;
    c->serial = ++s_serial;
    c->step = 1;
    calc_reset(&c->c);
    lv_obj_set_style_bg_color(p->root, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(p->root, LV_OPA_COVER, 0);

    /* the done pane (hidden until the new code is stored) */
    c->done = ui_box(p->root);
    lv_obj_set_size(c->done, UI_W, UI_H);
    lv_obj_set_hidden(c->done, true);
    ui_setup_glow(c->done, false);
    lv_obj_t *dc = ui_box(c->done);
    lv_obj_set_size(dc, UI_W, UI_H - UI_DOCK_H);
    lv_obj_set_style_pad_top(dc, 40, 0);
    lv_obj_set_style_pad_hor(dc, 24, 0);
    lv_obj_set_style_pad_bottom(dc, UI_PLATE_BAND, 0);
    lv_obj_set_flex_flow(dc, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(dc, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(dc, 20, 0);
    ui_overflow(dc, 24);
    ui_icon(dc, &ui_img_lr_check_96, 96);
    lv_obj_t *sp = ui_box(dc);
    lv_obj_set_size(sp, 1, 6);
    ui_label_center(dc, UI_F_DISPLAY_S, UI_C_TEXT, 34, UI_W - 48, ui_str(S_CC_D1));
    ui_label_center(dc, UI_F_BODY_S, UI_C_TEXT_SECONDARY, 22, UI_W - 48, ui_str(S_CC_D2));
    ui_above_dock(ui_plate(c->done, ui_str(S_DONE), cc_finish, p), LV_ALIGN_BOTTOM_MID, 0);

    /* the calculator */
    c->calc = ui_box(p->root);
    lv_obj_set_size(c->calc, UI_W, UI_H);
    c->step_lbl = ui_label(c->calc, UI_F_CAP, UI_C_ACC, 18, "");
    lv_obj_set_style_text_letter_space(c->step_lbl, 2, 0);
    lv_obj_set_width(c->step_lbl, UI_W);
    lv_obj_set_style_text_align(c->step_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(c->step_lbl, 0, 54);
    lv_obj_t *segs = ui_box(c->calc);
    lv_obj_set_size(segs, 3 * 44 + 2 * 8, 5);
    lv_obj_set_pos(segs, (UI_W - (3 * 44 + 2 * 8)) / 2, 84);
    ui_overflow(segs, 12);
    for (int i = 0; i < 3; i++) {
        c->seg[i] = ui_box(segs);
        lv_obj_set_size(c->seg[i], 44, 5);
        lv_obj_set_pos(c->seg[i], i * 52, 0);
        lv_obj_set_style_radius(c->seg[i], 3, 0);
        lv_obj_set_style_bg_opa(c->seg[i], LV_OPA_COVER, 0);
        lv_obj_set_style_shadow_color(c->seg[i], UI_COL(UI_C_ACC), 0);
        lv_obj_set_style_shadow_width(c->seg[i], 10, 0);
    }
    c->title = ui_label(c->calc, UI_F_DISPLAY, UI_C_TEXT, 40, "");
    lv_obj_set_width(c->title, UI_W);
    lv_obj_set_style_text_align(c->title, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(c->title, 0, 101);
    c->hint = ui_label_center(c->calc, UI_F_BODY_S, UI_C_TEXT_SECONDARY, 22, UI_W - 56, "");
    lv_obj_set_pos(c->hint, 28, 160);
    c->disp = ui_label(c->calc, &ui_font_sg_400_64, UI_C_TEXT, 84, "0");
    lv_obj_set_width(c->disp, UI_W - 48);
    lv_obj_set_style_text_align(c->disp, LV_TEXT_ALIGN_RIGHT, 0);
    lv_label_set_long_mode(c->disp, LV_LABEL_LONG_MODE_CLIP);
    lv_obj_set_pos(c->disp, 24, 222);

    /* the flash chip: "Set", "Confirmed" */
    c->chip = ui_box(c->calc);
    lv_obj_set_size(c->chip, LV_SIZE_CONTENT, 34);
    lv_obj_set_style_pad_hor(c->chip, 16, 0);
    lv_obj_set_style_radius(c->chip, 17, 0);
    lv_obj_set_style_bg_color(c->chip, UI_COL(C_CHIP), 0);
    lv_obj_set_style_bg_opa(c->chip, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(c->chip, 2, 0);
    lv_obj_set_style_border_color(c->chip, UI_COL(UI_C_ACC), 0);
    lv_obj_set_flex_flow(c->chip, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(c->chip, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(c->chip, 8, 0);
    lv_obj_t *ck = lv_image_create(c->chip);
    lv_image_set_src(ck, &ui_img_check_gold_14);
    c->chip_lbl = ui_label(c->chip, UI_F_CAP, C_FLASH, 0, "");
    lv_obj_align(c->chip, LV_ALIGN_TOP_MID, 0, 318);
    lv_obj_set_hidden(c->chip, true);

    /* the strength meter (step 2) */
    c->meter = ui_box(c->calc);
    lv_obj_set_size(c->meter, 250, 18);
    lv_obj_set_pos(c->meter, (UI_W - 250) / 2, 326);
    lv_obj_set_flex_flow(c->meter, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(c->meter, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(c->meter, 10, 0);
    ui_label(c->meter, UI_F_CAPTION, UI_C_TEXT_SECONDARY, 0, ui_str(S_CC_STRENGTH));
    lv_obj_t *bars = ui_box(c->meter);
    lv_obj_set_flex_grow(bars, 1);
    lv_obj_set_height(bars, 6);
    lv_obj_set_flex_flow(bars, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(bars, 4, 0);
    for (int i = 0; i < 3; i++) {
        c->bar[i] = ui_box(bars);
        lv_obj_set_flex_grow(c->bar[i], 1);
        lv_obj_set_height(c->bar[i], 6);
        lv_obj_set_style_radius(c->bar[i], 3, 0);
        lv_obj_set_style_bg_opa(c->bar[i], LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(c->bar[i], UI_COL(C_OFF_BAR), 0);
    }
    c->str_lbl = ui_label(c->meter, &ui_font_inter_600_13, C_EMPTY, 0, "");
    lv_obj_set_style_min_width(c->str_lbl, 56, 0);
    lv_obj_set_style_text_align(c->str_lbl, LV_TEXT_ALIGN_RIGHT, 0);

    /* Phone 17b: the keys 56 px high (70 before), above the dock */
    int ph = ui_calc_pad_h(56, 10);
    lv_obj_t *pad = ui_calc_pad(c->calc, UI_W - 32, 56, 10, cc_key, p);
    lv_obj_set_pos(pad, 16, UI_H - UI_DOCK_H - 16 - ph);
    cc_texts(p);
    cc_paint(p);
}

static void cc_destroy(ui_page_t *p)
{
    cc_ctx_t *c = p->ctx;
    if (c->timer) lv_timer_delete(c->timer);
    c->timer = NULL;
    sodium_memzero(&c->c, sizeof(c->c));
    sodium_memzero(c->cur, sizeof(c->cur));
    sodium_memzero(c->chosen, sizeof(c->chosen));
}

static bool cc_back(ui_page_t *p)
{
    cc_ctx_t *c = p->ctx;
    if (c->busy) return true;
    if (c->step == 4) {
        cc_finish(NULL);
        return true;
    }
    return false;
}

const ui_page_def_t ui_pg_cc = {
    .name = "cc",
    .go = UI_GO_HOME,
    .build = cc_build,
    .destroy = cc_destroy,
    .back = cc_back,
    .ctx_size = sizeof(cc_ctx_t),
};

/* ======================================================================
 * Settings > Calculator: SettingsLock
 * ====================================================================*/

typedef struct {
    uint32_t serial;
    lv_obj_t *emg_sub;
} setlock_ctx_t;

/* the switch (Settings.dc.html .sw): 52 x 32, knob 26 */
static lv_obj_t *switch_make(lv_obj_t *parent, bool on)
{
    lv_obj_t *sw = ui_box(parent);
    lv_obj_set_size(sw, 52, 32);
    lv_obj_set_style_radius(sw, 16, 0);
    lv_obj_set_style_bg_opa(sw, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(sw, UI_COL(on ? UI_C_ACC : UI_C_KEY), 0);
    lv_obj_t *k = ui_box(sw);
    lv_obj_set_size(k, 26, 26);
    lv_obj_set_style_radius(k, 13, 0);
    lv_obj_set_style_bg_opa(k, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(k, UI_COL(on ? UI_C_ON_GOLD : UI_C_TEXT_SECONDARY), 0);
    lv_obj_align(k, on ? LV_ALIGN_RIGHT_MID : LV_ALIGN_LEFT_MID, on ? -3 : 3, 0);
    return sw;
}

static void setlock_switch(lv_event_t *e)
{
    (void)e;
    ui_nav_push(&ui_pg_code, sg_profile_calc_enabled() ? UI_CODE_OFF : UI_CODE_ON, UI_TR_PUSH);
}

static void setlock_change(lv_event_t *e)
{
    (void)e;
    ui_nav_push(&ui_pg_cc_intro, 0, UI_TR_PUSH);
}

static void setlock_emergency(lv_event_t *e)
{
    (void)e;
    if (sg_profile_emergency_is_set()) ui_nav_push(&ui_pg_emg_mode, 1, UI_TR_PUSH);
    else ui_nav_push(&ui_pg_emg_intro, 0, UI_TR_PUSH);
}

static void setlock_autolock(lv_event_t *e)
{
    ui_autolock_set(ui_segment_get(lv_event_get_current_target(e)));
    ui_page_t *st = ui_nav_find(&ui_pg_settings);
    if (st) st->dirty = true;
}

static void setlock_now(lv_event_t *e)
{
    (void)e;
    ui_lock_now();
}

static const char *emg_sub(void)
{
    if (!sg_profile_emergency_is_set()) return ui_str(S_NOT_SET);
    return ui_str(sg_profile_emergency_erases() ? S_EMG_ERASE_SHORT : S_EMG_KEEP_SHORT);
}

static void setlock_build(ui_page_t *p)
{
    setlock_ctx_t *c = p->ctx;
    c->serial = ++s_serial;
    bool on = sg_profile_calc_enabled();
    ui_topbar(p->root, ui_str(S_CALCULATOR));
    lv_obj_t *col = ui_box(p->root);
    lv_obj_set_pos(col, 0, UI_TOPBAR_H);
    lv_obj_set_size(col, UI_W, UI_H - UI_TOPBAR_H - UI_DOCK_H);
    /* padding 16 24 24, gap 10 */
    lv_obj_set_style_pad_top(col, 16, 0);
    lv_obj_set_style_pad_hor(col, 24, 0);
    lv_obj_set_style_pad_bottom(col, 24, 0);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col, 10, 0);
    lv_obj_move_background(col);
    ui_nav_rows(p, col);

    lv_obj_t *card = ui_card(col);
    lv_obj_t *sw_sub;
    lv_obj_t *r = ui_card_row(card, &ui_img_lr_calc_44, ui_str(S_OPEN_AS_CALC), ui_str(S_OPEN_AS_CALC_SUB), false,
                              &sw_sub);
    lv_label_set_long_mode(sw_sub, LV_LABEL_LONG_MODE_WRAP);    /* two lines, as on the artboard */
    lv_obj_set_height(sw_sub, LV_SIZE_CONTENT);
    switch_make(r, on);
    ui_style_pressable(r, UI_C_LINE);
    lv_obj_add_event_cb(r, setlock_switch, LV_EVENT_CLICKED, NULL);
    if (!on) return;            /* only the switch while it is off */

    card = ui_card(col);
    r = ui_card_row(card, &ui_img_lr_key_44, ui_str(S_CHANGE_CALC), ui_str(S_CHANGE_CALC_SUB), true, NULL);
    ui_style_pressable(r, UI_C_LINE);
    lv_obj_add_event_cb(r, setlock_change, LV_EVENT_CLICKED, NULL);
    r = ui_card_row(card, &ui_img_lr_shield_44, ui_str(S_EMERGENCY), emg_sub(), true, &c->emg_sub);
    ui_style_pressable(r, UI_C_LINE);
    lv_obj_add_event_cb(r, setlock_emergency, LV_EVENT_CLICKED, NULL);

    lv_obj_t *cap = ui_cap(col, ui_str(S_CAP_AUTOLOCK));
    lv_obj_set_style_margin_top(cap, 6, 0);
    const char *labels[UI_AUTOLOCK_COUNT] = { ui_str(S_NOW), ui_str(S_MIN_1), ui_str(S_MIN_5), ui_str(S_MIN_15) };
    lv_obj_t *seg = ui_segment(col, labels, UI_AUTOLOCK_COUNT, ui_autolock(), setlock_autolock, NULL);
    lv_obj_set_width(seg, lv_pct(100));
    lv_obj_t *note = ui_label_center(col, UI_F_SUB, UI_C_TEXT_SECONDARY, 20, UI_W - 48, ui_str(S_LOCK_NOTE));
    lv_obj_set_style_margin_top(note, 2, 0);

    lv_obj_t *plate = ui_plate_outline(p->root, ui_str(S_LOCK_NOW), setlock_now, NULL);
    ui_above_dock(plate, LV_ALIGN_BOTTOM_MID, 0);
    lv_obj_t *row = lv_obj_get_child(plate, 0);
    lv_obj_t *ic = lv_image_create(row);
    lv_image_set_src(ic, &ui_img_lock_gold);
    lv_obj_move_to_index(ic, 0);
}

static void setlock_shown(ui_page_t *p)
{
    setlock_ctx_t *c = p->ctx;
    if (c->emg_sub) lv_label_set_text(c->emg_sub, emg_sub());
}

const ui_page_def_t ui_pg_set_lock = {
    .name = "set_lock",
    .go = UI_GO_HOME,
    .build = setlock_build,
    .shown = setlock_shown,
    .ctx_size = sizeof(setlock_ctx_t),
};

/** The Settings row's subtitle */
void ui_calc_privacy_sub(char *out, size_t cap)
{
    if (!sg_profile_calc_enabled()) snprintf(out, cap, "%s", ui_str(S_PRIV_OFF));
    else snprintf(out, cap, ui_str(S_PRIV_ON), ui_autolock_text(ui_autolock()));
}

/* ======================================================================
 * EmergencyIntro, EmergencyMode
 * ====================================================================*/

static void info_row(lv_obj_t *card, const lv_image_dsc_t *icon, ui_str_t title, ui_str_t sub)
{
    bool first = lv_obj_get_child_count(card) == 0;
    lv_obj_t *r = ui_box(card);
    lv_obj_set_size(r, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_style_pad_all(r, 16, 0);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_column(r, 14, 0);
    ui_overflow(r, 16);
    if (!first) {
        lv_obj_set_style_border_side(r, LV_BORDER_SIDE_TOP, 0);
        lv_obj_set_style_border_width(r, 1, 0);
        lv_obj_set_style_border_color(r, UI_COL(UI_C_LINE), 0);
    }
    ui_icon(r, icon, 44);
    lv_obj_t *col = ui_box(r);
    lv_obj_set_flex_grow(col, 1);
    lv_obj_set_height(col, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col, 3, 0);
    lv_obj_t *t = ui_label(col, UI_F_ROW, UI_C_TEXT, 22, ui_str(title));
    lv_obj_set_width(t, lv_pct(100));
    lv_obj_t *s = ui_label(col, UI_F_SUB, UI_C_TEXT_SECONDARY, 19, ui_str(sub));
    lv_obj_set_width(s, lv_pct(100));
    lv_label_set_long_mode(s, LV_LABEL_LONG_MODE_WRAP);
}

static void emgintro_next(lv_event_t *e)
{
    (void)e;
    ui_nav_push(&ui_pg_code, UI_CODE_EMG, UI_TR_PUSH);
}

static void emgintro_build(ui_page_t *p)
{
    ui_topbar(p->root, ui_str(S_EMERGENCY));
    lv_obj_t *col = ui_box(p->root);
    lv_obj_set_pos(col, 0, UI_TOPBAR_H);
    lv_obj_set_size(col, UI_W, UI_H - UI_TOPBAR_H - UI_DOCK_H - UI_PLATE_BAND);
    lv_obj_set_style_pad_top(col, 24, 0);
    lv_obj_set_style_pad_hor(col, 24, 0);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(col, 18, 0);
    ui_overflow(col, 16);
    lv_obj_move_background(col);
    ui_icon(col, &ui_img_lr_shield_72, 72);
    ui_label_center(col, UI_F_BODY, UI_C_TEXT_SECONDARY, 23, UI_W - 48, ui_str(S_EMG_INTRO));
    lv_obj_t *card = ui_card(col);
    info_row(card, &ui_img_lr_people_44, S_EMG_R1, S_EMG_R1S);
    info_row(card, &ui_img_lr_lock_44, S_EMG_R2, S_EMG_R2S);
    info_row(card, &ui_img_lr_key_44, S_EMG_R3, S_EMG_R3S);
    lv_obj_t *plate = ui_plate(p->root, ui_str(S_EMG_SET), emgintro_next, p);
    ui_above_dock(plate, LV_ALIGN_BOTTOM_MID, 0);
    ui_nav_plate(p, plate);
}

const ui_page_def_t ui_pg_emg_intro = {
    .name = "emg_intro",
    .go = UI_GO_HOME,
    .build = emgintro_build,
};

typedef struct {
    uint32_t serial;
    int sel;                    /* 0 keep closed, 1 erase */
    bool busy;
    lv_obj_t *card[2], *plate;
} emgmode_ctx_t;

static void emgmode_pick(lv_event_t *e)
{
    lv_obj_t *card = lv_event_get_current_target(e);
    ui_page_t *p = lv_event_get_user_data(e);
    emgmode_ctx_t *c = p->ctx;
    c->sel = card == c->card[1] ? 1 : 0;
    choice_paint(c->card[0], c->sel == 0);
    choice_paint(c->card[1], c->sel == 1);
}

static void emgmode_job(ui_page_t *p, op_t op, int rc)
{
    emgmode_ctx_t *c = p->ctx;
    (void)op;
    c->busy = false;
    sodium_memzero(s_emg_calc, sizeof(s_emg_calc));
    if (rc != 0) {
        ESP_LOGE(TAG, "emergency calculation not stored");
        ui_toast(ui_str(S_CC_FAILED));
        ui_plate_set_enabled(c->plate, true);
        return;
    }
    ESP_LOGI(TAG, "emergency calculation stored");
    ui_toast(ui_str(S_EMG_SAVED));
    ui_page_t *sl = ui_nav_find(&ui_pg_set_lock);
    if (sl) sl->dirty = true;
    ui_nav_pop_to(&ui_pg_set_lock);
}

static void emgmode_save(lv_event_t *e)
{
    ui_page_t *p = lv_event_get_user_data(e);
    emgmode_ctx_t *c = p->ctx;
    if (c->busy) return;
    if (p->arg == 1) c->busy = job_start(p, OP_EMG_MODE, NULL, c->sel == 1, emgmode_job);
    else c->busy = job_start(p, OP_EMG_SET, s_emg_calc, c->sel == 1, emgmode_job);
    if (c->busy) ui_plate_set_enabled(c->plate, false);
}

static void emgmode_build(ui_page_t *p)
{
    emgmode_ctx_t *c = p->ctx;
    c->serial = ++s_serial;
    c->sel = (p->arg == 1 && sg_profile_emergency_erases()) ? 1 : 0;
    ui_topbar(p->root, ui_str(S_EMERGENCY));
    lv_obj_t *col = ui_box(p->root);
    lv_obj_set_pos(col, 0, UI_TOPBAR_H);
    lv_obj_set_size(col, UI_W, UI_H - UI_TOPBAR_H - UI_DOCK_H - UI_PLATE_BAND);
    lv_obj_set_style_pad_top(col, 28, 0);
    lv_obj_set_style_pad_hor(col, 24, 0);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(col, 18, 0);
    ui_overflow(col, 16);
    lv_obj_move_background(col);
    ui_label_center(col, UI_F_DISPLAY_S, UI_C_TEXT, 32, UI_W - 48, ui_str(S_EMG_MODE_TITLE));
    ui_label_center(col, UI_F_BODY, UI_C_TEXT_SECONDARY, 23, UI_W - 48, ui_str(S_EMG_MODE_TEXT));
    lv_obj_t *grp = ui_box(col);
    lv_obj_set_size(grp, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(grp, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(grp, 12, 0);
    lv_obj_set_style_pad_top(grp, 6, 0);
    ui_overflow(grp, 16);
    c->card[0] = choice_card(grp, &ui_img_lr_lock_46, ui_str(S_EMG_KEEP), ui_str(S_EMG_KEEP_SUB),
                             UI_C_TEXT_SECONDARY, emgmode_pick, p);
    c->card[1] = choice_card(grp, &ui_img_lr_erase_46, ui_str(S_EMG_ERASE), ui_str(S_EMG_ERASE_SUB), UI_C_WARNING,
                             emgmode_pick, p);
    choice_paint(c->card[0], c->sel == 0);
    choice_paint(c->card[1], c->sel == 1);
    c->plate = ui_plate(p->root, ui_str(S_SAVE), emgmode_save, p);
    ui_above_dock(c->plate, LV_ALIGN_BOTTOM_MID, 0);
    ui_nav_plate(p, c->plate);
}

static void emgmode_destroy(ui_page_t *p)
{
    if (p->arg != 1) sodium_memzero(s_emg_calc, sizeof(s_emg_calc));
}

const ui_page_def_t ui_pg_emg_mode = {
    .name = "emg_mode",
    .go = UI_GO_HOME,
    .build = emgmode_build,
    .destroy = emgmode_destroy,
    .ctx_size = sizeof(emgmode_ctx_t),
};
