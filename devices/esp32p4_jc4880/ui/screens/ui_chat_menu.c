/**
 * SimpleGo - ui_chat_menu.c
 * Phone 23: the menu of a long press on a chat (see ui_chat_menu.h). A
 * panel on the ground #121214 with a top line #1E1E21 and 20 u corners,
 * over the dimmed list, ending at the Dock. It opens and closes composed
 * (ui_nav_slide, the stage spring: the list dims or brightens, the panel
 * slides).
 *
 * An entry runs after the menu has gone down: what it opens (a sheet, a
 * page) then comes in over the plain list.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_chat_menu.h"
#include "ui_screens.h"
#include "ui_spaces.h"
#include "ui_spring.h"
#include "ui_home.h"
#include "widgets/ui_statusbar.h"
#include "simplego_core.h"

#include <stdio.h>
#include <string.h>
#include "esp_log.h"

static const char *TAG = "UI_MENU";

#define C_GROUND        0x121214
#define C_TOP_LINE      0x1E1E21
#define C_PRESSED       0x1A1A1D
#define C_HANDLE        0x3A3A3E
#define C_LABEL         0xE8E2CC
#define C_DELETE        0xF2645A
#define DIM_OPA         128         /* as the section row dims the list */
#define RADIUS          20
#define ROW_H           52
#define PAD_X           20

typedef enum { A_SPACE, A_READ, A_UNREAD, A_INFO, A_VERIFY, A_CLEAR, A_DELETE } action_t;

static struct {
    ui_page_t *page;
    lv_obj_t *bd, *pn;
    int slot;
    int16_t bottom;             /* the panel ends here: over the Dock and the status bar */
    int action;                 /* runs once the menu is down, -1 none */
    lv_timer_t *after;
} s = { .action = -1 };

static void deleted(lv_event_t *e)
{
    if (lv_event_get_target_obj(e) != s.bd) return;
    s.bd = s.pn = NULL;
    s.page = NULL;
}

/* ---- in and out ---- */

static void show_change(ui_page_t *p)
{
    (void)p;
    lv_obj_set_hidden(s.bd, false);
}

static void hide_change(ui_page_t *p)
{
    (void)p;
    lv_obj_set_hidden(s.bd, true);
}

static bool slide(bool in)
{
    const int16_t y1 = s.bottom;
    const int16_t top = (int16_t)lv_obj_get_y(s.pn);
    const int16_t d = y1 - top;
    ui_band_t b[2];
    memset(b, 0, sizeof(b));
    b[0] = (ui_band_t){ .y0 = 0, .y1 = UI_H - UI_DOCK_H, .clip0 = 0, .clip1 = UI_H - UI_DOCK_H,
                        .veil0 = in ? 0 : DIM_OPA, .veil1 = in ? DIM_OPA : 0, .from_new = !in, .curve = UI_BAND_STAGE };
    b[1] = (ui_band_t){ .y0 = top, .y1 = y1, .dy0 = in ? d : 0, .dy1 = in ? 0 : d, .clip0 = 0, .clip1 = y1,
                        .from_new = in, .curve = UI_BAND_STAGE };
    ui_home_fps(in ? "chat menu opens" : "chat menu closes", true);
    bool ok = ui_nav_slide(s.page, in ? show_change : hide_change, b, 2, NULL, NULL, NULL, 0,
                           ui_spring_ms(UI_SPRING_STAGE));
    if (!ok) ui_home_fps(NULL, false);
    return ok;
}

/* ---- the entries ---- */

static void delete_confirmed(void *user)
{
    int slot = (int)(intptr_t)user;
    ESP_LOGI(TAG, "delete contact [%d]", slot);
    sg_contact_delete(slot);
    ui_chats_refresh();
}

static void clear_confirmed(void *user)
{
    int slot = (int)(intptr_t)user;
    ESP_LOGI(TAG, "clear history [%d]", slot);
    if (smp_request_clear_history(slot)) ui_toast(ui_str(S_CLEARED));
    else ui_toast(ui_str(S_SC_FAILED));
}

static void act(int action, int slot)
{
    ui_page_t *p = ui_nav_top();
    if (!p || !sg_contact_is_active(slot)) return;
    switch (action) {
    case A_SPACE:
        ui_spaces_add_chat_sheet(slot);
        break;
    case A_READ:
        /* a history load marks the chat read, as opening it does */
        ESP_LOGI(TAG, "mark read [%d]", slot);
        smp_request_load_history(slot);
        ui_chats_refresh();
        break;
    case A_UNREAD:
        /* the core marks it in the chat's file header; the list follows its event */
        ESP_LOGI(TAG, "mark unread [%d]", slot);
        if (!smp_request_mark_unread(slot)) ui_toast(ui_str(S_SC_FAILED));
        break;
    case A_INFO:
        ui_nav_push(&ui_pg_contact, slot, UI_TR_PUSH);
        break;
    case A_VERIFY:
        ui_nav_push(&ui_pg_seccode, slot, UI_TR_PUSH);
        break;
    case A_CLEAR: {
        char name[40], t[80];
        ui_contact_name(slot, name, sizeof(name));
        snprintf(t, sizeof(t), ui_str(S_CLEAR_TITLE), name);
        lv_obj_t *sh = ui_sheet(p->root, &ui_img_lr_trash_56, t, ui_str(S_CLEAR_TEXT), ui_str(S_CLEAR), true,
                                clear_confirmed, (void *)(intptr_t)slot);
        ui_sheet_dim_closes(sh);
        break;
    }
    case A_DELETE: {
        char name[40], t[80];
        ui_contact_name(slot, name, sizeof(name));
        snprintf(t, sizeof(t), ui_str(S_DELETE_TITLE), name);
        lv_obj_t *sh = ui_sheet(p->root, &ui_img_lr_trash_56, t, ui_str(S_DELETE_TEXT), ui_str(S_DELETE), true,
                                delete_confirmed, (void *)(intptr_t)slot);
        ui_sheet_dim_closes(sh);
        break;
    }
    default:
        break;
    }
}

/* the menu's way down has ended */
static void after_cb(lv_timer_t *t)
{
    if (ui_nav_busy()) return;
    lv_timer_delete(t);
    s.after = NULL;
    ui_home_fps(NULL, false);
    int action = s.action, slot = s.slot;
    ui_page_t *p = s.page;
    s.action = -1;
    if (s.bd) lv_obj_delete(s.bd);
    if (action >= 0 && p && ui_nav_top() == p) act(action, slot);
}

static void opened_cb(lv_timer_t *t)
{
    if (ui_nav_busy()) return;
    lv_timer_delete(t);
    s.after = NULL;
    ui_home_fps(NULL, false);
}

static void down(int action)
{
    if (s.after) {
        lv_timer_delete(s.after);
        s.after = NULL;
    }
    ui_home_fps(NULL, false);
    s.action = action;
    ui_page_t *p = s.page;
    if (ui_nav_top() == p && !ui_nav_busy()) slide(false);
    else lv_obj_set_hidden(s.bd, true);
    s.page = p;
    s.after = lv_timer_create(after_cb, 30, NULL);
}

static bool shows(void)
{
    return s.bd && !lv_obj_is_hidden(s.bd);
}

bool ui_chat_menu_close(void)
{
    if (!shows() || ui_nav_top() != s.page) return false;
    down(-1);
    return true;
}

void ui_chat_menu_drop(void)
{
    if (!s.bd) return;
    if (s.after) lv_timer_delete(s.after);
    s.after = NULL;
    s.action = -1;
    ui_home_fps(NULL, false);
    lv_obj_delete(s.bd);
}

static void dim_tapped(lv_event_t *e)
{
    if (lv_event_get_target_obj(e) != s.bd || !shows()) return;     /* the panel's own taps */
    down(-1);
}

static void entry_tapped(lv_event_t *e)
{
    if (!shows() || ui_nav_busy()) return;
    down((int)(intptr_t)lv_event_get_user_data(e));
}

/* ---- the panel ---- */

static void line(lv_obj_t *pn)
{
    lv_obj_t *l = ui_box(pn);
    lv_obj_set_size(l, lv_pct(100), 1);
    lv_obj_set_style_bg_color(l, UI_COL(C_TOP_LINE), 0);
    lv_obj_set_style_bg_opa(l, LV_OPA_COVER, 0);
}

static void entry(lv_obj_t *pn, action_t a, const lv_image_dsc_t *icon, ui_str_t text, uint32_t color)
{
    lv_obj_t *r = ui_box(pn);
    lv_obj_set_size(r, lv_pct(100), ROW_H);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_left(r, PAD_X + 3, 0);
    lv_obj_set_style_pad_column(r, 15, 0);
    lv_obj_set_clickable(r, true);
    ui_style_pressable(r, C_PRESSED);
    lv_obj_add_event_cb(r, entry_tapped, LV_EVENT_CLICKED, (void *)(intptr_t)a);
    ui_icon(r, icon, 20);
    ui_label(r, UI_F_SUB, color, 20, ui_str(text));
}

static void header(lv_obj_t *pn, int slot)
{
    lv_obj_t *h = ui_box(pn);
    lv_obj_set_size(h, lv_pct(100), 64);
    lv_obj_set_flex_flow(h, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(h, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_hor(h, PAD_X - 4, 0);
    lv_obj_set_style_pad_column(h, 12, 0);
    char name[40];
    ui_contact_name(slot, name, sizeof(name));
    lv_obj_t *av = ui_initial(h, name, 42, &ui_font_sg_600_18);
    lv_obj_set_style_border_width(av, 2, 0);
    lv_obj_set_style_border_color(av, UI_COL(UI_C_ACC), 0);
    lv_obj_t *n = ui_label(h, UI_F_ROW, UI_C_TEXT, 22, name);
    lv_obj_set_flex_grow(n, 1);
    ui_label_one_line(n);
    sg_chat_summary_t sum;
    if (sg_chat_summary(slot, &sum) && sum.timestamp > 0) {
        char tm[24];
        ui_time_list(sum.timestamp, tm, sizeof(tm));
        ui_label(h, UI_F_CAPTION, UI_C_TEXT_SECONDARY, 0, tm);
    }
}

void ui_chat_menu_open(ui_page_t *p, int slot)
{
    if (s.bd || s.after || ui_nav_busy() || ui_nav_top() != p || !sg_contact_is_active(slot)) return;
    s.page = p;
    s.slot = slot;
    s.action = -1;

    lv_obj_t *bd = ui_box(p->root);
    s.bd = bd;
    lv_obj_set_ignore_layout(bd, true);
    s.bottom = (int16_t)(UI_H - UI_DOCK_H - ui_statusbar_over());
    lv_obj_set_size(bd, UI_W, s.bottom);
    lv_obj_set_pos(bd, 0, 0);
    lv_obj_set_style_bg_color(bd, UI_COL(UI_C_DIM), 0);
    lv_obj_set_style_bg_opa(bd, DIM_OPA, 0);
    lv_obj_set_clickable(bd, true);
    lv_obj_add_event_cb(bd, dim_tapped, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(bd, deleted, LV_EVENT_DELETE, NULL);

    /* its lower corners are below the backdrop's edge, which clips them */
    lv_obj_t *pn = ui_box(bd);
    s.pn = pn;
    lv_obj_set_size(pn, UI_W, LV_SIZE_CONTENT);
    lv_obj_set_style_radius(pn, RADIUS, 0);
    lv_obj_set_style_bg_color(pn, UI_COL(C_GROUND), 0);
    lv_obj_set_style_bg_opa(pn, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(pn, 1, 0);
    lv_obj_set_style_border_color(pn, UI_COL(C_TOP_LINE), 0);
    lv_obj_set_style_pad_bottom(pn, 8 + RADIUS, 0);
    lv_obj_set_flex_flow(pn, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(pn, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_clickable(pn, true);

    lv_obj_t *top = ui_box(pn);
    lv_obj_set_size(top, lv_pct(100), 16);
    lv_obj_t *g = ui_box(top);
    lv_obj_set_size(g, 36, 4);
    lv_obj_align(g, LV_ALIGN_TOP_MID, 0, 8);
    lv_obj_set_style_radius(g, 2, 0);
    lv_obj_set_style_bg_color(g, UI_COL(C_HANDLE), 0);
    lv_obj_set_style_bg_opa(g, LV_OPA_COVER, 0);

    header(pn, slot);
    line(pn);
    entry(pn, A_SPACE, &ui_img_m20_space, S_SP_ADD_T, C_LABEL);
    /* Phone 23c: unread or read, whichever the chat is not (a chat without
     * a message has neither); Mute stays out until the Phone has
     * notifications */
    sg_chat_summary_t sum;
    if (sg_chat_summary(slot, &sum)) {
        if (sum.unread) entry(pn, A_READ, &ui_img_m20_read, S_MENU_MARK_READ, C_LABEL);
        else entry(pn, A_UNREAD, &ui_img_m20_unread, S_MENU_MARK_UNREAD, C_LABEL);
    }
    entry(pn, A_INFO, &ui_img_m20_person, S_MENU_CONTACT_INFO, C_LABEL);
    entry(pn, A_VERIFY, &ui_img_m20_verify, S_MENU_VERIFY, C_LABEL);
    line(pn);
    entry(pn, A_CLEAR, &ui_img_m20_clear, S_MENU_CLEAR, C_LABEL);
    entry(pn, A_DELETE, &ui_img_m20_trash, S_DELETE_CONTACT, C_DELETE);

    lv_obj_update_layout(bd);
    lv_obj_set_y(pn, s.bottom - lv_obj_get_height(pn) + RADIUS);
    lv_obj_update_layout(bd);
    lv_obj_set_hidden(bd, true);
    ESP_LOGI(TAG, "chat menu [%d]", slot);
    if (!slide(true)) {
        lv_obj_set_hidden(bd, false);
        return;
    }
    s.after = lv_timer_create(opened_cb, 30, NULL);
}
