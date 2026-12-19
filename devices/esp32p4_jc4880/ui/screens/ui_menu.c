/**
 * SimpleGo - ui_menu.c
 * Phone 24b: the one component of every context menu (see ui_menu.h). It is
 * the chat file menu's sheet (ui_sheet) with its card rows, made once.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_menu.h"

/* Phone 24b: a smaller ring, the same distance round it (top, bottom, left, right) */
#define MENU_RING   34
#define MENU_PAD    12

typedef struct {
    lv_obj_t *menu;
    ui_sheet_cb_t cb;
    void *user;
} item_t;

/* what the entry does runs when the sheet's way down has ended: a sheet or a
 * page it opens then comes in over the plain page, in its own motion */
typedef struct {
    ui_sheet_cb_t cb;
    void *user;
    int ticks;
} run_t;

static void run_tick(lv_timer_t *t)
{
    run_t *r = lv_timer_get_user_data(t);
    if (ui_nav_busy() && ++r->ticks < 60) return;
    ui_sheet_cb_t cb = r->cb;
    void *user = r->user;
    lv_free(r);
    lv_timer_delete(t);
    cb(user);
}

void ui_menu_after(ui_sheet_cb_t cb, void *user)
{
    if (!cb) return;
    run_t *r = lv_malloc_zeroed(sizeof(*r));
    if (!r) {
        cb(user);
        return;
    }
    r->cb = cb;
    r->user = user;
    lv_timer_create(run_tick, 30, r);
}

static void item_clicked(lv_event_t *e)
{
    item_t *it = lv_event_get_user_data(e);
    ui_sheet_cb_t cb = it->cb;
    void *user = it->user;
    lv_obj_t *menu = it->menu;
    ui_sheet_close(menu);
    ui_menu_after(cb, user);
}

static void item_deleted(lv_event_t *e)
{
    lv_free(lv_event_get_user_data(e));
}

/* the sheet's panel: the backdrop's first child */
static lv_obj_t *panel_of(lv_obj_t *menu)
{
    return ui_sheet_panel(menu);
}

/* the open card of a menu: the last child before Cancel when it is a card
 * made by ui_menu_group (marked by its user data) */
#define CARD_MARK ((void *)0x24B)

static lv_obj_t *open_card(lv_obj_t *menu, bool fresh)
{
    lv_obj_t *pn = panel_of(menu);
    uint32_t n = lv_obj_get_child_count(pn);
    if (!fresh && n >= 2) {
        lv_obj_t *c = lv_obj_get_child(pn, (int32_t)n - 2);
        if (lv_obj_get_user_data(c) == CARD_MARK) return c;
    }
    lv_obj_t *card = ui_card(pn);
    lv_obj_set_user_data(card, CARD_MARK);
    lv_obj_set_width(card, lv_pct(100));
    lv_obj_move_to_index(card, (int32_t)lv_obj_get_child_count(pn) - 2);       /* before Cancel */
    return card;
}

lv_obj_t *ui_menu(lv_obj_t *page_root, const char *title, const char *sub)
{
    lv_obj_t *s = ui_sheet(page_root, NULL, title ? title : "", sub, NULL, false, NULL, NULL);
    ui_sheet_dim_closes(s);
    ui_page_t *pg = ui_nav_page_of(page_root);
    if (pg && ui_nav_dock_top(pg) < UI_H) ui_sheet_dock(s);       /* out of the dock, GO is the X */
    if (!title) ui_sheet_hide_title(s);
    if (!sub) ui_sheet_hide_text(s);
    return s;
}

void ui_menu_group(lv_obj_t *menu)
{
    open_card(menu, true);
}

lv_obj_t *ui_menu_card(lv_obj_t *menu)
{
    lv_obj_t *c = open_card(menu, true);
    lv_obj_set_user_data(c, NULL);      /* its own content: no entry goes into it */
    return c;
}

lv_obj_t *ui_menu_item(lv_obj_t *menu, const lv_image_dsc_t *icon, const char *title, const char *sub,
                       unsigned flags, ui_sheet_cb_t cb, void *user)
{
    bool danger = flags & UI_MENU_DANGER_ROW;
    lv_obj_t *card = open_card(menu, false);
    bool first = lv_obj_get_child_count(card) == 0;
    lv_obj_t *r = ui_box(card);
    lv_obj_set_size(r, lv_pct(100), LV_SIZE_CONTENT);
    /* the same air on all four sides of the ring and the text */
    lv_obj_set_style_pad_all(r, MENU_PAD, 0);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(r, 14, 0);
    lv_obj_set_clickable(r, true);
    ui_style_pressable(r, UI_C_LINE);
    ui_overflow(r, 16);
    if (!first) {
        lv_obj_set_style_border_side(r, LV_BORDER_SIDE_TOP, 0);
        lv_obj_set_style_border_width(r, 1, 0);
        lv_obj_set_style_border_color(r, UI_COL(UI_C_LINE), 0);
    }
    item_t *it = lv_malloc_zeroed(sizeof(*it));
    if (it) {
        it->menu = menu;
        it->cb = cb;
        it->user = user;
        lv_obj_add_event_cb(r, item_clicked, LV_EVENT_CLICKED, it);
        lv_obj_add_event_cb(r, item_deleted, LV_EVENT_DELETE, it);
    }
    if (icon) ui_icon(r, icon, MENU_RING);
    lv_obj_t *col = ui_box(r);
    lv_obj_set_flex_grow(col, 1);
    lv_obj_set_height(col, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col, 3, 0);
    lv_obj_t *t = ui_label(col, UI_F_ROW, danger ? UI_MENU_DANGER : UI_C_TEXT, 22, title);
    lv_obj_set_width(t, lv_pct(100));
    lv_label_set_long_mode(t, LV_LABEL_LONG_MODE_DOTS);
    if (sub) {
        lv_obj_t *s = ui_label(col, UI_F_SUB, UI_C_TEXT_SECONDARY, 19, sub);
        ui_meta(s);
        lv_obj_set_width(s, lv_pct(100));
        lv_label_set_long_mode(s, LV_LABEL_LONG_MODE_DOTS);
    }
    if (flags & UI_MENU_CHEVRON) lv_image_set_src(lv_image_create(r), &ui_img_chevron_row);
    return r;
}

void ui_menu_no_cancel(lv_obj_t *menu)
{
    ui_sheet_hide_cancel(menu);
}
