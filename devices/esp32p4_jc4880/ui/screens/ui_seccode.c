/**
 * SimpleGo - ui_seccode.c
 * Phone 23c: the connection's security code of one contact, as SimpleX
 * computes it (the core's sg_security_code_t): in groups of 5 digits and as
 * a QR code, with the words to compare it, and the verified mark.
 *
 * The code comes from the core (the App Task makes it from the ratchet), so
 * the page asks and polls a few times a second. It is kept only while the
 * page lives (sg_security_code_drop on leaving, and the page's copy zeroed),
 * never logged. "Mark as verified" stores the code that is shown; the mark
 * goes by itself when the connection's code changes.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_screens.h"
#include "ui_nav.h"
#include "ui_strings.h"
#include "ui_main.h"
#include "theme/ui_theme.h"
#include "ui_images.h"
#include "simplego_core.h"

#include <stdio.h>
#include <string.h>
#include "esp_log.h"

static const char *TAG = "UI_SECCODE";

#define QR_MAX      264         /* the plate at most, with its quiet zone */
#define POLL_MS     120
#define POLL_MAX    100         /* 12 s without a code: none */
#define CONFIRM_MAX 30          /* 3.6 s for the mark to be stored */
#define PER_ROW     4           /* groups of 5 digits in a line */
#define ROWS        4           /* 78 digits: 16 groups */

typedef struct {
    int slot;
    char name[40];
    lv_obj_t *info, *card, *qr, *rows[ROWS], *state, *plate_set, *plate_unset;
    lv_draw_buf_t *buf;
    lv_timer_t *poll;
    int tries;
    int confirm;                /* polls left to see the mark stored; 0 none */
    bool want;                  /* the mark asked for */
    bool shown;                 /* the code is drawn */
    bool verified;
    sg_security_code_t code;
} sc_ctx_t;

static void state_text(sc_ctx_t *c, ui_str_t s, uint32_t color)
{
    lv_label_set_text(c->state, ui_str(s));
    lv_obj_set_style_text_color(c->state, UI_COL(color), 0);
    lv_obj_set_hidden(c->state, false);
}

/* the plate that fits the mark's state */
static void plates_paint(sc_ctx_t *c)
{
    lv_obj_set_hidden(c->plate_set, !c->shown || c->verified);
    lv_obj_set_hidden(c->plate_unset, !c->shown || !c->verified);
    if (c->shown) {
        if (c->verified) state_text(c, S_SC_VERIFIED, UI_C_ACC);
        else lv_obj_set_hidden(c->state, true);
    }
}

/* the code's groups into the rows, the QR code into its plate */
static void code_paint(sc_ctx_t *c)
{
    const char *t = c->code.text;
    size_t n = strlen(t);
    size_t at = 0;
    for (int r = 0; r < ROWS; r++) {
        char line[PER_ROW * 6 + 1];
        size_t o = 0;
        for (int g = 0; g < PER_ROW && at < n; g++) {
            size_t e = at;
            while (e < n && t[e] != ' ') e++;
            if (g) line[o++] = ' ';
            memcpy(line + o, t + at, e - at);
            o += e - at;
            at = e < n ? e + 1 : e;
        }
        line[o] = '\0';
        lv_label_set_text(c->rows[r], line);
        lv_obj_set_hidden(c->rows[r], o == 0);
        memset(line, 0, sizeof(line));
    }
    int plate = 0;
    ui_qr_free(c->qr, c->buf);
    c->buf = ui_qr_make(c->code.digits, QR_MAX, &plate);
    if (c->buf) {
        lv_image_set_src(c->qr, c->buf);
        lv_obj_set_size(c->card, plate, plate);
        lv_obj_set_hidden(c->card, false);
    }
    c->shown = true;
    c->verified = c->code.verified;
    lv_obj_set_hidden(c->info, false);
    plates_paint(c);
}

static void poll_cb(lv_timer_t *t)
{
    ui_page_t *p = lv_timer_get_user_data(t);
    sc_ctx_t *c = p->ctx;
    int r = sg_security_code_get(c->slot, &c->code);
    if (r == 1) {
        if (!c->shown) {
            code_paint(c);
        } else if (c->confirm) {
            if (c->code.verified == c->want) {
                c->confirm = 0;
                c->verified = c->want;
                ui_plate_set_enabled(c->plate_set, true);
                ui_plate_set_enabled(c->plate_unset, true);
                plates_paint(c);
                ui_toast(ui_str(c->want ? S_SC_SET : S_SC_UNSET));
            } else if (--c->confirm == 0) {
                ui_plate_set_enabled(c->plate_set, true);
                ui_plate_set_enabled(c->plate_unset, true);
                ui_toast(ui_str(S_SC_FAILED));
            }
        }
        if (!c->confirm) lv_timer_pause(c->poll);
        return;
    }
    if (r < 0 || ++c->tries >= POLL_MAX) {
        state_text(c, S_SC_NONE, UI_C_TEXT_SECONDARY);
        lv_timer_pause(c->poll);
    }
}

static void mark_tapped(lv_event_t *e)
{
    ui_page_t *p = lv_event_get_user_data(e);
    sc_ctx_t *c = p->ctx;
    if (!c->shown || c->confirm) return;
    bool on = lv_event_get_current_target_obj(e) == c->plate_set;
    if (!smp_request_security_verified(c->slot, on)) {
        ui_toast(ui_str(S_SC_FAILED));
        return;
    }
    ESP_LOGI(TAG, "contact [%d]: verified mark %s", c->slot, on ? "asked" : "removal asked");
    /* the code asked for again, after the mark: its answer shows whether it is stored */
    smp_request_security_code(c->slot);
    c->tries = 0;
    c->want = on;
    c->confirm = CONFIRM_MAX;
    ui_plate_set_enabled(c->plate_set, false);
    ui_plate_set_enabled(c->plate_unset, false);
    lv_timer_resume(c->poll);
}

static void back(lv_event_t *e)
{
    (void)e;
    ui_nav_pop();
}

static void seccode_build(ui_page_t *p)
{
    sc_ctx_t *c = p->ctx;
    c->slot = (int)p->arg;
    ui_contact_name(c->slot, c->name, sizeof(c->name));
    ui_topbar(p->root, ui_str(S_SC_TITLE), back, NULL);

    lv_obj_t *col = ui_box(p->root);
    lv_obj_set_pos(col, 0, UI_TOPBAR_H);
    lv_obj_set_size(col, UI_W, UI_H - UI_TOPBAR_H - 110);
    lv_obj_set_style_pad_top(col, 8, 0);
    lv_obj_set_style_pad_hor(col, 24, 0);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(col, 14, 0);
    lv_obj_move_background(col);

    char info[200];
    snprintf(info, sizeof(info), ui_str(S_SC_INFO), c->name);
    c->info = ui_label(col, UI_F_SUB, UI_C_TEXT_SECONDARY, 20, info);
    lv_obj_set_width(c->info, lv_pct(100));
    lv_label_set_long_mode(c->info, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_style_text_align(c->info, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_hidden(c->info, true);

    /* the cream plate of the link's code, the picture in it */
    c->card = ui_box(col);
    lv_obj_set_size(c->card, QR_MAX, QR_MAX);
    lv_obj_set_style_radius(c->card, 16, 0);
    lv_obj_set_style_bg_color(c->card, UI_COL(UI_C_TEXT), 0);
    lv_obj_set_style_bg_opa(c->card, LV_OPA_COVER, 0);
    c->qr = lv_image_create(c->card);
    lv_obj_center(c->qr);
    lv_obj_set_hidden(c->card, true);

    /* the digits, large: four groups to a line */
    lv_obj_t *box = ui_box(col);
    lv_obj_set_size(box, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(box, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(box, 4, 0);
    for (int r = 0; r < ROWS; r++) {
        c->rows[r] = ui_label(box, UI_F_TITLE, UI_C_TEXT, 30, "");
        lv_obj_set_hidden(c->rows[r], true);
    }

    c->state = ui_label(col, UI_F_LABEL, UI_C_TEXT_SECONDARY, 22, ui_str(S_SC_MAKING));
    lv_obj_set_style_text_align(c->state, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(c->state, lv_pct(100));

    c->plate_set = ui_plate(p->root, ui_str(S_SC_VERIFY), mark_tapped, p);
    c->plate_unset = ui_plate_outline(p->root, ui_str(S_SC_UNVERIFY), mark_tapped, p);
    lv_obj_set_hidden(c->plate_set, true);
    lv_obj_set_hidden(c->plate_unset, true);

    c->poll = lv_timer_create(poll_cb, POLL_MS, p);
    if (!smp_request_security_code(c->slot)) {
        state_text(c, S_SC_NONE, UI_C_TEXT_SECONDARY);
        lv_timer_pause(c->poll);
    }
}

static void seccode_destroy(ui_page_t *p)
{
    sc_ctx_t *c = p->ctx;
    if (c->poll) lv_timer_delete(c->poll);
    c->poll = NULL;
    ui_qr_free(c->qr, c->buf);
    c->buf = NULL;
    sg_security_code_drop();
    memset(&c->code, 0, sizeof(c->code));
}

const ui_page_def_t ui_pg_seccode = {
    .name = "seccode",
    .build = seccode_build,
    .destroy = seccode_destroy,
    .ctx_size = sizeof(sc_ctx_t),
};
