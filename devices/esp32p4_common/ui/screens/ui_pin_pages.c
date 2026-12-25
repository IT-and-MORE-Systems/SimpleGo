/**
 * SimpleGo - ui_pin_pages.c
 * Phone 37: Settings > Lock (the host's lock) and the pages of the PIN:
 * set it (twice), change it, switch it off (the present one first), and the
 * present one before Incognito takes its place.
 *
 * The key store calls (sg_profile.h) derive a key, about half a second:
 * they run on the UI worker; a page that is gone when one returns ignores
 * the result. PINs are wiped as soon as they are used.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_screens.h"
#include "widgets/ui_pin_pad.h"
#include "sg_profile.h"
#include "ui_apps.h"

#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "sodium.h"

static const char *TAG = "UI_PIN";

static uint32_t s_serial;

static void back(lv_event_t *e)
{
    (void)e;
    ui_nav_pop();
}

/* ======================================================================
 * the PIN page (arg: ui_pin_mode_t)
 * ====================================================================*/

typedef enum { PH_PRESENT = 0, PH_NEW, PH_AGAIN } phase_t;
typedef enum { OP_CHECK = 0, OP_SET, OP_OFF } op_t;

typedef struct {
    uint32_t serial;
    phase_t phase;
    bool busy, waits;
    char chosen[SG_PIN_MAX + 1];
    lv_obj_t *title, *pad;
} pin_ctx_t;

typedef struct {
    op_t op;
    int rc;
    uint32_t serial;
    char pin[SG_PIN_MAX + 1];
} job_t;

static void texts(ui_page_t *p)
{
    static const ui_str_t t[] = { S_PIN_PRESENT, S_PIN_NEW, S_PIN_AGAIN };
    static const ui_str_t x[] = { S_PIN_ENTER, S_PIN_NEW_TEXT, S_PIN_AGAIN_TEXT };
    pin_ctx_t *c = p->ctx;
    lv_label_set_text(c->title, ui_str(t[c->phase]));
    ui_pin_pad_text(c->pad, ui_str(x[c->phase]), false);
}

static void done(ui_page_t *p, ui_str_t said)
{
    ui_page_t *l = ui_nav_find(&ui_pg_set_lock);
    if (l) l->dirty = true;
    ui_page_t *st = ui_nav_find(&ui_pg_settings);
    if (st) st->dirty = true;
    (void)p;
    ui_toast(ui_str(said));
    ui_nav_pop();
}

static void job_run(void *arg)
{
    job_t *j = arg;
    switch (j->op) {
    case OP_CHECK: j->rc = sg_profile_check(j->pin); break;
    case OP_SET: j->rc = sg_profile_pin_set(j->pin); break;
    case OP_OFF: j->rc = sg_profile_pin_off(); break;
    }
    sodium_memzero(j->pin, sizeof(j->pin));
}

static void job_done(void *arg);

static void job_start(ui_page_t *p, op_t op, const char *pin)
{
    pin_ctx_t *c = p->ctx;
    job_t *j = lv_malloc_zeroed(sizeof(*j));
    if (!j) return;
    j->op = op;
    j->serial = c->serial;
    if (pin) snprintf(j->pin, sizeof(j->pin), "%s", pin);
    if (!ui_work(job_run, job_done, j)) {
        sodium_memzero(j, sizeof(*j));
        lv_free(j);
        return;
    }
    c->busy = true;
    ui_pin_pad_enable(c->pad, false);
}

static void job_done(void *arg)
{
    job_t j = *(job_t *)arg;
    lv_free(arg);
    ui_page_t *p = ui_nav_find(&ui_pg_pin);
    pin_ctx_t *c = p ? p->ctx : NULL;
    if (!c || c->serial != j.serial) return;
    c->busy = false;
    ui_pin_pad_enable(c->pad, true);
    if (j.rc < 0) {
        ESP_LOGE(TAG, "key store call %d: %d", (int)j.op, j.rc);  // log-ok: numbers
        sodium_memzero(c->chosen, sizeof(c->chosen));
        ui_pin_pad_clear(c->pad);
        if (j.rc != SG_PROFILE_WAIT) ui_pin_pad_text(c->pad, ui_str(S_CC_FAILED), true);
        return;
    }
    switch (j.op) {
    case OP_CHECK:
        if (j.rc != 1) {
            ui_pin_pad_text(c->pad, ui_str(S_PIN_WRONG), true);
            ui_pin_pad_wrong(c->pad);
            break;
        }
        ui_pin_pad_clear(c->pad);
        if (p->arg == UI_PIN_OFF) {
            job_start(p, OP_OFF, NULL);
        } else if (p->arg == UI_PIN_INCOGNITO) {
            ui_nav_push(&ui_pg_code, UI_CODE_ON, UI_TR_PUSH);
        } else {
            c->phase = PH_NEW;
            texts(p);
        }
        break;
    case OP_SET:
        done(p, S_PIN_SET_DONE);
        break;
    case OP_OFF:
        done(p, S_PIN_OFF_DONE);
        break;
    }
}

static void typed(const char *pin, void *user)
{
    ui_page_t *p = user;
    pin_ctx_t *c = p->ctx;
    if (c->busy) return;
    switch (c->phase) {
    case PH_PRESENT:
        job_start(p, OP_CHECK, pin);
        break;
    case PH_NEW:
        snprintf(c->chosen, sizeof(c->chosen), "%s", pin);
        c->phase = PH_AGAIN;
        ui_pin_pad_clear(c->pad);
        texts(p);
        break;
    case PH_AGAIN:
        if (strcmp(pin, c->chosen) != 0) {
            /* not the same: both once more */
            sodium_memzero(c->chosen, sizeof(c->chosen));
            c->phase = PH_NEW;
            texts(p);
            ui_pin_pad_text(c->pad, ui_str(S_PIN_DIFFER), true);
            ui_pin_pad_wrong(c->pad);
            break;
        }
        sodium_memzero(c->chosen, sizeof(c->chosen));
        job_start(p, OP_SET, pin);
        break;
    }
}

/* wrong entries wait here as they do in front of the locked device */
static void pin_tick(ui_page_t *p)
{
    pin_ctx_t *c = p->ctx;
    if (c->busy || c->phase != PH_PRESENT) return;
    uint32_t ms = sg_profile_pin_wait_ms();
    if (ms > 0) {
        char x[64];
        unsigned secs = (unsigned)((ms + 999) / 1000);
        snprintf(x, sizeof(x), ui_str(S_PIN_WAIT), secs / 60, secs % 60);
        ui_pin_pad_text(c->pad, x, true);
        ui_pin_pad_enable(c->pad, false);
        c->waits = true;
    } else if (c->waits) {
        c->waits = false;
        ui_pin_pad_enable(c->pad, true);
        texts(p);
    }
}

static void pin_build(ui_page_t *p)
{
    pin_ctx_t *c = p->ctx;
    c->serial = ++s_serial;
    c->phase = p->arg == UI_PIN_SET ? PH_NEW : PH_PRESENT;
    c->pad = ui_pin_pad(p->root, false, typed, p);
    ui_topbar(p->root, ui_str(S_PIN), back, NULL);
    c->title = ui_label_center(p->root, UI_F_SCREEN, UI_C_TEXT, 30, UI_W - 48, "");
    lv_obj_set_pos(c->title, 24, UI_TOPBAR_H + 40);
    if (p->arg == UI_PIN_INCOGNITO) {
        /* said before: the calculator takes the PIN's place */
        lv_obj_t *w = ui_label_center(p->root, UI_F_SUB, UI_C_WARNING, 20, UI_W - 48, ui_str(S_AI_ENDS_PIN));
        lv_obj_set_pos(w, 24, UI_TOPBAR_H + 82);
    }
    texts(p);
}

/* back from the calculation: the present PIN is asked again */
static void pin_shown(ui_page_t *p)
{
    pin_ctx_t *c = p->ctx;
    if (p->arg == UI_PIN_INCOGNITO && !c->busy) ui_pin_pad_clear(c->pad);
}

static void pin_destroy(ui_page_t *p)
{
    pin_ctx_t *c = p->ctx;
    sodium_memzero(c->chosen, sizeof(c->chosen));
}

const ui_page_def_t ui_pg_pin = {
    .name = "pin",
    .build = pin_build,
    .shown = pin_shown,
    .tick = pin_tick,
    .destroy = pin_destroy,
    .ctx_size = sizeof(pin_ctx_t),
};

/* ======================================================================
 * Settings > Lock
 * ====================================================================*/

static void open_pin(lv_event_t *e)
{
    if (!ui_nav_busy()) ui_nav_push(&ui_pg_pin, (intptr_t)lv_event_get_user_data(e), UI_TR_PUSH);
}

static void open_incognito(lv_event_t *e)
{
    (void)e;
    if (!ui_nav_busy()) ui_apps_show(UI_APP_INCOGNITO);
}

static void autolock_picked(lv_event_t *e)
{
    ui_autolock_set(ui_segment_get(lv_event_get_current_target(e)));
    ui_page_t *st = ui_nav_find(&ui_pg_settings);
    if (st) st->dirty = true;
}

static void lock_now(lv_event_t *e)
{
    (void)e;
    ui_lock_now();
}

static void lock_build(ui_page_t *p)
{
    sg_lock_kind_t kind = sg_profile_lock_kind();
    ui_topbar(p->root, ui_str(S_SEC_T_LOCK), back, NULL);
    lv_obj_t *col = ui_box(p->root);
    lv_obj_set_pos(col, 0, UI_TOPBAR_H);
    lv_obj_set_size(col, UI_W, UI_H - UI_TOPBAR_H);
    lv_obj_set_style_pad_top(col, 16, 0);
    lv_obj_set_style_pad_hor(col, 24, 0);
    lv_obj_set_style_pad_bottom(col, 24, 0);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col, 10, 0);
    lv_obj_move_background(col);
    ui_nav_rows(p, col);

    lv_obj_t *card = ui_card(col), *sub = NULL;
    lv_obj_t *r;
    if (kind == SG_LOCK_KIND_CALC) {
        /* the calculator is the lock: its settings are the App's */
        r = ui_card_row(card, &ui_img_lr_lock_44, ui_str(S_PIN), ui_str(S_PIN_SUB_CALC), true, &sub);
        lv_obj_add_event_cb(r, open_incognito, LV_EVENT_CLICKED, NULL);
    } else {
        r = ui_card_row(card, &ui_img_lr_lock_44, ui_str(S_PIN), ui_str(S_PIN_SUB), false, &sub);
        ui_switch(r, kind == SG_LOCK_KIND_PIN);
        lv_obj_add_event_cb(r, open_pin, LV_EVENT_CLICKED,
                            (void *)(intptr_t)(kind == SG_LOCK_KIND_PIN ? UI_PIN_OFF : UI_PIN_SET));
    }
    lv_label_set_long_mode(sub, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_height(sub, LV_SIZE_CONTENT);
    ui_style_pressable(r, UI_C_LINE);
    if (kind == SG_LOCK_KIND_PIN) {
        r = ui_card_row(card, &ui_img_lr_key_44, ui_str(S_PIN_CHANGE), ui_str(S_PIN_CHANGE_SUB), true, NULL);
        ui_style_pressable(r, UI_C_LINE);
        lv_obj_add_event_cb(r, open_pin, LV_EVENT_CLICKED, (void *)(intptr_t)UI_PIN_CHANGE);
    }
    if (kind != SG_LOCK_KIND_NONE) {
        lv_obj_t *cap = ui_cap(col, ui_str(S_CAP_AUTOLOCK));
        lv_obj_set_style_margin_top(cap, 6, 0);
        const char *labels[UI_AUTOLOCK_COUNT] = { ui_str(S_MIN_1), ui_str(S_MIN_5), ui_str(S_MIN_15) };
        lv_obj_t *seg = ui_segment(col, labels, UI_AUTOLOCK_COUNT, ui_autolock(), autolock_picked, NULL);
        lv_obj_set_width(seg, lv_pct(100));
    }
    lv_obj_t *note = ui_label_center(col, UI_F_SUB, UI_C_TEXT_SECONDARY, 20, UI_W - 48,
                                     ui_str(kind == SG_LOCK_KIND_NONE ? S_LOCK_DARK_NOTE : S_LOCK_KEYS_NOTE));
    lv_obj_set_style_margin_top(note, 2, 0);

    lv_obj_t *plate = ui_plate_outline(p->root, ui_str(S_LOCK_NOW), lock_now, NULL);
    lv_obj_align(plate, LV_ALIGN_BOTTOM_MID, 0, -24);
    lv_obj_t *row = lv_obj_get_child(plate, 0);
    lv_obj_t *ic = lv_image_create(row);
    lv_image_set_src(ic, &ui_img_lock_gold);
    lv_obj_move_to_index(ic, 0);
}

const ui_page_def_t ui_pg_set_lock = {
    .name = "set_lock",
    .build = lock_build,
};

/** The Settings row "Lock": what locks, and after how long */
void ui_lock_summary(char *out, size_t cap)
{
    sg_lock_kind_t kind = sg_profile_lock_kind();
    if (kind == SG_LOCK_KIND_NONE) snprintf(out, cap, "%s", ui_str(S_SEC_OFF));
    else snprintf(out, cap, ui_str(kind == SG_LOCK_KIND_PIN ? S_LOCK_SUM_PIN : S_LOCK_SUM_CALC),
                  ui_autolock_text(ui_autolock()));
}
