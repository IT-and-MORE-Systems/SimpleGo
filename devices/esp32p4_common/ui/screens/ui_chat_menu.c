/**
 * SimpleGo - ui_chat_menu.c
 * Phone 23: the menu of a long press on a chat (see ui_chat_menu.h). Since
 * Phone 24b it is the one menu component (ui_menu.c): the sheet of the chat
 * file menu with this chat's entries.
 *
 * An entry runs after the menu has gone down: what it opens (a sheet, a
 * page) then comes in over the plain list.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_chat_menu.h"
#include "ui_screens.h"
#include "ui_apps.h"
#include "ui_menu.h"
#include "ui_spaces.h"
#include "ui_home.h"
#include "simplego_core.h"

#include <stdio.h>
#include <string.h>
#include "esp_log.h"

static const char *TAG = "UI_MENU";

static struct {
    lv_obj_t *menu;
    int slot;
} s;

static void deleted(lv_event_t *e)
{
    if (lv_event_get_target_obj(e) == s.menu) s.menu = NULL;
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

static bool usable(int slot)
{
    return ui_nav_top() && sg_contact_is_active(slot);
}

static void do_space(void *u)
{
    int slot = (int)(intptr_t)u;
    if (usable(slot)) ui_spaces_add_chat_sheet(slot);
}

static void do_read(void *u)
{
    int slot = (int)(intptr_t)u;
    if (!usable(slot)) return;
    /* a history load marks the chat read, as opening it does */
    ESP_LOGI(TAG, "mark read [%d]", slot);
    smp_request_load_history(slot);
    ui_chats_refresh();
}

static void do_unread(void *u)
{
    int slot = (int)(intptr_t)u;
    if (!usable(slot)) return;
    /* the core marks it in the chat's file header; the list follows its event */
    ESP_LOGI(TAG, "mark unread [%d]", slot);
    if (!smp_request_mark_unread(slot)) ui_toast(ui_str(S_SC_FAILED));
}

static void do_info(void *u)
{
    int slot = (int)(intptr_t)u;
    if (usable(slot)) ui_nav_push(&ui_pg_contact, slot, UI_TR_PUSH);
}

static void do_verify(void *u)
{
    int slot = (int)(intptr_t)u;
    if (usable(slot)) ui_nav_push(&ui_pg_seccode, slot, UI_TR_PUSH);
}

static void do_clear(void *u)
{
    int slot = (int)(intptr_t)u;
    ui_page_t *p = ui_nav_top();
    if (!p || !usable(slot)) return;
    char name[40], t[80];
    ui_contact_name(slot, name, sizeof(name));
    snprintf(t, sizeof(t), ui_str(S_CLEAR_TITLE), name);
    lv_obj_t *sh = ui_sheet(p->root, &ui_img_lr_trash_56, t,
                            ui_str(ui_app_active(UI_APP_VAULT) ? S_CLEAR_TEXT : S_CLEAR_TEXT_NOV), ui_str(S_CLEAR), true,
                            clear_confirmed, u);
    ui_sheet_dim_closes(sh);
}

static void do_delete(void *u)
{
    int slot = (int)(intptr_t)u;
    ui_page_t *p = ui_nav_top();
    if (!p || !usable(slot)) return;
    char name[40], t[80];
    ui_contact_name(slot, name, sizeof(name));
    snprintf(t, sizeof(t), ui_str(S_DELETE_TITLE), name);
    lv_obj_t *sh = ui_sheet(p->root, &ui_img_lr_trash_56, t, ui_str(S_DELETE_TEXT), ui_str(S_DELETE), true,
                            delete_confirmed, u);
    ui_sheet_dim_closes(sh);
}

/* ---- the menu ---- */

bool ui_chat_menu_close(void)
{
    if (!s.menu || lv_obj_is_hidden(s.menu)) return false;
    ui_sheet_close(s.menu);
    return true;
}

void ui_chat_menu_drop(void)
{
    if (s.menu) lv_obj_delete(s.menu);
    s.menu = NULL;
}

void ui_chat_menu_open(ui_page_t *p, int slot)
{
    if (s.menu || ui_nav_busy() || ui_nav_top() != p || !sg_contact_is_active(slot)) return;
    s.slot = slot;
    void *u = (void *)(intptr_t)slot;
    char name[40], tm[24] = "";
    ui_contact_name(slot, name, sizeof(name));
    sg_chat_summary_t sum;
    bool have = sg_chat_summary(slot, &sum);
    if (have && sum.timestamp > 0) ui_time_list(sum.timestamp, tm, sizeof(tm));

    lv_obj_t *m = ui_menu(p->root, name, tm[0] ? tm : NULL);
    s.menu = m;
    lv_obj_add_event_cb(m, deleted, LV_EVENT_DELETE, NULL);
    ui_menu_item(m, &ui_img_lr_space_44, ui_str(S_SP_ADD_T), NULL, UI_MENU_CHEVRON, do_space, u);
    /* Phone 23c: unread or read, whichever the chat is not (a chat without
     * a message has neither); Mute stays out until the Phone has
     * notifications */
    if (have) {
        if (sum.unread) ui_menu_item(m, &ui_img_lr_read_44, ui_str(S_MENU_MARK_READ), NULL, 0, do_read, u);
        else ui_menu_item(m, &ui_img_lr_unread_44, ui_str(S_MENU_MARK_UNREAD), NULL, 0, do_unread, u);
    }
    ui_menu_item(m, &ui_img_lr_person_44, ui_str(S_MENU_CONTACT_INFO), NULL, UI_MENU_CHEVRON, do_info, u);
    ui_menu_item(m, &ui_img_lr_shield_check_44, ui_str(S_MENU_VERIFY), NULL, UI_MENU_CHEVRON, do_verify, u);
    ui_menu_group(m);
    ui_menu_item(m, &ui_img_lr_clear_44, ui_str(S_MENU_CLEAR), NULL, 0, do_clear, u);
    ui_menu_item(m, &ui_img_lr_trash_danger_44, ui_str(S_DELETE_CONTACT), NULL, UI_MENU_DANGER_ROW, do_delete, u);
    ESP_LOGI(TAG, "chat menu [%d]", slot);
}
