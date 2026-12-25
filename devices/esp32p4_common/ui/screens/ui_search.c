/**
 * SimpleGo - ui_search.c
 * Search.dc.html (push GO down): the keyboard opens with the page; the
 * results follow every key over contact names and the last message of
 * each chat (the chat summaries in RAM). A full history search comes in a
 * later step and is not claimed here.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_screens.h"
#include "widgets/ui_keyboard.h"
#include "ui_preview.h"

#include <string.h>
#include <stdio.h>
#include <ctype.h>

typedef struct {
    lv_obj_t *ta, *cap, *list, *kb;
    uint32_t hits;              /* which contacts the list shows (a hash) */
} search_ctx_t;

/* case-insensitive for ASCII and the Latin-1 letters (UTF-8 C3 xx) */
static void fold(const char *in, char *out, size_t cap)
{
    size_t n = 0;
    for (const unsigned char *s = (const unsigned char *)in; *s && n + 2 < cap; s++) {
        if (s[0] == 0xC3 && s[1] >= 0x80 && s[1] <= 0x9E && s[1] != 0x97) {
            out[n++] = (char)0xC3;
            out[n++] = (char)(s[1] + 0x20);
            s++;
        } else {
            out[n++] = (char)tolower(*s);
        }
    }
    out[n] = '\0';
}

static bool contains(const char *hay, const char *needle_folded)
{
    char h[SG_CHAT_PREVIEW_MAX + 48];
    fold(hay, h, sizeof(h));
    return strstr(h, needle_folded) != NULL;
}

static void results(ui_page_t *p)
{
    search_ctx_t *c = p->ctx;
    lv_obj_clean(c->list);
    char q[64];
    fold(lv_textarea_get_text(c->ta), q, sizeof(q));
    if (!q[0]) {
        c->hits = 0;
        lv_label_set_text(c->cap, "");
        lv_obj_set_hidden(c->cap, true);
        ui_label(c->list, UI_F_SUB, UI_C_TEXT_SECONDARY, 19, ui_str(S_SEARCH_HINT));
        return;
    }
    lv_obj_set_hidden(c->cap, false);
    int n = 0;
    uint32_t hits = 2166136261u;
    for (int i = 0; i < SG_MAX_CONTACTS; i++) {
        if (!sg_contact_is_active(i)) continue;
        char name[40];
        ui_contact_name(i, name, sizeof(name));
        sg_chat_summary_t s;
        bool hit = contains(name, q);
        if (!hit && sg_chat_summary(i, &s) && !(s.flags & HISTORY_FLAG_DELETED)) {
            /* an info record by its words, as the row shows it */
            char words[2 * SG_CHAT_PREVIEW_MAX], shown[2 * SG_CHAT_PREVIEW_MAX];
            const char *t = s.preview;
            if (ui_info_text(s.flags, s.preview, sizeof(s.preview), words, sizeof(words))) t = words;
            /* Phone 19j: a secret is its word, as the row shows it */
            ui_preview_words(t, ui_str(S_SECRET), shown, sizeof(shown));
            hit = contains(shown, q);
        }
        if (!hit) continue;
        ui_chat_row(c->list, i, true, false);
        hits = (hits ^ (uint32_t)i) * 16777619u;
        n++;
    }
    char cap[32];
    if (n == 0) snprintf(cap, sizeof(cap), "%s", ui_str(S_NO_RESULTS));
    else if (n == 1) snprintf(cap, sizeof(cap), "%s", ui_str(S_RESULTS_ONE));
    else snprintf(cap, sizeof(cap), ui_str(S_RESULTS_MANY), n);
    lv_label_set_text(c->cap, cap);
    /* other results: they come in row by row (the same ones stay still) */
    if (n > 0 && hits != c->hits) ui_nav_rows_play(p, c->list);
    c->hits = n > 0 ? hits : 0;
}

static void changed(lv_event_t *e)
{
    results(lv_event_get_user_data(e));
}

static void done(void *user)
{
    ui_page_t *p = user;
    search_ctx_t *c = p->ctx;
    /* Done closes the keyboard: the whole list is free to scroll */
    if (c->kb) {
        /* called from the keyboard's own key event */
        lv_obj_delete_async(c->kb);
        c->kb = NULL;
        lv_obj_set_height(lv_obj_get_parent(c->list), UI_H);
    }
}

static void field_tapped(lv_event_t *e)
{
    ui_page_t *p = lv_event_get_user_data(e);
    search_ctx_t *c = p->ctx;
    if (c->kb) return;
    lv_obj_set_height(lv_obj_get_parent(c->list), UI_H - UI_KB_H);
    c->kb = ui_kb_create(p->root, c->ta, S_KEY_DONE, false, done, p);
}

static void back(lv_event_t *e)
{
    (void)e;
    ui_nav_pop();
}

static void search_build(ui_page_t *p)
{
    search_ctx_t *c = p->ctx;
    /* top 470 px: padding 28px 24px 0, gap 16 */
    lv_obj_t *col = ui_box(p->root);
    lv_obj_set_size(col, UI_W, UI_H - UI_KB_H);
    lv_obj_set_style_pad_top(col, 28, 0);
    lv_obj_set_style_pad_hor(col, 24, 0);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col, 16, 0);

    lv_obj_t *head = ui_box(col);
    lv_obj_set_size(head, lv_pct(100), 30);
    lv_obj_t *h = ui_label(head, UI_F_SCREEN, UI_C_TEXT, 30, ui_str(S_SEARCH));
    lv_obj_center(h);
    /* not in the artboard: a way back without the keyboard's Done */
    ui_overflow(head, 0);               /* Back's 60 x 60 is taps too */
    lv_obj_t *b = ui_back_button(head, back, NULL);
    lv_obj_align(b, LV_ALIGN_LEFT_MID, -18, 0);

    /* field: 58 px, radius 14, 2 px gold, icon 22, 18 px text */
    lv_obj_t *f = ui_box(col);
    lv_obj_set_size(f, lv_pct(100), 58);
    lv_obj_set_style_radius(f, UI_RADIUS_TILE, 0);
    lv_obj_set_style_bg_color(f, UI_COL(UI_C_SURFACE), 0);
    lv_obj_set_style_bg_opa(f, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(f, 2, 0);
    lv_obj_set_style_border_color(f, UI_COL(UI_C_ACC), 0);
    lv_obj_set_style_pad_hor(f, 18, 0);
    lv_obj_set_flex_flow(f, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(f, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(f, 12, 0);
    lv_obj_set_clickable(f, true);
    lv_obj_add_event_cb(f, field_tapped, LV_EVENT_CLICKED, p);
    lv_obj_t *ic = lv_image_create(f);
    lv_image_set_src(ic, &ui_img_search);
    c->ta = lv_textarea_create(f);
    lv_obj_remove_style_all(c->ta);
    lv_obj_set_flex_grow(c->ta, 1);
    lv_obj_set_height(c->ta, LV_SIZE_CONTENT);
    lv_textarea_set_one_line(c->ta, true);
    lv_textarea_set_max_length(c->ta, 40);
    lv_obj_set_style_text_font(c->ta, &ui_font_inter_400_18, 0);
    lv_obj_set_style_text_color(c->ta, UI_COL(UI_C_TEXT), 0);
    lv_obj_set_style_border_side(c->ta, LV_BORDER_SIDE_LEFT, LV_PART_CURSOR);
    lv_obj_set_style_border_width(c->ta, 2, LV_PART_CURSOR);
    lv_obj_set_style_border_color(c->ta, UI_COL(UI_C_ACC), LV_PART_CURSOR);
    lv_obj_set_style_anim_duration(c->ta, 500, LV_PART_CURSOR);
    lv_obj_add_state(c->ta, LV_STATE_FOCUSED);
    lv_obj_add_event_cb(c->ta, changed, LV_EVENT_VALUE_CHANGED, p);
    lv_obj_add_event_cb(c->ta, field_tapped, LV_EVENT_CLICKED, p);

    c->cap = ui_cap(col, "");
    c->list = ui_box(col);
    lv_obj_set_width(c->list, lv_pct(100));
    lv_obj_set_flex_grow(c->list, 1);
    lv_obj_set_flex_flow(c->list, LV_FLEX_FLOW_COLUMN);
    ui_scroll_ver(c->list);
    c->kb = ui_kb_create(p->root, c->ta, S_KEY_DONE, false, done, p);
    /* opening with the circle: the parts rise in one after the other */
    ui_nav_rise(p, head, 80, UI_RISE_ITEM);
    ui_nav_rise(p, f, 120, UI_RISE_ITEM);
    ui_nav_rise(p, c->cap, 170, UI_RISE_ITEM);
    ui_nav_rise(p, c->list, 210, UI_RISE_ITEM);
    results(p);
}

static void search_event(ui_page_t *p, const sg_event_t *e)
{
    if (e->type == SG_EVT_MESSAGE || e->type == SG_EVT_CONNECT_DONE || e->type == SG_EVT_CONNECT_NAME) {
        results(p);
    }
}

const ui_page_def_t ui_pg_search = {
    .name = "search",
    .build = search_build,
    .event = search_event,
    .ctx_size = sizeof(search_ctx_t),
};
