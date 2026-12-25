/**
 * SimpleGo - ui_chats.c
 * Main.dc.html (the chats with the GO dock) and Menu.dc.html (the GO
 * menu).
 *
 * Rows come from the core: names (sg_contact_name), state
 * (sg_contact_state), and the last message, time and unread count from
 * the chat summaries the core keeps in RAM (sg_chat_summary). Three
 * segments (Sascha, Phone 18 addendum 2): "Contacts" lists every contact,
 * by the last message or by name (Settings > Appearance); "Unread" only
 * those with messages not read yet, by the last message; "Vault" shows
 * VaultHome itself. The vault has no row among the chats.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_screens.h"
#include "widgets/ui_go.h"
#include "widgets/ui_emoji.h"
#include "ui_preview.h"
#include "ui_home.h"
#include "ui_apps.h"
#include "ui_dock.h"
#include "ui_spaces.h"
#include "ui_chat_menu.h"
#include "ui_msg_menu.h"
#include "sg_files.h"
#include "sg_profile.h"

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
 * the menu over the page, or closes it (and the scan screen) when it is
 * open. A page that is
 * already in the stack is gone back to instead of opened again (the menu,
 * search, link and scan), so the stack stays short. A double tap locks
 * (with the calculator on). */
void ui_go_gesture(ui_go_gesture_t gesture, int x, int y)
{
    ui_page_t *top = ui_nav_top();
    if (!top) return;
    /* Phone 24b: a menu out of the dock shows: GO is its X */
    if (ui_sheet_dock_gesture(gesture == UI_GO_TAP)) return;
    /* the chat menu shows: a GO tap puts it away */
    if (gesture == UI_GO_TAP && ui_chat_menu_close()) return;
    /* anything else takes the screen: without the long-press menus */
    ui_chat_menu_drop();
    if (!(top->go == UI_GO_CHAT && (gesture == UI_GO_TAP || gesture == UI_GO_HOLD))) ui_msg_menu_drop();
    if (gesture == UI_GO_DOUBLE) {
        /* the calculator lock: the Dock's key dock.double_tap (Phone 26;
         * nothing without the calculator) */
        ui_dock_double_tap();
        return;
    }
    /* Phone 19d: the Tor start screen: GO opens nothing (the Dock's
     * handles and the double tap still work) */
    if (top->def == &ui_pg_torstart) return;
    if (top->go == UI_GO_CHAT && (gesture == UI_GO_TAP || gesture == UI_GO_HOLD)) {
        /* a conversation: GO works its field (Phone 17) */
        ui_conv_go(top, gesture);
        return;
    }
    if (gesture == UI_GO_HOLD) {
        /* Phone 19e: held on the chat list: the security centre */
        if (top->def == &ui_pg_chats) ui_nav_push(&ui_pg_security, 0, UI_TR_BOARD);
        return;
    }
    if (gesture == UI_GO_TAP) {
        /* Template release 1, section 3: a GO tap anywhere leads home.
         * At home already (the chat list as it starts, nothing open over
         * it) the tap opens the GO menu as before, so its pages (profile,
         * settings) stay reachable. */
        if (top->def == &ui_pg_chats && ui_chats_at_home()) ui_nav_push(&ui_pg_menu, 0, UI_TR_STAGE);
        else ui_home();
        return;
    }
    if (top->go != UI_GO_HOME && top->go != UI_GO_CHAT) return;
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

static int sort_name(const void *a, const void *b)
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
        char words[2 * SG_CHAT_PREVIEW_MAX];
        strlcpy(words, out, sizeof(words));
        ui_preview_words(words, ui_str(S_SECRET), out, cap);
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
    /* Phone 19j: a secret is never shown in the list */
    int n = snprintf(out, cap, "%s", s->outgoing ? ui_str(S_YOU_PREFIX) : "");
    if (n >= 0 && (size_t)n < cap) ui_preview_words(s->preview, ui_str(S_SECRET), out + n, cap - (size_t)n);
}

/* a long press on a chat: its menu in the chat list (Phone 23), elsewhere
 * (search) Add to Space */
static void row_long(lv_event_t *e)
{
    lv_obj_t *row = lv_event_get_current_target(e);
    ui_page_t *top = ui_nav_top();
    if (ui_nav_busy() || !top) return;
    lv_indev_wait_release(lv_indev_active());
    int idx = (int)(intptr_t)lv_obj_get_user_data(row);
    if (top->def == &ui_pg_chats) ui_chat_menu_open(top, idx);
    else ui_spaces_add_chat_sheet(idx);
}

static void row_clicked(lv_event_t *e)
{
    lv_obj_t *row = lv_event_get_current_target(e);
    int idx = (int)(intptr_t)lv_obj_get_user_data(row);
    if (ui_nav_busy()) return;
    ui_nav_push(&ui_pg_conv, idx, UI_TR_PUSH);
}

/* One row of Main.dc.html (search: 76 px, initial 48); the main list's
 * (template release 1, section 8): 64 u, the 38 u avatar, the name
 * (16/22 u 600), the preview (14/20 u #9C9CA3), the time (12 u #9C9CA3)
 * and the 20 u gold badge, a soft line in the middle of the 8 u gap
 * above it (but the first) */
lv_obj_t *ui_chat_row(lv_obj_t *list, int idx, bool compact, bool with_time)
{
    sg_chat_summary_t s;
    bool have = sg_chat_summary(idx, &s);
    char name[40];
    ui_contact_name(idx, name, sizeof(name));
    bool tpl = !compact && with_time;

    bool first = lv_obj_get_child_count(list) == 0;
    lv_obj_t *r = ui_box(list);
    lv_obj_set_size(r, lv_pct(100), compact ? 76 : tpl ? 64 : 80);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(r, tpl ? 12 : UI_SPACE_4, 0);
    if (tpl) {
        lv_obj_set_style_radius(r, 12, 0);
        lv_obj_set_style_pad_hor(r, 4, 0);
        if (!first) {
            ui_overflow(r, 6);
            lv_obj_t *ln = ui_soft_line(r, 12 - 4, -5, UI_W - 48);
            lv_obj_set_ignore_layout(ln, true);
        }
    } else {
        lv_obj_set_style_border_side(r, LV_BORDER_SIDE_BOTTOM, 0);
        lv_obj_set_style_border_width(r, 1, 0);
        lv_obj_set_style_border_color(r, UI_COL(UI_C_LINE), 0);
    }
    ui_style_pressable(r, UI_C_SURFACE);
    lv_obj_set_user_data(r, (void *)(intptr_t)idx);
    lv_obj_add_event_cb(r, row_clicked, LV_EVENT_SHORT_CLICKED, NULL);
    lv_obj_add_event_cb(r, row_long, LV_EVENT_LONG_PRESSED, NULL);

    ui_initial(r, name, compact ? 48 : tpl ? 38 : 52, compact ? &ui_font_sg_600_19 : tpl ? &ui_font_sg_600_15 : &ui_font_sg_600_20);
    lv_obj_t *col = ui_box(r);
    lv_obj_set_flex_grow(col, 1);
    lv_obj_set_height(col, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col, compact ? 3 : tpl ? 0 : 4, 0);
    lv_obj_t *n = ui_label(col, tpl ? UI_F_ROW : UI_F_HEAD, UI_C_TEXT, 22, name);
    lv_obj_set_width(n, lv_pct(100));
    ui_label_one_line(n);
    char pv[SG_CHAT_PREVIEW_MAX + 16];
    bool accent;
    row_preview(idx, &s, have, pv, sizeof(pv), &accent);
    /* emoji as Fluent images (their text images made now, before the
     * rows move in) */
    char *disp = ui_emoji_display_dup(pv);
    lv_obj_t *t = ui_label(col, ui_emoji_font(tpl ? UI_F_SUB : UI_F_BODY_S), accent ? UI_C_WARNING : UI_C_TEXT_SECONDARY,
                           20, disp ? disp : pv);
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
        ui_label(right, tpl ? UI_F_CAPTION : UI_F_SMALL, UI_C_TEXT_SECONDARY, 0, tm);
        if (tpl) lv_obj_set_style_pad_row(right, 4, 0);
        if (s.unread) {
            int32_t bh = tpl ? 20 : 22;
            lv_obj_t *b = ui_box(right);
            lv_obj_set_size(b, LV_SIZE_CONTENT, bh);
            lv_obj_set_style_min_width(b, bh, 0);
            lv_obj_set_style_pad_hor(b, 6, 0);
            lv_obj_set_style_radius(b, bh / 2, 0);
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
    lv_obj_t *seg, *list;
    lv_obj_t *filter, *ftab[3], *fline[3];     /* a Space's filter row (section 8) */
    int mode;                   /* 0 contacts, 1 unread, 2 the vault */
    ui_vault_home_t *home;      /* the Vault tab's content */
    bool refresh_due;
    bool shown;                 /* shown once: the list was built for it */
    lv_timer_t *refresh;
} chats_ctx_t;

static bool s_sheen_done;
static int s_filter;            /* a Space's filter: 0 All, 1 Chats, 2 Files */

/* a file of a Space as a row: its icon, its name, its size */
static void file_open(lv_event_t *e)
{
    if (!ui_nav_busy()) ui_vault_open_item((uint32_t)(uintptr_t)lv_event_get_user_data(e));
}

static void file_row(lv_obj_t *list, uint32_t id)
{
    sg_files_node_t n;
    if (sg_files_get(id, &n) != SG_FILES_OK || n.folder) return;
    static const lv_image_dsc_t *const ic[SG_AREA_COUNT] = {
        [SG_AREA_PHOTOS] = &ui_img_c18_photo, [SG_AREA_NOTES] = &ui_img_c18_note, [SG_AREA_FILES] = &ui_img_c18_file,
        [SG_AREA_VOICE] = &ui_img_c18_mic, [SG_AREA_VIDEOS] = &ui_img_c18_video,
        [SG_AREA_DOCUMENTS] = &ui_img_c18_document, [SG_AREA_AUDIO] = &ui_img_c18_music,
    };
    lv_obj_t *r = ui_box(list);
    lv_obj_set_size(r, lv_pct(100), 64);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(r, 12, 0);
    ui_style_pressable(r, UI_C_SURFACE);
    lv_obj_set_clickable(r, true);
    lv_obj_add_event_cb(r, file_open, LV_EVENT_CLICKED, (void *)(uintptr_t)id);
    lv_obj_t *ring = ui_icon(r, &ui_img_ring40_on, 38);
    lv_obj_t *im = lv_image_create(ring);
    lv_image_set_src(im, ic[n.area < SG_AREA_COUNT ? n.area : SG_AREA_FILES]);
    lv_obj_center(im);
    lv_obj_t *col = ui_box(r);
    lv_obj_set_flex_grow(col, 1);
    lv_obj_set_height(col, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_t *nm = ui_label(col, UI_F_ROW, UI_C_TEXT, 22, n.name);
    lv_obj_set_width(nm, lv_pct(100));
    ui_label_one_line(nm);
    char sz[24];
    ui_size_text(n.size, sz, sizeof(sz));
    ui_label(col, UI_F_SUB, UI_C_TEXT_SECONDARY, 20, sz);
}

static void filter_paint(chats_ctx_t *c)
{
    int cur = ui_spaces_current();
    lv_obj_set_hidden(c->filter, cur < 0);
    if (cur < 0) return;
    ui_accent_t a;
    ui_accent_colours(ui_space_accent(cur), &a);
    for (int i = 0; i < 3; i++) {
        lv_obj_t *l = lv_obj_get_child(c->ftab[i], 0);
        lv_obj_set_style_text_color(l, UI_COL(i == s_filter ? UI_C_TEXT : UI_C_TEXT_SECONDARY), 0);
        lv_obj_set_style_bg_color(c->fline[i], UI_COL(a.base), 0);
        lv_obj_set_hidden(c->fline[i], i != s_filter);
    }
}

static void list_fill(ui_page_t *p);

/* a filter: the list slides like a panel (section 6), in the order All,
 * Chats, Files */
static int s_filter_next;

static void filter_change(ui_page_t *p)
{
    chats_ctx_t *c = p->ctx;
    s_filter = s_filter_next;
    filter_paint(c);
    lv_obj_scroll_to_y(c->list, 0, LV_ANIM_OFF);
    list_fill(p);
}

static void filter_clicked(lv_event_t *e)
{
    ui_page_t *p = ui_nav_find(&ui_pg_chats);
    int f = (int)(intptr_t)lv_event_get_user_data(e);
    if (!p || f == s_filter || ui_nav_busy()) return;
    s_filter_next = f;
    int16_t d = f > s_filter ? -UI_W : UI_W;
    const int16_t y0 = UI_HEAD_H + 44, y1 = UI_H - UI_DOCK_H;
    ui_band_t b[3];
    memset(b, 0, sizeof(b));
    b[0] = (ui_band_t){ .y0 = y0, .y1 = y1, .dx0 = 0, .dx1 = d, .clip0 = y0, .clip1 = y1, .curve = UI_BAND_PAGE };
    b[1] = (ui_band_t){ .y0 = y0, .y1 = y1, .dx0 = (int16_t)-d, .dx1 = 0, .clip0 = y0, .clip1 = y1, .from_new = true,
                        .curve = UI_BAND_PAGE };
    b[2] = (ui_band_t){ .y0 = 0, .y1 = y0, .clip0 = 0, .clip1 = y0, .from_new = true, .curve = UI_BAND_PAGE };
    ESP_LOGI(TAG, "a Space's filter: %d", f);  // log-ok: a filter number
    ui_nav_slide(p, filter_change, b, 3, NULL, NULL, NULL, 0, ui_ms(560));
}

/* the filter row under the header bar: All · Chats · Files, 44 u, with
 * dividers; the active one #F2F2F2 with a 2 u underline in the Space's
 * colour */
static void filter_build(chats_ctx_t *c, lv_obj_t *col)
{
    static const ui_str_t name[3] = { S_SP_ALL, S_SP_CHATS, S_SP_FILES };
    c->filter = ui_box(col);
    lv_obj_set_size(c->filter, lv_pct(100), 44);
    lv_obj_set_style_border_side(c->filter, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_width(c->filter, 1, 0);
    lv_obj_set_style_border_color(c->filter, UI_COL(UI_C_LINE), 0);
    int32_t w = (UI_W - 24) / 3;
    for (int i = 0; i < 3; i++) {
        lv_obj_t *t = ui_box(c->filter);
        c->ftab[i] = t;
        lv_obj_set_size(t, w, 44);
        lv_obj_set_pos(t, i * w, 0);
        lv_obj_set_clickable(t, true);
        lv_obj_add_event_cb(t, filter_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        lv_obj_t *l = ui_label(t, UI_F_LABEL_S, UI_C_TEXT_SECONDARY, 18, ui_str(name[i]));
        lv_obj_center(l);
        c->fline[i] = ui_box(t);
        lv_obj_set_size(c->fline[i], 40, 2);
        lv_obj_align(c->fline[i], LV_ALIGN_BOTTOM_MID, 0, 0);
        lv_obj_set_style_bg_opa(c->fline[i], LV_OPA_COVER, 0);
        if (i > 0) {
            lv_obj_t *d = ui_box(t);
            lv_obj_set_size(d, 1, 44 - 28);
            lv_obj_set_pos(d, 0, 14);
            lv_obj_set_style_bg_color(d, UI_COL(0x26262A), 0);
            lv_obj_set_style_bg_opa(d, LV_OPA_COVER, 0);
        }
    }
    filter_paint(c);
}

void ui_chats_view_changed(void)
{
    ui_page_t *p = ui_nav_find(&ui_pg_chats);
    if (!p || !p->ctx) return;
    chats_ctx_t *c = p->ctx;
    s_filter = 0;
    filter_paint(c);
    lv_obj_scroll_to_y(c->list, 0, LV_ANIM_OFF);
    list_fill(p);
}
static int s_mode;              /* the segment survives the page */

static void show_tab(ui_page_t *p, int mode);

static void show_tab(ui_page_t *p, int mode);

static void list_fill(ui_page_t *p)
{
    chats_ctx_t *c = p->ctx;
    int64_t t0 = esp_timer_get_time();
    int32_t sy = lv_obj_get_scroll_y(c->list);
    ui_vault_home_free(c->home);
    c->home = NULL;
    lv_obj_clean(c->list);
    lv_obj_set_style_pad_row(c->list, c->mode == 2 ? 12 : 8, 0);
    /* the vault page (Vault8-B): 16 px from the screen's edges; the
     * segment bar keeps its 24 */
    lv_obj_t *col = lv_obj_get_parent(c->list);
    lv_obj_set_style_pad_hor(col, c->mode == 2 ? 16 : 12, 0);
    if (c->mode == 2) {
        /* the Vault segment: VaultHome itself */
        c->home = ui_vault_home_build(c->list);
        lv_obj_update_layout(c->list);
        lv_obj_scroll_to_y(c->list, sy, LV_ANIM_OFF);
        return;
    }
    int space = ui_spaces_current();
    if (space >= 0 && s_filter == 2) {
        /* a Space's files */
        uint32_t ids[96];
        int nf = ui_space_files(space, ids, 96);
        for (int i = 0; i < LV_MIN(nf, 96); i++) file_row(c->list, ids[i]);
        if (nf == 0) {
            lv_obj_t *l = ui_label_center(c->list, UI_F_BODY, UI_C_TEXT_SECONDARY, 23, UI_W - 48, ui_str(S_SP_NO_FILES));
            lv_obj_set_style_pad_top(l, 48, 0);
        }
        lv_obj_update_layout(c->list);
        ESP_LOGI(TAG, "list (a Space's files): %d", nf);  // log-ok: a count
        return;
    }
    entry_t *e = lv_malloc(sizeof(entry_t) * SG_MAX_CONTACTS);
    if (!e) return;
    int n = 0;
    for (int i = 0; i < SG_MAX_CONTACTS; i++) {
        if (!sg_contact_is_active(i)) continue;
        if (space >= 0 && !ui_space_has_chat(space, i)) continue;
        sg_chat_summary_t s;
        bool has = sg_chat_summary(i, &s);
        if (c->mode == 1 && (!has || s.unread == 0)) continue;
        e[n].idx = i;
        e[n].ts = has ? s.timestamp : 0;
        ui_contact_name(i, e[n].name, sizeof(e[n].name));
        n++;
    }
    bool az = c->mode == 0 && ui_contacts_by_name();
    qsort(e, n, sizeof(entry_t), az ? sort_name : by_time);
    for (int i = 0; i < n; i++) ui_chat_row(c->list, e[i].idx, false, true);
    lv_free(e);
    if (space >= 0 && s_filter == 0) {
        /* All: the chats, then the files */
        uint32_t ids[96];
        int nf = ui_space_files(space, ids, 96);
        for (int i = 0; i < LV_MIN(nf, 96); i++) file_row(c->list, ids[i]);
        n += nf;
    }
    if (n == 0) {
        lv_obj_t *l = ui_label_center(c->list, UI_F_BODY, UI_C_TEXT_SECONDARY, 23, UI_W - 48,
                                      ui_str(space >= 0 ? S_SP_EMPTY : c->mode == 0 ? S_EMPTY_CHATS : S_EMPTY_UNREAD));
        lv_obj_set_style_pad_top(l, 48, 0);
        lv_obj_set_style_pad_bottom(l, 48, 0);
    }
    lv_obj_update_layout(c->list);
    lv_obj_scroll_to_y(c->list, sy, LV_ANIM_OFF);
    ESP_LOGI(TAG, "list (%s): %d contact(s) in %lld ms%s",
             c->mode == 1 ? "unread" : az ? "contacts A-Z" : "contacts by the last message", n,
             (esp_timer_get_time() - t0) / 1000,
             ui_nav_rows_running(p) ? " (its rows were still coming in)" : "");
}

static void show_tab(ui_page_t *p, int mode)
{
    chats_ctx_t *c = p->ctx;
    c->mode = s_mode = mode;
    lv_obj_scroll_to_y(c->list, 0, LV_ANIM_OFF);
    list_fill(p);
    ui_nav_rows_play(p, c->list);
}


/* the chat list as it starts: Messages, nothing open over it */
bool ui_chats_at_home(void)
{
    return s_mode == 0 && ui_home_at_rest();
}

void ui_home(void)
{
    ui_home_reset();
    ui_page_t *p = ui_nav_find(&ui_pg_chats);
    if (p && p->ctx && s_mode != 0) {
        chats_ctx_t *c = p->ctx;
        c->mode = s_mode = 0;
        lv_obj_scroll_to_y(c->list, 0, LV_ANIM_OFF);
        list_fill(p);
    }
    s_mode = 0;
    if (ui_nav_top() != p) ui_nav_pop_to(&ui_pg_chats);
}

void ui_chats_open_tab(int mode)
{
    if (mode < 0 || mode > 2) return;
    s_mode = mode;
    ui_page_t *p = ui_nav_find(&ui_pg_chats);
    if (p && p->ctx) {
        chats_ctx_t *c = p->ctx;
        if (c->mode != mode) {
            c->mode = mode;
            lv_obj_scroll_to_y(c->list, 0, LV_ANIM_OFF);
            list_fill(p);
        }
    }
    if (ui_nav_top() != p) ui_nav_pop_to(&ui_pg_chats);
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

void ui_chats_refresh(void)
{
    ui_page_t *p = ui_nav_find(&ui_pg_chats);
    if (p && p->ctx) refresh_soon(p->ctx);
}

static bool chats_back(ui_page_t *p)
{
    (void)p;
    return ui_chat_menu_close();
}

static void chats_build(ui_page_t *p)
{
    chats_ctx_t *c = p->ctx;
    c->mode = s_mode;
    /* Template release 1: the header bar (section 4) over the list; the
     * segments are gone (the views are Messages and the Spaces) */
    lv_obj_t *content = ui_home_build(p, p->root);
    lv_obj_t *col = ui_box(content);
    lv_obj_set_size(col, UI_W, lv_pct(100));
    lv_obj_set_style_pad_hor(col, 12, 0);
    lv_obj_set_style_pad_top(col, 4, 0);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    filter_build(c, col);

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
    ui_vault_home_free(c->home);
    c->home = NULL;
    ui_home_gone();
}

/* once a second while on top: the header's connection lines */
static void chats_tick(ui_page_t *p)
{
    (void)p;
    ui_home_status_sync();
}

static void chats_shown(ui_page_t *p)
{
    ui_home_shown();
    if (!s_sheen_done) {
        s_sheen_done = true;
        ui_go_sheen();
    }
    /* the first time the list was just built; back from a conversation
     * counts and order may have changed */
    chats_ctx_t *c = p->ctx;
    if (!c->shown) {
        c->shown = true;
    } else if (c->mode == 2 && !ui_vault_home_stale(c->home)) {
        /* back to the Vault tab: nothing changed there */
    } else if (ui_nav_rows_running(p)) {
        refresh_soon(c);
    } else {
        list_fill(p);
    }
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
        /* many events come in bursts: one refresh after them (not on the
         * Vault tab: it shows no chat) */
        if (c->mode != 2) refresh_soon(c);
        break;
    case SG_EVT_MSG_EXPIRED:
        /* Phone 18s: a disappearing message went: the chat's last line,
         * and on the Vault tab its counts */
        if (c->mode != 2) refresh_soon(c);
        else if (ui_nav_top() == p && !ui_nav_busy()) ui_nav_rebuild(p);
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
    .event = chats_event,
    .tick = chats_tick,
    .back = chats_back,
    .ctx_size = sizeof(chats_ctx_t),
    .go = UI_GO_HOME,
    .go_hold = true,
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

/* template release 1: the Vault is a level-2 page under the section row */
static void menu_vault(lv_event_t *e)
{
    (void)e;
    ui_home_open_section(UI_SEC_VAULT);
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
    /* template release 1: the Vault's tile only while its App is active
     * (Phone 26: while its section_entry hook is registered) */
    if (ui_apps_section(UI_SEC_VAULT))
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
