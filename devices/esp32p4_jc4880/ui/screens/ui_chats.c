/**
 * SimpleGo - ui_chats.c
 * Main.dc.html (the chats with the GO dock) and Menu.dc.html (the GO
 * menu).
 *
 * Rows come from the core: names (sg_contact_name), state
 * (sg_contact_state), and the last message, time and unread count from
 * the chat summaries the core keeps in RAM (sg_chat_summary). "All" lists
 * every contact by last activity, "Contacts" by name. The "Vault" segment
 * and the vault row come with Phone 14.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_screens.h"
#include "widgets/ui_go.h"
#include "widgets/ui_emoji.h"
#include "sg_profile.h"
#include "sg_vault.h"

#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "UI_CHATS";

/* ======================================================================
 * GO gestures (chats and menu)
 * ====================================================================*/

/* GoReference: a tap opens the menu; the drags open their page as a
 * circle from where GO was released. Phone 17b (Sascha): GO does the same
 * on every page with it (in a conversation the tap sends): the tap opens
 * the menu over the page, or closes it when it is open. A page that is
 * already in the stack is gone back to instead of opened again (the menu,
 * search, link and scan), so the stack stays short. A double tap locks
 * (with the calculator on). */
void ui_go_gesture(ui_go_gesture_t gesture, int x, int y)
{
    ui_page_t *top = ui_nav_top();
    if (!top) return;
    if (gesture == UI_GO_DOUBLE) {
        /* the calculator lock: lock now (nothing without it) */
        if (sg_profile_calc_enabled()) ui_lock_now();
        return;
    }
    if (top->go == UI_GO_CHAT && (gesture == UI_GO_TAP || gesture == UI_GO_HOLD)) {
        /* a conversation: GO works its field (Phone 17) */
        ui_conv_go(top, gesture);
        return;
    }
    if (gesture == UI_GO_HOLD) return;
    if (top->go != UI_GO_HOME && top->go != UI_GO_CHAT) return;
    if (gesture == UI_GO_TAP) {
        if (top->def == &ui_pg_menu) ui_nav_pop();
        else if (ui_nav_find(&ui_pg_menu)) ui_nav_pop_to(&ui_pg_menu);
        else ui_nav_push(&ui_pg_menu, 0, UI_TR_STAGE);
        return;
    }
    const ui_page_def_t *def = gesture == UI_GO_DOWN ? &ui_pg_search
                             : gesture == UI_GO_LEFT ? &ui_pg_link : &ui_pg_scan;
    if (top->def == def) return;
    if (ui_nav_find(def)) {
        ui_nav_pop_to(def);
        return;
    }
    ui_nav_origin(x, y);
    ui_nav_push(def, 0, UI_TR_REVEAL);
}

/* ======================================================================
 * chat rows (also used by search)
 * ====================================================================*/

typedef struct {
    int idx;
    int64_t ts;
    char name[40];
} entry_t;

static int by_time(const void *a, const void *b)
{
    const entry_t *x = a, *y = b;
    if (x->ts != y->ts) return x->ts < y->ts ? 1 : -1;
    return strcasecmp(x->name, y->name);
}

static int by_name(const void *a, const void *b)
{
    const entry_t *x = a, *y = b;
    int c = strcasecmp(x->name, y->name);
    return c ? c : x->idx - y->idx;
}

/* The one line under the name: state, else the last message */
static void row_preview(int idx, const sg_chat_summary_t *s, bool have, char *out, size_t cap, bool *accent)
{
    *accent = false;
    switch (sg_contact_state(idx)) {
    case SG_CONTACT_PENDING:
        snprintf(out, cap, "%s", ui_str(S_WAITING));
        return;
    case SG_CONTACT_DELETED:
        snprintf(out, cap, "%s", ui_str(S_CONTACT_DELETED));
        *accent = true;
        return;
    case SG_CONTACT_BLOCKED:
        snprintf(out, cap, "%s", ui_str(S_CONTACT_BLOCKED));
        *accent = true;
        return;
    case SG_CONTACT_UNUSABLE:
        snprintf(out, cap, "%s", ui_str(S_CONTACT_UNUSABLE));
        *accent = true;
        return;
    default:
        break;
    }
    if (!have) {
        snprintf(out, cap, "%s", ui_str(S_NO_MESSAGES));
        return;
    }
    if (s->flags & HISTORY_FLAG_DELETED) {
        snprintf(out, cap, "%s%s", s->outgoing ? ui_str(S_YOU_PREFIX) : "", ui_str(S_MSG_DELETED));
        return;
    }
    if ((s->flags & HISTORY_FLAG_INFO_REC) && ui_info_text(s->flags, s->preview, sizeof(s->preview), out, cap)) {
        /* one line: the caption of a file stays out */
        char *nl = strchr(out, '\n');
        if (nl) *nl = '\0';
        return;
    }
    size_t off = 0, len = 0;
    /* the preview is cut: a long link may end in the middle */
    const char *web = strstr(s->preview, "https://");
    if (sl_find(s->preview, &off, &len) || strstr(s->preview, "simplex:/") || (web && strchr(web, '#'))) {
        /* a link in a preview: the long link would fill the row */
        snprintf(out, cap, "%s%s", s->outgoing ? ui_str(S_YOU_PREFIX) : "", ui_str(S_TAP_TO_JOIN));
        return;
    }
    snprintf(out, cap, "%s%s", s->outgoing ? ui_str(S_YOU_PREFIX) : "", s->preview);
}

static void row_clicked(lv_event_t *e)
{
    lv_obj_t *row = lv_event_get_current_target(e);
    int idx = (int)(intptr_t)lv_obj_get_user_data(row);
    if (ui_nav_busy()) return;
    ui_nav_push(&ui_pg_conv, idx, UI_TR_PUSH);
}

/* One row of Main.dc.html (80 px; search: 76 px, initial 48) */
lv_obj_t *ui_chat_row(lv_obj_t *list, int idx, bool compact, bool with_time)
{
    sg_chat_summary_t s;
    bool have = sg_chat_summary(idx, &s);
    char name[40];
    ui_contact_name(idx, name, sizeof(name));

    lv_obj_t *r = ui_box(list);
    lv_obj_set_size(r, lv_pct(100), compact ? 76 : 80);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(r, UI_SPACE_4, 0);
    lv_obj_set_style_border_side(r, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_width(r, 1, 0);
    lv_obj_set_style_border_color(r, UI_COL(UI_C_LINE), 0);
    ui_style_pressable(r, UI_C_SURFACE);
    lv_obj_set_user_data(r, (void *)(intptr_t)idx);
    lv_obj_add_event_cb(r, row_clicked, LV_EVENT_CLICKED, NULL);

    ui_initial(r, name, compact ? 48 : 52, compact ? &ui_font_sg_600_19 : &ui_font_sg_600_20);
    lv_obj_t *col = ui_box(r);
    lv_obj_set_flex_grow(col, 1);
    lv_obj_set_height(col, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col, compact ? 3 : 4, 0);
    lv_obj_t *n = ui_label(col, UI_F_HEAD, UI_C_TEXT, 22, name);
    lv_obj_set_width(n, lv_pct(100));
    ui_label_one_line(n);
    char pv[SG_CHAT_PREVIEW_MAX + 16];
    bool accent;
    row_preview(idx, &s, have, pv, sizeof(pv), &accent);
    /* emoji as Fluent images (their text images made now, before the
     * rows move in) */
    char *disp = ui_emoji_display_dup(pv);
    lv_obj_t *t = ui_label(col, ui_emoji_font(UI_F_BODY_S), accent ? UI_C_WARNING : UI_C_TEXT_SECONDARY, 20,
                           disp ? disp : pv);
    if (disp) lv_free(disp);
    lv_obj_set_width(t, lv_pct(100));
    ui_label_one_line(t);

    if (with_time && (have || s.unread)) {
        lv_obj_t *right = ui_box(r);
        lv_obj_set_size(right, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(right, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(right, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
        lv_obj_set_style_pad_row(right, 7, 0);
        char tm[24] = "";
        if (have && s.timestamp > 0) ui_time_list(s.timestamp, tm, sizeof(tm));
        ui_label(right, UI_F_SMALL, UI_C_TEXT_SECONDARY, 0, tm);
        if (s.unread) {
            lv_obj_t *b = ui_box(right);
            lv_obj_set_size(b, LV_SIZE_CONTENT, 22);
            lv_obj_set_style_min_width(b, 22, 0);
            lv_obj_set_style_pad_hor(b, 6, 0);
            lv_obj_set_style_radius(b, 11, 0);
            lv_obj_set_style_bg_color(b, UI_COL(UI_C_ACC), 0);
            lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
            char u[8];
            snprintf(u, sizeof(u), "%u", s.unread > 999 ? 999 : s.unread);
            lv_obj_t *ul = ui_label(b, UI_F_CAP, UI_C_ON_GOLD, 0, u);
            lv_obj_center(ul);
        }
    }
    return r;
}

/* ======================================================================
 * Main.dc.html
 * ====================================================================*/

typedef struct {
    lv_obj_t *dot, *status, *seg, *list;
    int mode;                   /* 0 all, 1 contacts */
    ui_net_t net;
    bool refresh_due;
    bool shown;                 /* shown once: the list was built for it */
    lv_timer_t *refresh;
} chats_ctx_t;

static bool s_sheen_done;
static int s_mode;              /* the segment survives the page */

static void status_paint(chats_ctx_t *c)
{
    c->net = ui_net_state();
    static const ui_str_t txt[4] = { S_ST_OFFLINE, S_ST_CONNECTING, S_ST_CONNECTED, S_ST_TOR_WAIT };
    lv_label_set_text(c->status, ui_str(txt[c->net]));
    /* gold dot with its glow when connected, warning colour when offline */
    uint32_t col = c->net == UI_NET_CONNECTED ? UI_C_ACC
                 : c->net == UI_NET_OFFLINE ? UI_C_WARNING : UI_C_TEXT_SECONDARY;
    lv_obj_set_style_bg_color(c->dot, UI_COL(col), 0);
    lv_obj_set_style_shadow_width(c->dot, c->net == UI_NET_CONNECTED ? 6 : 0, 0);
}

static void open_vault(lv_event_t *e)
{
    (void)e;
    ui_nav_push(&ui_pg_vault, 0, UI_TR_PUSH);
}

/* Main.dc.html: the vault after the chats (80 px, Leuchtring 52, 17/22
 * and 15/20) */
static void vault_row(lv_obj_t *list)
{
    lv_obj_t *r = ui_box(list);
    lv_obj_set_size(r, lv_pct(100), 80);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(r, 16, 0);
    ui_overflow(r, 16);
    ui_style_pressable(r, UI_C_BACKGROUND);
    lv_obj_add_event_cb(r, open_vault, LV_EVENT_CLICKED, NULL);
    ui_icon(r, &ui_img_lr_vault_52, 52);
    lv_obj_t *col = ui_box(r);
    lv_obj_set_flex_grow(col, 1);
    lv_obj_set_height(col, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col, 4, 0);
    ui_label(col, UI_F_HEAD, UI_C_TEXT, 22, ui_str(S_VAULT));
    lv_obj_t *s = ui_label(col, UI_F_BODY_S, UI_C_TEXT_SECONDARY, 20,
                           ui_str(sg_vault_available() ? S_VAULT_ROW_SUB : S_VAULT_NO_SD));
    lv_obj_set_width(s, lv_pct(100));
    ui_label_one_line(s);
}

static void list_fill(ui_page_t *p)
{
    chats_ctx_t *c = p->ctx;
    int64_t t0 = esp_timer_get_time();
    int32_t sy = lv_obj_get_scroll_y(c->list);
    lv_obj_clean(c->list);
    if (c->mode == 2) {
        /* the Vault segment */
        vault_row(c->list);
        return;
    }
    entry_t *e = lv_malloc(sizeof(entry_t) * SG_MAX_CONTACTS);
    if (!e) return;
    int n = 0;
    for (int i = 0; i < SG_MAX_CONTACTS; i++) {
        if (!sg_contact_is_active(i)) continue;
        sg_chat_summary_t s;
        e[n].idx = i;
        e[n].ts = sg_chat_summary(i, &s) ? s.timestamp : 0;
        ui_contact_name(i, e[n].name, sizeof(e[n].name));
        n++;
    }
    qsort(e, n, sizeof(entry_t), c->mode == 0 ? by_time : by_name);
    for (int i = 0; i < n; i++) ui_chat_row(c->list, e[i].idx, false, true);
    lv_free(e);
    if (n == 0) {
        lv_obj_t *l = ui_label_center(c->list, UI_F_BODY, UI_C_TEXT_SECONDARY, 23, UI_W - 48,
                                      ui_str(c->mode == 0 ? S_EMPTY_CHATS : S_EMPTY_CONTACTS));
        lv_obj_set_style_pad_top(l, 48, 0);
        lv_obj_set_style_pad_bottom(l, 48, 0);
    }
    if (c->mode == 0) vault_row(c->list);
    lv_obj_update_layout(c->list);
    lv_obj_scroll_to_y(c->list, sy, LV_ANIM_OFF);
    ESP_LOGI(TAG, "list: %d contact(s) in %lld ms%s", n, (esp_timer_get_time() - t0) / 1000,
             ui_nav_rows_running(p) ? " (its rows were still coming in)" : "");
}

static void seg_changed(lv_event_t *e)
{
    ui_page_t *p = lv_event_get_user_data(e);
    chats_ctx_t *c = p->ctx;
    c->mode = s_mode = ui_segment_get(lv_event_get_current_target(e));
    lv_obj_scroll_to_y(c->list, 0, LV_ANIM_OFF);
    list_fill(p);
    ui_nav_rows_play(p, c->list);
}

/* A flick sends BEGIN and END twice, nested (the drag, then the throw):
 * the frame count runs from the first BEGIN to the last END */
static void scroll_ev(lv_event_t *e)
{
    static int depth;
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_SCROLL_BEGIN) {
        if (depth++ == 0) ui_fps_start();
    } else if (code == LV_EVENT_SCROLL_END && depth > 0) {
        if (--depth == 0) ui_fps_stop();
    }
}

/* A new list ends its rows' entrance at once (Phone 15c: the rows jumped
 * after an unlock): while they still come in, the refresh waits for the
 * timer's next turn */
static void refresh_cb(lv_timer_t *t)
{
    ui_page_t *p = lv_timer_get_user_data(t);
    chats_ctx_t *c = p->ctx;
    if (ui_nav_rows_running(p)) return;
    lv_timer_pause(t);
    if (!c->refresh_due) return;
    c->refresh_due = false;
    list_fill(p);
}

static void refresh_soon(chats_ctx_t *c)
{
    c->refresh_due = true;
    lv_timer_reset(c->refresh);
    lv_timer_resume(c->refresh);
}

static void chats_build(ui_page_t *p)
{
    chats_ctx_t *c = p->ctx;
    c->mode = s_mode;
    /* padding 28px 24px 0, gap 18 */
    lv_obj_t *col = ui_box(p->root);
    lv_obj_set_size(col, UI_W, UI_H - UI_DOCK_H);
    lv_obj_set_style_pad_top(col, 28, 0);
    lv_obj_set_style_pad_hor(col, 24, 0);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col, 18, 0);

    lv_obj_t *head = ui_box(col);
    lv_obj_set_size(head, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(head, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(head, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(head, 6, 0);
    lv_obj_t *h = ui_label(head, UI_F_SCREEN, UI_C_TEXT, 30, ui_str(S_CHATS));
    lv_obj_set_style_text_letter_space(h, 0, 0);
    lv_obj_t *st = ui_box(head);
    lv_obj_set_size(st, LV_SIZE_CONTENT, 16);
    lv_obj_set_flex_flow(st, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(st, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(st, 6, 0);
    ui_overflow(st, 8);            /* the dot's glow */
    c->dot = ui_box(st);
    lv_obj_set_size(c->dot, 7, 7);
    lv_obj_set_style_radius(c->dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(c->dot, LV_OPA_COVER, 0);
    lv_obj_set_style_shadow_color(c->dot, UI_COL(UI_C_ACC), 0);
    lv_obj_set_style_shadow_opa(c->dot, 204, 0);
    c->status = ui_label(st, UI_F_CAPTION, UI_C_TEXT_SECONDARY, 16, "");
    status_paint(c);

    const char *segs[3] = { ui_str(S_SEG_ALL), ui_str(S_SEG_CONTACTS), ui_str(S_VAULT) };
    c->seg = ui_segment(col, segs, 3, c->mode, seg_changed, p);
    lv_obj_set_width(c->seg, lv_pct(100));

    c->list = ui_box(col);
    lv_obj_set_width(c->list, lv_pct(100));
    lv_obj_set_flex_grow(c->list, 1);
    lv_obj_set_flex_flow(c->list, LV_FLEX_FLOW_COLUMN);
    ui_scroll_ver(c->list);
    lv_obj_add_event_cb(c->list, scroll_ev, LV_EVENT_SCROLL_BEGIN, NULL);
    lv_obj_add_event_cb(c->list, scroll_ev, LV_EVENT_SCROLL_END, NULL);
    list_fill(p);
    ui_nav_rows(p, c->list);

    c->refresh = lv_timer_create(refresh_cb, 250, p);
    lv_timer_pause(c->refresh);
}

static void chats_destroy(ui_page_t *p)
{
    chats_ctx_t *c = p->ctx;
    if (c->refresh) lv_timer_delete(c->refresh);
    c->refresh = NULL;
}

static void chats_shown(ui_page_t *p)
{
    if (!s_sheen_done) {
        s_sheen_done = true;
        ui_go_sheen();
    }
    /* the first time the list was just built; back from a conversation
     * counts and order may have changed */
    chats_ctx_t *c = p->ctx;
    if (!c->shown) {
        c->shown = true;
    } else if (ui_nav_rows_running(p)) {
        refresh_soon(c);
    } else {
        list_fill(p);
    }
}

static void chats_tick(ui_page_t *p)
{
    chats_ctx_t *c = p->ctx;
    if (ui_net_state() != c->net) status_paint(c);
}

static void chats_event(ui_page_t *p, const sg_event_t *e)
{
    chats_ctx_t *c = p->ctx;
    switch (e->type) {
    case SG_EVT_MESSAGE:
    case SG_EVT_DELIVERY_STATUS:
    case SG_EVT_CONNECT_SCANNED:
    case SG_EVT_CONNECT_NAME:
    case SG_EVT_CONNECT_DONE:
    case SG_EVT_LINK_DONE:
    case SG_EVT_SET_CONTACT:
    case SG_EVT_UPDATE_STATUS:
    case SG_EVT_CHATS_CHANGED:
        /* many events come in bursts: one refresh after them */
        refresh_soon(c);
        break;
    default:
        break;
    }
}

const ui_page_def_t ui_pg_chats = {
    .name = "chats",
    .build = chats_build,
    .destroy = chats_destroy,
    .shown = chats_shown,
    .tick = chats_tick,
    .event = chats_event,
    .ctx_size = sizeof(chats_ctx_t),
    .go = UI_GO_HOME,
};

/* ======================================================================
 * Menu.dc.html
 * ====================================================================*/

static void menu_profile(lv_event_t *e)
{
    (void)e;
    ui_page_t *n = ui_nav_find(&ui_pg_name);
    if (n && n->arg == 1) ui_nav_pop_to(&ui_pg_name);
    else ui_nav_push(&ui_pg_name, 1, UI_TR_PUSH);
}

/* Phone 17b: a page already in the stack (the menu opens over any page)
 * is gone back to, not opened a second time */
static bool tile_back(const ui_page_def_t *def)
{
    if (!ui_nav_find(def)) return false;
    ui_nav_pop_to(def);
    return true;
}

/* the tiles of GO pages open them as a circle from the tile */
static void tile_reveal(lv_event_t *e, const ui_page_def_t *def)
{
    if (tile_back(def)) return;
    lv_area_t a;
    lv_obj_get_coords(lv_event_get_current_target(e), &a);
    ui_nav_origin((a.x1 + a.x2) / 2, (a.y1 + a.y2) / 2);
    ui_nav_push(def, 0, UI_TR_REVEAL);
}

static void menu_link(lv_event_t *e)
{
    tile_reveal(e, &ui_pg_link);
}

static void menu_scan(lv_event_t *e)
{
    tile_reveal(e, &ui_pg_scan);
}

static void menu_settings(lv_event_t *e)
{
    (void)e;
    if (!tile_back(&ui_pg_settings)) ui_nav_push(&ui_pg_settings, 0, UI_TR_PUSH);
}

static void menu_vault(lv_event_t *e)
{
    (void)e;
    if (!tile_back(&ui_pg_vault)) ui_nav_push(&ui_pg_vault, 0, UI_TR_PUSH);
}

/* Phone 17b: the way from the menu to the chat list, from any page */
static void menu_chats(lv_event_t *e)
{
    (void)e;
    ui_nav_pop_to(&ui_pg_chats);
}

static lv_obj_t *tile(lv_obj_t *grid, const lv_image_dsc_t *icon, const char *label, lv_event_cb_t cb)
{
    /* 128 px high, radius 22, surface; icon 54 + 12 gap + 15/18 500 */
    lv_obj_t *t = ui_box(grid);
    lv_obj_set_size(t, (UI_W - 48 - 24) / 3, 128);
    lv_obj_set_style_radius(t, UI_RADIUS_CARD, 0);
    lv_obj_set_style_bg_color(t, UI_COL(UI_C_SURFACE), 0);
    lv_obj_set_style_bg_opa(t, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_hor(t, 6, 0);
    lv_obj_set_flex_flow(t, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(t, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(t, 12, 0);
    ui_overflow(t, 16);
    ui_style_pressable(t, UI_C_LINE);
    lv_obj_add_event_cb(t, cb, LV_EVENT_CLICKED, NULL);
    ui_icon(t, icon, 54);
    lv_obj_t *l = ui_label_center(t, UI_F_TILE, UI_C_TEXT, 18, lv_pct(100), label);
    (void)l;
    return t;
}

/* GoReference: the profile rises at 60 ms; the tiles at the delays of
 * their places in the reference's grid (one row of three: 180, 100,
 * 180 ms; the vault and, Phone 17b, the chats in the second row at
 * 260 ms); the hint fades in after 300 ms */
static void menu_build(ui_page_t *p)
{
    lv_obj_t *col = ui_box(p->root);
    lv_obj_set_size(col, UI_W, UI_H - UI_DOCK_H);
    lv_obj_set_style_pad_hor(col, 24, 0);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(col, 30, 0);

    lv_obj_t *prof = ui_box(col);
    lv_obj_set_size(prof, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(prof, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(prof, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(prof, 12, 0);
    ui_overflow(prof, 32);
    lv_obj_set_clickable(prof, true);
    lv_obj_add_event_cb(prof, menu_profile, LV_EVENT_CLICKED, NULL);
    char name[32];
    storage_get_display_name(name, sizeof(name));
    lv_obj_t *circle = ui_icon(prof, &ui_img_profile_92, 92);
    char ini[8];
    ui_initial_of(name, ini, sizeof(ini));
    lv_obj_t *il = ui_label(circle, &ui_font_sg_600_38, UI_C_ACC_LIGHT, 0, ini);
    lv_obj_center(il);
    lv_obj_t *names = ui_box(prof);
    lv_obj_set_size(names, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(names, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(names, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(names, 2, 0);
    lv_obj_t *nl = ui_label(names, UI_F_DISPLAY_S, UI_C_TEXT, 32, name);
    ui_label_one_line(nl);
    lv_obj_set_style_max_width(nl, UI_W - 48, 0);
    lv_obj_t *yp = ui_box(names);
    lv_obj_set_size(yp, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(yp, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(yp, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(yp, 4, 0);
    ui_label(yp, UI_F_LABEL_S, UI_C_ACC, 0, ui_str(S_YOUR_PROFILE));
    lv_obj_t *ch = lv_image_create(yp);
    lv_image_set_src(ch, &ui_img_chevron_gold);
    ui_nav_rise(p, prof, 60, UI_RISE_ITEM);

    /* the grid keeps the design's tile size; the incomplete row is centred */
    lv_obj_t *grid = ui_box(col);
    lv_obj_set_size(grid, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(grid, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_flex_align(grid, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(grid, 12, 0);
    lv_obj_set_style_pad_row(grid, 12, 0);
    ui_overflow(grid, 24);
    static const uint16_t delay[5] = { 180, 100, 180, 260, 260 };
    ui_nav_rise(p, tile(grid, &ui_img_lr_link_54, ui_str(S_TILE_LINK), menu_link), delay[0], UI_RISE_ITEM);
    ui_nav_rise(p, tile(grid, &ui_img_lr_scan_54, ui_str(S_TILE_SCAN), menu_scan), delay[1], UI_RISE_ITEM);
    ui_nav_rise(p, tile(grid, &ui_img_lr_settings_54, ui_str(S_TILE_SETTINGS), menu_settings), delay[2],
                UI_RISE_ITEM);
    ui_nav_rise(p, tile(grid, &ui_img_lr_vault_54, ui_str(S_VAULT), menu_vault), delay[3], UI_RISE_ITEM);
    ui_nav_rise(p, tile(grid, &ui_img_lr_chats_54, ui_str(S_TILE_CHATS), menu_chats), delay[4], UI_RISE_ITEM);

    /* the double tap only with the calculator on */
    ui_str_t hs = sg_profile_calc_enabled() ? S_GESTURE_HINT_CALC : S_GESTURE_HINT;
    lv_obj_t *hint = ui_label_center(col, UI_F_SMALL, UI_C_TEXT_SECONDARY, 19, UI_W - 48, ui_str(hs));
    ui_nav_rise(p, hint, 0, UI_RISE_HINT);
}

const ui_page_def_t ui_pg_menu = {
    .name = "menu",
    .build = menu_build,
    .go = UI_GO_HOME,
    .go_open = true,
};
