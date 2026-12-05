/**
 * SimpleGo - ui_join.c
 * Join screen: the user types a SimpleX short link (one-time link or
 * address), the device fetches and verifies its link data and shows whose
 * it is; joining needs a second confirmation.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_join.h"
#include "ui_theme.h"
#include "ui_statusbar.h"
#include "ui_manager.h"
#include "simplego_core.h"     // the core's public API
#include "tdeck_keyboard.h"
#include "esp_log.h"
#include <stdio.h>
#include <string.h>

static const char *TAG = "UI_JOIN";

#define JOIN_LINK_MAX 1000

typedef enum {
    JOIN_ENTER = 0,      /* typing the link */
    JOIN_FETCHING,       /* the App Task fetches the link data */
    JOIN_PREVIEW,        /* "Join <name>?" */
    JOIN_JOINING,        /* sending our confirmation or request */
    JOIN_DONE,
} join_ui_state_t;

static lv_obj_t *s_screen = NULL;
static lv_obj_t *s_ta = NULL;
static lv_obj_t *s_status = NULL;
static lv_obj_t *s_action_lbl = NULL;
static lv_group_t *s_group = NULL;

/* kept while the screen is rebuilt (lock): state and the text shown */
static join_ui_state_t s_state = JOIN_ENTER;
static char s_status_text[128];
static bool s_status_error = false;

static void set_status(const char *text, bool error)
{
    snprintf(s_status_text, sizeof(s_status_text), "%s", text ? text : "");
    s_status_error = error;
    if (!s_status) return;
    lv_label_set_text(s_status, s_status_text);
    lv_obj_set_style_text_color(s_status, error ? UI_COLOR_ERROR : UI_COLOR_PRIMARY, 0);
}

static void update_action(void)
{
    if (!s_action_lbl) return;
    switch (s_state) {
    case JOIN_ENTER:    lv_label_set_text(s_action_lbl, "FETCH"); break;
    case JOIN_PREVIEW:  lv_label_set_text(s_action_lbl, "JOIN"); break;
    case JOIN_DONE:     lv_label_set_text(s_action_lbl, "OK"); break;
    default:            lv_label_set_text(s_action_lbl, "..."); break;
    }
}

static void release_keyboard(void)
{
    lv_indev_t *kb = tdeck_keyboard_get_indev();
    /* only if the keyboard is still ours: the next screen may own it already */
    if (kb && s_group && lv_indev_get_group(kb) == s_group) lv_indev_set_group(kb, NULL);
    if (s_group) {
        lv_group_delete(s_group);
        s_group = NULL;
    }
}

static void wipe_text(void)
{
    if (s_ta) lv_textarea_set_text(s_ta, "");
}

static void fetch(void)
{
    if (!s_ta || s_state != JOIN_ENTER) return;
    const char *text = lv_textarea_get_text(s_ta);
    if (!text || !text[0]) {
        set_status("Type a SimpleX link first", true);
        return;
    }
    if (smp_request_link_fetch(text) != 0) {
        set_status("Busy, try again", true);
        return;
    }
    s_state = JOIN_FETCHING;
    set_status("Fetching link...", false);
    update_action();
}

static void on_action(lv_event_t *e)
{
    (void)e;
    switch (s_state) {
    case JOIN_ENTER:
        fetch();
        break;
    case JOIN_PREVIEW:
        s_state = JOIN_JOINING;
        set_status("Joining...", false);
        update_action();
        smp_request_link_join();
        break;
    case JOIN_DONE:
        s_state = JOIN_ENTER;
        s_status_text[0] = '\0';
        release_keyboard();
        ui_manager_show_screen(UI_SCREEN_CONTACTS, LV_SCR_LOAD_ANIM_NONE);
        break;
    default:
        break;
    }
}

static void on_ready(lv_event_t *e)
{
    (void)e;
    if (s_state == JOIN_ENTER) fetch();
}

static void on_text_changed(lv_event_t *e)
{
    (void)e;
    /* editing the link after a preview or error starts over */
    if (s_state == JOIN_PREVIEW) {
        smp_request_link_cancel();
        s_state = JOIN_ENTER;
        update_action();
        set_status("", false);
    } else if (s_state == JOIN_ENTER && s_status_error) {
        set_status("", false);
    }
}

static void on_back(lv_event_t *e)
{
    (void)e;
    if (s_state == JOIN_PREVIEW) smp_request_link_cancel();
    if (s_state != JOIN_FETCHING && s_state != JOIN_JOINING) {
        s_state = JOIN_ENTER;
        s_status_text[0] = '\0';
    }
    wipe_text();
    release_keyboard();
    ui_manager_go_back();
}

lv_obj_t *ui_join_create(void)
{
    ESP_LOGI(TAG, "Creating join screen...");
    if (s_state == JOIN_DONE) {   /* a new join */
        s_state = JOIN_ENTER;
        s_status_text[0] = '\0';
        s_status_error = false;
    }
    s_screen = lv_obj_create(NULL);
    ui_theme_apply(s_screen);
    ui_statusbar_create(s_screen, "Join", NULL);

    lv_obj_t *hint = lv_label_create(s_screen);
    lv_label_set_text(hint, "SimpleX link (one-time link or address):");
    lv_obj_set_style_text_color(hint, UI_COLOR_TEXT_DIM, 0);
    lv_obj_set_style_text_font(hint, UI_FONT_SM, 0);
    lv_obj_set_pos(hint, 8, UI_STATUSBAR_HEIGHT + 4);

    s_ta = lv_textarea_create(s_screen);
    lv_obj_set_size(s_ta, UI_SCREEN_W - 16, 92);
    lv_obj_set_pos(s_ta, 8, UI_STATUSBAR_HEIGHT + 20);
    lv_textarea_set_one_line(s_ta, false);
    lv_textarea_set_placeholder_text(s_ta, "https://.../i#...  or  .../a#...");
    lv_textarea_set_max_length(s_ta, JOIN_LINK_MAX);
    lv_obj_set_style_bg_color(s_ta, lv_color_hex(0x000810), 0);
    lv_obj_set_style_bg_opa(s_ta, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(s_ta, UI_COLOR_PRIMARY, 0);
    lv_obj_set_style_border_width(s_ta, 1, 0);
    lv_obj_set_style_border_opa(s_ta, (lv_opa_t)60, 0);
    lv_obj_set_style_text_color(s_ta, UI_COLOR_TEXT_WHITE, 0);
    lv_obj_set_style_text_font(s_ta, UI_FONT_SM, 0);
    lv_obj_set_style_radius(s_ta, 4, 0);
    lv_obj_add_event_cb(s_ta, on_ready, LV_EVENT_READY, NULL);
    lv_obj_add_event_cb(s_ta, on_text_changed, LV_EVENT_VALUE_CHANGED, NULL);

    s_status = lv_label_create(s_screen);
    lv_obj_set_width(s_status, UI_SCREEN_W - 16);
    lv_label_set_long_mode(s_status, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(s_status, UI_FONT, 0);
    lv_obj_set_pos(s_status, 8, UI_STATUSBAR_HEIGHT + 118);
    set_status(s_status_text, s_status_error);

    ui_create_nav_bar(s_screen);
    lv_obj_t *back = ui_create_nav_btn(s_screen, "BACK", 0);
    lv_obj_add_event_cb(back, on_back, LV_EVENT_CLICKED, NULL);
    lv_obj_t *action = ui_create_nav_btn(s_screen, "FETCH", 3);
    s_action_lbl = lv_obj_get_child(action, 0);
    lv_obj_add_event_cb(action, on_action, LV_EVENT_CLICKED, NULL);
    update_action();

    lv_indev_t *kb = tdeck_keyboard_get_indev();
    if (kb) {
        s_group = lv_group_create();
        lv_group_add_obj(s_group, s_ta);
        lv_indev_set_group(kb, s_group);
        lv_group_focus_obj(s_ta);
        lv_obj_add_state(s_ta, LV_STATE_FOCUSED);
    }
    return s_screen;
}

void ui_join_show_preview(const char *name, char type)
{
    if (s_state != JOIN_FETCHING) {
        smp_request_link_cancel();   /* the user left meanwhile */
        return;
    }
    char msg[128];
    snprintf(msg, sizeof(msg), "%s %s\nJoin?", type == 'a' ? "Address of" : "One-time link of",
             name && name[0] ? name : "?");
    s_state = JOIN_PREVIEW;
    set_status(msg, false);
    update_action();
}

void ui_join_show_error(const char *msg)
{
    s_state = JOIN_ENTER;
    set_status(msg && msg[0] ? msg : "Failed", true);
    update_action();
}

void ui_join_show_done(const char *msg)
{
    s_state = JOIN_DONE;
    wipe_text();
    set_status(msg, false);
    update_action();
}

void ui_join_paste(const char *link)
{
    if (!s_ta || !link) return;
    if (s_state == JOIN_PREVIEW) smp_request_link_cancel();
    if (s_state == JOIN_FETCHING || s_state == JOIN_JOINING) return;
    s_state = JOIN_ENTER;
    lv_textarea_set_text(s_ta, link);
    fetch();
}

void ui_join_confirm(void)
{
    if (s_state == JOIN_PREVIEW) on_action(NULL);
}

void ui_join_cleanup(void)
{
    release_keyboard();
    s_screen = NULL;
    s_ta = NULL;
    s_status = NULL;
    s_action_lbl = NULL;
}
