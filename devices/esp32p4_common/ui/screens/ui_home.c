/**
 * SimpleGo - ui_home.c
 * Template release 1: the main screen's frame around the chat list (see
 * ui_home.h).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_home.h"
#include "ui_level2.h"
#include "ui_apps.h"
#include "ui_spaces.h"
#include "ui_screens.h"
#include "ui_spring.h"
#include "widgets/ui_go.h"
#include "simplego_core.h"
#include "sg_transport.h"

#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "UI_HOME";

#define HEAD_PAD        24
#define C_HEAD_OPEN     0x121214    /* the bar while the section row is open */
#define C_STATUS        0xC9C9CE
#define C_TOR_DOT       0xC9A5DF
#define C_TOR_GLOW      0x7D4698
#define C_DIRECT_DOT    0xC9C9CE
#define C_WAIT_DOT      0xF2A23A
#define C_OFF_DOT       0x6E6E75
#define PULL_OPEN       14          /* px pulled down that open the row */
#define ROW_H           104         /* the section row */
#define RING            50
#define C_ROW_TOP       0x121214
#define C_ROW_BOT       0x0C0C0E
#define C_TILE_TEXT     0xE8E2CC
#define C_TILE_BACK     0x8A8578
#define C_DIVIDER       0x26262A

typedef struct {
    ui_page_t *page;
    lv_obj_t *head, *fold, *dot_title, *title;
    lv_obj_t *st_dot, *st_line1, *st_line2;
    lv_obj_t *content, *dim;
    /* the section row: Vault, Apps, Spaces (the Phone has no Channels and
     * no Groups) */
    lv_obj_t *row, *tile[UI_SEC_COUNT], *ring[UI_SEC_COUNT], *icon[UI_SEC_COUNT], *label[UI_SEC_COUNT];
    int active;                 /* the section whose level-2 page is open, -1 none */
    lv_obj_t *l2;               /* the level-2 page (section 6) */
    lv_timer_t *ent;            /* its entrance's live part, after the slide */
    int32_t open_t;             /* 0 closed .. 1024 open (the stage spring) */
    bool open;
    bool pulled;                /* this press opened the row by pulling */
    lv_point_t press;
    int status;                 /* what the lines show (-1: nothing yet) */
} home_t;

static home_t s_h;

/* ---- the connection lines ----
 * "Connected over Tor" only while Tor really carries the connection (the
 * core is in TOR_STRICT, its transport is ready and the relay is online);
 * otherwise the line says what is true. */
enum { ST_TOR = 0, ST_DIRECT, ST_TOR_WAIT, ST_WAIT, ST_OFF };

static int status_now(void)
{
    ui_go_status_t g = ui_go_status();
    if (g != UI_GO_ST_ONLINE && g != UI_GO_ST_CONNECTING) return ST_OFF;
    /* Phone 26: an App's status_line hook first (Tor's: "Connected over
     * Tor" or "Connecting over Tor"); else the host's own line */
    uint8_t tone;
    if (ui_apps_status_line(&tone)) return tone >= 2 ? ST_TOR : ST_TOR_WAIT;
    return g == UI_GO_ST_ONLINE ? ST_DIRECT : ST_WAIT;
}

void ui_home_status_sync(void)
{
    home_t *h = &s_h;
    if (!h->head) return;
    int st = status_now();
    if (st == h->status) return;
    h->status = st;
    static const ui_str_t text[] = { S_HEAD_TOR, S_HEAD_DIRECT, S_HEAD_TOR_WAIT, S_HEAD_WAIT, S_HEAD_OFFLINE };
    static const uint32_t dot[] = { C_TOR_DOT, C_DIRECT_DOT, C_WAIT_DOT, C_WAIT_DOT, C_OFF_DOT };
    lv_label_set_text(h->st_line1, ui_str(text[st]));
    lv_obj_set_style_bg_color(h->st_dot, UI_COL(dot[st]), 0);
    /* the violet glow only for Tor: 0 0 6 rgba(125,70,152,.9) */
    lv_obj_set_style_shadow_opa(h->st_dot, st == ST_TOR ? 230 : 0, 0);
    ESP_LOGI(TAG, "header: connection line %d", st);  // log-ok: a state number
}

/* ---- the title ---- */

void ui_home_title(const char *name, int dot)
{
    home_t *h = &s_h;
    if (!h->head) return;
    lv_label_set_text(h->title, name ? name : ui_str(S_HOME_MESSAGES));
    lv_obj_set_hidden(h->dot_title, !name || dot < 0);
    if (name && dot >= 0) {
        ui_accent_t a;
        ui_accent_colours(dot, &a);
        lv_obj_set_style_bg_color(h->dot_title, UI_COL(a.base), 0);
    }
}

/* ---- open and closed: one value, the stage spring (260, 1.0) ---- */

/* the tiles that show (the Vault's only while its App is active), equal
 * cells across the full width */
static void tiles_place(void)
{
    home_t *h = &s_h;
    bool show[UI_SEC_COUNT] = { ui_apps_section(UI_SEC_VAULT), true, true };
    int n = 0;
    for (int i = 0; i < UI_SEC_COUNT; i++) n += show[i];
    int32_t w = UI_W / LV_MAX(n, 1), k = 0;
    for (int i = 0; i < UI_SEC_COUNT; i++) {
        lv_obj_set_hidden(h->tile[i], !show[i]);
        if (!show[i]) continue;
        lv_obj_set_size(h->tile[i], w, ROW_H);
        lv_obj_set_pos(h->tile[i], k * w, 0);
        lv_obj_set_width(h->label[i], w);
        /* the divider (child 0 of every tile but the first) only between two */
        if (i > 0) lv_obj_set_hidden(lv_obj_get_child(h->tile[i], 0), k == 0);
        k++;
    }
}

/* the tiles as the open page says: the active one gold, the others
 * stepped back (not grey); none active: all at rest */
static void tiles_paint(void)
{
    home_t *h = &s_h;
    static const lv_image_dsc_t *const icon[UI_SEC_COUNT][2] = {
        { &ui_img_sr_vault, &ui_img_sr_vault_dark },
        { &ui_img_sr_apps, &ui_img_sr_apps_dark },
        { &ui_img_sr_spaces, &ui_img_sr_spaces_dark },
    };
    for (int i = 0; i < UI_SEC_COUNT; i++) {
        bool act = h->active == i, back = h->active >= 0 && !act;
        const lv_image_dsc_t *ring = act ? &ui_img_dk_ring_sel : back ? &ui_img_ring50_back : &ui_img_dk_ring;
        lv_image_set_src(h->ring[i], ring);
        lv_obj_align(h->ring[i], LV_ALIGN_TOP_MID, 0, (ROW_H - RING - 7 - 16) / 2 + RING / 2 - (int32_t)ring->header.h / 2);
        lv_image_set_src(h->icon[i], icon[i][act]);
        lv_obj_set_style_image_opa(h->icon[i], back ? 153 : LV_OPA_COVER, 0);
        lv_obj_set_style_text_color(h->label[i], UI_COL(act ? UI_C_GOLD_LIGHT : back ? C_TILE_BACK : C_TILE_TEXT), 0);
    }
}

void ui_home_section_mark(int sec)
{
    home_t *h = &s_h;
    if (!h->row || sec == h->active) return;
    h->active = sec;
    tiles_paint();
}

int ui_home_section_active(void)
{
    return s_h.active;
}

static void open_apply(int32_t v)
{
    home_t *h = &s_h;
    h->open_t = v;
    int32_t f = LV_CLAMP(0, v, 1024);
    /* the row slides out from under the bar (with the spring's overshoot) */
    lv_obj_set_y(h->row, UI_HEAD_H - ROW_H + ROW_H * v / 1024);
    lv_obj_set_hidden(h->row, v <= 0);
    lv_image_set_rotation(h->fold, (int32_t)(1800 * f / 1024));
    lv_obj_set_style_bg_color(h->head, lv_color_mix(UI_COL(C_HEAD_OPEN), UI_COL(UI_C_BACKGROUND),
                                                    (uint8_t)(255 * f / 1024)), 0);
    lv_obj_set_hidden(h->dim, f <= 0);
    lv_obj_set_style_bg_opa(h->dim, (lv_opa_t)(128 * f / 1024), 0);
}

static void open_exec(void *var, int32_t v)
{
    (void)var;
    open_apply(v);
}

/* a motion's frame rate, logged when it ends (every frame while it runs) */
static struct {
    bool on;
    const char *what;
    uint32_t f0;
    int64_t t0;
} s_fps;

void ui_home_fps(const char *what, bool on)
{
    if (on == s_fps.on) return;
    s_fps.on = on;
    ui_nav_every_frame(on);
    if (on) {
        s_fps.what = what;
        s_fps.f0 = ui_fps_frames();
        s_fps.t0 = esp_timer_get_time();
    } else {
        int64_t ms = (esp_timer_get_time() - s_fps.t0) / 1000;
        uint32_t f = ui_fps_frames() - s_fps.f0;
        ESP_LOGI(TAG, "%s: %lu frames in %lld ms (%lld fps)", s_fps.what, (unsigned long)f, (long long)ms,
                 ms > 0 ? (long long)f * 1000 / ms : 0);  // log-ok: frame counts
    }
}

static void open_done(lv_anim_t *a)
{
    (void)a;
    ui_home_fps(NULL, false);
}

/* the row's motion composed from two pictures of the page (ui_nav_slide):
 * the content dims (or brightens) under the row, which slides out from
 * under the bar (or back), with the stage spring; the bar as it ends */
static void l2_close_now(void);

static void row_change(ui_page_t *p)
{
    (void)p;
    if (!s_h.open) l2_close_now();
    open_apply(s_h.open ? 1024 : 0);
}

#define CONTENT_Y0  UI_HEAD_H
#define CONTENT_Y1  (UI_H - UI_DOCK_H)

/* Phone 22a: the fold chevron over each composed frame, turned as
 * open_apply() turns it when the row moves live (k: the bar band's
 * progress, the stage spring) */
static void fold_live(lv_layer_t *layer, int32_t k)
{
    home_t *h = &s_h;
    if (!h->fold) return;
    int32_t f = LV_CLAMP(0, k, 1024);
    if (!h->open) f = 1024 - f;
    lv_draw_image_dsc_t d;
    lv_draw_image_dsc_init(&d);
    d.base.layer = layer;
    lv_obj_init_draw_image_dsc(h->fold, LV_PART_MAIN, &d);
    d.opa = lv_obj_get_style_image_opa(h->fold, LV_PART_MAIN);  /* not the page's 0 while it slides */
    d.src = &ui_img_fold_22;
    lv_image_get_pivot(h->fold, &d.pivot);
    d.rotation = 1800 * f / 1024;
    d.antialias = lv_image_get_antialias(h->fold);
    lv_obj_get_coords(h->fold, &d.image_area);
    lv_draw_image(layer, &d, &d.image_area);
}

static bool row_slide(bool open)
{
    home_t *h = &s_h;
    const int16_t y0 = CONTENT_Y0, y1 = CONTENT_Y1, r1 = CONTENT_Y0 + ROW_H;
    ui_band_t b[3];
    memset(b, 0, sizeof(b));
    /* the content: the old picture dims, or the new one brightens */
    b[0] = (ui_band_t){ .y0 = y0, .y1 = y1, .clip0 = y0, .clip1 = y1, .veil0 = open ? 0 : 128,
                        .veil1 = open ? 128 : 0, .from_new = !open, .curve = UI_BAND_STAGE };
    /* the row: the new one comes down, the old one goes up (with the
     * level-2 page under it, if one was open) */
    int16_t rb = !open && h->active >= 0 ? y1 : r1;
    b[1] = (ui_band_t){ .y0 = y0, .y1 = rb, .dy0 = open ? -ROW_H : 0, .dy1 = open ? 0 : (int16_t)-(rb - y0),
                        .clip0 = y0, .clip1 = y1, .from_new = open, .curve = UI_BAND_STAGE };
    /* the bar: its colour turns over the motion, as when the row moves
     * live; the fold chevron is not in either picture: it is drawn turning
     * over every frame (Phone 22a) */
    b[2] = (ui_band_t){ .y0 = 0, .y1 = y0, .clip0 = 0, .clip1 = y0, .fade = true, .curve = UI_BAND_STAGE };
    lv_obj_set_style_image_opa(h->fold, LV_OPA_TRANSP, 0);
    ui_nav_slide_live(fold_live);
    bool ok = ui_nav_slide(h->page, row_change, b, 3, NULL, NULL, NULL, 0, ui_spring_ms(UI_SPRING_STAGE));
    lv_obj_remove_local_style_prop(h->fold, LV_STYLE_IMAGE_OPA, 0);
    return ok;
}

void ui_home_row_open(bool open, bool anim)
{
    home_t *h = &s_h;
    if (!h->head) return;
    h->open = open;
    lv_anim_delete(h, open_exec);
    int32_t to = open ? 1024 : 0;
    if (!anim || h->open_t == to) {
        open_apply(to);
        return;
    }
    /* composed at the panel's rate; live (LVGL draws every frame) only if
     * the composer cannot run now */
    if (row_slide(open)) return;
    if (!open) l2_close_now();
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, h);
    lv_anim_set_values(&a, h->open_t, to);
    lv_anim_set_exec_cb(&a, open_exec);
    lv_anim_set_completed_cb(&a, open_done);
    ui_spring_anim(&a, UI_SPRING_STAGE);
    ui_home_fps("section row", true);
    lv_anim_start(&a);
}

bool ui_home_row_is_open(void)
{
    return s_h.open;
}

bool ui_home_at_rest(void)
{
    return !s_h.open && s_h.active < 0 && ui_spaces_current() < 0;
}

static void l2_close_now(void)
{
    home_t *h = &s_h;
    if (!h->l2) return;
    lv_obj_set_hidden(h->l2, true);
    lv_obj_clean(h->l2);
    ui_home_section_mark(-1);
}

/* a section to open once the chat list shows again */
static int s_pending = -1;

void ui_home_open_section(int sec)
{
    home_t *h = &s_h;
    if (!h->head) return;
    if (ui_nav_top() != h->page) {
        s_pending = sec;
        ui_nav_pop_to(&ui_pg_chats);
        return;
    }
    if (!h->open) ui_home_row_open(true, false);
    if (h->active != sec) ui_home_section(sec);
}

void ui_home_shown(void)
{
    home_t *h = &s_h;
    if (s_pending < 0 || !h->head) return;
    int sec = s_pending;
    s_pending = -1;
    l2_close_now();
    ui_home_row_open(true, false);
    lv_obj_set_hidden(h->l2, false);
    ui_apps_page_opens();
    lv_obj_t *els[UI_SLIDE_EL_MAX];
    uint8_t k[UI_SLIDE_EL_MAX];
    uint16_t d[UI_SLIDE_EL_MAX];
    ui_l2_build(sec, h->l2, els, k, d, UI_SLIDE_EL_MAX);
    ui_home_section_mark(sec);
    ui_l2_entrance(h->l2);
}

/* the main view: Messages (Everything) or a Space; it slides like a panel
 * in the order Messages, the Spaces */
static int s_view_next;

static void view_change(ui_page_t *p)
{
    (void)p;
    home_t *h = &s_h;
    l2_close_now();
    open_apply(0);
    h->open = false;
    ui_spaces_set_current(s_view_next);
    int cur = ui_spaces_current();
    ui_home_title(cur < 0 ? NULL : ui_space_name(cur), cur < 0 ? -1 : ui_space_accent(cur));
    ui_chats_view_changed();
}

void ui_home_show_space(int i)
{
    home_t *h = &s_h;
    if (!h->head) return;
    int was = ui_spaces_current();
    s_view_next = i;
    ESP_LOGI(TAG, "main view: %d", i);  // log-ok: an index
    int16_t d = i > was ? -UI_W : UI_W;
    ui_band_t b[3];
    memset(b, 0, sizeof(b));
    b[0] = (ui_band_t){ .y0 = CONTENT_Y0, .y1 = CONTENT_Y1, .dx0 = 0, .dx1 = d, .clip0 = CONTENT_Y0,
                        .clip1 = CONTENT_Y1, .curve = UI_BAND_PAGE };
    b[1] = (ui_band_t){ .y0 = CONTENT_Y0, .y1 = CONTENT_Y1, .dx0 = (int16_t)-d, .dx1 = 0, .clip0 = CONTENT_Y0,
                        .clip1 = CONTENT_Y1, .from_new = true, .curve = UI_BAND_PAGE };
    b[2] = (ui_band_t){ .y0 = 0, .y1 = CONTENT_Y0, .clip0 = 0, .clip1 = CONTENT_Y0, .from_new = true,
                        .curve = UI_BAND_PAGE };
    if (i == was) {
        /* the same view: the row and the page close as the row does */
        ui_home_row_open(false, true);
        return;
    }
    ui_nav_slide(h->page, view_change, b, 3, NULL, NULL, NULL, 0, ui_ms(560));
}

void ui_home_apps_changed(void)
{
    home_t *h = &s_h;
    if (!h->row) return;
    /* the Vault's page goes with its App */
    if (h->active == UI_SEC_VAULT && !ui_apps_section(UI_SEC_VAULT)) l2_close_now();
    tiles_place();
    if (h->active >= 0 && h->l2 && !lv_obj_is_hidden(h->l2)) {
        lv_obj_t *els[UI_SLIDE_EL_MAX];
        uint8_t k[UI_SLIDE_EL_MAX];
        uint16_t d[UI_SLIDE_EL_MAX];
        ui_l2_build(h->active, h->l2, els, k, d, UI_SLIDE_EL_MAX);
    }
}

void ui_home_reset(void)
{
    if (ui_spaces_current() >= 0) {
        ui_spaces_set_current(-1);
        ui_home_title(NULL, -1);
        ui_chats_view_changed();
    }
    l2_close_now();
    ui_home_row_open(false, false);
}

/* ---- the level-2 page (section 6) ---- */

#define L2_Y0       (UI_HEAD_H + ROW_H)
#define L2_Y1       (UI_H - UI_DOCK_H)
#define L2_OPEN_MS  560
#define L2_CLOSE_MS 420

static int s_next;                  /* the section change() puts in place, -1 none */
static lv_obj_t *s_els[UI_SLIDE_EL_MAX];
static uint8_t s_kinds[UI_SLIDE_EL_MAX];
static uint16_t s_delays[UI_SLIDE_EL_MAX];
static int s_n_els;

static void l2_change(ui_page_t *p)
{
    (void)p;
    home_t *h = &s_h;
    if (s_next < 0) {
        l2_close_now();
        return;
    }
    lv_obj_set_hidden(h->l2, false);
    s_n_els = ui_l2_build(s_next, h->l2, s_els, s_kinds, s_delays, UI_SLIDE_EL_MAX);
    ui_home_section_mark(s_next);
    lv_obj_update_layout(h->l2);
}

static void ent_cb(lv_timer_t *t)
{
    lv_timer_pause(t);
    if (s_h.l2 && !lv_obj_is_hidden(s_h.l2)) ui_l2_entrance(s_h.l2);
}

/* a section's tile: its level-2 page opens (sliding down from under the
 * row), closes (its tile again: sliding up) or replaces the open one
 * (sliding sideways in the order Vault, Apps, Spaces) */
void ui_home_section(int sec)
{
    home_t *h = &s_h;
    if (!h->row || sec < 0 || sec >= UI_SEC_COUNT) return;
    if (sec == UI_SEC_VAULT && !ui_apps_section(UI_SEC_VAULT)) return;    /* hidden with its App */
    int was = h->active;
    s_next = sec == was ? -1 : sec;
    s_n_els = 0;
    if (s_next >= 0) ui_apps_page_opens();
    ESP_LOGI(TAG, "section %d: %s", sec, s_next < 0 ? "close" : was < 0 ? "open" : "switch");  // log-ok: numbers
    ui_band_t b[4];
    memset(b, 0, sizeof(b));
    const int16_t y0 = L2_Y0, y1 = L2_Y1;
    int n = 0;
    uint32_t ms;
    bool entrance = false;
    if (s_next < 0) {
        /* closes: the page goes up, what was under it stays */
        b[n++] = (ui_band_t){ .y0 = y0, .y1 = y1, .clip0 = y0, .clip1 = y1, .from_new = true, .curve = UI_BAND_PAGE };
        b[n++] = (ui_band_t){ .y0 = y0, .y1 = y1, .dy0 = 0, .dy1 = -(y1 - y0), .clip0 = y0, .clip1 = y1,
                              .curve = UI_BAND_PAGE };
        ms = L2_CLOSE_MS;
    } else if (was < 0) {
        /* opens: the page comes down from under the row */
        b[n++] = (ui_band_t){ .y0 = y0, .y1 = y1, .clip0 = y0, .clip1 = y1, .curve = UI_BAND_PAGE };
        b[n++] = (ui_band_t){ .y0 = y0, .y1 = y1, .dy0 = -(y1 - y0), .dy1 = 0, .clip0 = y0, .clip1 = y1,
                              .from_new = true, .curve = UI_BAND_PAGE };
        ms = L2_OPEN_MS;
        entrance = true;
    } else {
        /* another section: the old page leaves to one side, the new one
         * comes in from the other */
        int16_t d = s_next > was ? -UI_W : UI_W;
        b[n++] = (ui_band_t){ .y0 = y0, .y1 = y1, .dx0 = 0, .dx1 = d, .clip0 = y0, .clip1 = y1, .curve = UI_BAND_PAGE };
        b[n++] = (ui_band_t){ .y0 = y0, .y1 = y1, .dx0 = (int16_t)-d, .dx1 = 0, .clip0 = y0, .clip1 = y1,
                              .from_new = true, .curve = UI_BAND_PAGE };
        ms = L2_OPEN_MS;
    }
    /* the bar and the row as they will be */
    b[n++] = (ui_band_t){ .y0 = 0, .y1 = y0, .clip0 = 0, .clip1 = y0, .from_new = true, .curve = UI_BAND_PAGE };
    /* the parts that come in on the entrance are known after change()
     * (ui_nav_slide reads them then; the unused ones stay NULL) */
    memset(s_els, 0, sizeof(s_els));
    if (!ui_nav_slide(h->page, l2_change, b, n, s_els, s_delays, s_kinds, entrance ? UI_SLIDE_EL_MAX : 0, ui_ms(ms)))
        entrance = entrance && s_next >= 0;     /* not composed: shown at once */
    if (entrance) {
        lv_timer_set_period(h->ent, ui_ms(ms) + 80);
        lv_timer_reset(h->ent);
        lv_timer_resume(h->ent);
    }
}

void ui_home_section_turn(int dir)
{
    home_t *h = &s_h;
    if (h->active < 0 || !h->l2 || lv_obj_is_hidden(h->l2)) return;
    s_next = h->active;
    s_n_els = 0;
    if (dir == 0 || ui_nav_top() != h->page) {
        l2_change(h->page);
        return;
    }
    const int16_t y0 = L2_Y0, y1 = L2_Y1, d = dir > 0 ? -UI_W : UI_W;
    ui_band_t b[3];
    memset(b, 0, sizeof(b));
    b[0] = (ui_band_t){ .y0 = y0, .y1 = y1, .dx0 = 0, .dx1 = d, .clip0 = y0, .clip1 = y1, .curve = UI_BAND_PAGE };
    b[1] = (ui_band_t){ .y0 = y0, .y1 = y1, .dx0 = (int16_t)-d, .dx1 = 0, .clip0 = y0, .clip1 = y1, .from_new = true,
                        .curve = UI_BAND_PAGE };
    b[2] = (ui_band_t){ .y0 = 0, .y1 = y0, .clip0 = 0, .clip1 = y0, .from_new = true, .curve = UI_BAND_PAGE };
    ui_nav_slide(h->page, l2_change, b, 3, NULL, NULL, NULL, 0, ui_ms(L2_OPEN_MS));
}

/* the bar: a tap opens or closes the row, a pull down opens it */
static void head_event(lv_event_t *e)
{
    home_t *h = &s_h;
    lv_event_code_t code = lv_event_get_code(e);
    lv_indev_t *in = lv_indev_active();
    lv_point_t pt = { 0 };
    if (in) lv_indev_get_point(in, &pt);
    if (code == LV_EVENT_PRESSED) {
        h->press = pt;
        h->pulled = false;
    } else if (code == LV_EVENT_PRESSING) {
        if (!h->pulled && !h->open && pt.y - h->press.y > PULL_OPEN) {
            h->pulled = true;
            ui_home_row_open(true, true);
        }
    } else if (code == LV_EVENT_CLICKED) {
        if (h->pulled || ui_nav_busy()) return;
        ui_home_row_open(!h->open, true);
    }
}

static void dim_clicked(lv_event_t *e)
{
    (void)e;
    ui_home_row_open(false, true);
}

static void tile_clicked(lv_event_t *e)
{
    int sec = (int)(intptr_t)lv_event_get_user_data(e);
    if (ui_nav_busy()) return;
    ui_home_section(sec);
}

/* Template release 1, section 5, with the Phone's decisions: three equal
 * cells across the full width (Vault, Apps, Spaces), each a Leuchtring of
 * 50 u with a 24 u icon and a label (Inter 600 13/16 #E8E2CC) 7 u below
 * it; dividers 1 u #26262A, 14 u short of both ends; 104 u high on
 * linear-gradient(180deg, #121214, #0C0C0E) with a #1E1E21 line below. */
static void row_build(lv_obj_t *root)
{
    home_t *h = &s_h;
    static const ui_str_t name[UI_SEC_COUNT] = { S_SEC_VAULT, S_SEC_APPS, S_SEC_SPACES };
    lv_obj_t *row = ui_box(root);
    h->row = row;
    lv_obj_set_size(row, UI_W, ROW_H);
    lv_obj_set_style_bg_color(row, UI_COL(C_ROW_TOP), 0);
    lv_obj_set_style_bg_grad_color(row, UI_COL(C_ROW_BOT), 0);
    lv_obj_set_style_bg_grad_dir(row, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
    lv_obj_set_style_border_side(row, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_width(row, 1, 0);
    lv_obj_set_style_border_color(row, UI_COL(UI_C_LINE), 0);
    lv_obj_set_clickable(row, true);        /* touches stay on the row */
    int32_t w = UI_W / UI_SEC_COUNT;
    for (int i = 0; i < UI_SEC_COUNT; i++) {
        lv_obj_t *t = ui_box(row);
        h->tile[i] = t;
        lv_obj_set_size(t, w, ROW_H);
        lv_obj_set_pos(t, i * w, 0);
        lv_obj_set_clickable(t, true);
        ui_overflow(t, 20);
        ui_style_pressable(t, 0x16161A);
        lv_obj_add_event_cb(t, tile_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        if (i > 0) {
            lv_obj_t *d = ui_box(t);
            lv_obj_set_size(d, 1, ROW_H - 28);
            lv_obj_set_pos(d, 0, 14);
            lv_obj_set_style_bg_color(d, UI_COL(C_DIVIDER), 0);
            lv_obj_set_style_bg_opa(d, LV_OPA_COVER, 0);
        }
        int32_t ring_y = (ROW_H - RING - 7 - 16) / 2;
        h->ring[i] = lv_image_create(t);
        h->icon[i] = lv_image_create(t);
        lv_obj_set_align(h->icon[i], LV_ALIGN_TOP_MID);
        lv_obj_set_y(h->icon[i], ring_y + RING / 2 - (24 + 12) / 2);
        h->label[i] = ui_label(t, &ui_font_inter_600_13, C_TILE_TEXT, 16, ui_str(name[i]));
        lv_obj_set_width(h->label[i], w);
        lv_obj_set_style_text_align(h->label[i], LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_pos(h->label[i], 0, ring_y + RING + 7);
    }
    h->active = -1;
    tiles_paint();
    tiles_place();
}

/* ---- building ---- */

lv_obj_t *ui_home_build(ui_page_t *p, lv_obj_t *root)
{
    home_t *h = &s_h;
    memset(h, 0, sizeof(*h));
    h->page = p;
    h->status = -1;

    /* the content first: the bar and the dimming lie over it */
    h->content = ui_box(root);
    lv_obj_set_pos(h->content, 0, UI_HEAD_H);
    lv_obj_set_size(h->content, UI_W, UI_H - UI_DOCK_H - UI_HEAD_H);

    h->dim = ui_box(root);
    lv_obj_set_pos(h->dim, 0, UI_HEAD_H);
    lv_obj_set_size(h->dim, UI_W, UI_H - UI_DOCK_H - UI_HEAD_H);
    lv_obj_set_style_bg_color(h->dim, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(h->dim, LV_OPA_TRANSP, 0);
    lv_obj_set_clickable(h->dim, true);
    lv_obj_set_hidden(h->dim, true);
    lv_obj_add_event_cb(h->dim, dim_clicked, LV_EVENT_CLICKED, NULL);
    /* the level-2 page, over the content, under the row */
    h->l2 = ui_box(root);
    lv_obj_set_pos(h->l2, 0, L2_Y0);
    lv_obj_set_size(h->l2, UI_W, L2_Y1 - L2_Y0);
    lv_obj_set_hidden(h->l2, true);
    lv_obj_set_clickable(h->l2, true);
    h->ent = lv_timer_create(ent_cb, 600, NULL);
    lv_timer_pause(h->ent);
    /* the section row under the bar: it slides out from under it */
    row_build(root);

    /* the bar: 72 u, #0A0A0B, padding 0 24, a soft line along its bottom */
    lv_obj_t *b = ui_box(root);
    h->head = b;
    lv_obj_set_size(b, UI_W, UI_HEAD_H);
    lv_obj_set_style_bg_color(b, UI_COL(UI_C_BACKGROUND), 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_clickable(b, true);
    lv_obj_set_gesture_bubble(b, false);
    lv_obj_add_event_cb(b, head_event, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(b, head_event, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(b, head_event, LV_EVENT_CLICKED, NULL);
    ui_a11y_name(b, ui_str(S_HEAD_A11Y));
    ui_soft_line(b, HEAD_PAD, UI_HEAD_H - 1, UI_W - 2 * HEAD_PAD);

    /* left: the fold chevron 22 u, 8 u, the title (SG 600 24/30) */
    lv_obj_t *l = ui_box(b);
    lv_obj_set_size(l, LV_SIZE_CONTENT, UI_HEAD_H);
    lv_obj_set_pos(l, HEAD_PAD - 6, 0);         /* the icon's 6 px glow box */
    lv_obj_set_flex_flow(l, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(l, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(l, 8 - 6, 0);
    lv_obj_set_clickable(l, false);
    h->fold = lv_image_create(l);
    lv_image_set_src(h->fold, &ui_img_fold_22);
    lv_image_set_pivot(h->fold, ui_img_fold_22.header.w / 2, ui_img_fold_22.header.h / 2);
    h->dot_title = ui_box(l);
    lv_obj_set_size(h->dot_title, 8, 8);
    lv_obj_set_style_radius(h->dot_title, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(h->dot_title, LV_OPA_COVER, 0);
    lv_obj_set_style_margin_right(h->dot_title, 6, 0);
    lv_obj_set_hidden(h->dot_title, true);
    h->title = ui_label(l, UI_F_SCREEN, UI_C_TEXT, 30, ui_str(S_HOME_MESSAGES));
    lv_obj_set_style_max_width(h->title, 230, 0);
    ui_label_one_line(h->title);

    /* right: two lines, right-aligned */
    lv_obj_t *r = ui_box(b);
    lv_obj_set_size(r, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_align(r, LV_ALIGN_RIGHT_MID, -HEAD_PAD, 0);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
    lv_obj_set_clickable(r, false);
    ui_overflow(r, 8);
    lv_obj_t *row = ui_box(r);
    lv_obj_set_size(row, LV_SIZE_CONTENT, 16);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, 6, 0);
    ui_overflow(row, 8);
    h->st_dot = ui_box(row);
    lv_obj_set_size(h->st_dot, 7, 7);
    lv_obj_set_style_radius(h->st_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(h->st_dot, LV_OPA_COVER, 0);
    lv_obj_set_style_shadow_width(h->st_dot, 6, 0);
    lv_obj_set_style_shadow_color(h->st_dot, UI_COL(C_TOR_GLOW), 0);
    lv_obj_set_style_shadow_opa(h->st_dot, 0, 0);
    h->st_line1 = ui_label(row, UI_F_CAPTION, C_STATUS, 16, "");
    h->st_line2 = ui_label(r, &ui_font_inter_400_11, UI_C_TEXT_SECONDARY, 14, ui_str(S_HEAD_E2EE));
    ui_home_status_sync();

    open_apply(0);
    return h->content;
}

void ui_home_gone(void)
{
    lv_anim_delete(&s_h, open_exec);
    if (s_h.ent) lv_timer_delete(s_h.ent);
    ui_home_fps(NULL, false);
    memset(&s_h, 0, sizeof(s_h));
}
