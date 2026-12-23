/**
 * SimpleGo - ui_contact.c
 * Phone 18f (P18s-3-Contact): the contact's page, opened from the chat's
 * header: its initial and name, and "Files you send to {Name}": whether
 * the metadata of files sent to this contact goes, as in Settings or On
 * or Off for this contact only (sg_send.h; stored in the contact's sealed
 * record).
 *
 * The briefing's row for disappearing messages is left out (rule 8, no
 * control without a backend): the device has no own setting it could
 * change. Phone 23c: the security code row (Verified or Not verified) opens
 * the page that shows the code.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_screens.h"
#include "ui_nav.h"
#include "ui_strings.h"
#include "ui_main.h"
#include "ui_spring.h"
#include "theme/ui_theme.h"
#include "ui_images.h"
#include "simplego_core.h"
#include "sg_send.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include "esp_log.h"

static const char *TAG = "UI_CONTACT";

#define SEG_H       44
#define SEG_SIDE    96          /* "On" and "Off" */
#define SEG_PAD     4

typedef struct {
    int slot;
    char name[40];
    lv_obj_t *status, *seg, *gold, *lab[3];
    lv_obj_t *sec_sub;          /* Phone 23c: the security code row's line */
    int sec_polls;              /* polls left for the core's answer */
    int sel;
    int32_t gx, gw;             /* the gold's place drawn */
    int32_t fx, fw, tx, tw;     /* its spring: from, to */
} contact_ctx_t;

static int sel_of(uint8_t ov)
{
    return ov == SG_STRIP_ON ? 1 : ov == SG_STRIP_OFF ? 2 : 0;
}

static void status_paint(contact_ctx_t *c)
{
    char t[96];
    static const uint8_t OV[3] = { SG_STRIP_INHERIT, SG_STRIP_ON, SG_STRIP_OFF };
    int ov = OV[c->sel];            /* the choice shown (its store may still run) */
    if (ov == SG_STRIP_ON) snprintf(t, sizeof(t), ui_str(S_CT_ST_ON), c->name);
    else if (ov == SG_STRIP_OFF) snprintf(t, sizeof(t), ui_str(S_CT_ST_OFF), c->name);
    else snprintf(t, sizeof(t), "%s", ui_str(sg_send_strip_global() ? S_CT_ST_INH_ON : S_CT_ST_INH_OFF));
    lv_label_set_text(c->status, t);
}

/* the segments' places inside the pill (its content box) */
static void seg_box(contact_ctx_t *c, int i, int32_t *x, int32_t *w)
{
    int32_t inner = lv_obj_get_content_width(c->seg);
    int32_t first = inner - 2 * SEG_SIDE - 2 * SEG_PAD;
    if (i == 0) { *x = 0; *w = first; }
    else if (i == 1) { *x = first + SEG_PAD; *w = SEG_SIDE; }
    else { *x = first + SEG_PAD + SEG_SIDE + SEG_PAD; *w = SEG_SIDE; }
}

static void labels_paint(contact_ctx_t *c)
{
    for (int i = 0; i < 3; i++)
        lv_obj_set_style_text_color(c->lab[i], UI_COL(i == c->sel ? UI_C_ON_GOLD : 0xB4B4BB), 0);
}

static void gold_exec(void *var, int32_t v)
{
    contact_ctx_t *c = var;
    c->gx = c->fx + (c->tx - c->fx) * v / 1024;
    c->gw = c->fw + (c->tw - c->fw) * v / 1024;
    lv_obj_set_pos(c->gold, c->gx, 0);
    lv_obj_set_width(c->gold, c->gw);
}

static void gold_move(contact_ctx_t *c, bool anim)
{
    seg_box(c, c->sel, &c->tx, &c->tw);
    lv_anim_delete(c, gold_exec);
    if (!anim) {
        c->fx = c->tx;
        c->fw = c->tw;
        gold_exec(c, 1024);
        return;
    }
    c->fx = c->gx;
    c->fw = c->gw;
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, c);
    lv_anim_set_exec_cb(&a, gold_exec);
    lv_anim_set_values(&a, 0, 1024);
    ui_spring_anim(&a, UI_SPRING_ITEM);         /* 150 / 0.86 */
    lv_anim_start(&a);
}

/* the contact's record is written on the UI's worker (flash: 0.35 s,
 * which held the gold's first frames on this task) */
typedef struct {
    int slot;
    uint8_t ov;
    int rc;
} store_t;

static store_t s_store;

static void store_run(void *arg)
{
    store_t *st = arg;
    st->rc = sg_send_set_contact_override(st->slot, st->ov);
}

static void store_done(void *arg)
{
    store_t *st = arg;
    if (st->rc == 0) return;
    ui_toast(ui_str(S_SETTING_NOT_SAVED));
    /* shown as it is stored */
    ui_page_t *p = ui_nav_find(&ui_pg_contact);
    if (!p) return;
    contact_ctx_t *c = p->ctx;
    int ov = sg_send_contact_override(c->slot);
    c->sel = sel_of(ov < 0 ? SG_STRIP_INHERIT : (uint8_t)ov);
    labels_paint(c);
    gold_move(c, true);
    status_paint(c);
}

static void seg_tapped(lv_event_t *e)
{
    ui_page_t *p = lv_event_get_user_data(e);
    contact_ctx_t *c = p->ctx;
    lv_obj_t *t = lv_event_get_current_target_obj(e);
    int i = (int)(intptr_t)lv_obj_get_user_data(t);
    if (i == c->sel) return;
    static const uint8_t ov[3] = { SG_STRIP_INHERIT, SG_STRIP_ON, SG_STRIP_OFF };
    s_store = (store_t){ .slot = c->slot, .ov = ov[i] };
    if (!ui_work(store_run, store_done, &s_store)) {
        ui_toast(ui_str(S_SETTING_NOT_SAVED));
        return;
    }
    ESP_LOGI(TAG, "contact [%d]: files sent %s", c->slot, i == 0 ? "as in Settings" : i == 1 ? "cleaned" : "as they are");
    c->sel = i;
    labels_paint(c);
    gold_move(c, true);
    status_paint(c);
}

static void back(lv_event_t *e)
{
    (void)e;
    ui_nav_pop();
}

/* Phone 23c: the verified mark comes from the core with the security code
 * (the App Task makes it from the ratchet): ask, and look once a second */
static void sec_paint(contact_ctx_t *c)
{
    sg_security_code_t code;
    int r = sg_security_code_get(c->slot, &code);
    if (r == 0) return;
    c->sec_polls = 0;
    lv_label_set_text(c->sec_sub, ui_str(r == 1 && code.verified ? S_SC_VERIFIED : S_SC_NOT_VERIFIED));
    lv_obj_set_style_text_color(c->sec_sub, UI_COL(r == 1 && code.verified ? UI_C_ACC : UI_C_TEXT_SECONDARY), 0);
    sg_security_code_drop();            /* only the mark is wanted here */
    memset(&code, 0, sizeof(code));
}

static void sec_ask(contact_ctx_t *c)
{
    if (smp_request_security_code(c->slot)) c->sec_polls = 12;
}

static void sec_tapped(lv_event_t *e)
{
    ui_page_t *p = lv_event_get_user_data(e);
    contact_ctx_t *c = p->ctx;
    ui_nav_push(&ui_pg_seccode, c->slot, UI_TR_PUSH);
}

/* "ANNA" for the caption (ASCII letters upper case, the rest as it is) */
static void upper(const char *in, char *out, size_t cap)
{
    size_t n = 0;
    for (; in[n] && n + 1 < cap; n++) out[n] = (char)((unsigned char)in[n] < 0x80 ? toupper((unsigned char)in[n]) : in[n]);
    out[n] = '\0';
}

static void contact_build(ui_page_t *p)
{
    contact_ctx_t *c = p->ctx;
    c->slot = (int)p->arg;
    ui_contact_name(c->slot, c->name, sizeof(c->name));
    ui_topbar(p->root, c->name, back, NULL);
    lv_obj_t *col = ui_box(p->root);
    lv_obj_set_pos(col, 0, UI_TOPBAR_H);
    lv_obj_set_size(col, UI_W, UI_H - UI_TOPBAR_H);
    lv_obj_set_style_pad_top(col, 20, 0);
    lv_obj_set_style_pad_hor(col, 24, 0);
    lv_obj_set_style_pad_bottom(col, 20, 0);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col, 10, 0);
    ui_scroll_ver(col);
    lv_obj_move_background(col);

    /* the initial: 88 px, its gold ring and glow, the name below */
    lv_obj_t *head = ui_box(col);
    lv_obj_set_size(head, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(head, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(head, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(head, 8, 0);
    lv_obj_set_style_pad_bottom(head, 6, 0);
    ui_overflow(head, 24);
    lv_obj_t *av = ui_initial(head, c->name, 88, UI_F_DISPLAY);
    lv_obj_set_style_border_width(av, 2, 0);
    lv_obj_set_style_border_color(av, UI_COL(UI_C_ACC), 0);
    lv_obj_set_style_shadow_width(av, 24, 0);
    lv_obj_set_style_shadow_color(av, UI_COL(UI_C_ACC), 0);
    lv_obj_set_style_shadow_opa(av, 64, 0);
    lv_obj_t *nm = ui_label_center(head, UI_F_SCREEN, UI_C_TEXT, 30, UI_W - 48, c->name);
    lv_label_set_long_mode(nm, LV_LABEL_LONG_MODE_DOTS);

    char up[40], cap[96];
    upper(c->name, up, sizeof(up));
    snprintf(cap, sizeof(cap), ui_str(S_CT_CAP_FILES), up);
    ui_cap(col, cap);
    lv_obj_t *card = ui_card(col);
    lv_obj_t *sub = NULL;
    lv_obj_t *r = ui_card_row(card, &ui_img_lr_shield_check_44, ui_str(S_META_REMOVE), "", false, &sub);
    lv_obj_set_style_pad_bottom(r, 6, 0);
    c->status = sub;

    /* the three-way control: pill #0F0F11, border #26262A, padding 4, gap
     * 4; the first segment takes the rest, On and Off 96 px; the gold
     * moves between them on the item spring */
    lv_obj_t *wrap = ui_box(card);
    lv_obj_set_size(wrap, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_style_pad_hor(wrap, 16, 0);
    lv_obj_set_style_pad_bottom(wrap, 16, 0);
    c->seg = ui_box(wrap);
    lv_obj_set_size(c->seg, lv_pct(100), SEG_H + 2 * SEG_PAD + 2);
    lv_obj_set_style_pad_all(c->seg, SEG_PAD, 0);
    lv_obj_set_style_radius(c->seg, UI_RADIUS_PILL, 0);
    lv_obj_set_style_bg_color(c->seg, UI_COL(0x0F0F11), 0);
    lv_obj_set_style_bg_opa(c->seg, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(c->seg, 1, 0);
    lv_obj_set_style_border_color(c->seg, UI_COL(0x26262A), 0);
    c->gold = ui_box(c->seg);
    lv_obj_set_height(c->gold, SEG_H);
    lv_obj_set_style_radius(c->gold, UI_RADIUS_PILL, 0);
    lv_obj_set_style_bg_color(c->gold, UI_COL(UI_C_ACC), 0);
    lv_obj_set_style_bg_opa(c->gold, LV_OPA_COVER, 0);
    static const ui_str_t L[3] = { S_CT_SEG_INHERIT, S_CT_SEG_ON, S_CT_SEG_OFF };
    lv_obj_update_layout(card);
    for (int i = 0; i < 3; i++) {
        int32_t x, w;
        seg_box(c, i, &x, &w);
        lv_obj_t *b = ui_box(c->seg);
        lv_obj_set_pos(b, x, 0);
        lv_obj_set_size(b, w, SEG_H);
        lv_obj_set_clickable(b, true);
        lv_obj_set_user_data(b, (void *)(intptr_t)i);
        lv_obj_add_event_cb(b, seg_tapped, LV_EVENT_CLICKED, p);
        c->lab[i] = ui_label(b, UI_F_LABEL, 0xB4B4BB, 0, ui_str(L[i]));
        lv_obj_center(c->lab[i]);
    }
    int ov = sg_send_contact_override(c->slot);
    c->sel = sel_of(ov < 0 ? SG_STRIP_INHERIT : (uint8_t)ov);
    labels_paint(c);
    gold_move(c, false);
    status_paint(c);

    char note[160];
    snprintf(note, sizeof(note), ui_str(S_CT_NOTE), c->name);
    lv_obj_t *l = ui_label(col, &ui_font_inter_400_13, 0x8A8A92, 18, note);
    lv_obj_set_width(l, lv_pct(100));
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_style_pad_hor(l, 4, 0);
    lv_obj_set_style_margin_top(l, 4, 0);

    /* Phone 23c: the security code */
    lv_obj_t *cs = ui_cap(col, ui_str(S_CT_CAP_SEC));
    lv_obj_set_style_margin_top(cs, 8, 0);
    lv_obj_t *scard = ui_card(col);
    lv_obj_t *srow = ui_card_row(scard, &ui_img_lr_shield_check_44, ui_str(S_SC_TITLE), "", true, &c->sec_sub);
    ui_style_pressable(srow, UI_C_LINE);
    lv_obj_add_event_cb(srow, sec_tapped, LV_EVENT_CLICKED, p);
    sec_ask(c);
    ui_nav_rows(p, col);
}

static void contact_destroy(ui_page_t *p)
{
    lv_anim_delete(p->ctx, gold_exec);
    sg_security_code_drop();
}

static void contact_shown(ui_page_t *p)
{
    /* Settings may have changed the global value meanwhile */
    status_paint(p->ctx);
    /* the code page may have changed the mark */
    sec_ask(p->ctx);
}

static void contact_tick(ui_page_t *p)
{
    contact_ctx_t *c = p->ctx;
    if (c->sec_polls > 0) {
        c->sec_polls--;
        sec_paint(c);
    }
}

const ui_page_def_t ui_pg_contact = {
    .name = "contact",
    .build = contact_build,
    .destroy = contact_destroy,
    .shown = contact_shown,
    .tick = contact_tick,
    .ctx_size = sizeof(contact_ctx_t),
};
