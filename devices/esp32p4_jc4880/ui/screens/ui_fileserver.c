/**
 * SimpleGo - ui_fileserver.c
 * The unknown file server (Phone 18 addendum, 2026-12-09)
 *
 *  UnknownServerFull  the warning, full screen: it slides up over the
 *                     conversation (UI_TR_COVER), the amber ring sends two
 *                     rings out once as it lands, its rows rise in with
 *                     the item spring 40 ms apart. Three choices: always
 *                     load from this server (approved for the profile),
 *                     this time only (nothing stored), not now (no
 *                     connection; the bubble keeps its Load plate). Back
 *                     is "not now". The ? opens the info page.
 *  UnknownServerInfo  "About file servers", with the normal push.
 *
 * The host is shown on this page only, never logged. The amber is a fixed
 * warning colour (#F2A23A), the buttons stay in the accent.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_screens.h"
#include "widgets/ui_emoji.h"
#include "fonts/ui_fonts.h"
#include "p4_files.h"

#include <string.h>
#include <stdio.h>
#include <ctype.h>
#include "sodium.h"

#define AMBER           0xF2A23A
#define LINE_TEXT       0xD8D8DD
#define CARD_BG         0x141416
#define TILE_BG         0x1D190E
#define COL_W           (UI_W - 48)
#define ROWS_DELAY      280         /* the rows after the page has nearly landed */

/* the file the warning is about (one at a time; wiped by the lock) */
static struct {
    int8_t slot;
    char id[SG_XFTP_MSGID_MAX + 1];
    char contact[40];
} s_warn;

/* "Anna's" / "Annas", "James'" / "Hans'" */
static void possessive(const char *name, char *out, size_t cap)
{
    size_t n = strlen(name);
    char last = n ? (char)tolower((unsigned char)name[n - 1]) : 0;
    bool sharp = n >= 2 && (unsigned char)name[n - 2] == 0xC3 && (unsigned char)name[n - 1] == 0x9F;   /* ß */
    if (ui_lang() == UI_LANG_DE) {
        bool apo = last == 's' || last == 'x' || last == 'z' || sharp;
        snprintf(out, cap, apo ? "%s'" : "%ss", name);
    } else {
        snprintf(out, cap, last == 's' ? "%s'" : "%s's", name);
    }
}

void ui_files_warn(int slot, const char *msg_id, const char *contact)
{
    if (!msg_id || strlen(msg_id) > SG_XFTP_MSGID_MAX || ui_nav_busy()) return;
    sodium_memzero(&s_warn, sizeof(s_warn));
    s_warn.slot = (int8_t)slot;
    snprintf(s_warn.id, sizeof(s_warn.id), "%s", msg_id);
    snprintf(s_warn.contact, sizeof(s_warn.contact), "%s", contact ? contact : "");
    ui_nav_push(&ui_pg_unknown, 0, UI_TR_COVER);
}

void ui_fileserver_wipe(void)
{
    sodium_memzero(&s_warn, sizeof(s_warn));
}

/* ======================================================================
 * UnknownServerFull
 * ====================================================================*/

typedef struct {
    lv_obj_t *head, *pulse[2];
    int chip_pic;
    lv_obj_t *chip_img;
    lv_timer_t *chip_t;
    bool decided;
} warn_ctx_t;

static void decide(p4_load_t how, bool load)
{
    if (!s_warn.id[0]) return;
    if (load) p4_files_load(s_warn.slot, s_warn.id, how);
    else p4_files_decline(s_warn.slot, s_warn.id);
}

static void warn_close(ui_page_t *p, p4_load_t how, bool load)
{
    warn_ctx_t *c = p->ctx;
    if (c->decided || ui_nav_busy()) return;
    c->decided = true;
    decide(how, load);
    ui_nav_pop();
}

/* the warning on top (its buttons are tapped only while it is) */
static ui_page_t *warn_page(void)
{
    ui_page_t *p = ui_nav_top();
    return p && p->def == &ui_pg_unknown ? p : NULL;
}

static void tap_always(lv_event_t *e)
{
    (void)e;
    ui_page_t *p = warn_page();
    if (p) warn_close(p, P4_LOAD_ALWAYS, true);
}

static void tap_once(lv_event_t *e)
{
    (void)e;
    ui_page_t *p = warn_page();
    if (p) warn_close(p, P4_LOAD_ONCE, true);
}

static void tap_not_now(lv_event_t *e)
{
    (void)e;
    ui_page_t *p = warn_page();
    if (p) warn_close(p, P4_LOAD_TAP, false);
}

static bool warn_back(ui_page_t *p)
{
    warn_close(p, P4_LOAD_TAP, false);
    return true;
}

static void tap_info(lv_event_t *e)
{
    (void)e;
    if (!ui_nav_busy()) ui_nav_push(&ui_pg_unknown_info, 0, UI_TR_PUSH);
}

/* a line of the card: the round tile with its icon, the words */
static lv_obj_t *warn_line(lv_obj_t *card, const lv_image_dsc_t *icon, const char *text)
{
    lv_obj_t *r = ui_box(card);
    lv_obj_set_size(r, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_column(r, 12, 0);
    lv_obj_t *t = ui_box(r);
    lv_obj_set_size(t, 28, 28);
    lv_obj_set_style_radius(t, 14, 0);
    lv_obj_set_style_bg_color(t, UI_COL(TILE_BG), 0);
    lv_obj_set_style_bg_opa(t, LV_OPA_COVER, 0);
    lv_obj_set_style_translate_y(t, -2, 0);
    lv_obj_t *ic = lv_image_create(t);
    lv_image_set_src(ic, icon);
    lv_obj_center(ic);
    lv_obj_t *l = ui_label(r, UI_F_BODY_S, LINE_TEXT, 21, text);
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
    ui_label_balance(l, COL_W - 32 - 28 - 12);
    return r;
}

static void pulse_exec(void *var, int32_t v)
{
    /* a ring from the warning ring's edge outwards, fading: v 0..1024 */
    lv_obj_t *o = var;
    int32_t d = 96 + (int32_t)(150 * v / 1024);
    lv_obj_set_size(o, d, d);
    lv_obj_center(o);
    lv_obj_set_style_border_opa(o, (lv_opa_t)(140 * (1024 - v) / 1024), 0);
}

static void warn_shown(ui_page_t *p)
{
    /* as it lands, two rings go out once (900 ms) */
    warn_ctx_t *c = p->ctx;
    for (int i = 0; i < 2; i++) {
        if (!c->pulse[i]) continue;
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, c->pulse[i]);
        lv_anim_set_exec_cb(&a, pulse_exec);
        lv_anim_set_values(&a, 0, 1024);
        lv_anim_set_duration(&a, ui_ms(900));
        lv_anim_set_delay(&a, ui_ms(i * 220));
        lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
        lv_anim_start(&a);
    }
}

static void chip_poll(lv_timer_t *t)
{
    ui_page_t *p = lv_timer_get_user_data(t);
    warn_ctx_t *c = p->ctx;
    const lv_image_dsc_t *img = NULL;
    p4_pic_state_t st = c->chip_pic ? p4_files_pic_state(c->chip_pic, &img) : P4_PIC_BAD;
    if (st == P4_PIC_WAIT) return;
    lv_timer_pause(t);
    if (img) lv_image_set_src(c->chip_img, img);
}

static lv_obj_t *ring_obj(lv_obj_t *parent, int d, lv_opa_t opa)
{
    lv_obj_t *r = ui_box(parent);
    lv_obj_set_ignore_layout(r, true);
    lv_obj_set_size(r, d, d);
    lv_obj_set_style_radius(r, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(r, 2, 0);
    lv_obj_set_style_border_color(r, UI_COL(AMBER), 0);
    lv_obj_set_style_border_opa(r, opa, 0);
    lv_obj_center(r);
    return r;
}

static void warn_build(ui_page_t *p)
{
    warn_ctx_t *c = p->ctx;
    lv_obj_set_style_bg_color(p->root, UI_COL(UI_C_BACKGROUND), 0);
    lv_obj_set_style_bg_opa(p->root, LV_OPA_COVER, 0);
    p4_file_t f;
    bool known = s_warn.id[0] && p4_files_get(s_warn.slot, s_warn.id, &f);
    if (!known) {
        memset(&f, 0, sizeof(f));
        f.kind = SG_XFTP_KIND_FILE;
    }
    char host[SG_XFTP_HOST_MAX] = "";
    if (s_warn.id[0]) p4_files_unknown_host(s_warn.slot, s_warn.id, host, sizeof(host));

    /* radial-gradient(90% 45% at 50% 18%, amber .10, 0 70%): the halo,
     * stretched and lighter */
    lv_obj_t *glow = lv_image_create(p->root);
    lv_image_set_src(glow, &ui_img_amber_halo);
    lv_image_set_scale_x(glow, 256 * 432 / 236);
    lv_image_set_scale_y(glow, 256 * 360 / 236);
    lv_obj_set_style_image_opa(glow, 85, 0);
    lv_obj_align(glow, LV_ALIGN_TOP_MID, 0, 144 - 118);

    lv_obj_t *col = ui_box(p->root);
    lv_obj_set_size(col, UI_W, UI_H - 40);
    lv_obj_set_pos(col, 0, 40);
    lv_obj_set_style_pad_hor(col, 24, 0);
    lv_obj_set_style_pad_bottom(col, 22, 0);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col, 14, 0);
    ui_overflow(col, 80);           /* the ring's glow and rings reach above it */

    /* a file on several servers it does not know: how many (one "Always"
     * trusts all of them); title and sentences then say so */
    int nsrv = s_warn.id[0] ? p4_files_unknown_count(s_warn.slot, s_warn.id) : 0;

    /* the head: the ring with its glow and rings, ATTENTION, the title */
    lv_obj_t *head = ui_box(col);
    lv_obj_set_size(head, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(head, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(head, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(head, 10, 0);
    lv_obj_set_style_pad_top(head, 26, 0);
    ui_overflow(head, 80);
    c->head = head;
    lv_obj_t *rb = ui_box(head);
    lv_obj_set_size(rb, 96, 96);
    ui_overflow(rb, 80);
    lv_obj_t *halo = lv_image_create(rb);
    lv_obj_set_ignore_layout(halo, true);
    lv_image_set_src(halo, &ui_img_amber_halo);
    lv_obj_center(halo);
    ring_obj(rb, 96 + 108, 23);
    ring_obj(rb, 96 + 72, 51);
    ring_obj(rb, 96 + 36, 97);
    c->pulse[0] = ring_obj(rb, 96, 0);
    c->pulse[1] = ring_obj(rb, 96, 0);
    lv_obj_t *ring = lv_image_create(rb);
    lv_obj_set_ignore_layout(ring, true);
    lv_image_set_src(ring, &ui_img_lr_amber_96);
    lv_obj_center(ring);
    lv_obj_t *att = ui_label(head, UI_F_CAP, AMBER, 16, ui_str(S_US_ATTENTION));
    lv_obj_set_style_text_letter_space(att, 3, 0);
    lv_obj_set_style_pad_top(att, 22, 0);
    lv_obj_t *title = ui_label_center(head, &ui_font_sg_600_28, UI_C_TEXT, 34, COL_W, ui_str(nsrv > 1 ? S_US_TITLE_N : S_US_TITLE));
    ui_label_balance(title, COL_W);

    /* the card: what lies where, what the server sees, what not */
    lv_obj_t *card = ui_box(col);
    lv_obj_set_size(card, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_style_pad_all(card, 16, 0);
    lv_obj_set_style_radius(card, UI_RADIUS_CARD, 0);
    lv_obj_set_style_bg_color(card, UI_COL(CARD_BG), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(card, 2, 0);
    lv_obj_set_style_border_color(card, UI_COL(0x2A2014), 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(card, 12, 0);
    bool pic = f.kind == SG_XFTP_KIND_IMAGE, voice = f.kind == SG_XFTP_KIND_VOICE;
    char who[56], t[200];
    possessive(s_warn.contact[0] ? s_warn.contact : "?", who, sizeof(who));
    /* Phone 24f: the first line says how many */
    if (nsrv > 1)
        snprintf(t, sizeof(t), ui_str(pic ? S_US_LIES_PIC_N : voice ? S_US_LIES_VOICE_N : S_US_LIES_FILE_N), who, nsrv);
    else
        snprintf(t, sizeof(t), ui_str(pic ? S_US_LIES_PIC : voice ? S_US_LIES_VOICE : S_US_LIES_FILE), who);
    lv_obj_t *l1 = warn_line(card, &ui_img_server_16, t);
    lv_obj_t *l2 = warn_line(card, &ui_img_eye_amber_16, ui_str(nsrv > 1 ? S_US_SEES_N : S_US_SEES));
    lv_obj_t *l3 = warn_line(card, &ui_img_lock_16,
                             ui_str(nsrv > 1 ? (pic ? S_US_CANNOT_PIC_N : voice ? S_US_CANNOT_VOICE_N : S_US_CANNOT_FILE_N)
                                             : (pic ? S_US_CANNOT_PIC : voice ? S_US_CANNOT_VOICE : S_US_CANNOT_FILE)));

    /* the file: its preview (or icon), from whom, the size, the host */
    lv_obj_t *chip = ui_box(col);
    lv_obj_set_size(chip, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_style_pad_hor(chip, 14, 0);
    lv_obj_set_style_pad_ver(chip, 10, 0);
    lv_obj_set_style_radius(chip, 18, 0);
    lv_obj_set_style_bg_color(chip, UI_COL(UI_C_SURFACE), 0);
    lv_obj_set_style_bg_opa(chip, LV_OPA_COVER, 0);
    lv_obj_set_flex_flow(chip, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(chip, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(chip, 12, 0);
    lv_obj_t *th = ui_box(chip);
    lv_obj_set_size(th, 44, 44);
    lv_obj_set_style_radius(th, 12, 0);
    lv_obj_set_style_clip_corner(th, true, 0);
    lv_obj_set_style_bg_color(th, UI_COL(UI_C_DISC), 0);
    lv_obj_set_style_bg_opa(th, LV_OPA_COVER, 0);
    c->chip_img = lv_image_create(th);
    lv_obj_center(c->chip_img);
    if (pic && f.has_preview) {
        c->chip_pic = p4_files_pic_get(s_warn.slot, s_warn.id, P4_PIC_CHIP);
        c->chip_t = lv_timer_create(chip_poll, 40, p);
        chip_poll(c->chip_t);
    } else {
        lv_image_set_src(c->chip_img, voice ? &ui_img_mic_26 : &ui_img_doc_26);
    }
    lv_obj_t *cc = ui_box(chip);
    lv_obj_set_flex_grow(cc, 1);
    lv_obj_set_height(cc, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(cc, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(cc, 3, 0);
    char sz[16];
    ui_size_text(f.size, sz, sizeof(sz));
    snprintf(t, sizeof(t), ui_str(pic ? S_US_CHIP_PIC : voice ? S_US_CHIP_VOICE : S_US_CHIP_FILE),
             s_warn.contact[0] ? s_warn.contact : "?", sz);
    lv_obj_t *ct = ui_label(cc, UI_F_LABEL, UI_C_TEXT, 21, t);
    lv_obj_set_width(ct, lv_pct(100));
    lv_label_set_long_mode(ct, LV_LABEL_LONG_MODE_DOTS);
    char hosts[SG_XFTP_HOST_MAX + 40];
    if (nsrv == 2) snprintf(hosts, sizeof(hosts), ui_str(S_US_HOSTS_MORE_1), host);
    else if (nsrv > 2) snprintf(hosts, sizeof(hosts), ui_str(S_US_HOSTS_MORE), host, nsrv - 1);
    else snprintf(hosts, sizeof(hosts), "%s", host);
    lv_obj_t *hl = ui_label(cc, UI_F_MONO, UI_C_TEXT_SECONDARY_STRONG, 19, hosts);
    lv_obj_set_width(hl, lv_pct(100));
    lv_label_set_long_mode(hl, LV_LABEL_LONG_MODE_DOTS);
    sodium_memzero(host, sizeof(host));
    sodium_memzero(hosts, sizeof(hosts));

    lv_obj_t *gap = ui_box(col);
    lv_obj_set_width(gap, 1);
    lv_obj_set_flex_grow(gap, 1);

    /* the choices: the gold plate with its line, the outlined one, Not now */
    lv_obj_t *always = ui_plate(col, ui_str(nsrv > 1 ? S_US_ALWAYS_N : S_US_ALWAYS), tap_always, NULL);
    lv_obj_set_ignore_layout(always, false);    /* in the column, not at the bottom */
    lv_obj_set_size(always, lv_pct(100), 62);
    lv_obj_t *arow = lv_obj_get_child(always, 0);
    lv_obj_set_flex_flow(arow, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(arow, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(arow, 0, 0);
    lv_obj_t *asub = ui_label(arow, UI_F_SMALL, UI_C_ON_GOLD, 16, ui_str(S_US_ALWAYS_SUB));
    lv_obj_set_style_text_opa(asub, 174, 0);
    lv_obj_t *once = ui_plate_outline(col, ui_str(S_US_ONCE), tap_once, NULL);
    lv_obj_set_ignore_layout(once, false);
    lv_obj_set_size(once, lv_pct(100), 56);
    lv_obj_t *later = ui_box(col);
    lv_obj_set_size(later, lv_pct(100), 44);
    lv_obj_set_clickable(later, true);
    lv_obj_add_event_cb(later, tap_not_now, LV_EVENT_CLICKED, NULL);
    lv_obj_t *ll = ui_label(later, UI_F_ROW, UI_C_TEXT_SECONDARY, 22, ui_str(S_US_NOT_NOW));
    lv_obj_center(ll);

    /* the top: Back, the info ring (Leuchtring 40) */
    lv_obj_t *back = ui_back_button(p->root, tap_not_now, NULL);
    lv_obj_set_pos(back, 6, 8);
    lv_obj_t *qb = ui_box(p->root);
    lv_obj_set_size(qb, 50, 50);
    lv_obj_set_pos(qb, UI_W - 16 - 50, 13);
    lv_obj_set_clickable(qb, true);
    lv_obj_add_event_cb(qb, tap_info, LV_EVENT_CLICKED, NULL);
    lv_obj_t *qi = lv_image_create(qb);
    lv_image_set_src(qi, &ui_img_lr_help_40);
    lv_obj_center(qi);

    /* the rows rise in with the item spring, 40 ms apart */
    lv_obj_t *rows[] = { l1, l2, l3, chip, always, once, later };
    for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++)
        ui_nav_rise(p, rows[i], (uint16_t)(ROWS_DELAY + 40 * i), UI_RISE_ITEM);
}

static void warn_destroy(ui_page_t *p)
{
    warn_ctx_t *c = p->ctx;
    for (int i = 0; i < 2; i++) {
        if (c->pulse[i]) lv_anim_delete(c->pulse[i], pulse_exec);
    }
    if (c->chip_t) lv_timer_delete(c->chip_t);
    c->chip_t = NULL;
    if (c->chip_img) lv_image_set_src(c->chip_img, NULL);
    if (c->chip_pic) p4_files_pic_release(c->chip_pic);
    c->chip_pic = 0;
}

const ui_page_def_t ui_pg_unknown = {
    .name = "unknown file server",
    .build = warn_build,
    .destroy = warn_destroy,
    .shown = warn_shown,
    .back = warn_back,
    .ctx_size = sizeof(warn_ctx_t),
};

/* ======================================================================
 * UnknownServerInfo
 * ====================================================================*/

static void info_back(lv_event_t *e)
{
    (void)e;
    ui_nav_pop();
}

static lv_obj_t *info_card(lv_obj_t *col, const lv_image_dsc_t *icon, ui_str_t title)
{
    lv_obj_t *card = ui_box(col);
    lv_obj_set_size(card, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_style_pad_all(card, 18, 0);
    lv_obj_set_style_radius(card, UI_RADIUS_CARD, 0);
    lv_obj_set_style_bg_color(card, UI_COL(CARD_BG), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(card, 12, 0);
    ui_overflow(card, 16);
    lv_obj_t *h = ui_box(card);
    lv_obj_set_size(h, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(h, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(h, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(h, 12, 0);
    ui_overflow(h, 16);
    ui_icon(h, icon, 44);
    ui_label(h, UI_F_HEAD, UI_C_TEXT, 24, ui_str(title));
    return card;
}

#define INFO_TEXT_W     (UI_W - 48 - 36)
#define INFO_BULLET_W   (INFO_TEXT_W - 28 - 12)

static void info_text(lv_obj_t *card, ui_str_t s)
{
    lv_obj_t *l = ui_label(card, UI_F_BODY_S, 0xC9C9CE, 22, ui_str(s));
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
    ui_label_balance(l, INFO_TEXT_W);
}

static lv_obj_t *bullet_row(lv_obj_t *card, const lv_image_dsc_t *icon)
{
    lv_obj_t *r = ui_box(card);
    lv_obj_set_size(r, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_column(r, 12, 0);
    lv_obj_t *t = ui_box(r);
    lv_obj_set_size(t, 28, 28);
    lv_obj_set_style_radius(t, 14, 0);
    lv_obj_set_style_bg_color(t, UI_COL(TILE_BG), 0);
    lv_obj_set_style_bg_opa(t, LV_OPA_COVER, 0);
    lv_obj_set_style_translate_y(t, -2, 0);
    lv_obj_t *ic = lv_image_create(t);
    lv_image_set_src(ic, icon);
    lv_obj_center(ic);
    return r;
}

static void bullet(lv_obj_t *card, const lv_image_dsc_t *icon, ui_str_t s)
{
    lv_obj_t *r = bullet_row(card, icon);
    lv_obj_t *l = ui_label(r, UI_F_BODY_S, LINE_TEXT, 21, ui_str(s));
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
    ui_label_balance(l, INFO_BULLET_W);
}

/* "**Always load from this server:** remembered for ..." */
static void bullet_bold(lv_obj_t *card, const lv_image_dsc_t *icon, ui_str_t b, ui_str_t t)
{
    lv_obj_t *r = bullet_row(card, icon);
    lv_obj_t *sg = lv_spangroup_create(r);
    lv_obj_set_style_text_font(sg, UI_F_BODY_S, 0);
    lv_obj_set_style_text_color(sg, UI_COL(LINE_TEXT), 0);
    lv_obj_set_style_text_line_space(sg, 21 - lv_font_get_line_height(UI_F_BODY_S), 0);
    lv_span_t *s1 = lv_spangroup_add_span(sg);
    lv_span_set_text(s1, ui_str(b));
    lv_style_set_text_font(lv_span_get_style(s1), UI_F_LABEL);
    lv_style_set_text_color(lv_span_get_style(s1), UI_COL(UI_C_TEXT));
    lv_span_t *s2 = lv_spangroup_add_span(sg);
    lv_span_set_text(s2, ui_str(t));
    /* balanced as the whole sentence in the regular font would be */
    char all[320];
    snprintf(all, sizeof(all), "%s%s", ui_str(b), ui_str(t));
    lv_obj_t *probe = ui_label(r, UI_F_BODY_S, LINE_TEXT, 21, all);
    int32_t w = ui_label_balance(probe, INFO_BULLET_W);
    lv_obj_delete(probe);
    lv_obj_set_width(sg, LV_MIN(w + 12, INFO_BULLET_W));
    lv_spangroup_refresh(sg);
}

static void info_build(ui_page_t *p)
{
    ui_topbar(p->root, ui_str(S_USI_TITLE), info_back, NULL);
    lv_obj_t *col = ui_box(p->root);
    lv_obj_set_pos(col, 0, UI_TOPBAR_H);
    lv_obj_set_size(col, UI_W, UI_H - UI_TOPBAR_H);
    lv_obj_set_style_pad_top(col, 18, 0);
    lv_obj_set_style_pad_hor(col, 24, 0);
    lv_obj_set_style_pad_bottom(col, 32, 0);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col, 14, 0);
    ui_scroll_ver(col);
    ui_nav_pace_scroll(col);
    lv_obj_move_background(col);

    lv_obj_t *c = info_card(col, &ui_img_lr_server_44, S_USI_WHAT);
    info_text(c, S_USI_WHAT_TEXT);
    c = info_card(col, &ui_img_lr_eye_44, S_USI_SEES);
    bullet(c, &ui_img_x_16, S_USI_SEES_1);
    bullet(c, &ui_img_x_16, S_USI_SEES_2);
    bullet(c, &ui_img_eye_amber_16, S_USI_SEES_3);
    bullet(c, &ui_img_eye_amber_16, S_USI_SEES_4);
    c = info_card(col, &ui_img_lr_warning_44, S_USI_RISK);
    info_text(c, S_USI_RISK_TEXT);
    c = info_card(col, &ui_img_lr_star_44, S_USI_CHOICES);
    bullet_bold(c, &ui_img_star_16, S_USI_ALWAYS_B, S_USI_ALWAYS_T);
    bullet_bold(c, &ui_img_clock_16, S_USI_ONCE_B, S_USI_ONCE_T);
    bullet_bold(c, &ui_img_ban_16, S_USI_NOT_NOW_B, S_USI_NOT_NOW_T);
    c = info_card(col, &ui_img_lr_shield_check_44, S_USI_PRACTICE);
    bullet(c, &ui_img_check_16, S_USI_PRACTICE_1);
    bullet(c, &ui_img_check_16, S_USI_PRACTICE_2);
    bullet(c, &ui_img_check_16, S_USI_PRACTICE_3);
    bullet(c, &ui_img_check_16, S_USI_PRACTICE_4);
    bullet(c, &ui_img_check_16, S_USI_PRACTICE_5);
}

const ui_page_def_t ui_pg_unknown_info = {
    .name = "about file servers",
    .build = info_build,
};
