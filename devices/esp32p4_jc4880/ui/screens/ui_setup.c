/**
 * SimpleGo - ui_setup.c
 * First start: Setup1Welcome, Setup2Name, Setup3Wifi, Setup3bPassword.
 *
 * The flow has five steps: welcome, name, Wi-Fi here, then how the
 * device opens (Setup4Lock) and the calculation (Setup4bConfirm) in
 * ui_calc_pages.c. The name is the core's
 * profile name (storage_set_display_name). The Wi-Fi list is a real scan
 * through the ESP32-C6; the network that connects is stored in NVS by
 * p4_wifi. The name page also changes the name later (from the menu),
 * the Wi-Fi pages also serve Settings.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_screens.h"
#include "widgets/ui_keyboard.h"
#include "widgets/ui_go.h"

#include <string.h>
#include <stdio.h>
#include "esp_log.h"
#include "sodium.h"

static const char *TAG = "UI_SETUP";

#define SETUP_STEPS     6       /* Phone 17: the colour after the name */
#define SCAN_MAX        24

/* ======================================================================
 * shared
 * ====================================================================*/

static lv_obj_t *flow_column(lv_obj_t *root, int pad_hor, int gap, bool glow)
{
    if (glow) ui_setup_glow(root, false);
    lv_obj_t *c = ui_box(root);
    lv_obj_set_size(c, UI_W, UI_H);
    /* padding 0 X 170px: the plate and the dots below */
    lv_obj_set_style_pad_hor(c, pad_hor, 0);
    lv_obj_set_style_pad_bottom(c, 170, 0);
    lv_obj_set_flex_flow(c, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(c, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(c, gap, 0);
    return c;
}

static lv_obj_t *title(lv_obj_t *parent, const char *text)
{
    /* .h: Space Grotesk 600, 30/36, centred */
    return ui_label_center(parent, UI_F_DISPLAY, UI_C_TEXT, 36, UI_W - 48, text);
}

static lv_obj_t *body(lv_obj_t *parent, const char *text)
{
    /* .t: 16/23, secondary, centred */
    return ui_label_center(parent, UI_F_BODY, UI_C_TEXT_SECONDARY, 23, UI_W - 32, text);
}

ui_str_t ui_wifi_signal_str(int8_t rssi)
{
    if (rssi >= -60) return S_SIGNAL_STRONG;
    if (rssi >= -72) return S_SIGNAL_MEDIUM;
    return S_SIGNAL_WEAK;
}

/* A pill input field (60 px, 2 px gold border, surface) with a textarea */
static lv_obj_t *pill_field(lv_obj_t *parent, lv_obj_t **ta_out, const lv_font_t *font, int pad_l, int pad_r)
{
    lv_obj_t *f = ui_box(parent);
    lv_obj_set_size(f, lv_pct(100), 60);
    lv_obj_set_style_radius(f, UI_RADIUS_PILL, 0);
    lv_obj_set_style_bg_color(f, UI_COL(UI_C_SURFACE), 0);
    lv_obj_set_style_bg_opa(f, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(f, 2, 0);
    lv_obj_set_style_border_color(f, UI_COL(UI_C_ACC), 0);
    lv_obj_set_style_pad_left(f, pad_l, 0);
    lv_obj_set_style_pad_right(f, pad_r, 0);
    lv_obj_set_flex_flow(f, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(f, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_clickable(f, true);

    lv_obj_t *ta = lv_textarea_create(f);
    lv_obj_remove_style_all(ta);
    lv_obj_set_flex_grow(ta, 1);
    lv_obj_set_height(ta, LV_SIZE_CONTENT);
    lv_textarea_set_one_line(ta, true);
    lv_obj_set_style_text_font(ta, font, 0);
    lv_obj_set_style_text_color(ta, UI_COL(UI_C_TEXT), 0);
    lv_obj_set_style_text_color(ta, UI_COL(UI_C_TEXT_SECONDARY), LV_PART_TEXTAREA_PLACEHOLDER);
    /* the caret: 2 px gold bar */
    lv_obj_set_style_border_side(ta, LV_BORDER_SIDE_LEFT, LV_PART_CURSOR);
    lv_obj_set_style_border_width(ta, 2, LV_PART_CURSOR);
    lv_obj_set_style_border_color(ta, UI_COL(UI_C_ACC), LV_PART_CURSOR);
    lv_obj_set_style_anim_duration(ta, 500, LV_PART_CURSOR);
    lv_obj_add_state(ta, LV_STATE_FOCUSED);
    lv_obj_set_scroll_on_focus(ta, false);
    *ta_out = ta;
    return f;
}

/* ======================================================================
 * Setup1Welcome
 * ====================================================================*/

static void lang_async(void *arg)
{
    (void)arg;
    ui_nav_rebuild_all();
}

static void welcome_lang(lv_event_t *e)
{
    lv_obj_t *seg = lv_event_get_current_target(e);
    ui_lang_set(ui_segment_get(seg) == 1 ? UI_LANG_DE : UI_LANG_EN);
    lv_async_call(lang_async, NULL);
}

static void welcome_next(lv_event_t *e)
{
    (void)e;
    ui_nav_push(&ui_pg_name, 0, UI_TR_PUSH);
}

static void welcome_build(ui_page_t *p)
{
    lv_obj_t *c = flow_column(p->root, 32, 22, true);
    ui_nav_rows(p, c);
    ui_icon(c, &ui_img_mark_glow, 168);
    lv_obj_t *gap = ui_box(c);
    lv_obj_set_size(gap, 1, 4);
    title(c, ui_str(S_WELCOME_TITLE));
    body(c, ui_str(S_WELCOME_TEXT));
    static const char *langs[2] = { "English", "Deutsch" };
    lv_obj_t *seg = ui_segment(c, langs, 2, ui_lang() == UI_LANG_DE ? 1 : 0, welcome_lang, NULL);
    lv_obj_set_width(seg, 280);
    ui_step_dots(p->root, SETUP_STEPS, 0);
    lv_obj_t *plate = ui_plate(p->root, ui_str(S_SET_UP), welcome_next, NULL);
    ui_plate_arrow(plate);
    ui_nav_plate(p, plate);
}

const ui_page_def_t ui_pg_welcome = {
    .name = "welcome",
    .build = welcome_build,
};

/* ======================================================================
 * Setup2Name
 * ====================================================================*/

typedef struct {
    lv_obj_t *col, *ta, *initial, *plate, *dots, *kb, *text;
} name_ctx_t;

static void name_save_and_go(ui_page_t *p)
{
    name_ctx_t *c = p->ctx;
    char name[64];
    snprintf(name, sizeof(name), "%s", lv_textarea_get_text(c->ta));
    /* trim spaces at both ends */
    char *s = name;
    while (*s == ' ') s++;
    size_t n = strlen(s);
    while (n && s[n - 1] == ' ') s[--n] = '\0';
    if (!n) return;
    if (storage_set_display_name(s) != ESP_OK) {
        ESP_LOGW(TAG, "profile name refused");
        return;
    }
    ESP_LOGI(TAG, "profile name stored (%u bytes)", (unsigned)n);
    if (p->arg == 1) {
        ui_nav_pop();
    } else {
        ui_nav_push(&ui_pg_colour, 0, UI_TR_PUSH);
    }
}

static void name_plate(lv_event_t *e)
{
    name_save_and_go(lv_event_get_user_data(e));
}

static void name_kb_action(void *user)
{
    name_save_and_go(user);
}

static void name_changed(lv_event_t *e)
{
    ui_page_t *p = lv_event_get_user_data(e);
    name_ctx_t *c = p->ctx;
    const char *t = lv_textarea_get_text(c->ta);
    /* the core keeps 31 bytes: cut at a whole character */
    while (strlen(t) > 31) {
        lv_textarea_delete_char(c->ta);
        t = lv_textarea_get_text(c->ta);
    }
    bool any = false;
    for (const char *q = t; *q; q++) {
        if (*q != ' ') any = true;
    }
    char ini[8];
    ui_initial_of(any ? t : "", ini, sizeof(ini));
    lv_label_set_text(lv_obj_get_child(c->initial, 1), any ? ini : "");
    ui_plate_set_enabled(c->plate, any);
    if (c->kb) ui_kb_set_action_enabled(c->kb, any);
}

/* quotes and backslashes cannot be in the profile name (Phone 08) */
static void name_insert(lv_event_t *e)
{
    const char *txt = lv_event_get_param(e);
    if (txt && (strchr(txt, '"') || strchr(txt, '\\'))) {
        lv_textarea_set_insert_replace(lv_event_get_current_target(e), "");
    }
}

static void name_open_kb(lv_event_t *e)
{
    ui_page_t *p = lv_event_get_user_data(e);
    name_ctx_t *c = p->ctx;
    if (c->kb) return;
    c->kb = ui_kb_create(p->root, c->ta, p->arg == 1 ? S_KEY_DONE : S_CONTINUE, true, name_kb_action, p);
    const char *t = lv_textarea_get_text(c->ta);
    ui_kb_set_action_enabled(c->kb, t && t[0]);
    /* the content moves up into the 500 px above the keyboard (396 above
     * the keyboard over the dock) */
    if (p->arg == 1) lv_obj_align(c->kb, LV_ALIGN_BOTTOM_MID, 0, -UI_DOCK_H);
    lv_obj_set_height(c->col, UI_H - UI_KB_H - (p->arg == 1 ? UI_DOCK_H : 0));
    lv_obj_set_style_pad_bottom(c->col, 0, 0);
    lv_obj_set_style_pad_top(c->col, p->arg == 1 ? 16 : 0, 0);
    lv_obj_set_hidden(c->plate, true);
    if (c->dots) lv_obj_set_hidden(c->dots, true);
    lv_obj_set_hidden(c->text, true);
}

static void name_build(ui_page_t *p)
{
    name_ctx_t *c = p->ctx;
    c->col = flow_column(p->root, 32, 22, true);
    ui_nav_rows(p, c->col);
    lv_obj_set_flex_align(c->col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    char cur[32];
    storage_get_display_name(cur, sizeof(cur));
    const char *start = (p->arg == 1 || storage_has_display_name()) ? cur : "";

    /* the initial circle: 104 px, 2.5 px ring, glow 0 0 26px .3, SG 44 */
    c->initial = ui_icon(c->col, &ui_img_profile_104, 104);
    char ini[8];
    ui_initial_of(start, ini, sizeof(ini));
    lv_obj_t *l = ui_label(c->initial, &ui_font_sg_600_44, UI_C_ACC_LIGHT, 0, start[0] ? ini : "");
    lv_obj_center(l);
    title(c->col, ui_str(S_NAME_TITLE));
    c->text = body(c->col, ui_str(S_NAME_TEXT));
    lv_obj_t *f = pill_field(c->col, &c->ta, &ui_font_inter_400_19, 22, 22);
    lv_textarea_set_placeholder_text(c->ta, ui_str(S_NAME_HINT));
    lv_obj_set_style_text_align(c->ta, LV_TEXT_ALIGN_CENTER, 0);
    lv_textarea_set_text(c->ta, start);
    lv_obj_add_event_cb(c->ta, name_changed, LV_EVENT_VALUE_CHANGED, p);
    lv_obj_add_event_cb(c->ta, name_insert, LV_EVENT_INSERT, p);
    lv_obj_add_event_cb(f, name_open_kb, LV_EVENT_CLICKED, p);
    lv_obj_add_event_cb(c->ta, name_open_kb, LV_EVENT_CLICKED, p);

    if (p->arg == 1) {
        /* from the menu: above the dock, Back in it */
        p->go = UI_GO_HOME;
        lv_obj_set_height(c->col, UI_H - UI_DOCK_H);
        lv_obj_set_style_pad_bottom(c->col, UI_PLATE_BAND, 0);
        c->plate = ui_plate(p->root, ui_str(S_KEY_DONE), name_plate, p);
        ui_above_dock(c->plate, LV_ALIGN_BOTTOM_MID, 0);
    } else {
        c->dots = ui_step_dots(p->root, SETUP_STEPS, 1);
        c->plate = ui_plate(p->root, ui_str(S_CONTINUE), name_plate, p);
        ui_plate_arrow(c->plate);
        ui_nav_plate(p, c->plate);
    }
    ui_plate_set_enabled(c->plate, start[0] != '\0');
}

const ui_page_def_t ui_pg_name = {
    .name = "name",
    .build = name_build,
    .ctx_size = sizeof(name_ctx_t),
};

/* ======================================================================
 * Setup2bColour (Phone 17): the accent colour, gold first
 * ====================================================================*/

typedef struct {
    lv_obj_t *grid;
} colour_ctx_t;

static void colour_pick(lv_event_t *e)
{
    ui_appear_pick(ui_accent_grid_index(e));
}

static void colour_next(lv_event_t *e)
{
    (void)e;
    if (ui_appear_busy()) return;
    if (!p4_wifi_has_network()) ui_nav_push(&ui_pg_wifi, 0, UI_TR_PUSH);
    else ui_setup_done();
}

static void colour_build(ui_page_t *p)
{
    colour_ctx_t *c = p->ctx;
    lv_obj_t *col = flow_column(p->root, 32, 22, true);
    ui_nav_rows(p, col);
    ui_icon(col, &ui_img_lr_palette_72, 72);
    title(col, ui_str(S_COLOUR_TITLE));
    body(col, ui_str(S_COLOUR_TEXT));
    lv_obj_t *gap = ui_box(col);
    lv_obj_set_size(gap, 1, 4);
    c->grid = ui_accent_grid(col, 64, 22, ui_accent(), colour_pick, p);
    ui_step_dots(p->root, SETUP_STEPS, 2);
    lv_obj_t *plate = ui_plate(p->root, ui_str(S_CONTINUE), colour_next, p);
    ui_plate_arrow(plate);
    ui_nav_plate(p, plate);
}

const ui_page_def_t ui_pg_colour = {
    .name = "colour",
    .build = colour_build,
    .ctx_size = sizeof(colour_ctx_t),
};

/* ======================================================================
 * Setup3Wifi (and Settings, Wi-Fi)
 * ====================================================================*/

typedef struct {
    p4_wifi_ap_t ap[SCAN_MAX];
    int count;
    esp_err_t err;
    uint32_t op;
} scan_job_t;

typedef struct {
    lv_obj_t *card, *plate, *status;
    scan_job_t *job;            /* the last scan (owned) */
    int sel;                    /* chosen row, -1 none */
    uint32_t op;
    bool joining;
} wifi_ctx_t;

static uint32_t s_op;
static ui_wifi_pick_t s_pick;

static void wifi_render(ui_page_t *p);

static void scan_run(void *arg)
{
    scan_job_t *j = arg;
    j->err = p4_wifi_scan(j->ap, SCAN_MAX, &j->count);
}

static void scan_done(void *arg)
{
    scan_job_t *j = arg;
    ui_page_t *p = ui_nav_find(&ui_pg_wifi);
    wifi_ctx_t *c = p ? p->ctx : NULL;
    if (!c || c->op != j->op) {
        lv_free(j);
        return;
    }
    if (c->job) lv_free(c->job);
    c->job = j;
    wifi_render(p);
}

static void wifi_scan(ui_page_t *p)
{
    wifi_ctx_t *c = p->ctx;
    scan_job_t *j = lv_malloc_zeroed(sizeof(*j));
    if (!j) return;
    j->op = c->op = ++s_op;
    if (!ui_work(scan_run, scan_done, j)) lv_free(j);
}

static void row_tapped(lv_event_t *e)
{
    ui_page_t *p = lv_event_get_user_data(e);
    wifi_ctx_t *c = p->ctx;
    if (c->joining) return;
    lv_obj_t *row = lv_event_get_current_target(e);
    c->sel = (int)(intptr_t)lv_obj_get_user_data(row);
    wifi_render(p);
}

static void rescan_tapped(lv_event_t *e)
{
    ui_page_t *p = lv_event_get_user_data(e);
    wifi_ctx_t *c = p->ctx;
    if (c->job) {
        lv_free(c->job);
        c->job = NULL;
    }
    c->sel = -1;
    wifi_render(p);
    wifi_scan(p);
}

static void text_row(lv_obj_t *card, const char *text, lv_event_cb_t cb, void *user)
{
    lv_obj_t *r = ui_card_row(card, NULL, text, NULL, false, NULL);
    lv_obj_t *t = lv_obj_get_child(lv_obj_get_child(r, 0), 0);
    lv_obj_set_style_text_color(t, UI_COL(cb ? UI_C_ACC : UI_C_TEXT_SECONDARY), 0);
    lv_obj_set_style_text_align(t, LV_TEXT_ALIGN_CENTER, 0);
    if (cb) {
        ui_style_pressable(r, UI_C_ACC_SELECTED);
        lv_obj_add_event_cb(r, cb, LV_EVENT_CLICKED, user);
    }
}

static void wifi_render(ui_page_t *p)
{
    wifi_ctx_t *c = p->ctx;
    lv_obj_clean(c->card);
    if (!c->job) {
        text_row(c->card, ui_str(S_SCANNING), NULL, NULL);
        ui_plate_set_enabled(c->plate, false);
        return;
    }
    if (c->job->err != ESP_OK || c->job->count == 0) {
        text_row(c->card, ui_str(S_NO_NETWORKS), NULL, NULL);
        text_row(c->card, ui_str(S_SCAN_AGAIN), rescan_tapped, p);
        ui_plate_set_enabled(c->plate, false);
        return;
    }
    char cur[33] = {0};
    p4_wifi_network_name(cur, sizeof(cur));
    for (int i = 0; i < c->job->count; i++) {
        const p4_wifi_ap_t *ap = &c->job->ap[i];
        char sub[64];
        snprintf(sub, sizeof(sub), "%s%s", ui_str(ui_wifi_signal_str(ap->rssi)),
                 ap->open ? ui_str(S_OPEN_SUFFIX) : "");
        bool chosen = i == c->sel;
        bool current = cur[0] && strcmp(cur, ap->ssid) == 0 && p4_wifi_is_up();
        if (current) {
            snprintf(sub, sizeof(sub), "%s, %s", ui_str(S_WIFI_CONNECTED),
                     ui_str(ui_wifi_signal_str(ap->rssi)));
        }
        lv_obj_t *r = ui_card_row(c->card, &ui_img_lr_wifi_44, ap->ssid, sub, false, NULL);
        lv_obj_set_user_data(r, (void *)(intptr_t)i);
        ui_style_pressable(r, UI_C_ACC_SELECTED);
        lv_obj_add_event_cb(r, row_tapped, LV_EVENT_CLICKED, p);
        if (chosen) {
            lv_obj_set_style_bg_color(r, UI_COL(UI_C_ACC_SELECTED), 0);
            lv_obj_set_style_bg_opa(r, LV_OPA_COVER, 0);
        }
        if (chosen || (c->sel < 0 && current)) ui_icon(r, &ui_img_lr_check_28, 28);
    }
    ui_plate_set_enabled(c->plate, c->sel >= 0 && !c->joining);
}

static void wifi_connect(lv_event_t *e)
{
    ui_page_t *p = lv_event_get_user_data(e);
    wifi_ctx_t *c = p->ctx;
    if (!c->job || c->sel < 0 || c->sel >= c->job->count || c->joining) return;
    const p4_wifi_ap_t *ap = &c->job->ap[c->sel];
    memset(&s_pick, 0, sizeof(s_pick));
    strncpy(s_pick.ssid, ap->ssid, sizeof(s_pick.ssid) - 1);
    s_pick.from_settings = p->arg == 1;
    if (ap->open) {
        c->joining = true;
        ui_plate_set_text(c->plate, ui_str(S_JOINING));
        ui_plate_set_enabled(c->plate, false);
        ui_wifi_join(&s_pick, "");
    } else {
        ui_nav_push(&ui_pg_password, (intptr_t)&s_pick, UI_TR_PUSH);
    }
}

/* Test hook: choose the network ssid in the list (never logged) */
bool ui_wifi_pick_test(const char *ssid)
{
    ui_page_t *p = ui_nav_top();
    if (!p || p->def != &ui_pg_wifi || !ssid || !ssid[0]) return false;
    wifi_ctx_t *c = p->ctx;
    if (!c->job || c->joining) return false;
    for (int i = 0; i < c->job->count; i++) {
        if (strcmp(c->job->ap[i].ssid, ssid) == 0) {
            c->sel = i;
            wifi_render(p);
            return true;
        }
    }
    return false;
}

static void wifi_build(ui_page_t *p)
{
    wifi_ctx_t *c = p->ctx;
    c->sel = -1;
    bool settings = p->arg == 1;
    lv_obj_t *col = flow_column(p->root, 24, 20, true);
    ui_nav_rows(p, col);
    if (settings) {
        /* from the settings: above the dock, Back in it */
        p->go = UI_GO_HOME;
        lv_obj_set_style_pad_top(col, UI_TOPBAR_H, 0);
        lv_obj_set_height(col, UI_H - UI_DOCK_H);
        lv_obj_set_style_pad_bottom(col, UI_PLATE_BAND, 0);
    }
    ui_icon(col, &ui_img_lr_wifi_72, 72);
    lv_obj_set_style_align(col, LV_ALIGN_CENTER, 0);
    title(col, ui_str(S_WIFI_TITLE));
    body(col, ui_str(S_WIFI_TEXT));
    c->card = ui_card(col);
    /* at most about five rows: the list scrolls inside the card */
    lv_obj_set_style_max_height(c->card, settings ? 236 : 360, 0);
    ui_scroll_ver(c->card);
    lv_obj_set_style_clip_corner(c->card, false, 0);
    if (settings) {
        ui_topbar(p->root, ui_str(S_WIFI));
    } else {
        ui_step_dots(p->root, SETUP_STEPS, 3);
    }
    c->plate = ui_plate(p->root, ui_str(S_CONNECT), wifi_connect, p);
    if (settings) ui_above_dock(c->plate, LV_ALIGN_BOTTOM_MID, 0);
    if (!settings) ui_plate_arrow(c->plate);
    ui_nav_plate(p, c->plate);
    wifi_render(p);
    wifi_scan(p);
}

static void wifi_destroy(ui_page_t *p)
{
    wifi_ctx_t *c = p->ctx;
    if (c->job) lv_free(c->job);
    c->job = NULL;
    c->op = 0;
}

static void wifi_shown(ui_page_t *p)
{
    /* back from the password page: the plate is ready again */
    wifi_ctx_t *c = p->ctx;
    c->joining = false;
    ui_plate_set_text(c->plate, ui_str(S_CONNECT));
    if (c->job) wifi_render(p);
}

const ui_page_def_t ui_pg_wifi = {
    .name = "wifi",
    .build = wifi_build,
    .destroy = wifi_destroy,
    .shown = wifi_shown,
    .ctx_size = sizeof(wifi_ctx_t),
};

/* ======================================================================
 * Setup3bPassword
 * ====================================================================*/

typedef struct {
    lv_obj_t *ta, *field, *eye, *msg, *kb;
    bool shown;
    bool joining;
} pw_ctx_t;

static void pw_set_msg(pw_ctx_t *c, const char *text, bool error)
{
    lv_label_set_text(c->msg, text ? text : "");
    lv_obj_set_style_text_color(c->msg, UI_COL(error ? UI_C_WARNING : UI_C_TEXT_SECONDARY), 0);
    lv_obj_set_style_border_color(c->field, UI_COL(error ? UI_C_WARNING : UI_C_ACC), 0);
}

static void pw_join(void *user)
{
    ui_page_t *p = user;
    pw_ctx_t *c = p->ctx;
    const char *pw = lv_textarea_get_text(c->ta);
    if (c->joining || !pw || strlen(pw) < 8) return;
    c->joining = true;
    pw_set_msg(c, ui_str(S_JOINING), false);
    ui_kb_set_action_enabled(c->kb, false);
    ui_wifi_join((const ui_wifi_pick_t *)p->arg, pw);
}

static void pw_changed(lv_event_t *e)
{
    ui_page_t *p = lv_event_get_user_data(e);
    pw_ctx_t *c = p->ctx;
    const char *t = lv_textarea_get_text(c->ta);
    if (!c->joining) {
        /* WPA2 passwords have 8 to 63 characters */
        ui_kb_set_action_enabled(c->kb, t && strlen(t) >= 8);
        if (lv_label_get_text(c->msg)[0]) pw_set_msg(c, "", false);
    }
}

static void pw_eye(lv_event_t *e)
{
    ui_page_t *p = lv_event_get_user_data(e);
    pw_ctx_t *c = p->ctx;
    c->shown = !c->shown;
    lv_textarea_set_password_mode(c->ta, !c->shown);
    lv_image_set_src(lv_obj_get_child(c->eye, 0), c->shown ? &ui_img_eye_off : &ui_img_eye);
}

static void pw_build(ui_page_t *p)
{
    pw_ctx_t *c = p->ctx;
    const ui_wifi_pick_t *pick = (const ui_wifi_pick_t *)p->arg;
    /* Phone 17b: the dock with Back below the keyboard; in the setup Back
     * only */
    p->go = pick && pick->from_settings ? UI_GO_HOME : UI_GO_BACK;
    ui_setup_glow(p->root, true);
    /* top 396 px: padding 40px 24px 0, gap 18 */
    lv_obj_t *col = ui_box(p->root);
    lv_obj_set_size(col, UI_W, UI_H - UI_KB_H - UI_DOCK_H);
    lv_obj_set_style_pad_top(col, 40, 0);
    lv_obj_set_style_pad_hor(col, 24, 0);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(col, 18, 0);
    ui_icon(col, &ui_img_lr_lock_56, 56);
    char t[96];
    snprintf(t, sizeof(t), ui_str(S_PW_TITLE), pick ? pick->ssid : "");
    lv_obj_t *h = ui_label_center(col, UI_F_DISPLAY_S, UI_C_TEXT, 32, UI_W - 48, t);
    ui_label_one_line(h);
    lv_obj_set_height(h, 64);
    /* field: padding 0 8 0 22, 20 px, letter spacing 3, the eye 44 px */
    c->field = pill_field(col, &c->ta, &ui_font_inter_400_20, 22, 8);
    lv_obj_set_style_text_letter_space(c->ta, 3, 0);
    lv_textarea_set_password_mode(c->ta, true);
    lv_textarea_set_password_bullet(c->ta, "•");
    lv_textarea_set_password_show_time(c->ta, 0);
    lv_textarea_set_max_length(c->ta, 63);
    lv_textarea_set_placeholder_text(c->ta, ui_str(S_PW_HINT));
    lv_obj_add_event_cb(c->ta, pw_changed, LV_EVENT_VALUE_CHANGED, p);
    c->eye = ui_box(c->field);
    lv_obj_set_size(c->eye, 44, 44);
    lv_obj_set_clickable(c->eye, true);
    lv_obj_set_ext_click_area(c->eye, 8);
    lv_obj_t *ei = lv_image_create(c->eye);
    lv_image_set_src(ei, &ui_img_eye);
    lv_obj_center(ei);
    lv_obj_add_event_cb(c->eye, pw_eye, LV_EVENT_CLICKED, p);
    c->msg = ui_label_center(col, UI_F_SUB, UI_C_TEXT_SECONDARY, 19, UI_W - 48, "");
    c->kb = ui_kb_create(p->root, c->ta, S_KEY_JOIN, false, pw_join, p);
    lv_obj_align(c->kb, LV_ALIGN_BOTTOM_MID, 0, -UI_DOCK_H);
    ui_kb_set_action_enabled(c->kb, false);
}

static void pw_destroy(ui_page_t *p)
{
    pw_ctx_t *c = p->ctx;
    /* the typed password leaves no copy in LVGL's heap */
    if (c->ta) {
        char *t = (char *)lv_textarea_get_text(c->ta);
        if (t) sodium_memzero(t, strlen(t));
    }
}

const ui_page_def_t ui_pg_password = {
    .name = "password",
    .build = pw_build,
    .destroy = pw_destroy,
    .ctx_size = sizeof(pw_ctx_t),
};

/* ======================================================================
 * joining
 * ====================================================================*/

typedef struct {
    p4_wifi_join_result_t r;
    bool from_settings;
} join_res_t;

static void join_result_ui(void *arg)
{
    join_res_t *j = arg;
    p4_wifi_join_result_t r = j->r;
    bool from_settings = j->from_settings;
    lv_free(j);
    ESP_LOGI(TAG, "join result %d", (int)r);
    ui_page_t *pw = ui_nav_find(&ui_pg_password);
    ui_page_t *wl = ui_nav_find(&ui_pg_wifi);
    if (r == P4_WIFI_JOIN_OK) {
        if (from_settings) {
            ui_nav_pop_to(&ui_pg_settings);
        } else {
            ui_setup_done();
        }
        return;
    }
    ui_str_t why = r == P4_WIFI_JOIN_WRONG_PASSWORD ? S_ERR_WRONG_PW
                 : r == P4_WIFI_JOIN_NOT_FOUND ? S_ERR_NOT_FOUND : S_ERR_FAILED;
    if (pw && pw == ui_nav_top()) {
        pw_ctx_t *c = pw->ctx;
        c->joining = false;
        pw_set_msg(c, ui_str(why), true);
        const char *t = lv_textarea_get_text(c->ta);
        ui_kb_set_action_enabled(c->kb, t && strlen(t) >= 8);
    } else if (wl && wl == ui_nav_top()) {
        wifi_ctx_t *c = wl->ctx;
        c->joining = false;
        ui_plate_set_text(c->plate, ui_str(S_CONNECT));
        ui_plate_set_enabled(c->plate, c->sel >= 0);
        ui_toast(ui_str(why));
    }
}

static void join_cb(p4_wifi_join_result_t r, void *ctx)
{
    join_res_t *j = lv_malloc_zeroed(sizeof(*j));
    if (!j) return;
    j->r = r;
    j->from_settings = (bool)(intptr_t)ctx;
    if (!ui_work(NULL, join_result_ui, j)) lv_free(j);
}

void ui_wifi_join(const ui_wifi_pick_t *pick, const char *password)
{
    if (!pick) return;
    esp_err_t err = p4_wifi_join(pick->ssid, password, join_cb, (void *)(intptr_t)pick->from_settings);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "join: %s", esp_err_to_name(err));
        join_cb(P4_WIFI_JOIN_FAILED, (void *)(intptr_t)pick->from_settings);
    }
}

/* ======================================================================
 * flow
 * ====================================================================*/

const ui_page_def_t *ui_setup_first(void)
{
    if (!storage_has_display_name()) return &ui_pg_welcome;
    if (!p4_wifi_has_network()) return &ui_pg_wifi;
    if (ui_setup_lock_pending()) return &ui_pg_lockchoice;
    return NULL;
}
