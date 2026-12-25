/**
 * SimpleGo - ui_msg_menu.c
 * Phone 23: the long press on a message (see ui_msg_menu.h).
 *
 * Phone 24b: the menu is the one menu component (ui_menu.c), rising out of
 * the dock. The message stays where it is, undimmed and shaped as its bubble
 * (with its info bar when it is the block's last), the chat dims around it
 * and the reaction bar stands above it. An action runs once the menu has
 * gone.
 *
 * Select puts a layer over the header (how many are chosen), one over the
 * field (Copy, Delete) and a tappable mark over every message it can take.
 *
 * A message's text is held only with its bubble, in PSRAM, and zeroed when
 * the bubble goes. Nothing of it is logged.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include <math.h>
#include "misc/lv_area_private.h"        /* lv_area_intersect */
#include "ui_msg_menu.h"
#include "ui_screens.h"
#include "ui_menu.h"
#include "ui_spring.h"
#include "ui_home.h"
#include "ui_bubbles.h"
#include "ui_main.h"
#include "widgets/ui_clip.h"
#include "widgets/ui_emoji.h"
#include "widgets/ui_statusbar.h"

#include <stdio.h>
#include <string.h>
#include <time.h>
#include "esp_heap_caps.h"
#include "esp_log.h"

static const char *TAG = "UI_MENU";

#define C_GROUND        0x121214
#define C_EDGE          0x1E1E21
#define C_PRESSED       0x1A1A1D
#define C_LABEL         0xE8E2CC
#define C_DELETE        0xF2645A
#define C_RIM           0xD4AF37
#define DIM_OPA         128         /* as the section row dims the list */
#define HEAD_H          76          /* the conversation's header */
#define BAR_H           64
#define PANEL_R         20          /* Phone 24a: the actions come up from the bottom, as the chat menu's panel */
#define PAD_X           20
#define C_HANDLE        0x3A3A3E
#define ROW_H           52
#define GAP             8
#define SIDE            16
#define SEL_MAX         64
#define RBAR_CELL       44          /* Phone 23b: the reaction bar's cells */
#define RBAR_PAD        6
#define RBAR_H          (RBAR_CELL + 2 * RBAR_PAD)
#define RBAR_IMG_SCALE  358         /* the 20 u emoji at 28 u */
#define LIFT_R          14          /* Phone 24b: a bubble's corner radius (template section 12) */

/* a message with a menu, held by its bubble */
typedef struct {
    int slot;
    bool out, fresh;            /* fresh: just sent, no id yet */
    uint8_t flags, status;
    int64_t ts;
    char id[HISTORY_MSG_ID_MAX];
    char *text;                 /* PSRAM, zeroed on free */
    size_t len;
    /* Phone 23b: what the core allows for it (sg_msg_can_*, the time
     * aside: that is checked when the menu opens) */
    bool quotable, can_edit, can_del_all;
    char own[HISTORY_REACT_MAX];        /* the device's reactions (emoji) */
    bool file;                  /* Phone 24b: a file's message (reactions only; the file menu has the rest) */
    bool cut;                   /* Phone 24d: the bubble shows only the start of the text */
} msg_t;

/* in the order of the menu (the Phone 23 briefing); A_REACT + i: the
 * reaction bar's i-th */
typedef enum { A_REPLY, A_COPY, A_EDIT, A_FORWARD, A_INFO, A_SELECT, A_DELETE, A_REACT } action_t;

static struct {
    ui_page_t *page;
    lv_obj_t *ov, *box, *rbar;
    lv_obj_t *menu;             /* Phone 24b: the menu (ui_menu.c, a sheet) */
    bool armed;                 /* the menu waits for its entry; cleared by Cancel, a tap on the dim, a drop */
    int32_t top;                /* the panel's top edge (0: no panel, only the reaction bar) */
    lv_draw_buf_t *pic;         /* Phone 24a's lifted picture: no longer taken (24b), always NULL */
    lv_draw_buf_t *corner[4];   /* live lift: the dim where a corner of the message is round */
    int action;                 /* runs once the menu is gone, -1 none */
    lv_timer_t *after;
    msg_t m;                    /* the message, its own copy */
    int32_t rr[4];              /* the lifted message's corner radii: top left, top right, bottom right, bottom left */
} s = { .action = -1 };

static struct {
    ui_page_t *page;            /* not NULL: selecting */
    lv_obj_t *head, *count, *bar, *copy, *del;
    int slot;
    int n;
    char (*id)[HISTORY_MSG_ID_MAX];     /* SEL_MAX of them, in PSRAM from the first selection on */
} s_sel;

static void sel_start(ui_page_t *p, int slot, const char *first);

/* ---- texts, wiped ---- */

static char *text_dup(const char *text, size_t len)
{
    char *t = heap_caps_malloc(len + 1, MALLOC_CAP_SPIRAM);
    if (!t) return NULL;
    memcpy(t, text, len);
    t[len] = '\0';
    return t;
}

static void text_free(msg_t *m)
{
    if (!m->text) return;
    memset(m->text, 0, m->len);
    heap_caps_free(m->text);
    m->text = NULL;
    m->len = 0;
}

/* ---- the menu's layer ---- */

static void pic_free(void)
{
    for (int i = 0; i < 4; i++) {
        if (s.corner[i]) lv_draw_buf_destroy(s.corner[i]);
        s.corner[i] = NULL;
    }
    if (!s.pic) return;
    memset(s.pic->data, 0, s.pic->data_size);
    lv_draw_buf_destroy(s.pic);
    s.pic = NULL;
}

static void ov_deleted(lv_event_t *e)
{
    if (lv_event_get_target_obj(e) != s.ov) return;
    s.ov = s.box = s.rbar = NULL;
    s.top = 0;
    s.page = NULL;
    pic_free();
    text_free(&s.m);
}

/* a live lift that had to move: the chat moves with it, once the old
 * picture is taken */
static int32_t s_scroll;
static lv_obj_t *s_list;

/* Phone 24b: the chat moves so that the message stands above the menu, also
 * where its end would not let it (room below the last message, for as long
 * as the menu shows); it moves back when the menu has gone */
static int32_t s_moved;         /* how far it moved */
static int32_t s_pad;           /* the room added below the last message */
static int32_t s_pad0;          /* the list's own room below */
static lv_obj_t *s_pad_list;

static void scroll_now(void)
{
    if (!s_scroll || !s_list) return;
    lv_obj_scroll_by(s_list, 0, s_scroll, LV_ANIM_OFF);
    s_moved += s_scroll;
    s_pad_list = s_list;
    s_scroll = 0;
}

/* the menu's sheet: the chat moves with it, in its motion (ui_nav_sheet_scroll) */
static void scroll_with_sheet(int32_t dy)
{
    if (!dy || !s_pad_list || !lv_obj_is_valid(s_pad_list)) return;
    lv_area_t la;
    lv_obj_get_coords(s_pad_list, &la);
    ui_nav_sheet_scroll(s_pad_list, dy, la.y1, la.y2 + 1);
}

static void pad_off(void)
{
    if (s_pad && s_pad_list && lv_obj_is_valid(s_pad_list)) lv_obj_set_style_pad_bottom(s_pad_list, s_pad0, 0);
    s_pad = 0;
}

/* the menu starts down: the chat goes back with it, in the same motion */
static void lift_unscroll(void *user)
{
    (void)user;
    if (!s_moved) return;
    s_list = s_pad_list;
    scroll_with_sheet(-s_moved);
    s_moved = 0;
}

/* the menu has gone: the room below the chat goes (the chat is back already) */
static void lift_back(void)
{
    if (!s_pad_list || !lv_obj_is_valid(s_pad_list)) {
        s_moved = 0;
        s_pad = 0;
        s_pad_list = NULL;
        return;
    }
    if (s_moved) lv_obj_scroll_by(s_pad_list, 0, -s_moved, LV_ANIM_OFF);
    s_moved = 0;
    pad_off();
    s_pad_list = NULL;
}

static void show_change(ui_page_t *p)
{
    (void)p;
    scroll_now();
    lv_obj_set_hidden(s.ov, false);
}

static void hide_change(ui_page_t *p)
{
    (void)p;
    lv_obj_set_hidden(s.ov, true);
}

static bool fade(ui_page_t *p, void (*change)(ui_page_t *p), lv_obj_t **el, int n_el, const char *what)
{
    int16_t y1 = (int16_t)ui_conv_bottom(p);
    bool in = change == show_change;
    ui_band_t b[3];
    memset(b, 0, sizeof(b));
    int nb = 0;
    static const uint8_t kind[] = { UI_RISE_ITEM, UI_RISE_ITEM };
    static const uint16_t delay[] = { 0, 40 };
    if (s.top > 0 && s.top < y1) {
        /* Phone 24a: above the panel the two pictures blend (the dim, the lifted
         * message); in the panel's rows the old picture dims, and the panel
         * itself slides up from the bottom (or down again) with the stage
         * spring, as the chat menu's */
        int16_t top = (int16_t)s.top;
        int16_t d = (int16_t)(y1 - top);
        b[nb++] = (ui_band_t){ .y0 = 0, .y1 = top, .clip0 = 0, .clip1 = top, .fade = true, .curve = UI_BAND_STAGE };
        b[nb++] = (ui_band_t){ .y0 = top, .y1 = y1, .clip0 = top, .clip1 = y1, .veil0 = in ? 0 : DIM_OPA,
                               .veil1 = in ? DIM_OPA : 0, .from_new = !in, .curve = UI_BAND_STAGE };
        b[nb++] = (ui_band_t){ .y0 = top, .y1 = y1, .dy0 = in ? d : 0, .dy1 = in ? 0 : d, .clip0 = 0, .clip1 = y1,
                               .from_new = in, .curve = UI_BAND_STAGE };
    } else {
        b[nb++] = (ui_band_t){ .y0 = 0, .y1 = y1, .clip0 = 0, .clip1 = y1, .fade = true, .curve = UI_BAND_STAGE };
    }
    ui_home_fps(what, true);
    bool ok = ui_nav_slide(p, change, b, nb, n_el ? el : NULL, n_el ? delay : NULL, n_el ? kind : NULL, n_el,
                           ui_spring_ms(UI_SPRING_STAGE));
    if (!ok) ui_home_fps(NULL, false);
    return ok;
}

/* ---- the actions ---- */

static void delete_confirmed(void *user)
{
    (void)user;
    ui_page_t *p = ui_nav_top();
    if (!s.m.id[0] || !p || p->def != &ui_pg_conv) return;
    if (smp_request_history_remove(s.m.slot, s.m.id)) {
        ESP_LOGI(TAG, "a message of [%d] deleted for me", s.m.slot);
        ui_conv_remove_msg(p, s.m.id);
    } else {
        ui_toast(ui_str(S_NOT_DELETED));
    }
}

/* Phone 23b: delete for everyone (the contact's copy shows it deleted) */
static void delete_all_confirmed(void *user)
{
    (void)user;
    ui_page_t *p = ui_nav_top();
    if (!s.m.id[0] || !p || p->def != &ui_pg_conv) return;
    if (sg_msg_delete_for_all(s.m.slot, s.m.id, ui_conv_act_seq(p))) {
        ESP_LOGI(TAG, "a message of [%d]: delete for everyone asked", s.m.slot);
    } else {
        ui_toast(ui_str(S_NOT_DELETED));
    }
}

static bool in_window(const msg_t *m)
{
    int64_t d = (int64_t)time(NULL) - m->ts;
    return m->ts > 0 && d > -300 && d < SG_MSG_EDIT_WINDOW_S;
}

static bool contact_ready(int slot)
{
    return sg_contact_state(slot) == SG_CONTACT_READY;
}

/* Phone 23b: the i-th of SimpleX's reactions put or taken back */
static void react_msg(const msg_t *m, int i, uint32_t seq)
{
    const char *e = ui_conv_react_utf8((size_t)i);
    if (!e || !m || !m->id[0]) return;
    bool has = strstr(m->own, e) != NULL;
    int n = 0;
    for (size_t k = 0; k < 8; k++) {
        const char *o = ui_conv_react_utf8(k);
        if (o && strstr(m->own, o)) n++;
    }
    if (!has && n >= SG_MSG_REACT_MAX) {
        ui_toast(ui_str(S_REACT_MAX));
        return;
    }
    if (!sg_msg_react(m->slot, m->id, e, !has, seq)) ui_toast(ui_str(S_ST_FAILED));
    else ESP_LOGI(TAG, "a %s of [%d]: reaction %d %s", m->file ? "file" : "message", m->slot, i,
                  has ? "taken back" : "put");
}

static void react(ui_page_t *p, int i)
{
    react_msg(&s.m, i, ui_conv_act_seq(p));
}

static const char *status_word(uint8_t st)
{
    switch (st) {
    case HISTORY_STATUS_SENT:      return ui_str(S_ST_SENT);
    case HISTORY_STATUS_DELIVERED: return ui_str(S_ST_DELIVERED);
    case HISTORY_STATUS_PENDING:   return ui_str(S_ST_SENDING);
    default:                       return ui_str(S_ST_FAILED);
    }
}

static void info_sheet(ui_page_t *p, const msg_t *m)
{
    char day[40] = "", clock[8] = "", when[56], t[320];
    if (m->ts > 0) {
        ui_time_day(m->ts, day, sizeof(day));
        ui_time_clock(m->ts, clock, sizeof(clock));
    }
    snprintf(when, sizeof(when), "%s, %s", day, clock);
    int n = snprintf(t, sizeof(t), ui_str(m->out ? S_MSG_SENT_AT : S_MSG_RECV_AT), when);
    if (m->out && !m->fresh) n += snprintf(t + n, sizeof(t) - (size_t)n, "\n%s", status_word(m->status));
    if (m->flags & HISTORY_FLAG_DELETED) n += snprintf(t + n, sizeof(t) - (size_t)n, "\n%s", ui_str(S_MSG_DELETED));
    else if (m->flags & HISTORY_FLAG_EDITED) n += snprintf(t + n, sizeof(t) - (size_t)n, "\n%s", ui_str(S_EDITED));
    snprintf(t + n, sizeof(t) - (size_t)n, "\n%s",
             ui_str(sg_contact_pq_status(m->slot) == SG_PQ_ACTIVE ? S_E2E_PQ : S_E2E));
    lv_obj_t *sh = ui_sheet(p->root, &ui_img_lr_info_44, ui_str(S_MSG_INFO_T), t, ui_str(S_OK), false, NULL, NULL);
    ui_sheet_hide_cancel(sh);
    ui_sheet_dim_closes(sh);
}

static void act(ui_page_t *p, int action)
{
    if (action >= A_REACT) {
        react(p, action - A_REACT);
        return;
    }
    switch (action) {
    case A_REPLY:
        if (s.m.text) ui_conv_reply(p, s.m.id, s.m.text, s.m.out);
        break;
    case A_EDIT:
        if (s.m.text && in_window(&s.m)) ui_conv_edit(p, s.m.id, s.m.text);
        else ui_toast(ui_str(S_EDIT_NOT_POSSIBLE));
        break;
    case A_FORWARD:
        if (s.m.text) ui_forward_open(s.m.slot, s.m.text);
        break;
    case A_COPY:
        if (s.m.text && ui_clip_set(s.m.text)) ui_toast(ui_str(S_LINK_COPIED));
        else ui_toast(ui_str(S_NOT_COPIED));
        break;
    case A_INFO:
        info_sheet(p, &s.m);
        break;
    case A_SELECT:
        sel_start(p, s.m.slot, s.m.id);
        break;
    case A_DELETE: {
        /* Phone 23b: an own message the contact got, in its 24 hours: for
         * me, or for everyone */
        bool all = s.m.can_del_all && in_window(&s.m) && contact_ready(s.m.slot);
        lv_obj_t *sh = ui_sheet(p->root, &ui_img_lr_trash_56, ui_str(S_MSG_DEL_T),
                                ui_str(all ? S_MSG_DEL_CHOOSE : S_MSG_DEL_TEXT),
                                ui_str(all ? S_MSG_DEL_ALL : S_MSG_DEL_ME), true,
                                all ? delete_all_confirmed : delete_confirmed, NULL);
        if (all) ui_sheet_option(sh, ui_str(S_MSG_DEL_ME), UI_SHEET_OUTLINE, delete_confirmed, NULL);
        ui_sheet_dim_closes(sh);
        break;
    }
    default:
        break;
    }
}

/* the layer goes; the message stays for a Delete that asks first */
static void ov_remove(void)
{
    msg_t keep = s.m;
    s.m.text = NULL;
    lv_obj_delete(s.ov);
    s.m = keep;
}

/* the way out has ended */
static void after_cb(lv_timer_t *t)
{
    if (ui_nav_busy()) return;
    lv_timer_delete(t);
    s.after = NULL;
    ui_home_fps(NULL, false);
    int action = s.action;
    ui_page_t *p = s.page;
    s.action = -1;
    if (s.ov) ov_remove();
    if (action >= 0 && p && ui_nav_top() == p) act(p, action);
    if (action != A_DELETE) {
        text_free(&s.m);
        memset(&s.m, 0, sizeof(s.m));
    } else {
        text_free(&s.m);        /* Delete needs the id (and its time) only */
    }
}

static void opened_cb(lv_timer_t *t)
{
    if (ui_nav_busy()) return;
    lv_timer_delete(t);
    s.after = NULL;
    ui_home_fps(NULL, false);
}

static bool menu_shows(void)
{
    return s.ov && !lv_obj_is_hidden(s.ov);
}

static void down(int action)
{
    if (s.after) {
        lv_timer_delete(s.after);
        s.after = NULL;
    }
    ui_home_fps(NULL, false);
    s.action = action;
    if (ui_nav_top() == s.page && !ui_nav_busy()) fade(s.page, hide_change, NULL, 0, "message menu closes");
    else lv_obj_set_hidden(s.ov, true);
    s.after = lv_timer_create(after_cb, 30, NULL);
}

static void dim_tapped(lv_event_t *e)
{
    lv_obj_t *t = lv_event_get_target_obj(e);
    if (t == s.box || (s.rbar && t == s.rbar) || !menu_shows()) return;
    down(-1);
}

static msg_t *msg_of(lv_obj_t *b);

/* Phone 23b: SimpleX's eight reactions as Fluent emoji, the device's own
 * ones in a gold ring; a tap puts one or takes it back */
static lv_obj_t *rbar_new(lv_obj_t *ov, const msg_t *m, lv_event_cb_t cb)
{
    lv_obj_t *rb = ui_box(ov);
    s.rbar = rb;
    lv_obj_set_size(rb, LV_SIZE_CONTENT, RBAR_H);
    lv_obj_set_style_radius(rb, RBAR_H / 2, 0);
    lv_obj_set_style_bg_color(rb, UI_COL(C_GROUND), 0);
    lv_obj_set_style_bg_opa(rb, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(rb, 1, 0);
    lv_obj_set_style_border_color(rb, UI_COL(C_EDGE), 0);
    lv_obj_set_style_pad_hor(rb, RBAR_PAD, 0);
    lv_obj_set_style_pad_column(rb, 2, 0);
    lv_obj_set_flex_flow(rb, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(rb, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_clickable(rb, true);
    for (int i = 0; i < 8; i++) {
        const char *e = ui_conv_react_utf8((size_t)i);
        bool mine = e && strstr(m->own, e);
        lv_obj_t *c = ui_box(rb);
        lv_obj_set_size(c, RBAR_CELL, RBAR_CELL);
        lv_obj_set_style_radius(c, RBAR_CELL / 2, 0);
        lv_obj_set_clickable(c, true);
        ui_style_pressable(c, C_PRESSED);
        if (mine) {
            lv_obj_set_style_border_width(c, 2, 0);
            lv_obj_set_style_border_color(c, UI_COL(C_RIM), 0);
            lv_obj_set_style_bg_color(c, UI_COL(0x2A2416), 0);
            lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
        }
        lv_obj_add_event_cb(c, cb, LV_EVENT_CLICKED, (void *)(intptr_t)(A_REACT + i));
        lv_obj_t *im = lv_image_create(c);
        lv_image_set_src(im, ui_conv_react_img((size_t)i, UI_EMOJI_PX_TEXT));
        lv_image_set_scale(im, RBAR_IMG_SCALE);
        lv_obj_center(im);
        lv_obj_set_clickable(im, false);
    }
    lv_obj_update_layout(rb);
    return rb;
}

/* Phone 24a, a live lift: the dim lies around the lifted part (four bars),
 * and in a round corner of the message as the picture's own alpha would:
 * a small picture (r u square) of the dim, clear inside the circle */
static void dim_rect(lv_obj_t *ov, int32_t x, int32_t y, int32_t w, int32_t h)
{
    if (w <= 0 || h <= 0) return;
    lv_obj_t *d = ui_box(ov);
    lv_obj_set_pos(d, x, y);
    lv_obj_set_size(d, w, h);
    lv_obj_set_style_bg_color(d, UI_COL(UI_C_DIM), 0);
    lv_obj_set_style_bg_opa(d, DIM_OPA, 0);
}

/* the corner pictures of a live lift: they fade in with the dim (the hole is square) */
static lv_obj_t *s_corner_obj[4];

static void dim_around(lv_obj_t *ov, const lv_area_t *va, int32_t bottom, const int32_t r[4], const lv_area_t *ba)
{
    memset(s_corner_obj, 0, sizeof(s_corner_obj));
    int32_t vh = lv_area_get_height(va);
    dim_rect(ov, 0, 0, UI_W, va->y1);
    dim_rect(ov, 0, va->y2 + 1, UI_W, bottom - va->y2 - 1);
    dim_rect(ov, 0, va->y1, va->x1, vh);
    dim_rect(ov, va->x2 + 1, va->y1, UI_W - va->x2 - 1, vh);
    for (int c = 0; c < 4; c++) {
        int32_t R = r[c];
        bool left = c == 0 || c == 3, top = c == 0 || c == 1;
        bool at = (left ? va->x1 == ba->x1 : va->x2 == ba->x2) && (top ? va->y1 == ba->y1 : va->y2 == ba->y2);
        if (R <= 0 || !at) continue;
        lv_draw_buf_t *b = lv_draw_buf_create((uint32_t)R, (uint32_t)R, LV_COLOR_FORMAT_ARGB8888, LV_STRIDE_AUTO);
        if (!b) continue;
        float cx = left ? (float)R : 0.0f, cy = top ? (float)R : 0.0f;
        for (int32_t y = 0; y < R; y++) {
            uint8_t *row = (uint8_t *)b->data + (size_t)y * b->header.stride;
            for (int32_t x = 0; x < R; x++) {
                float dx = cx - ((float)x + 0.5f), dy = cy - ((float)y + 0.5f);
                float cov = (float)R - sqrtf(dx * dx + dy * dy) + 0.5f;
                cov = cov < 0.0f ? 0.0f : cov > 1.0f ? 1.0f : cov;
                row[x * 4 + 0] = (uint8_t)(UI_C_DIM & 0xFF);
                row[x * 4 + 1] = (uint8_t)((UI_C_DIM >> 8) & 0xFF);
                row[x * 4 + 2] = (uint8_t)((UI_C_DIM >> 16) & 0xFF);
                row[x * 4 + 3] = (uint8_t)((float)DIM_OPA * (1.0f - cov) + 0.5f);
            }
        }
        s.corner[c] = b;
        lv_obj_t *im = lv_image_create(ov);
        s_corner_obj[c] = im;
        lv_image_set_src(im, b);
        lv_obj_set_pos(im, left ? va->x1 : va->x2 + 1 - R, top ? va->y1 : va->y2 + 1 - R);
    }
}

/* ---- the lift (Phone 24a; Phone 24b: for the menu and for the reaction bar) ---- */

typedef struct {
    lv_area_t ba, la, va;       /* the lifted block, the list, the part that is lifted */
    bool live, shows;
    ui_bub_look_t lk;
    int32_t bottom;
    lv_obj_t *list;
} lift_t;

static lift_t s_lift;

/* what the screen shows of the message is all the lift is made of: its own
 * rows, where they are (Phone 24b: no picture is taken any more) */
static void lift_take(lv_obj_t *b, ui_page_t *p, lift_t *L)
{
    L->list = ui_conv_list(p);
    L->bottom = ui_conv_bottom(p);
    lv_obj_update_layout(p->root);
    ui_bub_look(b, &L->lk);
    if (!L->lk.whole) {
        /* Phone 24b (Sascha): the lifted message is its own bubble (template
         * section 12): 14 u corners, the tail's corner square, the block's
         * colour, no frame; not the square cell it is within its block */
        L->lk.r[0] = L->lk.r[1] = LIFT_R;
        L->lk.r[2] = s.m.out ? 0 : LIFT_R;
        L->lk.r[3] = s.m.out ? LIFT_R : 0;
    }
    lv_obj_t *lift = L->lk.lift ? L->lk.lift : b;
    lv_obj_get_coords(lift, &L->ba);
    /* Phone 24b (Sascha): the block's last message is lifted with its info
     * bar (name, time), as the bubble shows it */
    if (!L->lk.whole && L->lk.last && L->lk.blk) {
        lv_area_t ka;
        lv_obj_get_coords(L->lk.blk, &ka);
        L->ba.y2 = LV_MAX(L->ba.y2, ka.y2);
    }
    lv_obj_get_coords(L->list, &L->la);
    memcpy(s.rr, L->lk.r, sizeof(s.rr));
    lv_area_t seen = { L->la.x1, L->la.y1, L->la.x2, LV_MIN(L->la.y2, L->bottom - 1) }, vis;
    L->shows = lv_area_intersect(&vis, &L->ba, &seen);
    /* Phone 24b (Sascha): the lifted message lies exactly on the original:
     * no picture moved beside it. It lifts live: the page's own rows stay
     * undimmed (the chat scrolls to make room where it can), the dim lies
     * around them with the bubble's round corners */
    L->live = true;
    ESP_LOGI(TAG, "lift: on the message, %ld x %ld u", (long)lv_area_get_width(L->shows ? &vis : &L->ba),
             (long)lv_area_get_height(L->shows ? &vis : &L->ba));
    L->va = L->shows ? vis : L->ba;                  /* the part that is lifted */
}

/* the room for the message: top to bottom the reaction bar, the message, then
 * the actions (low: the room's lower edge). Where the message does not lie in
 * that room, the chat scrolls (as far as it can) so that it does; one taller
 * than the room has its top under the bar and the actions over its lower part.
 * Builds, in ov: the dim around the message (its corners round), the reaction
 * bar. *clip_out: none any more; *hole: the message's rows (screen). */
static void lift_build(lv_obj_t *ov, lift_t *L, const msg_t *m, int32_t low, int32_t dim_bottom, bool bar,
                       lv_event_cb_t react_cb, lv_obj_t **clip_out, lv_area_t *hole)
{
    lv_obj_t *list = L->list;
    s.rbar = NULL;
    int32_t hi0 = HEAD_H + GAP;
    lv_area_t va = L->va, ba = L->ba;
    bool live = L->live;
    int32_t bh = lv_area_get_height(&va), rbh = bar ? RBAR_H + GAP : 0;
    int32_t want = rbh + bh <= low - hi0 ? LV_CLAMP(hi0 + rbh, va.y1, low - bh) : hi0 + rbh;
    int32_t shift = want - va.y1;
    if (live) {
        /* the chat can move down as far as it is scrolled, up as far as it has more */
        int32_t room = shift > 0 ? lv_obj_get_scroll_top(list) : -lv_obj_get_scroll_bottom(list);
        if (shift < room && s.menu) {
            /* Phone 24b: up past its end: room below the last message while the menu shows */
            pad_off();
            s_pad0 = lv_obj_get_style_pad_bottom(list, LV_PART_MAIN);
            s_pad = room - shift;
            lv_obj_set_style_pad_bottom(list, s_pad0 + s_pad, 0);
            lv_obj_update_layout(list);
            room = -lv_obj_get_scroll_bottom(list);
        }
        shift = shift > 0 ? LV_MIN(shift, room) : LV_MAX(shift, room);
    }
    s_scroll = live ? shift : 0;
    s_list = list;
    lv_area_t vs = { va.x1, va.y1 + shift, va.x2, va.y2 + shift };   /* where the lifted part lies */
    if (hole) {
        *hole = vs;
        if (!live) hole->x2 = hole->x1 - 1;                          /* none */
    }
    if (live) {
        lv_obj_set_style_bg_opa(ov, LV_OPA_TRANSP, 0);
        dim_around(ov, &vs, dim_bottom, L->lk.r, &ba);
    } else {
        lv_obj_set_style_bg_color(ov, UI_COL(UI_C_DIM), 0);
        lv_obj_set_style_bg_opa(ov, DIM_OPA, 0);
    }

    if (clip_out) *clip_out = NULL;

    if (bar) {
        lv_obj_t *rb = rbar_new(ov, m, react_cb);
        int32_t w = lv_obj_get_width(rb);
        int32_t rx = m->out ? ba.x2 + 1 - w : ba.x1;
        int32_t ry = va.y1 + shift - GAP - RBAR_H;
        lv_obj_set_pos(rb, LV_CLAMP(SIDE, rx, UI_W - SIDE - w), ry);
        /* for the tests: where the cells are (nothing of the message) */
        ESP_LOGI(TAG, "reaction bar at %ld %ld, cells %d from x %ld", (long)lv_obj_get_x(rb), (long)ry, RBAR_CELL + 2,
                 (long)(lv_obj_get_x(rb) + RBAR_PAD + 1));
    }
}

/* ---- Phone 24b: the menu (ui_menu.c, the chat file menu's sheet) ---- */

static void menu_cleanup(void)
{
    s.armed = false;
    text_free(&s.m);
    memset(&s.m, 0, sizeof(s.m));
}

static void menu_deleted(lv_event_t *e)
{
    if (lv_event_get_target_obj(e) != s.menu) return;
    s.menu = NULL;
    s.rbar = NULL;
    lift_back();
    s.page = s.ov ? s.page : NULL;
    pic_free();
}

static void menu_cancel(lv_event_t *e)
{
    (void)e;
    menu_cleanup();
}

/* an entry has been chosen and the menu is down */
static void entry_run(void *user)
{
    int action = (int)(intptr_t)user;
    ui_page_t *p = ui_nav_top();
    if (!s.armed || !p || p->def != &ui_pg_conv) {
        menu_cleanup();
        return;
    }
    act(p, action);
    s.armed = false;
    if (action != A_DELETE) {
        text_free(&s.m);
        memset(&s.m, 0, sizeof(s.m));
    } else {
        text_free(&s.m);        /* Delete needs the id (and its time) only */
    }
}

static void react_tapped(lv_event_t *e)
{
    if (!s.menu || lv_obj_is_hidden(s.menu) || ui_nav_busy()) return;
    int action = (int)(intptr_t)lv_event_get_user_data(e);
    ui_sheet_close(s.menu);
    ui_menu_after(entry_run, (void *)(intptr_t)action);
}

static lv_obj_t *s_fades[6];

/* the panel has its place: the room above it holds the message and the bar */
static void lift_place(void *user)
{
    (void)user;
    if (!s.menu || !s.page) return;
    lv_obj_t *bd = s.menu;
    lv_obj_t *pn = ui_sheet_panel(bd);
    msg_t *m = &s.m;
    bool words = !(m->flags & HISTORY_FLAG_DELETED) && m->len;
    bool bar = false;               /* Phone 24b: the reactions are the panel's top card */
    (void)words;
    lv_obj_t *clip = NULL;
    lv_area_t hole;
    s.top = lv_obj_get_y(pn);
    lift_build(bd, &s_lift, m, s.top - GAP, UI_H, bar, react_tapped, &clip, &hole);
    int nf = 0;
    lv_obj_t *rb = s.rbar;
    lv_obj_move_to_index(pn, -1);       /* the panel over the lifted message */
    if (clip) s_fades[nf++] = clip;
    if (rb) s_fades[nf++] = rb;
    if (s_lift.live)
        for (int c = 0; c < 4; c++)
            if (s_corner_obj[c]) s_fades[nf++] = s_corner_obj[c];
    ui_sheet_layers(bd, s_fades, nf, s_lift.live && hole.x2 >= hole.x1 ? &hole : NULL);
    lv_obj_update_layout(bd);
    /* Phone 24b: the chat moves in the sheet's motion (the composer scrolls it between its two pictures) */
    if (s_scroll && s_list) {
        s_pad_list = s_list;
        s_moved = s_scroll;
        scroll_with_sheet(s_scroll);
        s_scroll = 0;
    }
    lv_obj_update_layout(bd);
}

/* ---- Phone 24b: the eight reactions as the panel's top card ---- */

#define RC_H            60          /* the card's row */
#define RC_CELL         44          /* a reaction's round (the device's own: a gold ring) */
#define RC_IMG_SCALE    358         /* the 20 u emoji at 28 u */

typedef struct {
    ui_sheet_cb_t cb;
    int user;
    lv_obj_t *menu;
} rc_t;

static void rc_clicked(lv_event_t *e)
{
    rc_t *r = lv_event_get_user_data(e);
    if (!r->menu || lv_obj_is_hidden(r->menu) || ui_nav_busy()) return;
    ui_sheet_cb_t cb = r->cb;
    void *user = (void *)(intptr_t)r->user;
    ui_sheet_close(r->menu);
    ui_menu_after(cb, user);
}

static void rc_deleted(lv_event_t *e)
{
    lv_free(lv_event_get_user_data(e));
}

/* the card: eight rounds evenly spread over its width, the same gap at both
 * ends; a tap closes the menu, then cb(base + i) */
static void react_card(lv_obj_t *menu, const char *own, ui_sheet_cb_t cb, int base)
{
    lv_obj_t *card = ui_menu_card(menu);
    lv_obj_t *row = ui_box(card);
    lv_obj_set_size(row, lv_pct(100), RC_H);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    for (int i = 0; i < 8; i++) {
        const char *e = ui_conv_react_utf8((size_t)i);
        bool mine = e && own && strstr(own, e);
        lv_obj_t *c = ui_box(row);
        lv_obj_set_size(c, RC_CELL, RC_CELL);
        lv_obj_set_style_radius(c, RC_CELL / 2, 0);
        lv_obj_set_clickable(c, true);
        ui_style_pressable(c, C_PRESSED);
        if (mine) {
            lv_obj_set_style_border_width(c, 2, 0);
            lv_obj_set_style_border_color(c, UI_COL(C_RIM), 0);
            lv_obj_set_style_bg_color(c, UI_COL(0x2A2416), 0);
            lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
        }
        rc_t *r = lv_malloc_zeroed(sizeof(*r));
        if (r) {
            r->cb = cb;
            r->user = base + i;
            r->menu = menu;
            lv_obj_add_event_cb(c, rc_clicked, LV_EVENT_CLICKED, r);
            lv_obj_add_event_cb(c, rc_deleted, LV_EVENT_DELETE, r);
        }
        lv_obj_t *im = lv_image_create(c);
        lv_image_set_src(im, ui_conv_react_img((size_t)i, UI_EMOJI_PX_TEXT));
        lv_image_set_scale(im, RC_IMG_SCALE);
        lv_obj_center(im);
        lv_obj_set_clickable(im, false);
    }
    /* the same gap between the rounds and at both ends, to the pixel (flex's
     * own spreading leaves the remainder at the end) */
    lv_obj_update_layout(lv_obj_get_parent(card));
    int32_t w = lv_obj_get_content_width(row), free = w - 8 * RC_CELL, g = free / 9, rem = free - 9 * g;
    lv_obj_set_style_pad_column(row, g, 0);
    lv_obj_set_style_pad_left(row, g + rem / 2, 0);
    lv_obj_set_style_pad_right(row, g + rem - rem / 2, 0);
}

/* the file menu's card (ui_files.c): the message of cell, kept here until the menu is down */
static msg_t s_rk;

static void rk_run(void *user)
{
    ui_page_t *p = ui_nav_top();
    if (p && p->def == &ui_pg_conv) react_msg(&s_rk, (int)(intptr_t)user, ui_conv_act_seq(p));
    memset(&s_rk, 0, sizeof(s_rk));
}

void ui_msg_menu_react_card(lv_obj_t *menu, lv_obj_t *cell)
{
    msg_t *m = msg_of(cell);
    if (!menu || !m || !(ui_msg_menu_caps(cell) & UI_MQ_CAP_REACT)) return;
    s_rk = *m;
    s_rk.text = NULL;
    s_rk.len = 0;
    react_card(menu, m->own, rk_run, 0);
}

bool ui_msg_menu_react_mine(lv_obj_t *cell, int i)
{
    msg_t *m = msg_of(cell);
    const char *e = ui_conv_react_utf8((size_t)i);
    return m && e && strstr(m->own, e);
}

void ui_msg_menu_react(lv_obj_t *cell, int i)
{
    msg_t *m = msg_of(cell);
    ui_page_t *p = ui_nav_top();
    if (!m || !p || p->def != &ui_pg_conv || !(ui_msg_menu_caps(cell) & UI_MQ_CAP_REACT)) return;
    react_msg(m, i, ui_conv_act_seq(p));
}

static void entry_add(lv_obj_t *menu, action_t a, const lv_image_dsc_t *icon, ui_str_t text, unsigned flags)
{
    ui_menu_item(menu, icon, ui_str(text), NULL, flags, entry_run, (void *)(intptr_t)a);
}

static void open_menu(lv_obj_t *b)
{
    msg_t *m = msg_of(b);
    ui_page_t *p = ui_nav_top();
    if (!m || !p || p->def != &ui_pg_conv || ui_nav_busy() || s.ov || s.menu || s.after || s_sel.page) return;
    s.page = p;
    s.action = -1;
    s.m = *m;
    s.m.text = text_dup(m->text ? m->text : "", m->len);
    lift_take(b, p, &s_lift);

    bool words = !(m->flags & HISTORY_FLAG_DELETED) && m->len;
    bool ready = contact_ready(m->slot);
    lv_obj_t *menu = ui_menu(p->root, NULL, NULL);
    s.menu = menu;
    s.armed = true;
    /* Phone 24b (Sascha): the eight reactions are the panel's top card */
    if (ui_msg_menu_caps(b) & UI_MQ_CAP_REACT) {
        react_card(menu, m->own, entry_run, A_REACT);
        ui_menu_group(menu);
    }
    if (words && m->quotable && ready) entry_add(menu, A_REPLY, &ui_img_lr_reply_44, S_MENU_REPLY, 0);
    if (words) entry_add(menu, A_COPY, &ui_img_lr_copy_44, S_COPY, 0);
    if (words && m->out && m->can_edit && in_window(m) && ready)
        entry_add(menu, A_EDIT, &ui_img_lr_pencil_44, S_MENU_EDIT, 0);
    /* a forward goes as a typed text does. Phone 24e: up to the core's limit as sent (SG_TEXT_MAX; the
     * forward mark is in the message's envelope); a text over it keeps the entry and is refused, whole,
     * with the known hint once Forward is tapped (ui_forward_open) */
    if (words) entry_add(menu, A_FORWARD, &ui_img_lr_forward_44, S_MENU_FORWARD, 0);
    entry_add(menu, A_INFO, &ui_img_lr_info_44, S_MENU_INFO, 0);
    if (m->id[0]) {
        entry_add(menu, A_SELECT, &ui_img_lr_select_44, S_SELECT, 0);
        ui_menu_group(menu);
        entry_add(menu, A_DELETE, &ui_img_lr_trash_danger_44, S_DELETE, UI_MENU_DANGER_ROW);
    }
    lv_obj_add_event_cb(menu, menu_deleted, LV_EVENT_DELETE, NULL);
    lv_obj_add_event_cb(menu, menu_cancel, LV_EVENT_CANCEL, NULL);
    ui_sheet_on_show(menu, lift_place, NULL);
    ui_sheet_on_close(menu, lift_unscroll, NULL);
    ESP_LOGI(TAG, "message menu [%d], %s", m->slot, m->out ? "own" : "received");
}

/* ---- a bubble's events ---- */

static void held(lv_event_t *e)
{
    lv_obj_t *b = lv_event_get_user_data(e);
    if (ui_bub_swiping()) return;       /* a finger that swipes is not holding */
    if (!ui_bub_hold_ok(b)) return;     /* Phone 24b: one gesture, one thing */
    lv_indev_t *in = lv_indev_active();
    if (in) lv_indev_wait_release(in);      /* no tap with the lift: a link, a secret, "Tap to join" */
    open_menu(b);
}

static void bubble_tapped(lv_event_t *e)
{
    (void)e;
    ui_page_t *p = ui_nav_top();
    if (p && p->def == &ui_pg_conv) ui_conv_rest(p);    /* as a tap beside the bubbles */
}

static void bubble_gone(lv_event_t *e)
{
    msg_t *m = lv_event_get_user_data(e);
    text_free(m);
    lv_free(m);
}

static msg_t *msg_of(lv_obj_t *b)
{
    uint32_t n = lv_obj_get_event_count(b);
    for (uint32_t i = 0; i < n; i++) {
        lv_event_dsc_t *d = lv_obj_get_event_dsc(b, i);
        if (lv_event_dsc_get_cb(d) == bubble_gone) return lv_event_dsc_get_user_data(d);
    }
    return NULL;
}

/* b and everything in it that takes a press: links and secrets too */
static void hold_on(lv_obj_t *o, lv_obj_t *b)
{
    if (lv_obj_is_clickable(o)) lv_obj_add_event_cb(o, held, LV_EVENT_LONG_PRESSED, b);
    for (uint32_t i = 0; i < lv_obj_get_child_count(o); i++) hold_on(lv_obj_get_child(o, (int32_t)i), b);
}

static msg_t *attach(lv_obj_t *b, int slot, const char *text, size_t len)
{
    msg_t *m = lv_malloc_zeroed(sizeof(*m));
    if (!m) return NULL;
    m->slot = slot;
    m->text = text_dup(text, len);
    m->len = m->text ? len : 0;
    lv_obj_add_event_cb(b, bubble_gone, LV_EVENT_DELETE, m);
    bool was = lv_obj_is_clickable(b);
    lv_obj_set_clickable(b, true);
    if (!was) lv_obj_add_event_cb(b, bubble_tapped, LV_EVENT_CLICKED, NULL);
    hold_on(b, b);
    return m;
}

void ui_msg_menu_attach(lv_obj_t *b, int slot, const history_message_t *h)
{
    if (!b || (h->flags & HISTORY_FLAG_INFO)) return;
    msg_t *m = attach(b, slot, h->text, strnlen(h->text, sizeof(h->text)));
    if (!m) return;
    m->out = h->direction == HISTORY_DIR_SENT;
    m->flags = h->flags;
    m->status = h->delivery_status;
    m->ts = h->timestamp;
    memcpy(m->id, h->msg_id, sizeof(m->id));
    m->id[sizeof(m->id) - 1] = '\0';
    /* Phone 23b: the rules without the time (its 24 hours are checked
     * when the menu opens) */
    m->quotable = sg_msg_can_react(h);
    m->can_edit = sg_msg_can_edit(h, h->timestamp);
    m->can_del_all = sg_msg_can_delete_for_all(h, h->timestamp);
    memcpy(m->own, h->own_reactions, sizeof(m->own));
    m->own[sizeof(m->own) - 1] = '\0';
}

void ui_msg_menu_set_cut(lv_obj_t *b)
{
    msg_t *m = b ? msg_of(b) : NULL;
    if (m) m->cut = true;
}

bool ui_msg_menu_read(lv_obj_t *b)
{
    msg_t *m = b ? msg_of(b) : NULL;
    if (!m || !m->cut || !m->text || !m->len || s.menu || s.ov || s.after || s_sel.page) return false;
    bool words = !(m->flags & HISTORY_FLAG_DELETED);
    ui_reader_open(m->slot, m->out, m->ts, m->text, m->len, words);
    return true;
}

void ui_msg_menu_attach_file(lv_obj_t *b, int slot, const history_message_t *h)
{
    if (!b || !h || !h->msg_id[0]) return;
    msg_t *m = lv_malloc_zeroed(sizeof(*m));
    if (!m) return;
    m->slot = slot;
    m->file = true;
    m->out = h->direction == HISTORY_DIR_SENT;
    m->flags = h->flags;
    m->status = h->delivery_status;
    m->ts = h->timestamp;
    memcpy(m->id, h->msg_id, sizeof(m->id));
    m->id[sizeof(m->id) - 1] = '\0';
    m->quotable = sg_msg_can_react(h);
    memcpy(m->own, h->own_reactions, sizeof(m->own));
    m->own[sizeof(m->own) - 1] = '\0';
    /* the cell keeps its own press and long press (the file menu) */
    lv_obj_add_event_cb(b, bubble_gone, LV_EVENT_DELETE, m);
}

void ui_msg_menu_attach_new(lv_obj_t *b, int slot, const char *text, int64_t ts)
{
    if (!b) return;
    msg_t *m = attach(b, slot, text, strlen(text));
    if (!m) return;
    m->out = m->fresh = true;
    m->status = HISTORY_STATUS_PENDING;
    m->ts = ts;
}

/* ======================================================================
 * Phone 24: the quick row and the swipe
 * ====================================================================*/

uint8_t ui_msg_menu_caps(lv_obj_t *cell)
{
    msg_t *m = msg_of(cell);
    if (!m) return 0;
    bool words = !(m->flags & HISTORY_FLAG_DELETED) && m->len;
    bool ready = contact_ready(m->slot);
    uint8_t c = 0;
    if (words && m->quotable && ready && !m->file) c |= UI_MQ_CAP_REPLY;
    /* Phone 24b: a reaction needs no words (a file's message takes them too) */
    if (!(m->flags & HISTORY_FLAG_DELETED) && m->quotable && ready) c |= UI_MQ_CAP_REACT;
    if (words && m->out && m->can_edit && in_window(m) && ready) c |= UI_MQ_CAP_EDIT;
    if (m->id[0] && !m->file) c |= UI_MQ_CAP_DELETE;
    return c;
}

void ui_msg_menu_quick(lv_obj_t *cell, int what)
{
    msg_t *m = msg_of(cell);
    ui_page_t *p = ui_nav_top();
    if (!m || !p || p->def != &ui_pg_conv || s.ov || s.menu || s.after || s_sel.page) return;
    uint8_t caps = ui_msg_menu_caps(cell);
    int action = what == UI_MQ_REPLY ? A_REPLY : what == UI_MQ_EDIT ? A_EDIT : what == UI_MQ_DELETE ? A_DELETE : -1;
    uint8_t need = what == UI_MQ_REPLY ? UI_MQ_CAP_REPLY : what == UI_MQ_EDIT ? UI_MQ_CAP_EDIT : UI_MQ_CAP_DELETE;
    if (action < 0 || !(caps & need)) return;
    text_free(&s.m);
    s.m = *m;
    s.m.text = text_dup(m->text ? m->text : "", m->len);
    act(p, action);
    text_free(&s.m);                    /* Delete needs the id (and its time) only */
}

/* ======================================================================
 * Select: several messages
 * ====================================================================*/

static int sel_find(const char *id)
{
    for (int i = 0; i < s_sel.n; i++)
        if (!strcmp(s_sel.id[i], id)) return i;
    return -1;
}

static void mark_paint(lv_obj_t *mark, bool on)
{
    lv_obj_set_style_border_width(mark, on ? 2 : 1, 0);
    lv_obj_set_style_border_color(mark, UI_COL(C_RIM), 0);
    lv_obj_set_style_border_opa(mark, on ? LV_OPA_COVER : LV_OPA_30, 0);
    lv_obj_set_style_bg_opa(mark, on ? LV_OPA_20 : LV_OPA_TRANSP, 0);
}

static void sel_paint(void)
{
    char t[48];
    snprintf(t, sizeof(t), ui_str(S_N_SELECTED), s_sel.n);
    lv_label_set_text(s_sel.count, t);
    lv_opa_t opa = s_sel.n ? LV_OPA_COVER : LV_OPA_40;
    lv_obj_set_style_opa(s_sel.copy, opa, 0);
    lv_obj_set_style_opa(s_sel.del, opa, 0);
}

static void mark_tapped(lv_event_t *e)
{
    lv_obj_t *mark = lv_event_get_current_target(e);
    msg_t *m = msg_of(lv_event_get_user_data(e));
    if (!m || !s_sel.page || ui_nav_busy()) return;
    int i = sel_find(m->id);
    if (i >= 0) {
        s_sel.n--;
        memmove(s_sel.id[i], s_sel.id[i + 1], (size_t)(s_sel.n - i) * sizeof(s_sel.id[0]));
    } else if (s_sel.n < SEL_MAX) {
        memcpy(s_sel.id[s_sel.n++], m->id, sizeof(m->id));
    }
    mark_paint(mark, i < 0);
    sel_paint();
}

#define CELLS_MAX   96

/* the cells of the list that hold a message, in the list's order; row[i]:
 * the group each lies in */
static int cells_of(lv_obj_t *list, lv_obj_t **cell, lv_obj_t **row, int max)
{
    int n = 0;
    for (int32_t i = 0; i < (int32_t)lv_obj_get_child_count(list) && n < max; i++) {
        lv_obj_t *r = lv_obj_get_child(list, i);
        lv_obj_t *c[16];
        int k = ui_bub_cells(r, c, 16);
        for (int j = 0; j < k && n < max; j++) {
            if (!msg_of(c[j])) continue;
            if (row) row[n] = r;
            cell[n++] = c[j];
        }
    }
    return n;
}

static bool is_mark(lv_obj_t *o)
{
    uint32_t n = lv_obj_get_event_count(o);
    for (uint32_t i = 0; i < n; i++)
        if (lv_event_dsc_get_cb(lv_obj_get_event_dsc(o, i)) == mark_tapped) return true;
    return false;
}

static void marks_remove(lv_obj_t *list)
{
    for (int32_t i = 0; i < (int32_t)lv_obj_get_child_count(list); i++) {
        lv_obj_t *r = lv_obj_get_child(list, i);
        for (int32_t k = (int32_t)lv_obj_get_child_count(r) - 1; k >= 0; k--) {
            lv_obj_t *o = lv_obj_get_child(r, k);
            if (is_mark(o)) lv_obj_delete(o);
        }
    }
}

static void marks_put(ui_page_t *p)
{
    lv_obj_t *list = ui_conv_list(p);
    lv_obj_update_layout(p->root);
    lv_obj_t *cells[CELLS_MAX], *rows[CELLS_MAX];
    int n = cells_of(list, cells, rows, CELLS_MAX);
    for (int i = 0; i < n; i++) {
        lv_obj_t *r = rows[i], *b = cells[i];
        msg_t *m = msg_of(b);
        if (!m->id[0]) continue;
        /* the mark lies over the cell (a child of the group, drawn after the
         * block's picture), its border inside the cell */
        lv_area_t ca, ga;
        lv_obj_get_coords(b, &ca);
        lv_obj_get_coords(r, &ga);
        lv_obj_t *mark = ui_box(r);
        lv_obj_set_ignore_layout(mark, true);
        lv_obj_set_pos(mark, ca.x1 - ga.x1 - lv_obj_get_style_pad_left(r, LV_PART_MAIN), ca.y1 - ga.y1);
        lv_obj_set_size(mark, lv_area_get_width(&ca), lv_area_get_height(&ca));
        lv_obj_set_style_radius(mark, 4, 0);
        lv_obj_set_style_bg_color(mark, UI_COL(C_RIM), 0);
        lv_obj_set_clickable(mark, true);
        lv_obj_add_event_cb(mark, mark_tapped, LV_EVENT_CLICKED, b);
        mark_paint(mark, sel_find(m->id) >= 0);
    }
}

static void sel_layers_gone(void)
{
    if (s_sel.head) lv_obj_delete(s_sel.head);
    if (s_sel.bar) lv_obj_delete(s_sel.bar);
    s_sel.head = s_sel.bar = s_sel.count = s_sel.copy = s_sel.del = NULL;
}

static void sel_end(void);

static void sel_hide_change(ui_page_t *p)
{
    marks_remove(ui_conv_list(p));
    sel_layers_gone();
}

static void sel_end(void)
{
    ui_page_t *p = s_sel.page;
    if (!p) return;
    if (ui_nav_top() == p && !ui_nav_busy()) {
        if (fade(p, sel_hide_change, NULL, 0, "selection closes") && !s.after)
            s.after = lv_timer_create(opened_cb, 30, NULL);
    } else {
        sel_hide_change(p);
    }
    s_sel.page = NULL;
    s_sel.n = 0;
}

/* the chosen messages' words, oldest first, a blank line between them */
static void sel_copy(lv_event_t *e)
{
    (void)e;
    ui_page_t *p = s_sel.page;
    if (!p || !s_sel.n || ui_nav_busy()) return;
    lv_obj_t *list = ui_conv_list(p);
    size_t cap = 1;
    for (int pass = 0; pass < 2; pass++) {
        char *out = pass ? heap_caps_malloc(cap, MALLOC_CAP_SPIRAM) : NULL;
        if (pass && !out) break;
        size_t at = 0;
        lv_obj_t *cells[CELLS_MAX];
        int nc = cells_of(list, cells, NULL, CELLS_MAX);
        for (int i = 0; i < nc; i++) {
            lv_obj_t *b = cells[i];
            msg_t *m = msg_of(b);
            if (!m || !m->id[0] || !m->text || !m->len || (m->flags & HISTORY_FLAG_DELETED) || sel_find(m->id) < 0)
                continue;
            if (!pass) {
                cap += m->len + 2;
            } else if (at + m->len + 3 <= cap) {
                if (at) {
                    out[at++] = '\n';
                    out[at++] = '\n';
                }
                memcpy(out + at, m->text, m->len);
                at += m->len;
            }
        }
        if (pass) {
            out[at] = '\0';
            bool ok = at && ui_clip_set(out);
            memset(out, 0, cap);
            heap_caps_free(out);
            ui_toast(ui_str(ok ? S_LINK_COPIED : S_NOT_COPIED));
        }
    }
    sel_end();
}

/* removals the core's queue has no room for yet */
static struct {
    lv_timer_t *t;
    int slot, n, tries;
    char (*id)[HISTORY_MSG_ID_MAX];     /* as s_sel.id */
} s_rm;

static void rm_cb(lv_timer_t *t)
{
    while (s_rm.n && smp_request_history_remove(s_rm.slot, s_rm.id[s_rm.n - 1])) {
        s_rm.n--;
        s_rm.tries = 0;
    }
    if (s_rm.n && ++s_rm.tries < 50) return;
    if (s_rm.n) ui_toast(ui_str(S_NOT_DELETED));
    s_rm.n = 0;
    lv_timer_delete(t);
    s_rm.t = NULL;
    /* the chat as it is stored now (date lines, the newest at the top of
     * the batch) */
    ui_page_t *p = ui_nav_top();
    if (p && p->def == &ui_pg_conv) smp_request_load_history(s_rm.slot);
}

static void sel_delete_confirmed(void *user)
{
    (void)user;
    ui_page_t *p = s_sel.page;
    if (!p || !s_sel.n || s_rm.t) return;
    s_rm.slot = s_sel.slot;
    s_rm.n = s_sel.n;
    s_rm.tries = 0;
    memcpy(s_rm.id, s_sel.id, sizeof(s_sel.id[0]) * (size_t)s_sel.n);
    ESP_LOGI(TAG, "%d message(s) of [%d] deleted for me", s_sel.n, s_sel.slot);
    if (s_sel.n == 1) {
        char id[HISTORY_MSG_ID_MAX];
        memcpy(id, s_sel.id[0], sizeof(id));
        sel_end();
        if (smp_request_history_remove(s_rm.slot, id)) {
            s_rm.n = 0;
            ui_conv_remove_msg(p, id);
            return;
        }
    } else {
        sel_end();
    }
    /* several: their rows go when the history has been read again */
    s_rm.t = lv_timer_create(rm_cb, 120, NULL);
}

static void sel_delete(lv_event_t *e)
{
    (void)e;
    ui_page_t *p = s_sel.page;
    if (!p || !s_sel.n || ui_nav_busy()) return;
    char title[64];
    if (s_sel.n == 1) snprintf(title, sizeof(title), "%s", ui_str(S_MSG_DEL_T));
    else snprintf(title, sizeof(title), ui_str(S_MSG_DEL_N_T), s_sel.n);
    lv_obj_t *sh = ui_sheet(p->root, &ui_img_lr_trash_56, title, ui_str(s_sel.n == 1 ? S_MSG_DEL_TEXT : S_MSG_DEL_N_TEXT),
                            ui_str(S_MSG_DEL_ME), true, sel_delete_confirmed, NULL);
    ui_sheet_dim_closes(sh);
}

static void sel_cancel(lv_event_t *e)
{
    (void)e;
    if (!ui_nav_busy()) sel_end();
}

static lv_obj_t *bar_button(lv_obj_t *bar, int32_t x, const lv_image_dsc_t *icon, ui_str_t text, uint32_t color,
                            lv_event_cb_t cb)
{
    lv_obj_t *r = ui_box(bar);
    lv_obj_set_pos(r, x, 0);
    lv_obj_set_size(r, UI_W / 2, BAR_H);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(r, 12, 0);
    lv_obj_set_clickable(r, true);
    ui_style_pressable(r, C_PRESSED);
    lv_obj_add_event_cb(r, cb, LV_EVENT_CLICKED, NULL);
    ui_icon(r, icon, 20);
    ui_label(r, UI_F_SUB, color, 20, ui_str(text));
    return r;
}

static void sel_show_change(ui_page_t *p)
{
    lv_obj_t *h = ui_box(p->root);
    s_sel.head = h;
    lv_obj_set_ignore_layout(h, true);
    lv_obj_set_pos(h, 0, 0);
    lv_obj_set_size(h, UI_W, HEAD_H);
    lv_obj_set_style_bg_color(h, UI_COL(UI_C_BACKGROUND), 0);
    lv_obj_set_style_bg_opa(h, LV_OPA_COVER, 0);
    lv_obj_set_style_border_side(h, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_width(h, 1, 0);
    lv_obj_set_style_border_color(h, UI_COL(UI_C_LINE), 0);
    lv_obj_set_clickable(h, true);
    lv_obj_t *x = ui_box(h);
    lv_obj_set_size(x, 60, 60);
    lv_obj_align(x, LV_ALIGN_LEFT_MID, 8, 0);
    lv_obj_set_clickable(x, true);
    lv_obj_add_event_cb(x, sel_cancel, LV_EVENT_CLICKED, NULL);
    lv_obj_t *xi = lv_image_create(x);
    lv_image_set_src(xi, &ui_img_x_22);
    lv_obj_center(xi);
    ui_a11y_name(x, ui_str(S_CANCEL));
    s_sel.count = ui_label(h, UI_F_HEAD, UI_C_TEXT, 22, "");
    lv_obj_align(s_sel.count, LV_ALIGN_LEFT_MID, 76, 0);

    lv_obj_t *bar = ui_box(p->root);
    s_sel.bar = bar;
    lv_obj_set_ignore_layout(bar, true);
    lv_obj_set_pos(bar, 0, ui_conv_bottom(p) - ui_statusbar_lift() - BAR_H);
    lv_obj_set_size(bar, UI_W, BAR_H);
    lv_obj_set_style_bg_color(bar, UI_COL(C_GROUND), 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    lv_obj_set_style_border_side(bar, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_border_width(bar, 1, 0);
    lv_obj_set_style_border_color(bar, UI_COL(C_EDGE), 0);
    lv_obj_set_clickable(bar, true);
    s_sel.copy = bar_button(bar, 0, &ui_img_m20_copy, S_COPY, C_LABEL, sel_copy);
    s_sel.del = bar_button(bar, UI_W / 2, &ui_img_m20_trash, S_DELETE, C_DELETE, sel_delete);
    sel_paint();
    marks_put(p);
}

/* the keyboard goes down first; then the selection comes */
static void sel_wait(lv_timer_t *t)
{
    ui_page_t *p = s_sel.page;
    if (p && ui_nav_top() == p && ui_nav_busy()) return;
    lv_timer_delete(t);
    s.after = NULL;
    if (!p || ui_nav_top() != p) {
        s_sel.page = NULL;
        s_sel.n = 0;
        return;
    }
    if (!fade(p, sel_show_change, NULL, 0, "selection opens")) return;
    s.after = lv_timer_create(opened_cb, 30, NULL);
}

static void sel_start(ui_page_t *p, int slot, const char *first)
{
    if (s_sel.page || !first[0]) return;
    if (!s_sel.id) s_sel.id = heap_caps_calloc(SEL_MAX, sizeof(s_sel.id[0]), MALLOC_CAP_SPIRAM);
    if (!s_rm.id) s_rm.id = heap_caps_calloc(SEL_MAX, sizeof(s_rm.id[0]), MALLOC_CAP_SPIRAM);
    if (!s_sel.id || !s_rm.id) {
        ui_toast(ui_str(S_SELECT_NOT_POSSIBLE));
        return;
    }
    s_sel.page = p;
    s_sel.slot = slot;
    s_sel.n = 1;
    memcpy(s_sel.id[0], first, sizeof(s_sel.id[0]));
    ui_conv_rest(p);
    s.after = lv_timer_create(sel_wait, 30, NULL);
}

void ui_msg_menu_rendered(ui_page_t *p)
{
    if (s_sel.page != p || !s_sel.head) return;
    marks_put(p);
}

/* ---- out ---- */

bool ui_msg_menu_shows(void)
{
    return s.ov || s.menu || s_sel.page;
}

bool ui_msg_menu_escape(void)
{
    ui_page_t *top = ui_nav_top();
    if (s.menu && !lv_obj_is_hidden(s.menu) && top == s.page) {
        ui_sheet_close(s.menu);
        menu_cleanup();
        return true;
    }
    if (menu_shows() && top == s.page) {
        down(-1);
        return true;
    }
    if (s_sel.page && top == s_sel.page) {
        if (!ui_nav_busy()) sel_end();
        return true;
    }
    return false;
}

void ui_msg_menu_drop(void)
{
    if (s.after) lv_timer_delete(s.after);
    s.after = NULL;
    s.action = -1;
    if (s.ov || s_sel.page) ui_home_fps(NULL, false);
    if (s.ov) lv_obj_delete(s.ov);
    if (s.menu) lv_obj_delete(s.menu);
    s.menu = NULL;
    s.armed = false;
    text_free(&s.m);
    memset(&s.m, 0, sizeof(s.m));
    if (s_sel.page) {
        ui_page_t *p = s_sel.page;
        sel_hide_change(p);
        s_sel.page = NULL;
        s_sel.n = 0;
    }
}

#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
bool ui_msg_menu_test(int k)
{
    ui_page_t *p = ui_nav_top();
    if (!p || p->def != &ui_pg_conv || k < 1) return false;
    lv_obj_t *list = ui_conv_list(p);
    lv_obj_t *cells[CELLS_MAX];
    int n = cells_of(list, cells, NULL, CELLS_MAX);
    if (k > n) return false;
    open_menu(cells[n - k]);
    return true;
}

/* tests (Phone 24): the quick row's actions, as a tap on its buttons */
bool ui_msg_menu_test_quick(int k, int what)
{
    ui_page_t *p = ui_nav_top();
    if (!p || p->def != &ui_pg_conv || k < 1) return false;
    lv_obj_t *cells[CELLS_MAX];
    int n = cells_of(ui_conv_list(p), cells, NULL, CELLS_MAX);
    if (k > n) return false;
    ui_msg_menu_quick(cells[n - k], what);
    return true;
}
#endif
