/**
 * SimpleGo - ui_apps.c
 * Template release 1, section 7: the App system and the Apps page (see
 * ui_apps.h).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_apps.h"
#include "ui_main.h"
#include "ui_strings.h"
#include "screens/ui_screens.h"
#include "screens/ui_menu.h"
#include "screens/ui_home.h"
#include "screens/ui_level2.h"
#include "theme/ui_theme.h"
#include "simplego_core.h"
#include "sg_transport.h"
#include "sg_files.h"
#include "sg_profile.h"
#include "p4_tor.h"
#include "ui_spaces.h"

#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_app_desc.h"

static const char *TAG = "UI_APPS";

#define APPS_KEY        "ui_apps"
#define APPS_VERSION    1

#define C_ACTIVE        0x8FD9A8
#define C_REQUIRED      0xEACB6B
#define C_OFF_NAME      0x8A8A92
#define C_SW_ON         0xD4AF37
#define C_SW_OFF        0x2A2A2E
#define C_SW_LOCK       0x6B5418
#define C_KNOB_OFF      0x9C9CA3

/* the profile's record: the Vault's and Incognito's state (Tor's is the
 * device's), the order on the Apps page */
typedef struct {
    uint8_t version;
    uint8_t installed;          /* bit per App (Tor's bit unused) */
    uint8_t active;
    uint8_t required;
    uint8_t order[UI_APP_COUNT];
    uint8_t pad[1];
} apps_t;

#define APPS_DEFAULT { APPS_VERSION, 0x07, 0x07, 0x00, { UI_APP_VAULT, UI_APP_TOR, UI_APP_INCOGNITO }, { 0 } }

static apps_t s_apps = APPS_DEFAULT;
static bool s_tor_required;     /* tests: Tor marked required (a Pro device's tor_required) */

static void save(void)
{
    if (smp_storage_save_blob(APPS_KEY, &s_apps, sizeof(s_apps)) != ESP_OK) ESP_LOGW(TAG, "App records not stored");
}

static bool order_valid(const uint8_t *o)
{
    uint8_t seen = 0;
    for (int i = 0; i < UI_APP_COUNT; i++) {
        if (o[i] >= UI_APP_COUNT || (seen & (1u << o[i]))) return false;
        seen |= (uint8_t)(1u << o[i]);
    }
    return true;
}

void ui_apps_load(void)
{
    apps_t a;
    size_t n = 0;
    s_apps = (apps_t)APPS_DEFAULT;
    if (smp_storage_load_blob(APPS_KEY, &a, sizeof(a), &n) == ESP_OK && n == sizeof(a) && a.version == APPS_VERSION &&
        order_valid(a.order)) {
        s_apps = a;
    }
    ESP_LOGI(TAG, "Apps: installed 0x%02x, active 0x%02x, Tor %s%s", s_apps.installed, s_apps.active,
             p4_tor_app_removed() ? "removed" : simplego_core_stored_tor_strict() ? "active" : "off",
             p4_tor_linked() ? "" : " (not in this build)");  // log-ok: flags only
}

bool ui_app_installed(ui_app_t a)
{
    if (a == UI_APP_TOR) return !p4_tor_app_removed();
    return a < UI_APP_COUNT && (s_apps.installed & (1u << a));
}

bool ui_app_active(ui_app_t a)
{
    if (!ui_app_installed(a)) return false;
    if (a == UI_APP_TOR) return simplego_core_transport_mode() == SG_TRANSPORT_TOR_STRICT;
    return (s_apps.active & (1u << a)) != 0;
}

bool ui_app_required(ui_app_t a)
{
    if (a == UI_APP_TOR) return s_tor_required;
    return a < UI_APP_COUNT && (s_apps.required & (1u << a));
}

void ui_app_test_install(ui_app_t a)
{
    if (a == UI_APP_TOR) {
        p4_tor_app_restore();
    } else if (a < UI_APP_COUNT) {
        s_apps.installed |= (uint8_t)(1u << a);
        s_apps.active |= (uint8_t)(1u << a);
        save();
    }
    ui_home_apps_changed();
}

void ui_app_test_required(ui_app_t a, bool on)
{
    if (a == UI_APP_TOR) s_tor_required = on;
    else if (a < UI_APP_COUNT) s_apps.required = (uint8_t)(on ? s_apps.required | (1u << a) : s_apps.required & ~(1u << a));
    ui_home_apps_changed();
}

/* ======================================================================
 * what each App is
 * ====================================================================*/

static const struct {
    const char *id;
    ui_str_t name;
    const lv_image_dsc_t *icon, *icon_off;
    ui_str_t lost;              /* the warning's text: what Remove wipes */
} APP[UI_APP_COUNT] = {
    [UI_APP_VAULT] = { "simplego.vault", S_SEC_VAULT, &ui_img_c18_vault, &ui_img_c18_vault_off, S_APP_LOST_VAULT },
    [UI_APP_TOR] = { "simplego.tor", S_APP_TOR, &ui_img_c18_sec_tor, &ui_img_c18_sec_tor_off, S_APP_LOST_TOR },
    [UI_APP_INCOGNITO] = { "simplego.incognito", S_APP_INCOGNITO, &ui_img_c18_calculator, &ui_img_c18_calculator_off,
                           S_APP_LOST_INCOGNITO },
};

static const char *version(void)
{
    const esp_app_desc_t *d = esp_app_get_description();
    const char *v = d ? d->version : "";
    return v[0] == 'v' ? v + 1 : v;     /* "v" is the line's own */
}

/* the Vault's files, in bytes (the index is in RAM) */
uint64_t ui_apps_vault_bytes(void)
{
    if (!sg_files_ready()) return 0;
    enum { CAP = 512, QMAX = 256 };
    sg_files_node_t *nodes = heap_caps_malloc(sizeof(sg_files_node_t) * CAP, MALLOC_CAP_SPIRAM);
    uint32_t *queue = heap_caps_malloc(sizeof(uint32_t) * QMAX, MALLOC_CAP_SPIRAM);
    uint8_t *qarea = heap_caps_malloc(QMAX, MALLOC_CAP_SPIRAM);
    uint64_t sum = 0;
    if (nodes && queue && qarea) {
        int qn = 0;
        for (int a = 0; a < SG_AREA_COUNT && qn < QMAX; a++) {
            queue[qn] = 0;
            qarea[qn++] = (uint8_t)a;
        }
        for (int qi = 0; qi < qn; qi++) {
            int n = sg_files_list((sg_area_t)qarea[qi], queue[qi], nodes, CAP);
            for (int i = 0; i < LV_MIN(n, CAP); i++) {
                if (!nodes[i].folder) {
                    sum += nodes[i].size;
                } else if (qn < QMAX) {
                    queue[qn] = nodes[i].id;
                    qarea[qn++] = qarea[qi];
                }
            }
        }
    }
    heap_caps_free(nodes);
    heap_caps_free(queue);
    heap_caps_free(qarea);
    return sum;
}

/* ======================================================================
 * activate, deactivate, remove
 * ====================================================================*/

/* Tor: its switch is the transport mode (an explicit choice, asked first) */
static void tor_mode_run(void *arg)
{
    bool strict = (bool)(intptr_t)arg;
    int rc = simplego_core_set_transport_mode(strict ? SG_TRANSPORT_TOR_STRICT : SG_TRANSPORT_DIRECT, 8000);
    ESP_LOGI(TAG, "Tor App %s: mode switch rc %d", strict ? "activated" : "deactivated", rc);  // log-ok: a code
}

static void tor_mode_done(void *arg)
{
    (void)arg;
    ui_home_apps_changed();
}

static void tor_switch_yes(void *user)
{
    bool on = (bool)(intptr_t)user;
    if (!ui_work(tor_mode_run, tor_mode_done, (void *)(intptr_t)on)) ui_toast(ui_str(S_APP_BUSY));
}

static void set_active(ui_app_t a, bool on)
{
    if (!ui_app_installed(a) || ui_app_active(a) == on) return;
    if (!on && ui_app_required(a)) return;
    if (a == UI_APP_TOR) {
        if (!p4_tor_linked()) {
            ui_toast(ui_str(S_APP_NOT_BUILT));
            return;
        }
        ui_page_t *top = ui_nav_top();
        if (!top) return;
        ui_sheet(top->root, &ui_img_lr_sec_tor_40, ui_str(on ? S_APP_TOR_ON_T : S_APP_TOR_OFF_T),
                 ui_str(on ? S_APP_TOR_ON : S_APP_TOR_OFF), ui_str(on ? S_APP_ACTIVATE : S_APP_DEACTIVATE), !on,
                 tor_switch_yes, (void *)(intptr_t)on);
        return;
    }
    s_apps.active = (uint8_t)(on ? s_apps.active | (1u << a) : s_apps.active & ~(1u << a));
    save();
    ESP_LOGI(TAG, "App %d %s", a, on ? "activated" : "deactivated");  // log-ok: an App number
    ui_home_apps_changed();
}

/* the Vault removed: every item and folder of every area (the files go
 * with their last reference; a chat's own copy stays in the chat) */
static void vault_wipe_run(void *arg)
{
    (void)arg;
    sg_files_node_t *nodes = heap_caps_malloc(sizeof(sg_files_node_t) * 256, MALLOC_CAP_SPIRAM);
    int gone = 0;
    if (nodes) {
        for (int a = 0; a < SG_AREA_COUNT; a++) {
            for (int round = 0; round < 64; round++) {
                int n = sg_files_list((sg_area_t)a, 0, nodes, 256);
                if (n <= 0) break;
                for (int i = 0; i < LV_MIN(n, 256); i++) {
                    if (sg_files_delete(nodes[i].id) == SG_FILES_OK) gone++;
                }
            }
        }
        heap_caps_free(nodes);
    }
    ESP_LOGI(TAG, "Vault App removed: %d top item(s) and folder(s) deleted", gone);  // log-ok: a count
}

static void tor_remove_run(void *arg)
{
    (void)arg;
    if (simplego_core_transport_mode() == SG_TRANSPORT_TOR_STRICT)
        simplego_core_set_transport_mode(SG_TRANSPORT_DIRECT, 8000);
    p4_tor_app_remove();
}

static void incognito_remove_run(void *arg)
{
    (void)arg;
    /* the calculator off (the emergency profile kept, as Settings does) */
    int rc = sg_profile_calc_enabled() ? sg_profile_calc_off(false) : 0;
    ESP_LOGI(TAG, "Incognito App removed: calculator off rc %d", rc);  // log-ok: a code
}

static void remove_done(void *arg)
{
    (void)arg;
    ui_home_apps_changed();
    ui_toast(ui_str(S_APP_REMOVED));
}

static void remove_yes(void *user)
{
    ui_app_t a = (ui_app_t)(intptr_t)user;
    if (ui_app_required(a) || !ui_app_installed(a)) return;
    if (a != UI_APP_TOR) {
        s_apps.installed &= (uint8_t)~(1u << a);
        s_apps.active &= (uint8_t)~(1u << a);
        save();
    }
    if (a == UI_APP_VAULT) ui_spaces_drop_file_links();    /* the links go with the files */
    ui_work_fn_t run = a == UI_APP_VAULT ? vault_wipe_run : a == UI_APP_TOR ? tor_remove_run : incognito_remove_run;
    ESP_LOGI(TAG, "App %d: remove", a);  // log-ok: an App number
    if (!ui_work(run, remove_done, NULL)) ui_toast(ui_str(S_APP_BUSY));
    ui_home_apps_changed();
}

static void ask_remove(ui_app_t a)
{
    ui_page_t *top = ui_nav_top();
    if (!top || ui_app_required(a)) return;
    char t[64];
    snprintf(t, sizeof(t), ui_str(S_APP_REMOVE_T), ui_str(APP[a].name));
    ui_sheet(top->root, &ui_img_lr_warning_72, t, ui_str(APP[a].lost), ui_str(S_APP_REMOVE), true, remove_yes,
             (void *)(intptr_t)a);
}

/* ======================================================================
 * open, settings, info
 * ====================================================================*/

static void app_open(ui_app_t a)
{
    switch (a) {
    case UI_APP_VAULT: ui_home_section(UI_SEC_VAULT); break;
    case UI_APP_TOR: ui_nav_push(&ui_pg_security, 0, UI_TR_BOARD); break;
    default: ui_nav_push(&ui_pg_set_lock, 0, UI_TR_PUSH); break;
    }
}

static void app_settings(ui_app_t a)
{
    switch (a) {
    case UI_APP_VAULT: ui_nav_push(&ui_pg_set_storage, 0, UI_TR_PUSH); break;
    case UI_APP_TOR: ui_nav_push(&ui_pg_security, 0, UI_TR_BOARD); break;
    default: ui_nav_push(&ui_pg_set_lock, 0, UI_TR_PUSH); break;
    }
}

static void app_info(ui_app_t a)
{
    ui_page_t *top = ui_nav_top();
    if (!top) return;
    char t[200], sz[24] = "";
    if (a == UI_APP_VAULT) ui_size_text(ui_apps_vault_bytes(), sz, sizeof(sz));
    snprintf(t, sizeof(t), ui_str(S_APP_INFO_TEXT), APP[a].id, version(),
             ui_str(!ui_app_active(a) ? S_APP_ST_OFF : ui_app_required(a) ? S_APP_ST_REQUIRED : S_APP_ST_ACTIVE),
             sz[0] ? sz : "-");
    lv_obj_t *s = ui_sheet(top->root, a == UI_APP_TOR ? &ui_img_lr_sec_tor_40 : &ui_img_lr_info_44,
                           ui_str(APP[a].name), t, NULL, false, NULL, NULL);
    (void)s;
}

/* the context functions of a long press on a cell */
static ui_app_t s_ctx;

static void ctx_open(void *u) { (void)u; app_open(s_ctx); }
static void ctx_settings(void *u) { (void)u; app_settings(s_ctx); }
static void ctx_info(void *u) { (void)u; app_info(s_ctx); }
static void ctx_toggle(void *u) { (void)u; set_active(s_ctx, !ui_app_active(s_ctx)); }
static void ctx_remove(void *u) { (void)u; ask_remove(s_ctx); }

static void cell_long(lv_event_t *e)
{
    ui_app_t a = (ui_app_t)(intptr_t)lv_event_get_user_data(e);
    ui_page_t *top = ui_nav_top();
    if (!top || ui_nav_busy()) return;
    s_ctx = a;
    char sub[48];
    snprintf(sub, sizeof(sub), "v%s · SimpleGo", version());
    /* Phone 24b: the menu component (screens/ui_menu.c) */
    lv_obj_t *s = ui_menu(top->root, ui_str(APP[a].name), sub);
    ui_menu_item(s, &ui_img_lr_open_44, ui_str(S_APP_OPEN), NULL, UI_MENU_CHEVRON, ctx_open, NULL);
    ui_menu_item(s, &ui_img_lr_settings_44, ui_str(S_APP_SETTINGS), NULL, UI_MENU_CHEVRON, ctx_settings, NULL);
    ui_menu_item(s, &ui_img_lr_info_44, ui_str(S_APP_INFO), NULL, UI_MENU_CHEVRON, ctx_info, NULL);
    if (!ui_app_required(a))
        ui_menu_item(s, &ui_img_lr_power_44, ui_str(ui_app_active(a) ? S_APP_DEACTIVATE : S_APP_ACTIVATE), NULL, 0,
                     ctx_toggle, NULL);
    if (!ui_app_required(a)) {
        ui_menu_group(s);
        ui_menu_item(s, &ui_img_lr_trash_danger_44, ui_str(S_APP_REMOVE), NULL, UI_MENU_DANGER_ROW, ctx_remove, NULL);
    }
    ESP_LOGI(TAG, "App %d: context functions", a);  // log-ok: an App number
}

static void cell_click(lv_event_t *e)
{
    ui_app_t a = (ui_app_t)(intptr_t)lv_event_get_user_data(e);
    if (ui_nav_busy() || !ui_app_active(a)) return;
    app_open(a);
}

/* ======================================================================
 * the switch (the Phone canvas .sw): 40 x 24 u
 * ====================================================================*/

static void sw_paint(lv_obj_t *sw, bool on, bool locked)
{
    lv_obj_t *knob = lv_obj_get_child(sw, 0), *lock = lv_obj_get_child(sw, 1);
    lv_obj_set_style_bg_color(sw, UI_COL(locked ? C_SW_LOCK : on ? C_SW_ON : C_SW_OFF), 0);
    lv_obj_set_style_bg_color(knob, UI_COL(on || locked ? UI_C_BACKGROUND : C_KNOB_OFF), 0);
    lv_obj_set_x(knob, on || locked ? 40 - 20 - 2 : 2);
    lv_obj_set_hidden(lock, !locked);
}

static void sw_clicked(lv_event_t *e)
{
    ui_app_t a = (ui_app_t)(intptr_t)lv_event_get_user_data(e);
    if (ui_nav_busy() || ui_app_required(a)) return;
    set_active(a, !ui_app_active(a));
}

static lv_obj_t *app_switch(lv_obj_t *parent, ui_app_t a)
{
    lv_obj_t *sw = ui_box(parent);
    lv_obj_set_size(sw, 40, 24);
    lv_obj_set_style_radius(sw, 12, 0);
    lv_obj_set_style_bg_opa(sw, LV_OPA_COVER, 0);
    lv_obj_set_ext_click_area(sw, 14);
    lv_obj_set_clickable(sw, true);
    lv_obj_add_event_cb(sw, sw_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)a);
    lv_obj_t *knob = ui_box(sw);
    lv_obj_set_size(knob, 20, 20);
    lv_obj_set_y(knob, 2);
    lv_obj_set_style_radius(knob, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(knob, LV_OPA_COVER, 0);
    lv_obj_t *lock = lv_image_create(sw);
    lv_image_set_src(lock, &ui_img_lock_small);
    lv_obj_align(lock, LV_ALIGN_LEFT_MID, 5, 0);
    sw_paint(sw, ui_app_active(a), ui_app_required(a));
    ui_a11y_name(sw, ui_str(APP[a].name));
    return sw;
}

/* ======================================================================
 * the Apps page (level 2)
 * ====================================================================*/

static void soon(lv_event_t *e)
{
    (void)e;
    ui_toast(ui_str(S_COMING_SOON));
}

/* Manage: the order (a tap moves an App to the top) and each App's settings */
static void manage_order(void *user)
{
    ui_app_t a = (ui_app_t)(intptr_t)user;
    int k = 0;
    for (int i = 0; i < UI_APP_COUNT; i++) {
        if (s_apps.order[i] == a) k = i;
    }
    for (int i = k; i > 0; i--) s_apps.order[i] = s_apps.order[i - 1];
    s_apps.order[0] = (uint8_t)a;
    save();
    ui_home_apps_changed();
}

static void manage_settings(void *user)
{
    app_settings((ui_app_t)(intptr_t)user);
}

static void manage_to_order(void *user)
{
    (void)user;
    ui_page_t *top = ui_nav_top();
    if (!top) return;
    lv_obj_t *s = ui_menu(top->root, ui_str(S_APPS_ORDER_T), ui_str(S_APPS_ORDER));
    for (int i = 0; i < UI_APP_COUNT; i++) {
        ui_app_t a = (ui_app_t)s_apps.order[i];
        if (ui_app_installed(a))
            ui_menu_item(s, &ui_img_lr_order_44, ui_str(APP[a].name), NULL, 0, manage_order, (void *)(intptr_t)a);
    }
}

static void manage(lv_event_t *e)
{
    (void)e;
    ui_page_t *top = ui_nav_top();
    if (!top || ui_nav_busy()) return;
    lv_obj_t *s = ui_menu(top->root, ui_str(S_APPS_MANAGE), ui_str(S_APPS_MANAGE_TEXT));
    ui_menu_item(s, &ui_img_lr_order_44, ui_str(S_APPS_ORDER_T), NULL, UI_MENU_CHEVRON, manage_to_order, NULL);
    ui_menu_group(s);
    for (int i = 0; i < UI_APP_COUNT; i++) {
        ui_app_t a = (ui_app_t)s_apps.order[i];
        if (!ui_app_installed(a)) continue;
        char t[48];
        snprintf(t, sizeof(t), ui_str(S_APPS_SETTINGS_OF), ui_str(APP[a].name));
        ui_menu_item(s, &ui_img_lr_settings_44, t, NULL, UI_MENU_CHEVRON, manage_settings, (void *)(intptr_t)a);
    }
}

static void apps_build(ui_l2_t *l)
{
    int installed = 0, active = 0;
    for (int i = 0; i < UI_APP_COUNT; i++) {
        installed += ui_app_installed((ui_app_t)i);
        active += ui_app_active((ui_app_t)i);
    }
    /* Storage: the Vault's files, in the unit they need */
    uint64_t b = ui_apps_vault_bytes();
    int32_t num;
    const char *unit;
    if (b >= 1000ull * 1000 * 1000) {
        num = (int32_t)(b / (1000ull * 1000 * 1000));
        unit = "GB";
    } else if (b >= 1000ull * 1000) {
        num = (int32_t)(b / (1000ull * 1000));
        unit = "MB";
    } else {
        num = (int32_t)(b / 1000);
        unit = "KB";
    }
    ui_l2_summary(l, 0, installed, NULL, ui_str(S_APPS_INSTALLED));
    ui_l2_summary(l, 1, active, NULL, ui_str(S_APPS_ACTIVE));
    ui_l2_summary(l, 2, num, unit, ui_str(S_APPS_STORAGE));
    char tech[48];
    snprintf(tech, sizeof(tech), "v%s · SimpleGo", version());
    for (int i = 0; i < UI_APP_COUNT; i++) {
        ui_app_t a = (ui_app_t)s_apps.order[i];
        if (!ui_app_installed(a)) continue;
        bool on = ui_app_active(a), req = ui_app_required(a);
        bool built = a != UI_APP_TOR || p4_tor_linked();
        ui_l2_cell_t c = {
            .ring = on ? &ui_img_ring40_on : &ui_img_ring40_off,
            .icon = on ? APP[a].icon : APP[a].icon_off,
            .name = ui_str(APP[a].name),
            .tech = tech,
            .status = ui_str(!built ? S_APP_NOT_BUILT : req ? S_APP_ST_REQUIRED : on ? S_APP_ST_ACTIVE : S_APP_ST_OFF),
            .status_color = !built || !on ? C_OFF_NAME : req ? C_REQUIRED : C_ACTIVE,
            .active = on,
            .clicked = cell_click,
            .long_pressed = cell_long,
            .user = (void *)(intptr_t)a,
        };
        lv_obj_t *cell = ui_l2_cell(l, &c);
        if (!cell) continue;
        if (!on) {
            /* Off: the name in #8A8A92 */
            lv_obj_t *col = lv_obj_get_child(cell, 1);
            if (col) lv_obj_set_style_text_color(lv_obj_get_child(col, 0), UI_COL(C_OFF_NAME), 0);
        }
        app_switch(ui_l2_cell_right(cell), a);
    }
    ui_l2_action(l, 0, &ui_img_a18_sec_refresh, ui_str(S_APPS_UPDATES), soon, NULL);
    ui_l2_action(l, 1, &ui_img_a18_bag, ui_str(S_APPS_STORE), soon, NULL);
    ui_l2_action(l, 2, &ui_img_a18_settings, ui_str(S_APPS_MANAGE), manage, NULL);
}

void ui_apps_init(void)
{
    ui_l2_register(UI_SEC_APPS, apps_build);
}
