/**
 * SimpleGo - ui_settings.c
 * Settings.dc.html with its groups (Connection, Privacy, Device), and its
 * pages (the calculator's in ui_calc_pages.c), which the
 * design does not draw: they are built from the same cards, rows and
 * captions.
 *
 *  Wi-Fi                the network list and password pages (setup.c)
 *  Relays               the relays of the core and whether each answers:
 *                       the home relay from the core's own connection, the
 *                       others by a stream to their port through the core's
 *                       transport (simplego_core_probe_relay: Tor in
 *                       TOR_STRICT; while Tor is not ready the page says
 *                       reachability cannot be checked)
 *  Display and language brightness (p4_backlight_set, stored), language
 *  Storage              SD card size and free space, chat history size
 *  About                firmware version, build, licences
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_screens.h"
#include "p4_tor.h"
#include "p4_files.h"
#include "ui_main.h"
#include "widgets/ui_go.h"
#include "ui_dock.h"
#include "sg_files.h"
#include "sg_send.h"
#include "sg_xftp.h"
#include "esp_heap_caps.h"
#include "sodium.h"

#include <string.h>
#include <stdio.h>
#include <dirent.h>
#include <sys/stat.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "sg_transport.h"
#include "esp_app_desc.h"
#include "esp_vfs_fat.h"
#include "esp_idf_version.h"

static const char *TAG = "UI_SET";

#define RELAY_MAX           32      /* the core keeps at most 32 relays */
#define RELAY_PROBE_MS      4000
#define RELAY_PROBE_TOR_MS  20000   /* measured on the device: 2.1 to 6.3 s, one 20 s and more */
#define RELAY_FRESH_US      (60LL * 1000 * 1000)
#define SD_BASE             "/sdcard"
#define HISTORY_DIR         "/sdcard/simplego/msgs"

static void back(lv_event_t *e)
{
    (void)e;
    ui_nav_pop();
}

static lv_obj_t *page_column(ui_page_t *p, const char *title)
{
    ui_topbar(p->root, title, back, NULL);
    lv_obj_t *col = ui_box(p->root);
    lv_obj_set_pos(col, 0, UI_TOPBAR_H);
    lv_obj_set_size(col, UI_W, UI_H - UI_TOPBAR_H);
    /* Settings.dc.html: padding 16px 24px 20px, gap 10 */
    lv_obj_set_style_pad_top(col, 16, 0);
    lv_obj_set_style_pad_hor(col, 24, 0);
    lv_obj_set_style_pad_bottom(col, 20, 0);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col, 10, 0);
    ui_scroll_ver(col);
    lv_obj_move_background(col);
    /* the cards and their captions come in one by one */
    ui_nav_rows(p, col);
    return col;
}

static lv_obj_t *cap_gap(lv_obj_t *col, const char *text, bool first)
{
    lv_obj_t *c = ui_cap(col, text);
    if (!first) lv_obj_set_style_margin_top(c, 4, 0);
    return c;
}

/* A row's value on the right (.val: 15 px, 600, gold) */
static lv_obj_t *row_value(lv_obj_t *row, const char *text)
{
    return ui_label(row, UI_F_LABEL, UI_C_ACC, 0, text);
}

/* ======================================================================
 * relays: reachability (shared by Settings and the Relays page)
 * ====================================================================*/

typedef enum { RS_UNKNOWN = 0, RS_CHECKING, RS_OK, RS_FAIL, RS_NOT_READY } relay_state_t;

static relay_state_t s_relay[RELAY_MAX];
static int64_t s_relay_when;

typedef struct {
    int idx;
    char host[64];
    uint16_t port;
    uint8_t key_hash[32];
    sg_probe_result_t result;
} probe_t;

uint32_t ui_relay_probe_ms(void)
{
    return simplego_core_transport_mode() == SG_TRANSPORT_TOR_STRICT ? RELAY_PROBE_TOR_MS : RELAY_PROBE_MS;
}

static void probe_run(void *arg)
{
    probe_t *pr = arg;
    pr->result = simplego_core_probe_relay(pr->host, pr->port, pr->key_hash, ui_relay_probe_ms());
}

static void relays_repaint(void);

static void probe_done(void *arg)
{
    probe_t *pr = arg;
    static const relay_state_t st[] = { RS_OK, RS_FAIL, RS_NOT_READY };
    static const char *const txt[] = { "reachable", "not reachable", "not checked, transport not ready" };
    int r = pr->result <= SG_PROBE_NOT_READY ? (int)pr->result : (int)SG_PROBE_UNREACHABLE;
    if (pr->idx >= 0 && pr->idx < RELAY_MAX) s_relay[pr->idx] = st[r];
    /* Phone 27c: the relay's row number, not its host (no relay addresses in logs) */
    ESP_LOGI(TAG, "relay %d: %s", pr->idx + 1, txt[r]);
    lv_free(pr);
    relays_repaint();
}

static bool relay_listed(int i)
{
    smp_server_t *s = smp_servers_get(i);
    return s && (s->enabled || i == smp_servers_get_active_index());
}

/* the home relay: online if the core's connection is */
static bool home_online(void)
{
    char buf[48];
    return p4_wifi_is_up() && smp_relay_status_text(buf, sizeof(buf)) == NULL;
}

static relay_state_t relay_state(int i)
{
    if (i == smp_servers_get_active_index() && home_online()) return RS_OK;
    return i < RELAY_MAX ? s_relay[i] : RS_UNKNOWN;
}

static void relays_check(bool force)
{
    int64_t now = esp_timer_get_time();
    bool unchecked = false;                 /* a result of "not ready" is not kept */
    for (int i = 0; i < RELAY_MAX; i++) unchecked |= s_relay[i] == RS_NOT_READY;
    if (!force && !unchecked && s_relay_when && now - s_relay_when < RELAY_FRESH_US) return;
    if (!p4_wifi_is_up()) return;
    s_relay_when = now;
    int n = smp_servers_count();
    for (int i = 0; i < n && i < RELAY_MAX; i++) {
        if (!relay_listed(i) || s_relay[i] == RS_CHECKING) continue;
        smp_server_t *s = smp_servers_get(i);
        probe_t *pr = lv_malloc_zeroed(sizeof(*pr));
        if (!pr) break;
        pr->idx = i;
        snprintf(pr->host, sizeof(pr->host), "%s", s->host);
        pr->port = s->port ? s->port : 5223;
        memcpy(pr->key_hash, s->key_hash, sizeof(pr->key_hash));
        if (!ui_work_net(probe_run, probe_done, pr)) {
            lv_free(pr);
            break;
        }
        s_relay[i] = RS_CHECKING;
    }
}

/* Phone 19e: the security centre's Tor page */
bool ui_relay_home_online(void)
{
    return home_online();
}

static void relays_summary(char *out, size_t cap)
{
    int n = smp_servers_count(), listed = 0, ok = 0, checking = 0, not_ready = 0;
    for (int i = 0; i < n && i < RELAY_MAX; i++) {
        if (!relay_listed(i)) continue;
        listed++;
        relay_state_t st = relay_state(i);
        if (st == RS_OK) ok++;
        else if (st == RS_CHECKING || st == RS_UNKNOWN) checking++;
        else if (st == RS_NOT_READY) not_ready++;
    }
    if (checking && p4_wifi_is_up()) snprintf(out, cap, "%s", ui_str(S_RELAYS_CHECKING));
    else if (not_ready && p4_wifi_is_up()) snprintf(out, cap, "%s", ui_str(S_RELAYS_NOT_CHECKABLE));
    else snprintf(out, cap, ui_str(S_RELAYS_SUB), ok, listed);
}

/* ======================================================================
 * storage figures (worker task: the SD card is slow)
 * ====================================================================*/

typedef struct {
    bool valid;
    bool has_sd;
    uint64_t total, free, history;
} storage_t;

static storage_t s_store;
static bool s_store_busy;

/* the lock: the next profile checks and counts again */
void ui_settings_wipe(void)
{
    memset(s_relay, 0, sizeof(s_relay));
    s_relay_when = 0;
    memset(&s_store, 0, sizeof(s_store));
    s_store_busy = false;
}

static uint64_t dir_size(const char *path, int depth)
{
    uint64_t sum = 0;
    DIR *d = opendir(path);
    if (!d) return 0;
    struct dirent *de;
    char *full = malloc(300);
    while (full && (de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        snprintf(full, 300, "%s/%s", path, de->d_name);
        struct stat st;
        if (stat(full, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            if (depth < 2) sum += dir_size(full, depth + 1);
        } else {
            sum += (uint64_t)st.st_size;
        }
    }
    free(full);
    closedir(d);
    return sum;
}

static void storage_run(void *arg)
{
    storage_t *s = arg;
    uint64_t total = 0, fr = 0;
    s->has_sd = esp_vfs_fat_info(SD_BASE, &total, &fr) == ESP_OK;
    s->total = total;
    s->free = fr;
    s->history = s->has_sd ? dir_size(HISTORY_DIR, 0) : 0;
    s->valid = true;
}

static void storage_repaint(void);

static void storage_done(void *arg)
{
    storage_t *s = arg;
    s_store = *s;
    s_store_busy = false;
    lv_free(s);
    storage_repaint();
}

static void storage_check(void)
{
    if (s_store_busy) return;
    storage_t *s = lv_malloc_zeroed(sizeof(*s));
    if (!s) return;
    s_store_busy = true;
    if (!ui_work(storage_run, storage_done, s)) {
        s_store_busy = false;
        lv_free(s);
    }
}

/* ======================================================================
 * Settings
 * ====================================================================*/

static void bg_summary(char *out, size_t cap);
static lv_obj_t *switch_row(lv_obj_t *card, ui_str_t title, ui_str_t sub_s, bool on, lv_obj_t **sw);

typedef struct {
    lv_obj_t *wifi_sub, *relays_sub, *display_sub, *storage_sub, *calc_sub, *appear_sub, *bg_sub, *go_sub;
    lv_obj_t *files_sub;        /* Phone 18f: Files */
} settings_ctx_t;

static void open_wifi(lv_event_t *e)
{
    (void)e;
    ui_nav_push(&ui_pg_wifi, 1, UI_TR_PUSH);
}

/* Phone 19d addendum 1: Tor again after a Cancel on its start screen */
static void start_tor(lv_event_t *e)
{
    (void)e;
    ui_torstart_restart();
}

/* Phone 26 (Sascha 2026-12-20): Settings > Device > Restart, asked
 * first; the restart waits for Tor's stop and save ("Stopping Tor…").
 * No Power off: the board cannot cut its own power (no latch, no PMIC; the
 * C6 and the panel stay on the USB supply) */
static void restart_yes(void *user)
{
    (void)user;
    ESP_LOGW(TAG, "Settings: restart");
    ui_restart();
}

static void restart_ask(lv_event_t *e)
{
    (void)e;
    ui_page_t *top = ui_nav_top();
    if (!top) return;
    ui_sheet(top->root, &ui_img_lr_power_44, ui_str(S_RESTART_T), ui_str(S_RESTART_TEXT), ui_str(S_RESTART), false,
             restart_yes, NULL);
}

static void open_page(lv_event_t *e)
{
    ui_nav_push(lv_event_get_user_data(e), 0, UI_TR_PUSH);
}

static lv_obj_t *nav_row(lv_obj_t *card, const lv_image_dsc_t *icon, ui_str_t title, const char *sub,
                         lv_event_cb_t cb, void *user, lv_obj_t **sub_out)
{
    lv_obj_t *r = ui_card_row(card, icon, ui_str(title), sub, true, sub_out);
    ui_style_pressable(r, UI_C_LINE);
    lv_obj_add_event_cb(r, cb, LV_EVENT_CLICKED, user);
    return r;
}

static void settings_paint(ui_page_t *p)
{
    settings_ctx_t *c = p->ctx;
    char t[96], name[33];
    if (!p4_wifi_has_network()) {
        snprintf(t, sizeof(t), "%s", ui_str(S_WIFI_NONE));
    } else {
        p4_wifi_network_name(name, sizeof(name));
        if (p4_wifi_is_up()) snprintf(t, sizeof(t), "%s", name);
        else snprintf(t, sizeof(t), "%s, %s", name, ui_str(S_WIFI_NOT_CONNECTED));
    }
    lv_label_set_text(c->wifi_sub, t);
    relays_summary(t, sizeof(t));
    lv_label_set_text(c->relays_sub, t);
    snprintf(t, sizeof(t), ui_str(S_DISPLAY_SUB), ui_brightness(), ui_tz_city(ui_tz_current()));
    lv_label_set_text(c->display_sub, t);
    ui_calc_privacy_sub(t, sizeof(t));
    lv_label_set_text(c->calc_sub, t);
    lv_label_set_text(c->go_sub, ui_str(ui_dock_lock_kind() == UI_LOCK_DEACTIVATED ? S_SET_GO_SUB_DEACT
                                                                                  : S_SET_GO_SUB_STANDBY));
    if (c->files_sub) lv_label_set_text(c->files_sub, ui_str(sg_send_strip_global() ? S_SET_FILES_ON : S_SET_FILES_OFF));
    snprintf(t, sizeof(t), ui_str(S_APPEARANCE_SUB), ui_accent_name(ui_accent()),
             ui_str(ui_go_in_field() ? S_GO_IN_FIELD : S_GO_IN_DOCK));
    lv_label_set_text(c->appear_sub, t);
    bg_summary(t, sizeof(t));
    lv_label_set_text(c->bg_sub, t);
    if (!s_store.valid) {
        lv_label_set_text(c->storage_sub, "");
    } else if (!s_store.has_sd) {
        lv_label_set_text(c->storage_sub, ui_str(S_NO_SD));
    } else {
        char sz[24];
        ui_size_text(s_store.free, sz, sizeof(sz));
        snprintf(t, sizeof(t), ui_str(S_STORAGE_SUB), sz);
        lv_label_set_text(c->storage_sub, t);
    }
}

static void settings_build(ui_page_t *p)
{
    settings_ctx_t *c = p->ctx;
    lv_obj_t *col = page_column(p, ui_str(S_SETTINGS));
    cap_gap(col, ui_str(S_CAP_CONNECTION), true);
    lv_obj_t *card = ui_card(col);
    nav_row(card, &ui_img_lr_wifi_44, S_WIFI, "", open_wifi, NULL, &c->wifi_sub);
    nav_row(card, &ui_img_lr_relays_44, S_RELAYS, "", open_page, (void *)&ui_pg_set_relays, &c->relays_sub);
    /* only while offline after a Cancel (the row needs a stopped Tor) */
    if (p4_tor_offline()) nav_row(card, &ui_img_lr_shield_44, S_TOR_START, ui_str(S_TOR_START_SUB), start_tor, NULL, NULL);
    cap_gap(col, ui_str(S_CAP_PRIVACY), false);
    card = ui_card(col);
    nav_row(card, &ui_img_lr_lock_44, S_CALCULATOR, "", open_page, (void *)&ui_pg_set_lock, &c->calc_sub);
    /* Phone 18f: Files, below Calculator (the vault must be open: its switches live in the profile's index) */
    if (sg_files_ready())
        nav_row(card, &ui_img_lr_shield_44, S_SET_FILES, "", open_page, (void *)&ui_pg_set_files, &c->files_sub);
    nav_row(card, &ui_img_lr_kb_tap_44, S_SET_GO, "", open_page, (void *)&ui_pg_set_go, &c->go_sub);
    cap_gap(col, ui_str(S_CAP_DEVICE), false);
    card = ui_card(col);
    nav_row(card, &ui_img_lr_palette_44, S_APPEARANCE, "", open_page, (void *)&ui_pg_set_appear, &c->appear_sub);
    nav_row(card, &ui_img_lr_sparkle_44, S_BACKGROUNDS, "", open_page, (void *)&ui_pg_set_bg, &c->bg_sub);
    nav_row(card, &ui_img_lr_keyboard_44, S_TYPING, ui_str(S_TYPING_SUB), open_page, (void *)&ui_pg_set_typing,
            NULL);
    nav_row(card, &ui_img_lr_display_44, S_DISPLAY_LANG, "", open_page, (void *)&ui_pg_set_display,
            &c->display_sub);
    nav_row(card, &ui_img_lr_storage_44, S_STORAGE, "", open_page, (void *)&ui_pg_set_storage, &c->storage_sub);
    nav_row(card, &ui_img_lr_about_44, S_ABOUT, ui_str(S_ABOUT_SUB), open_page, (void *)&ui_pg_set_about, NULL);
    nav_row(card, &ui_img_lr_power_44, S_RESTART, ui_str(S_RESTART_SUB), restart_ask, NULL, NULL);
    relays_check(false);
    storage_check();
    settings_paint(p);
}

static void settings_tick(ui_page_t *p)
{
    relays_check(false);
    settings_paint(p);
}

static void settings_shown(ui_page_t *p)
{
    settings_paint(p);
}

const ui_page_def_t ui_pg_settings = {
    .name = "settings",
    .build = settings_build,
    .shown = settings_shown,
    .tick = settings_tick,
    .ctx_size = sizeof(settings_ctx_t),
};

/* ======================================================================
 * Appearance (Phone 17, SettingsAppearance): the accent colour and where
 * GO sits in a conversation
 * ====================================================================*/

typedef struct {
    lv_obj_t *grid;
} appear_ctx_t;

/* Phone 19: Settings > GO (the position of GO moved here) */
typedef struct {
    lv_obj_t *pos[2];
    lv_obj_t *sb_sw;
} go_ctx_t;

/* the chat list's Contacts: by the last message or by name */
static void sort_changed(lv_event_t *e)
{
    ui_contacts_by_name_set(ui_segment_get(lv_event_get_current_target(e)) == 1);
}

static void appear_pick(lv_event_t *e)
{
    ui_appear_pick(ui_accent_grid_index(e));
}

/* a picture card's look: chosen (selected ground, 2 px accent border,
 * label 600 #F2F2F2) or not (#161618, 2 px #2A2A2E, 500 secondary) */
static void pos_paint(lv_obj_t *card, bool on)
{
    lv_obj_set_style_bg_color(card, UI_COL(on ? UI_C_ACC_SELECTED : UI_C_SURFACE), 0);
    lv_obj_set_style_border_color(card, UI_COL(on ? UI_C_ACC : UI_C_KEY), 0);
    lv_obj_t *l = lv_obj_get_child(card, 1);
    lv_obj_set_style_text_font(l, on ? &ui_font_inter_600_14 : &ui_font_inter_400_14, 0);
    lv_obj_set_style_text_color(l, UI_COL(on ? UI_C_TEXT : UI_C_TEXT_SECONDARY), 0);
}

static void appear_pos(lv_event_t *e)
{
    ui_page_t *p = lv_event_get_user_data(e);
    go_ctx_t *c = p->ctx;
    bool field = lv_event_get_current_target(e) == c->pos[1];
    ui_go_in_field_set(field);
    /* an open conversation takes the new layout when it shows again */
    ui_nav_rebuild_kind(&ui_pg_conv);
    pos_paint(c->pos[0], !field);
    pos_paint(c->pos[1], field);
}

/* a block of the miniature screen */
static lv_obj_t *mini_rect(lv_obj_t *parent, int x, int y, int w, int h, int r, uint32_t bg, int border)
{
    lv_obj_t *o = ui_box(parent);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_radius(o, r, 0);
    if (border) {
        lv_obj_set_style_border_width(o, border, 0);
        lv_obj_set_style_border_color(o, UI_COL(UI_C_ACC), 0);
    } else {
        lv_obj_set_style_bg_color(o, UI_COL(bg), 0);
        lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    }
    return o;
}

static lv_obj_t *pos_card(ui_page_t *p, lv_obj_t *row, bool field)
{
    lv_obj_t *card = ui_box(row);
    lv_obj_set_flex_grow(card, 1);
    lv_obj_set_height(card, LV_SIZE_CONTENT);
    lv_obj_set_style_pad_top(card, 14, 0);
    lv_obj_set_style_pad_hor(card, 10, 0);
    lv_obj_set_style_pad_bottom(card, 12, 0);
    lv_obj_set_style_radius(card, 18, 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(card, 2, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(card, 10, 0);
    lv_obj_set_clickable(card, true);
    lv_obj_add_event_cb(card, appear_pos, LV_EVENT_CLICKED, p);
    /* the miniature: 96 x 72, radius 12, 2 px #2A2A2E border, clipped */
    lv_obj_t *m = ui_box(card);
    lv_obj_set_size(m, 96, 72);
    lv_obj_set_style_radius(m, 12, 0);
    lv_obj_set_style_bg_color(m, UI_COL(UI_C_BACKGROUND), 0);
    lv_obj_set_style_bg_opa(m, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(m, 2, 0);
    lv_obj_set_style_border_color(m, UI_COL(UI_C_KEY), 0);
    lv_obj_set_style_clip_corner(m, true, 0);
    lv_obj_set_scrollable(m, false);
    /* inside the 2 px border: 92 x 68 */
    if (!field) {
        mini_rect(m, 0, 68 - 20 - 12, 92, 12, 0, 0x1C1C1F, 0);
        mini_rect(m, 38, 68 - 3 - 16, 16, 16, LV_RADIUS_CIRCLE, 0, 2);
    } else {
        mini_rect(m, 6, 68 - 6 - 16, 80, 16, 8, 0x1C1C1F, 0);
        mini_rect(m, 92 - 8 - 12, 68 - 8 - 12, 12, 12, LV_RADIUS_CIRCLE, 0, 2);
    }
    for (uint32_t i = 0; i < lv_obj_get_child_count(m); i++) lv_obj_set_clickable(lv_obj_get_child(m, i), false);
    lv_obj_set_clickable(m, false);
    lv_obj_t *l = ui_label(card, &ui_font_inter_400_14, UI_C_TEXT_SECONDARY, 0,
                           ui_str(field ? S_GO_IN_FIELD : S_GO_IN_DOCK));
    lv_obj_set_clickable(l, false);
    return card;
}

static void appear_build(ui_page_t *p)
{
    appear_ctx_t *c = p->ctx;
    lv_obj_t *col = page_column(p, ui_str(S_APPEARANCE));
    /* SettingsAppearance: padding 18px 24px 24px, gap 14 */
    lv_obj_set_style_pad_top(col, 18, 0);
    lv_obj_set_style_pad_bottom(col, 24, 0);
    lv_obj_set_style_pad_row(col, 14, 0);
    cap_gap(col, ui_str(S_CAP_ACCENT), true);
    lv_obj_t *card = ui_card(col);
    lv_obj_set_style_pad_top(card, 22, 0);
    lv_obj_set_style_pad_hor(card, 8, 0);
    lv_obj_set_style_pad_bottom(card, 20, 0);
    ui_overflow(card, 30);
    c->grid = ui_accent_grid(card, 56, 18, ui_accent(), appear_pick, p);
    lv_obj_t *note = ui_label(col, UI_F_SUB, UI_C_TEXT_SECONDARY, 20, ui_str(S_ACCENT_NOTE));
    lv_obj_set_width(note, lv_pct(100));
    lv_obj_set_style_text_align(note, LV_TEXT_ALIGN_CENTER, 0);
    /* Phone 19: GO's double tap, position and status bar have their own page */
    lv_obj_t *gap = ui_box(col);
    lv_obj_set_size(gap, 1, 4);
    card = ui_card(col);
    nav_row(card, &ui_img_lr_kb_tap_44, S_SET_GO, ui_str(S_AP_GO_SUB), open_page, (void *)&ui_pg_set_go, NULL);
    /* Sascha (addendum 2): some like their contacts A-Z */
    lv_obj_t *gap2 = ui_box(col);
    lv_obj_set_size(gap2, 1, 4);
    cap_gap(col, ui_str(S_CAP_SORT), true);
    const char *sorts[2] = { ui_str(S_SORT_LAST), ui_str(S_SORT_NAME) };
    lv_obj_t *seg = ui_segment(col, sorts, 2, ui_contacts_by_name() ? 1 : 0, sort_changed, p);
    lv_obj_set_width(seg, lv_pct(100));
}

const ui_page_def_t ui_pg_set_appear = {
    .name = "appearance",
    .build = appear_build,
    .ctx_size = sizeof(appear_ctx_t),
};

/* ======================================================================
 * GO (Phone 19): what the double tap does (also auto-lock and Lock now),
 * where GO sits in a conversation, the connection status bar
 * ====================================================================*/

static void go_dt_changed(lv_event_t *e)
{
    int i = ui_segment_get(lv_event_get_current_target(e));
    ui_dock_lock_kind_set(i == 1 ? UI_LOCK_DEACTIVATED : UI_LOCK_STANDBY);
}

static void go_sb_tapped(lv_event_t *e)
{
    ui_page_t *p = lv_event_get_user_data(e);
    go_ctx_t *c = p->ctx;
    bool on = !ui_dock_status_bar();
    ui_dock_status_bar_set(on);
    ui_switch_set(c->sb_sw, on);
    ui_go_status_bar_sync();
}

static lv_obj_t *go_note(lv_obj_t *col, ui_str_t s)
{
    lv_obj_t *note = ui_label(col, UI_F_SUB, UI_C_TEXT_SECONDARY, 20, ui_str(s));
    lv_obj_set_width(note, lv_pct(100));
    lv_label_set_long_mode(note, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_style_pad_hor(note, 6, 0);
    return note;
}

static void go_build(ui_page_t *p)
{
    go_ctx_t *c = p->ctx;
    lv_obj_t *col = page_column(p, ui_str(S_SET_GO));
    lv_obj_set_style_pad_top(col, 18, 0);
    lv_obj_set_style_pad_bottom(col, 24, 0);
    lv_obj_set_style_pad_row(col, 14, 0);
    cap_gap(col, ui_str(S_CAP_DOUBLE_TAP), true);
    const char *dt[2] = { ui_str(S_DK_STANDBY), ui_str(S_DK_DEACT) };
    lv_obj_t *seg = ui_segment(col, dt, 2, ui_dock_lock_kind() == UI_LOCK_DEACTIVATED ? 1 : 0, go_dt_changed, p);
    lv_obj_set_width(seg, lv_pct(100));
    go_note(col, S_GO_DT_NOTE);
    lv_obj_t *gap = ui_box(col);
    lv_obj_set_size(gap, 1, 4);
    cap_gap(col, ui_str(S_CAP_GO_POS), true);
    lv_obj_t *row = ui_box(col);
    lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(row, 10, 0);
    c->pos[0] = pos_card(p, row, false);
    c->pos[1] = pos_card(p, row, true);
    pos_paint(c->pos[0], !ui_go_in_field());
    pos_paint(c->pos[1], ui_go_in_field());
    gap = ui_box(col);
    lv_obj_set_size(gap, 1, 4);
    lv_obj_t *card = ui_card(col);
    lv_obj_t *r = switch_row(card, S_CONN_STATUS, S_CONN_STATUS_SUB, ui_dock_status_bar(), &c->sb_sw);
    lv_obj_add_event_cb(r, go_sb_tapped, LV_EVENT_CLICKED, p);
    go_note(col, S_CONN_STATUS_NOTE);
}

const ui_page_def_t ui_pg_set_go = {
    .name = "set_go",
    .build = go_build,
    .ctx_size = sizeof(go_ctx_t),
};

/* ======================================================================
 * Backgrounds (Phone 17b, SettingsBackgrounds): the dock's and the
 * chats' living background, the chats' strength and the shooting stars;
 * every tile a live preview of its background
 * ====================================================================*/

#define BG_TILE_W   100         /* (432 - 3 x 10) / 4, the 2 px left over between */
#define BG_TILE_H   58

static const ui_str_t BG_KIND_STR[UI_BG_KINDS] = { S_BG_STARS, S_BG_AURORA, S_BG_DUST, S_BG_OFF };

typedef struct {
    lv_obj_t *frame[2][UI_BG_KINDS];
    lv_obj_t *label[2][UI_BG_KINDS];
    lv_obj_t *sw;
} bg_ctx_t;

/* the Settings row's subtitle: "Starry sky in dock and chats" */
static void bg_summary(char *out, size_t cap)
{
    const ui_bg_prefs_t *b = ui_bg_prefs();
    int d = b->dock < UI_BG_KINDS ? b->dock : UI_BG_OFF, ch = b->chat < UI_BG_KINDS ? b->chat : UI_BG_OFF;
    if (d == ch && d == UI_BG_OFF) snprintf(out, cap, "%s", ui_str(S_BG_OFF));
    else if (d == ch) snprintf(out, cap, ui_str(S_BG_SUB_SAME), ui_str(BG_KIND_STR[d]));
    else snprintf(out, cap, ui_str(S_BG_SUB_TWO), ui_str(BG_KIND_STR[d]), ui_str(BG_KIND_STR[ch]));
}

/* a tile chosen (2 px accent border, label 600 #F2F2F2) or not (2 px
 * #2A2A2E, 500 secondary) */
static void bg_paint(bg_ctx_t *c)
{
    const ui_bg_prefs_t *b = ui_bg_prefs();
    for (int r = 0; r < 2; r++) {
        int sel = r == 0 ? b->dock : b->chat;
        for (int k = 0; k < UI_BG_KINDS; k++) {
            bool on = k == sel;
            lv_obj_set_style_border_color(c->frame[r][k], UI_COL(on ? UI_C_ACC : UI_C_KEY), 0);
            lv_obj_set_style_text_font(c->label[r][k], on ? &ui_font_inter_600_13 : &ui_font_inter_500_13, 0);
            lv_obj_set_style_text_color(c->label[r][k], UI_COL(on ? UI_C_TEXT : UI_C_TEXT_SECONDARY), 0);
        }
    }
    ui_switch_set(c->sw, b->meteors);
}

static void bg_store(ui_page_t *p, const ui_bg_prefs_t *b)
{
    ui_bg_prefs_set(b);
    bg_paint(p->ctx);
    ui_page_t *st = ui_nav_find(&ui_pg_settings);
    if (st) st->dirty = true;
}

static void bg_tile_tapped(lv_event_t *e)
{
    ui_page_t *p = lv_event_get_user_data(e);
    int v = (int)(intptr_t)lv_obj_get_user_data(lv_event_get_current_target(e));
    ui_bg_prefs_t b = *ui_bg_prefs();
    if (v / UI_BG_KINDS == 0) b.dock = (uint8_t)(v % UI_BG_KINDS);
    else b.chat = (uint8_t)(v % UI_BG_KINDS);
    bg_store(p, &b);
}

static void bg_strength(lv_event_t *e)
{
    ui_bg_prefs_t b = *ui_bg_prefs();
    b.strength = (uint8_t)ui_segment_get(lv_event_get_current_target(e));
    bg_store(lv_event_get_user_data(e), &b);
}

static void bg_often(lv_event_t *e)
{
    ui_bg_prefs_t b = *ui_bg_prefs();
    b.often = (uint8_t)ui_segment_get(lv_event_get_current_target(e));
    bg_store(lv_event_get_user_data(e), &b);
}

static void bg_colour(lv_event_t *e)
{
    ui_bg_prefs_t b = *ui_bg_prefs();
    b.colour = (uint8_t)ui_segment_get(lv_event_get_current_target(e));
    bg_store(lv_event_get_user_data(e), &b);
}

static void bg_meteors(lv_event_t *e)
{
    ui_bg_prefs_t b = *ui_bg_prefs();
    b.meteors = !b.meteors;
    bg_store(lv_event_get_user_data(e), &b);
}

/* the design's captions here: 13 / 600, letter-space .08em, no padding */
static void bg_cap(lv_obj_t *col, ui_str_t text, bool gap)
{
    if (gap) {
        lv_obj_t *g = ui_box(col);
        lv_obj_set_size(g, 1, 4);
    }
    lv_obj_t *l = ui_cap(col, ui_str(text));
    lv_obj_set_style_text_letter_space(l, 1, 0);
    lv_obj_set_style_pad_hor(l, 0, 0);
}

static void bg_tiles(ui_page_t *p, lv_obj_t *col, int r)
{
    bg_ctx_t *c = p->ctx;
    lv_obj_t *row = ui_box(col);
    lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    for (int k = 0; k < UI_BG_KINDS; k++) {
        lv_obj_t *t = ui_box(row);
        lv_obj_set_size(t, BG_TILE_W, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(t, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(t, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_row(t, 8, 0);
        lv_obj_set_clickable(t, true);
        lv_obj_set_user_data(t, (void *)(intptr_t)(r * UI_BG_KINDS + k));
        lv_obj_add_event_cb(t, bg_tile_tapped, LV_EVENT_CLICKED, p);
        /* the frame: 58 high, radius 14, its 2 px border over the
         * preview (the preview rounds its own corners) */
        lv_obj_t *f = ui_box(t);
        lv_obj_set_size(f, BG_TILE_W, BG_TILE_H);
        lv_obj_set_style_radius(f, 14, 0);
        lv_obj_set_style_border_width(f, 2, 0);
        lv_obj_set_clickable(f, false);
        lv_obj_t *pv = ui_bg_preview(t, (ui_bg_kind_t)k, BG_TILE_W, BG_TILE_H, 14);
        if (pv) {
            lv_obj_set_pos(pv, 0, 0);
            lv_obj_move_to_index(pv, 0);
        }
        lv_obj_t *l = ui_label(t, &ui_font_inter_500_13, UI_C_TEXT_SECONDARY, 16, ui_str(BG_KIND_STR[k]));
        lv_obj_set_clickable(l, false);
        c->frame[r][k] = f;
        c->label[r][k] = l;
    }
}

/* a row: the 16 / 500 label at the left, its control at the right */
static lv_obj_t *bg_row(lv_obj_t *col, ui_str_t text)
{
    lv_obj_t *r = ui_box(col);
    lv_obj_set_size(r, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(r, 12, 0);
    ui_label(r, &ui_font_inter_500_16, UI_C_TEXT, 22, ui_str(text));
    return r;
}

/* the small segment: w wide, padding 3, gap 3, items 34, 13 / 600 */
static lv_obj_t *bg_seg(lv_obj_t *row, int w, ui_str_t a, ui_str_t b, ui_str_t c3, int sel, lv_event_cb_t cb,
                        ui_page_t *p)
{
    const char *labels[3] = { ui_str(a), ui_str(b), ui_str(c3) };
    lv_obj_t *s = ui_segment(row, labels, 3, sel, cb, p);
    lv_obj_set_size(s, w, 34 + 6);
    lv_obj_set_style_pad_all(s, 3, 0);
    lv_obj_set_style_pad_column(s, 3, 0);
    for (uint32_t i = 0; i < lv_obj_get_child_count(s); i++) {
        lv_obj_t *it = lv_obj_get_child(s, i);
        lv_obj_set_height(it, 34);
        lv_obj_set_style_text_font(lv_obj_get_child(it, 0), &ui_font_inter_600_13, 0);
    }
    return s;
}

static void bg_build(ui_page_t *p)
{
    bg_ctx_t *c = p->ctx;
    const ui_bg_prefs_t *b = ui_bg_prefs();
    lv_obj_t *col = page_column(p, ui_str(S_BACKGROUNDS));
    /* SettingsBackgrounds: padding 14px 24px 16px, gap 12 */
    lv_obj_set_style_pad_top(col, 14, 0);
    lv_obj_set_style_pad_bottom(col, 16, 0);
    lv_obj_set_style_pad_row(col, 12, 0);
    bg_cap(col, S_CAP_DOCK, false);
    bg_tiles(p, col, 0);
    bg_cap(col, S_CAP_CHATS, true);
    bg_tiles(p, col, 1);
    lv_obj_t *r = bg_row(col, S_STRENGTH);
    bg_seg(r, 220, S_SUBTLE, S_MEDIUM, S_FULL, b->strength, bg_strength, p);
    bg_cap(col, S_CAP_METEORS, true);
    r = bg_row(col, S_SHOW_METEORS);
    c->sw = ui_switch(r, b->meteors);
    lv_obj_set_clickable(r, true);
    lv_obj_add_event_cb(r, bg_meteors, LV_EVENT_CLICKED, p);
    r = bg_row(col, S_HOW_OFTEN);
    bg_seg(r, 240, S_RARE, S_SOMETIMES, S_OFTEN, b->often, bg_often, p);
    r = bg_row(col, S_COLOUR);
    bg_seg(r, 240, S_WHITE, S_COL_GOLD, S_BOTH, b->colour, bg_colour, p);
    bg_paint(c);
}

const ui_page_def_t ui_pg_set_bg = {
    .name = "backgrounds",
    .build = bg_build,
    .ctx_size = sizeof(bg_ctx_t),
};

/* ======================================================================
 * Typing (Phone 17c, KbHelp): the keyboard's nine gestures, the texts of
 * guide-typing.md. Under the top bar padding 2 24 0; rows of a Leuchtring
 * 44 (icon 20), 14 px to the text, padding 8 0, a line below; title
 * 16/600, one line of 14 px secondary text 2 px under it.
 * ====================================================================*/

static const struct {
    const lv_image_dsc_t *icon;
    ui_str_t title, sub;
} s_gestures[] = {
    { &ui_img_lr_kb_tap_44, S_KB_TAP, S_KB_TAP_SUB },
    { &ui_img_lr_kb_up_44, S_KB_UP, S_KB_UP_SUB },
    { &ui_img_lr_kb_down_44, S_KB_DOWN, S_KB_DOWN_SUB },
    { &ui_img_lr_kb_hold_44, S_KB_HOLD, S_KB_HOLD_SUB },
    { &ui_img_lr_kb_space_44, S_KB_SPACE, S_KB_SPACE_SUB },
    { &ui_img_lr_kb_words_44, S_KB_WORDS, S_KB_WORDS_SUB },
    { &ui_img_lr_kb_caps_44, S_KB_CAPS, S_KB_CAPS_SUB },
    { &ui_img_lr_kb_stop_44, S_KB_STOP, S_KB_STOP_SUB },
    { &ui_img_lr_kb_smiley_44, S_KB_SMILEY, S_KB_SMILEY_SUB },
};

static void typing_build(ui_page_t *p)
{
    lv_obj_t *col = page_column(p, ui_str(S_TYPING));
    lv_obj_set_style_pad_top(col, 2, 0);
    lv_obj_set_style_pad_row(col, 0, 0);
    for (size_t i = 0; i < sizeof(s_gestures) / sizeof(s_gestures[0]); i++) {
        lv_obj_t *r = ui_box(col);
        lv_obj_set_size(r, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_style_pad_ver(r, 8, 0);
        lv_obj_set_style_pad_column(r, 14, 0);
        lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_border_side(r, LV_BORDER_SIDE_BOTTOM, 0);
        lv_obj_set_style_border_width(r, 1, 0);
        lv_obj_set_style_border_color(r, UI_COL(UI_C_LINE), 0);
        ui_overflow(r, 16);            /* the icon glow */
        ui_icon(r, s_gestures[i].icon, 44);
        lv_obj_t *t = ui_box(r);
        lv_obj_set_flex_grow(t, 1);
        lv_obj_set_height(t, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(t, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_row(t, 2, 0);
        lv_obj_t *h = ui_label(t, UI_F_ROW, UI_C_TEXT, 22, ui_str(s_gestures[i].title));
        lv_obj_set_width(h, lv_pct(100));
        lv_obj_t *s = ui_label(t, UI_F_SUB, UI_C_TEXT_SECONDARY, 19, ui_str(s_gestures[i].sub));
        lv_obj_set_width(s, lv_pct(100));
    }
}

const ui_page_def_t ui_pg_set_typing = {
    .name = "typing",
    .build = typing_build,
};

/* ======================================================================
 * Relays
 * ====================================================================*/

typedef struct {
    lv_obj_t *val[RELAY_MAX];
} relays_ctx_t;

static void relays_paint(ui_page_t *p)
{
    relays_ctx_t *c = p->ctx;
    for (int i = 0; i < RELAY_MAX; i++) {
        if (!c->val[i]) continue;
        relay_state_t st = relay_state(i);
        ui_str_t s = st == RS_OK ? S_RELAY_REACHABLE : st == RS_FAIL ? S_RELAY_UNREACHABLE
                   : st == RS_NOT_READY ? S_RELAY_NOT_CHECKABLE : S_RELAY_CHECKING;
        if (!p4_wifi_is_up() && st != RS_OK) s = S_RELAY_UNREACHABLE;
        lv_label_set_text(c->val[i], ui_str(s));
        lv_obj_set_style_text_color(c->val[i], UI_COL(st == RS_OK ? UI_C_ACC : UI_C_TEXT_SECONDARY), 0);
    }
}

static void relays_repaint(void)
{
    ui_page_t *p = ui_nav_find(&ui_pg_set_relays);
    if (p) relays_paint(p);
    p = ui_nav_find(&ui_pg_settings);
    if (p) settings_paint(p);
}

static void relay_row(relays_ctx_t *c, lv_obj_t *card, int i)
{
    smp_server_t *s = smp_servers_get(i);
    lv_obj_t *r = ui_card_row(card, NULL, s->host, smp_operators_get_name(s->op), false, NULL);
    lv_obj_t *t = lv_obj_get_child(lv_obj_get_child(r, 0), 0);
    ui_label_one_line(t);
    if (i < RELAY_MAX) c->val[i] = row_value(r, "");
}

/* Phone 18 addendum: the trusted file servers (approved "Always load
 * from this server"), each removable with one confirmation */
static void trusted_remove_yes(void *user)
{
    int i = (int)(intptr_t)user;
    if (sg_xftp_trusted_remove(i) != 0) ui_toast(ui_str(S_SERVER_NOT_REMOVED));
    ui_page_t *p = ui_nav_find(&ui_pg_set_relays);
    if (p) ui_nav_rebuild(p);
}

static void trusted_remove(lv_event_t *e)
{
    ui_page_t *p = ui_nav_top();
    if (!p || ui_nav_busy()) return;
    ui_sheet(p->root, &ui_img_lr_trash_56, ui_str(S_REMOVE_SERVER), ui_str(S_REMOVE_SERVER_TEXT), ui_str(S_REMOVE),
             true, trusted_remove_yes, lv_event_get_user_data(e));
}

static void trusted_servers(lv_obj_t *col)
{
    sg_xftp_trusted_t *t = heap_caps_calloc(64, sizeof(*t), MALLOC_CAP_SPIRAM);
    if (!t) return;
    int n = sg_xftp_trusted_list(t, 64);
    if (n > 64) n = 64;
    if (n > 0) {
        cap_gap(col, ui_str(S_CAP_TRUSTED), false);
        lv_obj_t *card = ui_card(col);
        for (int i = 0; i < n; i++) {
            char day[40], sub[64];
            ui_time_day(t[i].since, day, sizeof(day));
            snprintf(sub, sizeof(sub), ui_str(S_TRUSTED_SINCE), day);
            lv_obj_t *r = ui_card_row(card, NULL, t[i].host, sub, false, NULL);
            lv_obj_t *h = lv_obj_get_child(lv_obj_get_child(r, 0), 0);
            lv_obj_set_style_text_font(h, UI_F_MONO, 0);
            ui_label_one_line(h);
            lv_obj_t *rm = ui_box(r);
            lv_obj_set_size(rm, LV_SIZE_CONTENT, 44);
            lv_obj_set_style_pad_hor(rm, 8, 0);
            lv_obj_set_clickable(rm, true);
            lv_obj_center(ui_label(rm, UI_F_LABEL, UI_C_ACC, 20, ui_str(S_REMOVE)));
            lv_obj_add_event_cb(rm, trusted_remove, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        }
    }
    sodium_memzero(t, 64 * sizeof(*t));
    heap_caps_free(t);
}

static void relays_build(ui_page_t *p)
{
    relays_ctx_t *c = p->ctx;
    lv_obj_t *col = page_column(p, ui_str(S_RELAYS));
    int home = smp_servers_get_active_index();
    int n = smp_servers_count();
    cap_gap(col, ui_str(S_CAP_HOME_RELAY), true);
    lv_obj_t *card = ui_card(col);
    if (home >= 0 && home < n) relay_row(c, card, home);
    bool others = false;
    for (int i = 0; i < n && i < RELAY_MAX; i++) {
        if (i == home || !relay_listed(i)) continue;
        if (!others) {
            cap_gap(col, ui_str(S_CAP_OTHER_RELAYS), false);
            card = ui_card(col);
            others = true;
        }
        relay_row(c, card, i);
    }
    lv_obj_t *note = ui_label(col, UI_F_SMALL, UI_C_TEXT_SECONDARY, 19, ui_str(S_RELAYS_NOTE));
    lv_obj_set_width(note, lv_pct(100));
    lv_obj_set_style_pad_hor(note, 4, 0);
    lv_obj_set_style_margin_top(note, 4, 0);
    trusted_servers(col);
    relays_check(true);
    relays_paint(p);
}

static void relays_tick(ui_page_t *p)
{
    relays_paint(p);
}

const ui_page_def_t ui_pg_set_relays = {
    .name = "relays",
    .build = relays_build,
    .tick = relays_tick,
    .ctx_size = sizeof(relays_ctx_t),
};

/* ======================================================================
 * Display and language
 * ====================================================================*/

typedef struct {
    lv_obj_t *val, *slider, *tz_sub;
} display_ctx_t;

static void display_paint(ui_page_t *p)
{
    display_ctx_t *c = p->ctx;
    char off[16], t[64];
    ui_tz_offset_text(ui_tz_current(), off, sizeof(off));
    snprintf(t, sizeof(t), "%s, %s", ui_tz_city(ui_tz_current()), off);
    lv_label_set_text(c->tz_sub, t);
}

static void slider_changed(lv_event_t *e)
{
    ui_page_t *p = lv_event_get_user_data(e);
    display_ctx_t *c = p->ctx;
    int v = lv_slider_get_value(c->slider);
    bool store = lv_event_get_code(e) == LV_EVENT_RELEASED;
    ui_brightness_set(v, store);
    char t[16];
    snprintf(t, sizeof(t), "%d %%", v);
    lv_label_set_text(c->val, t);
}

static void lang_async(void *arg)
{
    (void)arg;
    ui_nav_rebuild_all();
}

static void lang_changed(lv_event_t *e)
{
    lv_obj_t *seg = lv_event_get_current_target(e);
    ui_lang_t l = ui_segment_get(seg) == 1 ? UI_LANG_DE : UI_LANG_EN;
    if (l == ui_lang()) return;
    ui_lang_set(l);
    lv_async_call(lang_async, NULL);
}

static void display_build(ui_page_t *p)
{
    display_ctx_t *c = p->ctx;
    lv_obj_t *col = page_column(p, ui_str(S_DISPLAY_LANG));
    cap_gap(col, ui_str(S_BRIGHTNESS), true);
    lv_obj_t *card = ui_card(col);
    lv_obj_t *r = ui_card_row(card, &ui_img_lr_display_44, ui_str(S_BRIGHTNESS), NULL, false, NULL);
    char t[16];
    snprintf(t, sizeof(t), "%d %%", ui_brightness());
    c->val = row_value(r, t);
    /* the slider: route-line track, gold fill, a 28 px knob like the
     * switch's (Settings.dc.html .sw) */
    lv_obj_t *sr = ui_box(card);
    lv_obj_set_size(sr, lv_pct(100), 56);
    lv_obj_set_style_pad_hor(sr, 24, 0);
    lv_obj_set_style_pad_bottom(sr, 12, 0);
    c->slider = lv_slider_create(sr);
    lv_obj_set_width(c->slider, lv_pct(100));
    lv_obj_set_height(c->slider, 8);
    lv_obj_center(c->slider);
    lv_slider_set_range(c->slider, 10, 100);
    lv_slider_set_value(c->slider, ui_brightness(), LV_ANIM_OFF);
    lv_obj_set_style_bg_color(c->slider, UI_COL(UI_C_KEY), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(c->slider, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(c->slider, 4, LV_PART_MAIN);
    lv_obj_set_style_bg_color(c->slider, UI_COL(UI_C_ACC), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(c->slider, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_radius(c->slider, 4, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(c->slider, UI_COL(UI_C_ON_GOLD), LV_PART_KNOB);
    lv_obj_set_style_bg_opa(c->slider, LV_OPA_COVER, LV_PART_KNOB);
    lv_obj_set_style_border_width(c->slider, 3, LV_PART_KNOB);
    lv_obj_set_style_border_color(c->slider, UI_COL(UI_C_ACC), LV_PART_KNOB);
    lv_obj_set_style_radius(c->slider, LV_RADIUS_CIRCLE, LV_PART_KNOB);
    lv_obj_set_style_pad_all(c->slider, 10, LV_PART_KNOB);
    lv_obj_set_ext_click_area(c->slider, 20);
    lv_obj_add_event_cb(c->slider, slider_changed, LV_EVENT_VALUE_CHANGED, p);
    lv_obj_add_event_cb(c->slider, slider_changed, LV_EVENT_RELEASED, p);
    /* the time zone, in the same card: its city and offset, the list
     * behind it */
    nav_row(card, &ui_img_lr_clock_44, S_TIME_ZONE, "", open_page, (void *)&ui_pg_set_tz, &c->tz_sub);
    display_paint(p);

    cap_gap(col, ui_str(S_LANGUAGE), false);
    static const char *const langs[] = { "English", "Deutsch" };
    lv_obj_t *seg = ui_segment(col, langs, 2, ui_lang() == UI_LANG_DE ? 1 : 0, lang_changed, NULL);
    lv_obj_set_width(seg, lv_pct(100));
}

const ui_page_def_t ui_pg_set_display = {
    .name = "display",
    .build = display_build,
    .shown = display_paint,
    .ctx_size = sizeof(display_ctx_t),
};

/* ======================================================================
 * Time zone: a list in the style of the Wi-Fi list, the zone in effect
 * marked (row colour and check) as the chosen network there
 * ====================================================================*/

typedef struct {
    lv_obj_t *card;
} tz_ctx_t;

static void tz_render(ui_page_t *p);

static void tz_tapped(lv_event_t *e)
{
    ui_page_t *p = lv_event_get_user_data(e);
    int i = (int)(intptr_t)lv_obj_get_user_data(lv_event_get_current_target(e));
    if (i == ui_tz_current()) return;
    ui_tz_set(i);
    /* every time shown is local: the pages below show them anew */
    ui_nav_rebuild_below();
    tz_render(p);
}

static void tz_render(ui_page_t *p)
{
    tz_ctx_t *c = p->ctx;
    for (int i = 0; i < ui_tz_count(); i++) {
        lv_obj_t *r = lv_obj_get_child(c->card, i);
        bool on = i == ui_tz_current();
        lv_obj_set_style_bg_color(r, UI_COL(UI_C_ACC_SELECTED), 0);
        lv_obj_set_style_bg_opa(r, on ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        lv_obj_set_hidden(lv_obj_get_child(r, -1), !on);
    }
}

static void tz_build(ui_page_t *p)
{
    tz_ctx_t *c = p->ctx;
    lv_obj_t *col = page_column(p, ui_str(S_TIME_ZONE));
    c->card = ui_card(col);
    for (int i = 0; i < ui_tz_count(); i++) {
        char off[16];
        ui_tz_offset_text(i, off, sizeof(off));
        lv_obj_t *r = ui_card_row(c->card, NULL, ui_tz_city(i), off, false, NULL);
        lv_obj_set_user_data(r, (void *)(intptr_t)i);
        ui_style_pressable(r, UI_C_ACC_SELECTED);
        lv_obj_add_event_cb(r, tz_tapped, LV_EVENT_CLICKED, p);
        ui_icon(r, &ui_img_lr_check_28, 28);
    }
    tz_render(p);
    /* the zone in effect in view */
    lv_obj_update_layout(col);
    lv_obj_scroll_to_view(lv_obj_get_child(c->card, ui_tz_current()), LV_ANIM_OFF);
}

const ui_page_def_t ui_pg_set_tz = {
    .name = "time zone",
    .build = tz_build,
    .ctx_size = sizeof(tz_ctx_t),
};

/* ======================================================================
 * Storage
 * ====================================================================*/

typedef struct {
    lv_obj_t *sd_sub, *hist_sub, *copy_sw;
} storage_ctx_t;

static void storage_paint(ui_page_t *p)
{
    storage_ctx_t *c = p->ctx;
    char t[64], a[24], b[24];
    if (!s_store.valid) {
        lv_label_set_text(c->sd_sub, ui_str(S_RELAY_CHECKING));
        lv_label_set_text(c->hist_sub, "");
        return;
    }
    if (!s_store.has_sd) {
        lv_label_set_text(c->sd_sub, ui_str(S_NO_SD));
        lv_label_set_text(c->hist_sub, ui_str(S_NO_SD));
        return;
    }
    ui_size_text(s_store.free, a, sizeof(a));
    ui_size_text(s_store.total, b, sizeof(b));
    snprintf(t, sizeof(t), ui_str(S_SD_SIZE), a, b);
    lv_label_set_text(c->sd_sub, t);
    ui_size_text(s_store.history, a, sizeof(a));
    snprintf(t, sizeof(t), ui_str(S_HISTORY_SUB), a);
    lv_label_set_text(c->hist_sub, t);
}

static void storage_repaint(void)
{
    ui_page_t *p = ui_nav_find(&ui_pg_set_storage);
    if (p) storage_paint(p);
    p = ui_nav_find(&ui_pg_settings);
    if (p) settings_paint(p);
}

/* Phone 18: "Copy attachments to the vault", per profile, on by default */
static void copy_tapped(lv_event_t *e)
{
    ui_page_t *p = lv_event_get_user_data(e);
    storage_ctx_t *c = p->ctx;
    bool on = !sg_files_auto_copy();
    if (sg_files_set_auto_copy(on) != SG_FILES_OK) {
        ui_toast(ui_str(S_SETTING_NOT_SAVED));
        return;
    }
    ui_switch_set(c->copy_sw, on);
}


/* a switch row with two balanced lines beside the switch */
static lv_obj_t *switch_row(lv_obj_t *card, ui_str_t title, ui_str_t sub_s, bool on, lv_obj_t **sw)
{
    lv_obj_t *r = ui_card_row(card, NULL, ui_str(title), ui_str(sub_s), false, NULL);
    lv_obj_t *sub = lv_obj_get_child(lv_obj_get_child(r, 0), 1);
    if (sub) {
        lv_label_set_long_mode(sub, LV_LABEL_LONG_MODE_WRAP);
        lv_obj_set_height(sub, LV_SIZE_CONTENT);
        ui_label_balance(sub, UI_W - 48 - 32 - 52 - 14);
    }
    *sw = ui_switch(r, on);
    lv_obj_set_clickable(r, true);
    return r;
}

static void storage_build(ui_page_t *p)
{
    storage_ctx_t *c = p->ctx;
    lv_obj_t *col = page_column(p, ui_str(S_STORAGE));
    lv_obj_t *card = ui_card(col);
    ui_card_row(card, NULL, ui_str(S_SD_CARD), "", false, &c->sd_sub);
    ui_card_row(card, NULL, ui_str(S_HISTORY_SIZE), "", false, &c->hist_sub);
    if (sg_files_ready()) {
        lv_obj_t *vc = ui_card(col);
        lv_obj_t *r = switch_row(vc, S_SET_COPY, S_SET_COPY_SUB, sg_files_auto_copy(), &c->copy_sw);
        lv_obj_add_event_cb(r, copy_tapped, LV_EVENT_CLICKED, p);
        /* Phone 18f: "Remove metadata from received files" moved to Settings > Files */
    }
    storage_check();
    storage_paint(p);
}

const ui_page_def_t ui_pg_set_storage = {
    .name = "storage",
    .build = storage_build,
    .ctx_size = sizeof(storage_ctx_t),
};

/* ======================================================================
 * Files (Phone 18f, P18s-2-SettingsFiles): metadata when you send (on by
 * default, a contact can differ) and when you receive (off by default,
 * moved here from Storage)
 * ====================================================================*/

typedef struct {
    lv_obj_t *send_sw, *recv_sw;
    lv_obj_t *rec_sub;          /* Phone 24e: "Look for lost files": its state */
    char rec_text[96];
} files_ctx_t;

/* The two switches are stored in the vault's index, which is written as
 * a whole: on the UI's worker, the switch moves at once and goes back if
 * the store failed */
typedef struct {
    bool send;          /* which switch */
    bool on;
    int rc;
} fstore_t;

static fstore_t s_fstore;
static bool s_fstore_busy;

static void files_store_run(void *arg)
{
    fstore_t *f = arg;
    f->rc = f->send ? sg_send_set_strip_global(f->on) : sg_files_set_auto_clean(f->on);
}

static void files_store_done(void *arg)
{
    fstore_t *f = arg;
    s_fstore_busy = false;
    ui_page_t *p = ui_nav_find(&ui_pg_set_files);
    if (f->rc != 0) {
        ui_toast(ui_str(S_SETTING_NOT_SAVED));
        if (p) {
            files_ctx_t *c = p->ctx;
            ui_switch_set(f->send ? c->send_sw : c->recv_sw, !f->on);
        }
    }
    ui_page_t *st = ui_nav_find(&ui_pg_settings);
    if (st) settings_paint(st);
}

static void files_switch(ui_page_t *p, bool send)
{
    files_ctx_t *c = p->ctx;
    if (s_fstore_busy) return;
    bool on = !(send ? sg_send_strip_global() : sg_files_auto_clean());
    s_fstore = (fstore_t){ .send = send, .on = on };
    if (!ui_work(files_store_run, files_store_done, &s_fstore)) {
        ui_toast(ui_str(S_SETTING_NOT_SAVED));
        return;
    }
    s_fstore_busy = true;
    ui_switch_set(send ? c->send_sw : c->recv_sw, on);
}

static void files_send_tapped(lv_event_t *e)
{
    files_switch(lv_event_get_user_data(e), true);
}

/* Phone 18 addendum 4: "Remove metadata from received files", per profile,
 * off by default */
static void files_recv_tapped(lv_event_t *e)
{
    files_switch(lv_event_get_user_data(e), false);
}

/* the row of P18s-2: Leuchtring 44, title, two lines, the switch */
static lv_obj_t *icon_switch_row(lv_obj_t *card, const lv_image_dsc_t *icon, ui_str_t title, ui_str_t sub_s, bool on,
                                 lv_obj_t **sw)
{
    lv_obj_t *sub = NULL;
    lv_obj_t *r = ui_card_row(card, icon, ui_str(title), ui_str(sub_s), false, &sub);
    if (sub) {
        lv_label_set_long_mode(sub, LV_LABEL_LONG_MODE_WRAP);
        lv_obj_set_height(sub, LV_SIZE_CONTENT);
        ui_label_balance(sub, UI_W - 48 - 32 - 44 - 14 - 52 - 14);
    }
    *sw = ui_switch(r, on);
    lv_obj_set_clickable(r, true);
    return r;
}

/* the note under a card: 13/18, #8A8A92 */
static void files_note(lv_obj_t *col, ui_str_t s)
{
    lv_obj_t *l = ui_label(col, &ui_font_inter_400_13, 0x8A8A92, 18, ui_str(s));
    lv_obj_set_width(l, lv_pct(100));
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_style_pad_hor(l, 4, 0);
    lv_obj_set_style_margin_top(l, 4, 0);
    lv_obj_set_style_margin_bottom(l, 6, 0);
    ui_label_balance(l, UI_W - 48 - 8);        /* P18s-2: two even lines */
}

/* Phone 24e: the recovery row's line: what it does, its progress, its
 * result (counts only) */
static void rec_paint(ui_page_t *p)
{
    files_ctx_t *c = p->ctx;
    if (!c->rec_sub) return;
    p4_recover_t r;
    p4_files_recover_get(&r);
    char t[96];
    switch (r.state) {
    case P4_REC_RUNNING:
        if (r.total < 0) snprintf(t, sizeof(t), "%s", ui_str(S_REC_LOOKING));
        else snprintf(t, sizeof(t), ui_str(S_REC_CHECKING), r.checked < r.total ? r.checked + 1 : r.total, r.total);
        break;
    case P4_REC_DONE:
        if (r.recovered > 0) snprintf(t, sizeof(t), ui_str_n(S_REC_DONE_1, S_REC_DONE_N, r.recovered), r.recovered);
        else snprintf(t, sizeof(t), "%s", ui_str(S_REC_NONE));
        break;
    case P4_REC_STOPPED: snprintf(t, sizeof(t), ui_str(S_REC_STOPPED), r.recovered); break;
    case P4_REC_FAILED: snprintf(t, sizeof(t), "%s", ui_str(S_REC_FAILED)); break;
    default: snprintf(t, sizeof(t), "%s", ui_str(S_REC_LINE)); break;
    }
    if (strcmp(t, c->rec_text) == 0) return;
    snprintf(c->rec_text, sizeof(c->rec_text), "%s", t);
    lv_label_set_text(c->rec_sub, t);
    ui_label_balance(c->rec_sub, UI_W - 48 - 32 - 44 - 14);
}

static void rec_tapped(lv_event_t *e)
{
    ui_page_t *p = lv_event_get_user_data(e);
    p4_recover_t r;
    p4_files_recover_get(&r);
    if (r.state == P4_REC_RUNNING) p4_files_recover_stop();
    else if (!p4_files_recover_start()) ui_toast(ui_str(S_SEARCH_NOT_STARTED));
    rec_paint(p);
}

static void files_tick(ui_page_t *p)
{
    rec_paint(p);
}

static void files_build(ui_page_t *p)
{
    files_ctx_t *c = p->ctx;
    lv_obj_t *col = page_column(p, ui_str(S_SET_FILES));
    cap_gap(col, ui_str(S_FILES_CAP_SEND), true);
    lv_obj_t *card = ui_card(col);
    lv_obj_t *r = icon_switch_row(card, &ui_img_lr_shield_check_44, S_META_REMOVE, S_FILES_SEND_LINE,
                                  sg_send_strip_global(), &c->send_sw);
    lv_obj_add_event_cb(r, files_send_tapped, LV_EVENT_CLICKED, p);
    files_note(col, S_FILES_SEND_NOTE);
    cap_gap(col, ui_str(S_FILES_CAP_RECV), false);
    card = ui_card(col);
    r = icon_switch_row(card, &ui_img_lr_download_44, S_META_REMOVE, S_FILES_RECV_LINE, sg_files_auto_clean(),
                        &c->recv_sw);
    lv_obj_add_event_cb(r, files_recv_tapped, LV_EVENT_CLICKED, p);
    files_note(col, S_FILES_RECV_NOTE);
    /* Phone 24e: files of this profile the Vault lost */
    cap_gap(col, ui_str(S_FILES_CAP_VAULT), false);
    card = ui_card(col);
    r = ui_card_row(card, &ui_img_lr_folder_44, ui_str(S_REC_TITLE), ui_str(S_REC_LINE), false, &c->rec_sub);
    if (c->rec_sub) {
        lv_label_set_long_mode(c->rec_sub, LV_LABEL_LONG_MODE_WRAP);
        lv_obj_set_height(c->rec_sub, LV_SIZE_CONTENT);
    }
    lv_obj_set_clickable(r, true);
    lv_obj_add_event_cb(r, rec_tapped, LV_EVENT_CLICKED, p);
    files_note(col, S_REC_NOTE);
    rec_paint(p);
}

const ui_page_def_t ui_pg_set_files = {
    .name = "files",
    .build = files_build,
    .tick = files_tick,
    .ctx_size = sizeof(files_ctx_t),
};

/* ======================================================================
 * About
 * ====================================================================*/

static const struct {
    const char *name;
    const char *licence;
} s_licences[] = {
    { "SimpleGo", "AGPL-3.0" },
    { "LVGL", "MIT" },
    { "esp_hosted, ESP-IDF", "Apache-2.0" },
    { "wolfSSL", "GPL-3.0-or-later" },
    { "libsodium", "ISC" },
    { "sntrup761", "Public domain" },
    { "zstd", "BSD-3-Clause" },
    { "cJSON", "MIT" },
    { "QR Code generator", "MIT" },
    { "FreeRTOS", "MIT" },
    { "lwIP", "BSD-3-Clause" },
    { "ST7701 init table", "Apache-2.0" },
    { "Inter, Space Grotesk", "SIL OFL 1.1" },
    { "Fluent Emoji (Microsoft)", "MIT" },
    { "flag-icons (P. Lipiridis)", "MIT" },
};

static void info_row(lv_obj_t *card, const char *title, const char *value)
{
    lv_obj_t *r = ui_card_row(card, NULL, title, NULL, false, NULL);
    lv_obj_set_style_min_height(r, 56, 0);
    lv_obj_t *v = ui_label(r, UI_F_SUB, UI_C_TEXT_SECONDARY, 19, value);
    lv_obj_set_style_text_align(v, LV_TEXT_ALIGN_RIGHT, 0);
}

static void about_build(ui_page_t *p)
{
    lv_obj_t *col = page_column(p, ui_str(S_ABOUT));
    const esp_app_desc_t *d = esp_app_get_description();
    char t[64];
    cap_gap(col, ui_str(S_CAP_FIRMWARE), true);
    lv_obj_t *card = ui_card(col);
    info_row(card, ui_str(S_VERSION), simplego_core_version());
    /* "Dec  5 2026" (the compiler's date) without the double space */
    snprintf(t, sizeof(t), "%.6s %.4s %.5s", d->date, d->date + 7, d->time);
    if (t[4] == ' ') memmove(t + 4, t + 5, strlen(t + 5) + 1);
    info_row(card, ui_str(S_BUILD), t);
    info_row(card, "ESP-IDF", esp_get_idf_version());
    uint32_t ma, mi, pa;
    if (p4_wifi_cp_version(&ma, &mi, &pa)) {
        snprintf(t, sizeof(t), "esp_hosted %lu.%lu.%lu", (unsigned long)ma, (unsigned long)mi, (unsigned long)pa);
        info_row(card, "ESP32-C6", t);
    }
    cap_gap(col, ui_str(S_CAP_LICENCES), false);
    card = ui_card(col);
    for (size_t i = 0; i < sizeof(s_licences) / sizeof(s_licences[0]); i++) {
        info_row(card, s_licences[i].name, s_licences[i].licence);
    }
}

const ui_page_def_t ui_pg_set_about = {
    .name = "about",
    .build = about_build,
};
