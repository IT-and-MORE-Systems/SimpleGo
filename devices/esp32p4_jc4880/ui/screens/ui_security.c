/**
 * SimpleGo - ui_security.c
 * Phone 19e: the security centre (GO held 2 s on the chat list;
 * P19e-1-SecHome), its Tor page (P19e-2-SecTor) and the short pages of the
 * tiles whose page or backend does not exist yet.
 *
 * What it shows is what the device knows: Tor's status interface (PUBLIC and
 * UNLOCKED class only; never a relay, guard, address, country, onion
 * address, server name or key), the calculator lock, the received-files
 * setting and the key store. What has no backend says so (rule 8).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_screens.h"
#include "p4_tor.h"
#include "ui_dock.h"
#include "widgets/ui_statusbar.h"
#include "sg_files.h"
#include "sg_profile.h"
#include "simplego_core.h"
#include "sg_relays.h"
#include "sg_transport.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>
#include "sodium.h"
#include "esp_timer.h"
#include "esp_log.h"

static const char *TAG = "UI_SEC";

#define TILE_W          210             /* two in 432 px, gap 12 */
#define TILE_H          84
#define SEG_H           36              /* one of the level's three */
#define TILE_ICON       40
#define TILE_TEXT_X     (TILE_ICON + 10)
#define TILE_TEXT_W     132             /* the tile less border, padding, icon and gap */
#define ROW_H           46
#define ROW_SEP         2
#define C_LEVEL_BG      0x0F0F11        /* the level control */
#define C_LEVEL_LINE    0x26262A
#define C_LEVEL_TEXT    0x8A8A92
#define C_GOOD          0x8FD9A8
#define C_DOT_GOOD      0x4CC377
#define C_WARN          0xF2A23A
#define PAINT_MS        500             /* the pages poll Tor twice a second */
#define RELAYS_FRESH_US (30LL * 1000 * 1000)    /* loaded and probed again */
#define PROBE_MS        4000
#define C_DOT_GREY      0x6E6E75

enum { T_TOR = 0, T_RELAYS, T_LOCK, T_EMG, T_CONTACTS, T_FILES, T_DEVICE, T_LEVEL, T_N };

static void back(lv_event_t *e)
{
    (void)e;
    ui_nav_pop();
}

/* a label's text only when it changed: no redraw for the same words */
static bool set_text(lv_obj_t *l, const char *text)
{
    if (strcmp(lv_label_get_text(l), text) == 0) return false;
    lv_label_set_text(l, text);
    return true;
}

static void set_colour(lv_obj_t *l, uint32_t c)
{
    if (!lv_color_eq(lv_obj_get_style_text_color(l, 0), UI_COL(c))) lv_obj_set_style_text_color(l, UI_COL(c), 0);
}

static const char *dec_sep(void)
{
    return ui_lang() == UI_LANG_DE ? "," : ".";
}

static void uptime_text(uint32_t min, char *out, size_t cap)
{
    if (min >= 60) snprintf(out, cap, "%lu h %lu min", (unsigned long)(min / 60), (unsigned long)(min % 60));
    else snprintf(out, cap, "%lu min", (unsigned long)min);
}

/* Tor's state in a word; good: ready */
static const char *tor_state(const p4_tor_view_t *v, bool *good)
{
    *good = false;
    switch (v->pub.phase) {
    case SG_TOR_PHASE_READY:
    case SG_TOR_PHASE_DIR_UPDATE:
        *good = true;
        return ui_str(S_SEC_READY);
    case SG_TOR_PHASE_RECONNECTING:
        return ui_str(p4_tor_rebuild_supported() ? S_SEC_REBUILDING : S_SEC_RECONNECTING);
    case SG_TOR_PHASE_LINK_LOST:
        return ui_str(S_SEC_LINK_LOST);
    case SG_TOR_PHASE_BLOCKED:
        return ui_str(S_SEC_BLOCKED);
    case SG_TOR_PHASE_OFF:
        return ui_str(S_SEC_OFF);
    default:
        return ui_str(S_SEC_STARTING);
    }
}

/* ======================================================================
 * a new Tor identity
 * ====================================================================*/

/* the status bar hears when Tor is ready again, wherever the user is */
static lv_timer_t *s_watch;

static void relays_wipe(void);

static void watch_tick(lv_timer_t *t)
{
    p4_tor_view_t v;
    bool on = p4_tor_view(&v);
    if (on && v.pub.phase != SG_TOR_PHASE_READY) return;
    if (on) ui_statusbar_local("Tor ready");
    lv_timer_delete(t);
    s_watch = NULL;
}

void ui_security_wipe(void)
{
    if (s_watch) lv_timer_delete(s_watch);
    s_watch = NULL;
    relays_wipe();
}

/* ======================================================================
 * the relays' data: loaded and probed on the worker task
 * ====================================================================*/

typedef enum { PR_CHECKING = 0, PR_OK, PR_FAIL, PR_NOT_READY } probe_state_t;

typedef struct {
    int nr, nf;
    sg_relay_use_t r[SG_RELAYS_MAX];
    sg_file_server_t f[SG_FILE_SERVERS_MAX];
} relays_t;

static relays_t *s_relays;                  /* the last load, NULL before it */
static uint8_t s_probe[SG_RELAYS_MAX + SG_FILE_SERVERS_MAX];
static int64_t s_relays_at;
static uint32_t s_relays_gen, s_wipe_gen;
static bool s_relays_loading;

typedef struct {
    uint32_t wipe_gen;
    relays_t d;
} load_t;

typedef struct {
    uint32_t gen;
    int idx;                                /* relays first, then file servers */
    char host[64];
    uint16_t port;
    uint8_t key_hash[32];
    sg_probe_result_t result;
} probe_t;

static void probe_next(int idx);

static void probe_run(void *arg)
{
    probe_t *pr = arg;
    pr->result = simplego_core_probe_relay(pr->host, pr->port, pr->key_hash, PROBE_MS);
}

static void probe_done(void *arg)
{
    probe_t *pr = arg;
    if (pr->gen == s_relays_gen && s_relays) {
        s_probe[pr->idx] = pr->result == SG_PROBE_REACHABLE ? PR_OK
                           : pr->result == SG_PROBE_NOT_READY ? PR_NOT_READY : PR_FAIL;
        probe_next(pr->idx + 1);
    }
    sodium_memzero(pr, sizeof(*pr));
    lv_free(pr);
}

/* One probe at a time, so that the lock never waits for a row of them.
 * The home relay is not probed: its connection says more. */
static void probe_next(int idx)
{
    while (s_relays && idx < s_relays->nr && s_relays->r[idx].home) idx++;
    if (!s_relays || idx >= s_relays->nr + s_relays->nf) return;
    probe_t *pr = lv_malloc_zeroed(sizeof(*pr));
    if (!pr) return;
    bool file = idx >= s_relays->nr;
    const sg_relay_use_t *r = file ? NULL : &s_relays->r[idx];
    const sg_file_server_t *f = file ? &s_relays->f[idx - s_relays->nr] : NULL;
    const char *host = file ? f->host : r->host;
    const char *onion = file ? f->onion_host : r->onion_host;
    bool tor_mode = simplego_core_transport_mode() == SG_TRANSPORT_TOR_STRICT;
    snprintf(pr->host, sizeof(pr->host), "%s", tor_mode && onion[0] ? onion : host);
    pr->port = file ? f->port : r->port;
    memcpy(pr->key_hash, file ? f->key_hash : r->key_hash, sizeof(pr->key_hash));
    pr->gen = s_relays_gen;
    pr->idx = idx;
    if (!ui_work(probe_run, probe_done, pr)) lv_free(pr);
}

static void load_run(void *arg)
{
    load_t *l = arg;
    l->d.nr = sg_relays_used(l->d.r, SG_RELAYS_MAX);
    l->d.nf = sg_file_servers_used(l->d.f, SG_FILE_SERVERS_MAX);
}

static void load_done(void *arg)
{
    load_t *l = arg;
    s_relays_loading = false;
    if (l->wipe_gen == s_wipe_gen) {
        if (!s_relays) s_relays = lv_malloc_zeroed(sizeof(*s_relays));
        if (s_relays) {
            *s_relays = l->d;
            s_relays_gen++;
            s_relays_at = esp_timer_get_time();
            memset(s_probe, PR_CHECKING, sizeof(s_probe));
            probe_next(0);
        }
    }
    sodium_memzero(l, sizeof(*l));
    lv_free(l);
}

/* loads again when the last load is old; cheap to call on every paint */
static void relays_refresh(void)
{
    if (s_relays_loading || (s_relays && esp_timer_get_time() - s_relays_at < RELAYS_FRESH_US)) return;
    load_t *l = lv_malloc_zeroed(sizeof(*l));
    if (!l) return;
    l->wipe_gen = s_wipe_gen;
    s_relays_loading = ui_work(load_run, load_done, l);
    if (!s_relays_loading) lv_free(l);
}

static void relays_wipe(void)
{
    s_wipe_gen++;
    s_relays_gen++;
    s_relays_at = 0;
    if (!s_relays) return;
    sodium_memzero(s_relays, sizeof(*s_relays));
    lv_free(s_relays);
    s_relays = NULL;
}

static bool tor_active(void)
{
    p4_tor_view_t v;
    sg_tor_status_unlocked_t u;
    return p4_tor_view(&v) && p4_tor_unlocked(&u);
}

/* a message relay's state: its word and dot */
static ui_str_t relay_state(int i, uint32_t *dot)
{
    *dot = C_DOT_GREY;
    if (!p4_wifi_is_up()) return S_SEC_NOT_REACHABLE;
    if (s_relays->r[i].home) {
        switch (smp_relay_link()) {
        case SG_RELAY_LINK_ONLINE: *dot = C_DOT_GOOD; return S_SEC_CONNECTED;
        case SG_RELAY_LINK_TRYING: *dot = C_WARN; return S_SEC_RECONNECTING;
        default: return S_SEC_NOT_REACHABLE;
        }
    }
    if (s_probe[i] == PR_OK) *dot = C_DOT_GOOD;
    if (s_probe[i] == PR_NOT_READY) *dot = C_WARN;
    return s_probe[i] == PR_OK ? S_SEC_REACHABLE : s_probe[i] == PR_FAIL ? S_SEC_NOT_REACHABLE
           : s_probe[i] == PR_NOT_READY ? S_SEC_RECONNECTING : S_SEC_CHECKING;
}

/* the tile's line */
static void relays_line(char *out, size_t cap, uint32_t *colour)
{
    *colour = UI_C_META;
    if (!p4_wifi_is_up()) {
        snprintf(out, cap, "%s", ui_str(S_SEC_DISCONNECTED));
        return;
    }
    int ok = 0, down = 0, open = 0, n = s_relays ? s_relays->nr : 0;
    for (int i = 0; i < n; i++) {
        uint32_t dot;
        ui_str_t st = relay_state(i, &dot);
        if (dot == C_DOT_GOOD) ok++;
        else if (st == S_SEC_NOT_REACHABLE) down++;
        else open++;
    }
    if (down) {
        snprintf(out, cap, ui_str(S_SEC_RELAYS_DOWN), down, n);
        *colour = C_WARN;
    } else if (!s_relays || open) {
        snprintf(out, cap, "%s", ui_str(S_SEC_CHECKING));
    } else {
        snprintf(out, cap, ui_str(tor_active() ? S_SEC_RELAYS_TOR : S_SEC_RELAYS_DIRECT), ok);
    }
}

/* ======================================================================
 * the security centre
 * ====================================================================*/

typedef struct {
    lv_obj_t *col, *title, *line, *seg[3], *seg_text[3];
    lv_obj_t *tile_line[T_N];
    lv_obj_t *plate, *plate_text, *plate_icon, *none_line;
    lv_timer_t *timer;
} centre_ctx_t;

/* the line under a tile's name: on one line, or two where it is too long;
 * an odd column height cannot sit centred in the tile */
static void tile_line_set(lv_obj_t *l, const char *text, uint32_t colour)
{
    set_colour(l, colour);
    /* too long for one line: two, broken at the dot between its parts */
    char two[96];
    lv_point_t sz = { 0 };
    lv_text_get_size(&sz, text, UI_F_SMALL, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    const char *dot = sz.x > TILE_TEXT_W ? strstr(text, " · ") : NULL;
    if (dot) {
        snprintf(two, sizeof(two), "%.*s\n%s", (int)(dot - text), text, dot + strlen(" · "));
        text = two;
    }
    if (!set_text(l, text)) return;
    lv_text_get_size(&sz, text, UI_F_SMALL, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    lv_obj_set_width(l, sz.x > TILE_TEXT_W ? TILE_TEXT_W : LV_SIZE_CONTENT);
    lv_obj_t *col = lv_obj_get_parent(l);
    lv_obj_set_style_pad_bottom(col, 0, 0);
    lv_obj_update_layout(col);
    if (lv_obj_get_height(col) & 1) lv_obj_set_style_pad_bottom(col, 1, 0);
}

/* the levels of the security assistant; LEVEL_CUSTOM: settings of one's own */
enum { LEVEL_STANDARD, LEVEL_ELEVATED, LEVEL_MAXIMUM, LEVEL_CUSTOM };

static ui_str_t level_name(int level)
{
    static const ui_str_t name[] = { S_SEC_STANDARD, S_SEC_ELEVATED, S_SEC_MAXIMUM, S_SEC_CUSTOM };
    return name[level];
}

static void centre_paint(ui_page_t *p)
{
    centre_ctx_t *c = p->ctx;
    p4_tor_view_t v;
    sg_tor_status_unlocked_t u;
    bool tor = p4_tor_view(&v) && p4_tor_unlocked(&u);
    char t[96], a[32];

    /* the status card. The level: Standard until the security assistant
     * exists (the only one there is); LEVEL_CUSTOM: none of the three */
    const int level = LEVEL_STANDARD;
    unsigned long leaks = tor ? (unsigned long)v.pub.leak_direct_tcp + v.pub.leak_dns + v.pub.leak_udp : 0;
    set_text(c->title, ui_str(leaks ? S_SEC_LEAK : S_SEC_PROTECTED));
    set_colour(c->title, leaks ? C_WARN : UI_C_TEXT);
    for (int i = 0; i < 3; i++) {
        bool on = i == level;
        lv_obj_set_style_bg_opa(c->seg[i], on ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        set_colour(c->seg_text[i], on ? UI_C_BACKGROUND : C_LEVEL_TEXT);
    }
    if (level == LEVEL_CUSTOM) {
        snprintf(t, sizeof(t), "%s", ui_str(S_SEC_CUSTOM));
    } else if (tor && v.pub.tor_only) {
        if (leaks == 1) snprintf(t, sizeof(t), "%s", ui_str(S_SEC_LINE_TOR_1));
        else snprintf(t, sizeof(t), ui_str(S_SEC_LINE_TOR), leaks);
    } else {
        snprintf(t, sizeof(t), "%s", ui_str(S_SEC_LINE_DIRECT));
    }
    set_text(c->line, t);

    bool good = false;
    if (tor) {
        const char *st = tor_state(&v, &good);
        if (good) {
            uptime_text(u.uptime_min, a, sizeof(a));
            snprintf(t, sizeof(t), "%s · %s", st, a);
        } else {
            snprintf(t, sizeof(t), "%s", st);
        }
    } else {
        snprintf(t, sizeof(t), "%s", ui_str(S_SEC_OFF));
    }
    tile_line_set(c->tile_line[T_TOR], t, good ? C_GOOD : UI_C_META);

    relays_refresh();
    uint32_t relays_colour;
    relays_line(t, sizeof(t), &relays_colour);
    tile_line_set(c->tile_line[T_RELAYS], t, relays_colour);

    if (!sg_profile_calc_enabled()) {
        snprintf(t, sizeof(t), "%s", ui_str(S_SEC_OFF));
    } else {
        static const ui_str_t after[UI_AUTOLOCK_COUNT] = { S_NOW, S_MIN_1, S_MIN_5, S_MIN_15 };
        int i = ui_autolock();
        snprintf(t, sizeof(t), "%s · %s",
                 ui_str(ui_dock_lock_kind() == UI_LOCK_DEACTIVATED ? S_SEC_DEACT : S_SEC_STANDBY),
                 ui_str(after[i >= 0 && i < UI_AUTOLOCK_COUNT ? i : 0]));
    }
    tile_line_set(c->tile_line[T_LOCK], t, UI_C_META);

    tile_line_set(c->tile_line[T_EMG], ui_str(sg_profile_emergency_is_set() ? S_SEC_PROFILE_B : S_SEC_OFF),
                  UI_C_META);
    tile_line_set(c->tile_line[T_CONTACTS], ui_str(S_SEC_NOT_SET), UI_C_META);
    tile_line_set(c->tile_line[T_FILES],
                  ui_str(sg_files_ready() && sg_files_auto_clean() ? S_SEC_META_REMOVED : S_SEC_META_KEPT),
                  UI_C_META);
    tile_line_set(c->tile_line[T_DEVICE], ui_str(S_SEC_SEALED), C_GOOD);
    tile_line_set(c->tile_line[T_LEVEL], ui_str(level_name(level)), UI_C_META);

    /* New identity: only where the call exists and Tor is ready */
    bool supported = tor && p4_tor_rebuild_supported();
    bool possible = supported && p4_tor_rebuild_possible();
    set_text(c->plate_text, ui_str(supported && !possible && v.pub.phase == SG_TOR_PHASE_RECONNECTING
                                   ? S_SEC_REBUILDING : S_SEC_NEW_ID));
    if (possible == lv_obj_has_state(c->plate, LV_STATE_DISABLED)) {
        if (possible) lv_obj_remove_state(c->plate, LV_STATE_DISABLED);
        else lv_obj_add_state(c->plate, LV_STATE_DISABLED);
        lv_obj_set_style_image_recolor(c->plate_icon, UI_COL(UI_C_TEXT_DISABLED), 0);
        lv_obj_set_style_image_recolor_opa(c->plate_icon, possible ? LV_OPA_TRANSP : LV_OPA_COVER, 0);
    }
    lv_obj_set_hidden(c->none_line, supported);
}

static void open_tile(lv_event_t *e)
{
    switch ((int)(intptr_t)lv_event_get_user_data(e)) {
    case T_TOR:
        ui_nav_push(&ui_pg_security_tor, 0, UI_TR_PUSH);
        break;
    case T_RELAYS:
        ui_nav_push(&ui_pg_security_relays, 0, UI_TR_PUSH);
        break;
    case T_LOCK:
        /* the calculator off: switch it on there; on: Standby or Deactivated */
        ui_nav_push(sg_profile_calc_enabled() ? &ui_pg_set_go : &ui_pg_set_lock, 0, UI_TR_PUSH);
        break;
    case T_EMG:
        ui_nav_push(&ui_pg_set_lock, 0, UI_TR_PUSH);
        break;
    case T_CONTACTS:
        ui_nav_push(&ui_pg_security_info, UI_SEC_INFO_CONTACTS, UI_TR_PUSH);
        break;
    case T_FILES:
        ui_nav_push(&ui_pg_set_storage, 0, UI_TR_PUSH);     /* the received files' switch */
        break;
    case T_DEVICE:
        ui_nav_push(&ui_pg_security_info, UI_SEC_INFO_DEVICE, UI_TR_PUSH);
        break;
    default:
        ui_nav_push(&ui_pg_security_info, UI_SEC_INFO_LEVEL, UI_TR_PUSH);
        break;
    }
}

static lv_obj_t *tile(lv_obj_t *col, int which, const lv_image_dsc_t *icon, ui_str_t name)
{
    lv_obj_t *t = ui_box(col);
    lv_obj_set_size(t, TILE_W, TILE_H);
    lv_obj_set_style_radius(t, 22, 0);
    lv_obj_set_style_bg_color(t, UI_COL(UI_C_SURFACE), 0);
    lv_obj_set_style_bg_opa(t, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_left(t, 16, 0);
    lv_obj_set_style_pad_right(t, 10, 0);
    ui_style_pressable(t, UI_C_LINE);
    ui_overflow(t, 16);
    lv_obj_add_event_cb(t, open_tile, LV_EVENT_CLICKED, (void *)(intptr_t)which);
    lv_obj_align(ui_icon(t, icon, TILE_ICON), LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_t *tx = ui_box(t);
    lv_obj_set_size(tx, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(tx, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(tx, 4, 0);
    lv_obj_align(tx, LV_ALIGN_LEFT_MID, TILE_TEXT_X, 0);
    lv_obj_set_clickable(tx, false);
    ui_label(tx, UI_F_LABEL, UI_C_TEXT_SECONDARY, 20, ui_str(name));
    lv_obj_t *line = ui_label(tx, UI_F_SMALL, UI_C_META, 17, "");
    return line;
}

static void rebuild_confirmed(void *user)
{
    (void)user;
    if (!p4_tor_rebuild()) return;
    ui_statusbar_local("New Tor identity ...");
    if (!s_watch) s_watch = lv_timer_create(watch_tick, 200, NULL);
    ui_page_t *p = ui_nav_top();
    if (p && p->def == &ui_pg_security) centre_paint(p);
}

static void new_identity(lv_event_t *e)
{
    ui_page_t *p = lv_event_get_user_data(e);
    if (!p4_tor_rebuild_possible()) return;
    ui_sheet(p->root, &ui_img_lr_sec_refresh_56, ui_str(S_SEC_ID_TITLE), ui_str(S_SEC_ID_TEXT),
             ui_str(S_SEC_REBUILD), false, rebuild_confirmed, NULL);
}

static lv_obj_t *column(ui_page_t *p, const char *title, int32_t h)
{
    ui_topbar(p->root, title, back, NULL);
    lv_obj_t *col = ui_box(p->root);
    lv_obj_set_pos(col, 0, UI_TOPBAR_H);
    lv_obj_set_size(col, UI_W, h);
    lv_obj_set_style_pad_hor(col, 24, 0);
    ui_scroll_ver(col);
    lv_obj_move_background(col);
    return col;
}

static void centre_timer(lv_timer_t *t)
{
    ui_page_t *p = lv_timer_get_user_data(t);
    if (ui_nav_top() == p && !ui_nav_busy()) centre_paint(p);
}

static void open_level(lv_event_t *e)
{
    (void)e;
    ui_nav_push(&ui_pg_security_info, UI_SEC_INFO_LEVEL, UI_TR_PUSH);
}

/* the level, named: three in one pill, the current one in gold */
static void level_control(centre_ctx_t *c, lv_obj_t *card)
{
    lv_obj_t *pill = ui_box(card);
    lv_obj_set_size(pill, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_radius(pill, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(pill, UI_COL(C_LEVEL_BG), 0);
    lv_obj_set_style_bg_opa(pill, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(pill, 2, 0);
    lv_obj_set_style_border_color(pill, UI_COL(C_LEVEL_LINE), 0);
    lv_obj_set_style_pad_all(pill, 4, 0);
    lv_obj_set_style_pad_column(pill, 4, 0);
    lv_obj_set_flex_flow(pill, LV_FLEX_FLOW_ROW);
    lv_obj_set_clickable(pill, true);
    lv_obj_add_event_cb(pill, open_level, LV_EVENT_CLICKED, NULL);
    for (int i = 0; i < 3; i++) {
        lv_obj_t *s = c->seg[i] = ui_box(pill);
        lv_obj_set_size(s, LV_SIZE_CONTENT, SEG_H);
        lv_obj_set_style_pad_hor(s, 14, 0);
        lv_obj_set_style_radius(s, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(s, UI_COL(UI_C_ACC_TOP), 0);
        lv_obj_set_style_bg_grad_color(s, UI_COL(UI_C_ACC), 0);
        lv_obj_set_style_bg_grad_dir(s, LV_GRAD_DIR_VER, 0);
        lv_obj_set_flex_flow(s, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(s, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_clickable(s, false);
        c->seg_text[i] = ui_label(s, UI_F_LABEL_S, C_LEVEL_TEXT, 18, ui_str(level_name(i)));
    }
}

static void centre_build(ui_page_t *p)
{
    centre_ctx_t *c = p->ctx;
    /* above the dock, which stays: a board that moves as one (no rows). The
     * page scrolls: the status has room, the tiles follow below */
    lv_obj_t *col = c->col = column(p, ui_str(S_SEC_TITLE), UI_H - UI_TOPBAR_H - UI_DOCK_H);
    lv_obj_set_style_pad_bottom(col, 24, 0);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_column(col, 12, 0);
    lv_obj_set_style_pad_row(col, 12, 0);

    lv_obj_t *card = ui_box(col);
    lv_obj_set_size(card, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_style_pad_top(card, 28, 0);
    lv_obj_set_style_pad_bottom(card, 22, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(card, 16, 0);
    ui_overflow(card, 16);
    ui_icon(card, &ui_img_lr_sec_shield_72, 72);
    c->title = ui_label(card, UI_F_TITLE, UI_C_TEXT, 28, "");
    level_control(c, card);
    c->line = ui_label(card, UI_F_SUB, UI_C_META, 20, "");
    lv_obj_set_width(c->line, lv_pct(100));
    lv_obj_set_style_text_align(c->line, LV_TEXT_ALIGN_CENTER, 0);

    c->tile_line[T_TOR] = tile(col, T_TOR, &ui_img_lr_sec_tor_40, S_SEC_T_TOR);
    c->tile_line[T_RELAYS] = tile(col, T_RELAYS, &ui_img_lr_sec_server_40, S_SEC_T_RELAYS);
    c->tile_line[T_LOCK] = tile(col, T_LOCK, &ui_img_lr_sec_lock_40, S_SEC_T_LOCK);
    c->tile_line[T_EMG] = tile(col, T_EMG, &ui_img_lr_sec_power_40, S_SEC_T_EMG);
    c->tile_line[T_CONTACTS] = tile(col, T_CONTACTS, &ui_img_lr_sec_verified_40, S_SEC_T_CONTACTS);
    c->tile_line[T_FILES] = tile(col, T_FILES, &ui_img_lr_sec_files_40, S_SEC_T_FILES);
    c->tile_line[T_DEVICE] = tile(col, T_DEVICE, &ui_img_lr_sec_chip_40, S_SEC_T_DEVICE);
    c->tile_line[T_LEVEL] = tile(col, T_LEVEL, &ui_img_lr_sec_bars_40, S_SEC_T_LEVEL);

    c->plate = ui_plate(col, ui_str(S_SEC_NEW_ID), new_identity, p);
    lv_obj_set_ignore_layout(c->plate, false);
    lv_obj_set_size(c->plate, lv_pct(100), 56);
    lv_obj_set_style_margin_top(c->plate, 16, 0);
    lv_obj_t *row = lv_obj_get_child(c->plate, 0);
    c->plate_text = lv_obj_get_child(row, 0);
    c->plate_icon = lv_image_create(row);
    lv_image_set_src(c->plate_icon, &ui_img_sec_refresh_dark);
    lv_obj_move_to_index(c->plate_icon, 0);

    c->none_line = ui_label(col, UI_F_SMALL, UI_C_META, 17, ui_str(S_SEC_NEW_ID_NONE));
    lv_obj_set_width(c->none_line, lv_pct(100));
    lv_obj_set_style_text_align(c->none_line, LV_TEXT_ALIGN_CENTER, 0);

    c->timer = lv_timer_create(centre_timer, PAINT_MS, p);
    centre_paint(p);
}

static void centre_destroy(ui_page_t *p)
{
    centre_ctx_t *c = p->ctx;
    if (c->timer) lv_timer_delete(c->timer);
    c->timer = NULL;
}

const ui_page_def_t ui_pg_security = {
    .name = "security",
    .go = UI_GO_HOME,
    .go_open = true,
    .build = centre_build,
    .destroy = centre_destroy,
    .shown = centre_paint,
    .ctx_size = sizeof(centre_ctx_t),
};

/* ======================================================================
 * rows of the Tor page and the short pages
 * ====================================================================*/

/* a card row: label left, value right; the value's label */
static lv_obj_t *kv_row(lv_obj_t *card, const char *label, uint32_t colour)
{
    bool first = lv_obj_get_child_count(card) == 0;
    lv_obj_t *r = ui_box(card);
    lv_obj_set_size(r, lv_pct(100), first ? ROW_H : ROW_H + ROW_SEP);
    lv_obj_set_style_pad_hor(r, 16, 0);
    if (!first) {
        lv_obj_set_style_border_side(r, LV_BORDER_SIDE_TOP, 0);
        lv_obj_set_style_border_width(r, ROW_SEP, 0);
        lv_obj_set_style_border_color(r, UI_COL(UI_C_LINE), 0);
    }
    lv_obj_align(ui_label(r, UI_F_BODY_S, UI_C_META, 20, label), LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_t *v = ui_label(r, UI_F_MONO, colour, 20, "");
    lv_obj_align(v, LV_ALIGN_RIGHT_MID, 0, 0);
    return v;
}

static void caption(lv_obj_t *col, const char *text, bool first)
{
    lv_obj_t *c = ui_cap(col, text);
    if (!first) lv_obj_set_style_margin_top(c, 2, 0);
}

static lv_obj_t *info_column(ui_page_t *p, const char *title)
{
    lv_obj_t *col = column(p, title, UI_H - UI_TOPBAR_H);
    ui_nav_rows(p, col);
    lv_obj_set_style_pad_top(col, 16, 0);
    lv_obj_set_style_pad_bottom(col, 20, 0);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col, 10, 0);
    return col;
}

/* a card holding one text, wrapped */
static void text_card(lv_obj_t *col, const char *head, const char *text)
{
    lv_obj_t *card = ui_card(col);
    lv_obj_set_style_pad_all(card, 16, 0);
    lv_obj_set_style_pad_row(card, 8, 0);
    lv_obj_t *h = ui_label(card, UI_F_HEAD, UI_C_TEXT, 22, head);
    lv_obj_set_width(h, lv_pct(100));
    lv_label_set_long_mode(h, LV_LABEL_LONG_MODE_WRAP);
    if (!text) return;
    lv_obj_t *t = ui_label(card, UI_F_BODY_S, UI_C_META, 21, text);
    lv_obj_set_width(t, lv_pct(100));
    lv_label_set_long_mode(t, LV_LABEL_LONG_MODE_WRAP);
}

/* ======================================================================
 * the Tor page
 * ====================================================================*/

enum {
    R_STATE = 0, R_MODE, R_UPTIME, R_CLOCK, R_GUARDS, R_VANGUARDS, R_LEAKS, R_CIRCUITS, R_ONION, R_DIRECTORY,
    R_MEMORY, R_N
};

typedef struct {
    bool active;                    /* built for a device with Tor */
    lv_obj_t *v[R_N], *dot;
    lv_obj_t *relay;                /* without Tor */
    lv_timer_t *timer;
} tor_ctx_t;

static void tor_paint(ui_page_t *p)
{
    tor_ctx_t *c = p->ctx;
    p4_tor_view_t v;
    sg_tor_status_unlocked_t u;
    bool tor = p4_tor_view(&v) && p4_tor_unlocked(&u);
    if (tor != c->active) {
        ui_nav_rebuild(p);
        return;
    }
    if (!tor) {
        set_text(c->relay, ui_str(ui_relay_home_online() ? S_SEC_CONNECTED : S_SEC_DISCONNECTED));
        return;
    }
    char t[96], a[32];
    bool good;
    const char *st = tor_state(&v, &good);
    set_text(c->v[R_STATE], st);
    lv_obj_set_style_bg_color(c->dot, UI_COL(good ? C_DOT_GOOD : C_WARN), 0);
    lv_obj_align_to(c->dot, c->v[R_STATE], LV_ALIGN_OUT_LEFT_MID, -8, 0);

    const char *link = u.link_type == SG_TOR_LINK_ETHERNET ? ui_str(S_SEC_CABLE)
                     : u.link_type == SG_TOR_LINK_WIFI ? ui_str(S_WIFI) : ui_str(S_SEC_DISCONNECTED);
    if (v.pub.tor_only) snprintf(t, sizeof(t), ui_str(S_SEC_MODE_V), link);
    else snprintf(t, sizeof(t), "%s", link);
    set_text(c->v[R_MODE], t);

    uptime_text(u.uptime_min, a, sizeof(a));
    if (u.reconnects == 1) snprintf(t, sizeof(t), ui_str(S_SEC_RECONNECT_1), a);
    else snprintf(t, sizeof(t), ui_str(S_SEC_RECONNECT_N), a, (unsigned)u.reconnects);
    set_text(c->v[R_UPTIME], t);

    if (u.clock_relays_heard == 0xFF || u.clock_relays_agree == 0xFF || u.clock_spread_ds == 0xFFFF) {
        snprintf(t, sizeof(t), "%s", ui_str(S_SEC_UNKNOWN));
    } else {
        snprintf(a, sizeof(a), "%u%s%u", u.clock_spread_ds / 10, dec_sep(), u.clock_spread_ds % 10);
        snprintf(t, sizeof(t), ui_str(S_SEC_CLOCK_V), (unsigned)u.clock_relays_agree,
                 (unsigned)u.clock_relays_heard, a);
    }
    set_text(c->v[R_CLOCK], t);

    if (u.guards_usable == 0xFF) snprintf(t, sizeof(t), "%s", ui_str(S_SEC_UNKNOWN));
    else snprintf(t, sizeof(t), ui_str(S_SEC_GUARDS_V), (unsigned)u.guards_usable);
    set_text(c->v[R_GUARDS], t);

    /* version 1 of the interface has no vanguards field */
    set_text(c->v[R_VANGUARDS], ui_str(S_SEC_NOT_REPORTED));

    snprintf(t, sizeof(t), ui_str(S_SEC_LEAKS_V), (unsigned long)v.pub.leak_direct_tcp,
             (unsigned long)v.pub.leak_dns, (unsigned long)v.pub.leak_udp);
    set_text(c->v[R_LEAKS], t);

    if (u.circuits_open == 0xFFFF) snprintf(t, sizeof(t), "%s", ui_str(S_SEC_UNKNOWN));
    else snprintf(t, sizeof(t), "%u", (unsigned)u.circuits_open);
    set_text(c->v[R_CIRCUITS], t);
    if (u.onion_streams == 0xFFFF) snprintf(t, sizeof(t), "%s", ui_str(S_SEC_UNKNOWN));
    else snprintf(t, sizeof(t), "%u", (unsigned)u.onion_streams);
    set_text(c->v[R_ONION], t);

    if (u.dir_age_min < 0 || u.dir_relays == 0xFFFF) {
        snprintf(t, sizeof(t), "%s", ui_str(S_SEC_UNKNOWN));
    } else {
        if (u.dir_relays >= 1000) {
            snprintf(a, sizeof(a), "%u%s%03u", u.dir_relays / 1000, ui_lang() == UI_LANG_DE ? "." : ",",
                     u.dir_relays % 1000);
        } else {
            snprintf(a, sizeof(a), "%u", (unsigned)u.dir_relays);
        }
        snprintf(t, sizeof(t), ui_str(S_SEC_DIRECTORY_V), (int)u.dir_age_min, a);
    }
    set_text(c->v[R_DIRECTORY], t);

    if (u.tor_heap_half_mb == 0xFFFF) snprintf(t, sizeof(t), "%s", ui_str(S_SEC_UNKNOWN));
    else snprintf(t, sizeof(t), "%u%s%u MB", u.tor_heap_half_mb / 2, dec_sep(), (u.tor_heap_half_mb % 2) * 5);
    set_text(c->v[R_MEMORY], t);
}

static void tor_timer(lv_timer_t *t)
{
    ui_page_t *p = lv_timer_get_user_data(t);
    if (ui_nav_top() == p && !ui_nav_busy()) tor_paint(p);
}

static void tor_build(ui_page_t *p)
{
    tor_ctx_t *c = p->ctx;
    p4_tor_view_t view;
    sg_tor_status_unlocked_t un;
    c->active = p4_tor_view(&view) && p4_tor_unlocked(&un);
    lv_obj_t *col = info_column(p, ui_str(S_SEC_T_TOR));
    lv_obj_set_style_pad_top(col, 15, 0);
    lv_obj_set_style_pad_row(col, 11, 0);
    caption(col, ui_str(S_CAP_CONNECTION), true);
    if (!c->active) {
        /* cancelled on the start screen: Tor is there but stopped */
        text_card(col, ui_str(p4_tor_offline() ? S_TOR_START_SUB : S_SEC_NO_TOR), NULL);
        lv_obj_t *card = ui_card(col);
        c->relay = kv_row(card, ui_str(S_SEC_RELAY), UI_C_TEXT);
        set_text(kv_row(card, ui_str(S_SEC_ENCRYPTION), UI_C_TEXT), "TLS 1.3");
    } else {
        lv_obj_t *card = ui_card(col);
        c->v[R_STATE] = kv_row(card, ui_str(S_SEC_STATE), UI_C_TEXT);
        c->dot = ui_box(lv_obj_get_parent(c->v[R_STATE]));
        lv_obj_set_size(c->dot, 8, 8);
        lv_obj_set_style_radius(c->dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(c->dot, LV_OPA_COVER, 0);
        c->v[R_MODE] = kv_row(card, ui_str(S_SEC_MODE), UI_C_ACC_TOP);
        c->v[R_UPTIME] = kv_row(card, ui_str(S_SEC_UPTIME), UI_C_TEXT);
        caption(col, ui_str(S_SEC_CAP_PROT), false);
        card = ui_card(col);
        c->v[R_CLOCK] = kv_row(card, ui_str(S_SEC_CLOCK), UI_C_TEXT);
        c->v[R_GUARDS] = kv_row(card, ui_str(S_SEC_GUARDS), UI_C_TEXT);
        c->v[R_VANGUARDS] = kv_row(card, ui_str(S_SEC_VANGUARDS), UI_C_TEXT);
        c->v[R_LEAKS] = kv_row(card, ui_str(S_SEC_LEAKS), UI_C_ACC_TOP);
        caption(col, ui_str(S_SEC_CAP_NET), false);
        card = ui_card(col);
        c->v[R_CIRCUITS] = kv_row(card, ui_str(S_SEC_CIRCUITS), UI_C_TEXT);
        c->v[R_ONION] = kv_row(card, ui_str(S_SEC_ONION), UI_C_TEXT);
        c->v[R_DIRECTORY] = kv_row(card, ui_str(S_SEC_DIRECTORY), UI_C_TEXT);
        c->v[R_MEMORY] = kv_row(card, ui_str(S_SEC_MEMORY), UI_C_TEXT);
    }
    c->timer = lv_timer_create(tor_timer, PAINT_MS, p);
    tor_paint(p);
}

static void tor_destroy(ui_page_t *p)
{
    tor_ctx_t *c = p->ctx;
    if (c->timer) lv_timer_delete(c->timer);
    c->timer = NULL;
}

const ui_page_def_t ui_pg_security_tor = {
    .name = "security_tor",
    .build = tor_build,
    .destroy = tor_destroy,
    .shown = tor_paint,
    .ctx_size = sizeof(tor_ctx_t),
};

/* ======================================================================
 * the Relays page
 * ====================================================================*/

typedef struct {
    lv_obj_t *state, *dot, *queues, *answer, *addr, *button;
} relay_card_t;

typedef struct {
    relay_card_t card[SG_RELAYS_MAX + SG_FILE_SERVERS_MAX];
    uint32_t gen, shape;
    lv_timer_t *timer;
} relays_ctx_t;

/* what the cards are built from: another value, another build */
static uint32_t relays_shape(void)
{
    if (!s_relays) return 0;
    uint32_t h = 2166136261u;
#define MIX(v) (h = (h ^ (uint32_t)(v)) * 16777619u)
    MIX(s_relays->nr);
    MIX(s_relays->nf);
    for (int i = 0; i < s_relays->nr; i++) {
        const sg_relay_use_t *r = &s_relays->r[i];
        for (const char *p = r->host; *p; p++) MIX(*p);
        MIX(r->port);
        MIX(r->subscribed >= 0);
        MIX(r->answer_ms >= 0);
    }
    for (int i = 0; i < s_relays->nf; i++)
        for (const char *p = s_relays->f[i].host; *p; p++) MIX(*p);
#undef MIX
    return h | 1;
}

static void server_title(uint8_t op, unsigned number, const char *host, bool files, char *out, size_t cap)
{
    const char *who = op == SMP_OP_SIMPLEX ? "SimpleX Chat" : op == SMP_OP_FLUX ? "Flux"
                      : op == SMP_OP_SIMPLEGO ? "IT & MORE Systems" : ui_str(S_SEC_OP_OWN);
    char name[32];
    if (op == SMP_OP_SIMPLEX || op == SMP_OP_FLUX) snprintf(name, sizeof(name), "%.*s", (int)strcspn(host, "."), host);
    else snprintf(name, sizeof(name), ui_str(files ? S_SEC_SERVER_N : S_SEC_RELAY_N), number);
    snprintf(out, cap, "%s · %s", who, name);
}

static ui_str_t route_of(const char *host, const char *onion, bool tor)
{
    if (!tor) return S_SEC_ROUTE_DIRECT;
    size_t n = strlen(host);
    bool is_onion = onion[0] || (n > 6 && strcasecmp(host + n - 6, ".onion") == 0);
    return is_onion ? S_SEC_ROUTE_ONION : S_SEC_ROUTE_TOR;
}

/* "Show address": the full address in this card until the page is left */
static void show_address(lv_event_t *e)
{
    ui_page_t *p = ui_nav_top();
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    if (!p || p->def != &ui_pg_security_relays || !s_relays) return;
    relay_card_t *card = &((relays_ctx_t *)p->ctx)->card[i];
    bool show = lv_obj_is_hidden(card->addr);
    if (show) {
        bool file = i >= s_relays->nr;
        const sg_relay_use_t *r = file ? NULL : &s_relays->r[i];
        const sg_file_server_t *f = file ? &s_relays->f[i - s_relays->nr] : NULL;
        char a[SG_RELAY_ADDR_MAX];
        if (!sg_server_address(file, file ? f->host : r->host, file ? f->onion_host : r->onion_host,
                               file ? f->port : r->port, file ? f->key_hash : r->key_hash, a, sizeof(a)))
            return;
        lv_label_set_text(card->addr, a);
    } else {
        lv_label_set_text(card->addr, "");
    }
    lv_obj_set_hidden(card->addr, !show);
    set_text(card->button, ui_str(show ? S_SEC_HIDE_ADDR : S_SEC_SHOW_ADDR));
}

static void server_card(lv_obj_t *col, relays_ctx_t *c, int i, const char *title)
{
    relay_card_t *k = &c->card[i];
    bool file = i >= s_relays->nr;
    const sg_relay_use_t *r = file ? NULL : &s_relays->r[i];
    const sg_file_server_t *f = file ? &s_relays->f[i - s_relays->nr] : NULL;
    lv_obj_t *card = ui_card(col);

    lv_obj_t *head = ui_box(card);
    lv_obj_set_size(head, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_style_pad_hor(head, 16, 0);
    lv_obj_set_style_pad_ver(head, 12, 0);
    lv_obj_t *t = ui_label(head, UI_F_HEAD, UI_C_TEXT, 22, title);
    lv_obj_set_width(t, lv_pct(100));
    lv_label_set_long_mode(t, LV_LABEL_LONG_MODE_WRAP);

    k->state = kv_row(card, ui_str(S_SEC_STATE), UI_C_TEXT);
    k->dot = ui_box(lv_obj_get_parent(k->state));
    lv_obj_set_size(k->dot, 8, 8);
    lv_obj_set_style_radius(k->dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(k->dot, LV_OPA_COVER, 0);
    set_text(kv_row(card, ui_str(S_SEC_ROUTE), UI_C_ACC_TOP),
             ui_str(route_of(file ? f->host : r->host, file ? f->onion_host : r->onion_host, tor_active())));
    if (file) {
        char n[32];
        snprintf(n, sizeof(n), ui_str(S_SEC_RECEIVED_V), (unsigned long)f->received);
        set_text(kv_row(card, ui_str(S_SEC_T_FILES), UI_C_TEXT), n);
    } else {
        /* a value the core does not have is left out */
        if (r->subscribed >= 0) k->queues = kv_row(card, ui_str(S_SEC_QUEUES), UI_C_TEXT);
        if (r->answer_ms >= 0) k->answer = kv_row(card, ui_str(S_SEC_ANSWER), UI_C_TEXT);
    }

    k->addr = ui_label(card, UI_F_SMALL, UI_C_TEXT_SECONDARY, 17, "");
    lv_obj_set_width(k->addr, lv_pct(100));
    lv_label_set_long_mode(k->addr, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_style_pad_hor(k->addr, 16, 0);
    lv_obj_set_style_pad_ver(k->addr, 8, 0);
    lv_obj_set_hidden(k->addr, true);

    lv_obj_t *b = ui_box(card);
    lv_obj_set_size(b, lv_pct(100), ROW_H + ROW_SEP);
    lv_obj_set_style_border_side(b, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_border_width(b, ROW_SEP, 0);
    lv_obj_set_style_border_color(b, UI_COL(UI_C_LINE), 0);
    ui_style_pressable(b, UI_C_LINE);
    lv_obj_add_event_cb(b, show_address, LV_EVENT_CLICKED, (void *)(intptr_t)i);
    k->button = ui_label(b, UI_F_LABEL, UI_C_ACC, 20, ui_str(S_SEC_SHOW_ADDR));
    lv_obj_center(k->button);
}

static void relays_paint(ui_page_t *p)
{
    relays_ctx_t *c = p->ctx;
    relays_refresh();
    if (relays_shape() != c->shape) {
        ui_nav_rebuild(p);
        return;
    }
    if (!s_relays) return;
    for (int i = 0; i < s_relays->nr + s_relays->nf; i++) {
        relay_card_t *k = &c->card[i];
        if (!k->state) continue;
        uint32_t dot = C_DOT_GREY;
        if (i < s_relays->nr) {
            set_text(k->state, ui_str(relay_state(i, &dot)));
            const sg_relay_use_t *r = &s_relays->r[i];
            char t[48];
            if (k->queues) {
                snprintf(t, sizeof(t), ui_str(S_SEC_QUEUES_V), r->subscribed);
                set_text(k->queues, t);
            }
            if (k->answer) {
                if (r->answer_ms < 100) snprintf(t, sizeof(t), "< 0%s1 s", dec_sep());
                else snprintf(t, sizeof(t), "%ld%s%ld s", (long)(r->answer_ms / 1000), dec_sep(),
                              (long)(r->answer_ms % 1000 / 100));
                set_text(k->answer, t);
            }
        } else {
            probe_state_t st = s_probe[i];
            if (st == PR_OK) dot = C_DOT_GOOD;
            if (st == PR_NOT_READY) dot = C_WARN;
            set_text(k->state, ui_str(st == PR_OK ? S_SEC_REACHABLE : st == PR_FAIL ? S_SEC_NOT_REACHABLE
                                      : st == PR_NOT_READY ? S_SEC_RECONNECTING : S_SEC_CHECKING));
        }
        lv_obj_set_style_bg_color(k->dot, UI_COL(dot), 0);
        lv_obj_align_to(k->dot, k->state, LV_ALIGN_OUT_LEFT_MID, -8, 0);
    }
}

static void relays_timer(lv_timer_t *t)
{
    ui_page_t *p = lv_timer_get_user_data(t);
    if (ui_nav_top() == p && !ui_nav_busy()) relays_paint(p);
}

static void relays_build(ui_page_t *p)
{
    relays_ctx_t *c = p->ctx;
    memset(c, 0, sizeof(*c));
    relays_refresh();
    c->shape = relays_shape();
    lv_obj_t *col = info_column(p, ui_str(S_SEC_T_RELAYS));
    caption(col, ui_str(S_SEC_CAP_SMP), true);
    if (!s_relays) {
        text_card(col, ui_str(S_SEC_CHECKING), NULL);
    } else {
        char title[96];
        for (int i = 0; i < s_relays->nr; i++) {
            const sg_relay_use_t *r = &s_relays->r[i];
            server_title(r->op, r->number, r->host, false, title, sizeof(title));
            server_card(col, c, i, title);
        }
        caption(col, ui_str(S_SEC_CAP_XFTP), false);
        if (!s_relays->nf) text_card(col, ui_str(S_SEC_NO_XFTP), NULL);
        for (int i = 0; i < s_relays->nf; i++) {
            const sg_file_server_t *f = &s_relays->f[i];
            server_title(f->op, f->number, f->host, true, title, sizeof(title));
            server_card(col, c, s_relays->nr + i, title);
        }
    }
    c->timer = lv_timer_create(relays_timer, PAINT_MS, p);
    relays_paint(p);
}

static void relays_destroy(ui_page_t *p)
{
    relays_ctx_t *c = p->ctx;
    if (c->timer) lv_timer_delete(c->timer);
    c->timer = NULL;
}

const ui_page_def_t ui_pg_security_relays = {
    .name = "security_relays",
    .build = relays_build,
    .destroy = relays_destroy,
    .shown = relays_paint,
    .ctx_size = sizeof(relays_ctx_t),
};

/* ======================================================================
 * the short pages: contacts, security level, this device
 * ====================================================================*/

static void info_build(ui_page_t *p)
{
    ui_str_t title = p->arg == UI_SEC_INFO_CONTACTS ? S_SEC_T_CONTACTS
                     : p->arg == UI_SEC_INFO_LEVEL ? S_SEC_T_LEVEL : S_SEC_T_DEVICE;
    lv_obj_t *col = info_column(p, ui_str(title));
    if (p->arg != UI_SEC_INFO_DEVICE) {
        text_card(col, ui_str(S_SEC_NOT_SET),
                  ui_str(p->arg == UI_SEC_INFO_CONTACTS ? S_SEC_CONTACTS_TEXT : S_SEC_LEVEL_TEXT));
        return;
    }
    lv_obj_t *card = ui_card(col);
    set_text(kv_row(card, ui_str(S_SEC_STORAGE), UI_C_TEXT), ui_str(S_SEC_ENCRYPTED));
    set_text(kv_row(card, ui_str(S_SEC_KEYS), UI_C_TEXT), ui_str(S_SEC_KEYS_STORE));
    set_text(kv_row(card, ui_str(S_SEC_OPENS), UI_C_TEXT),
             ui_str(sg_profile_calc_enabled() ? S_SEC_OPENS_CALC : S_SEC_OPENS_BOOT));
    set_text(kv_row(card, ui_str(S_SEC_FIRMWARE), UI_C_TEXT), simplego_core_version());
}

const ui_page_def_t ui_pg_security_info = {
    .name = "security_info",
    .build = info_build,
};

/* ======================================================================
 * test builds: every text against its box
 * ====================================================================*/

#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE

/* A label is cut if it cannot wrap and its text is wider than its box, or
 * if it leaves its parent; a row's label and value must not touch */
static void measure_obj(lv_obj_t *o, bool quiet, int *labels, int *bad)
{
    if (lv_obj_is_hidden(o)) return;
    if (lv_obj_check_type(o, &lv_label_class) && lv_label_get_text(o)[0]) {
        lv_area_t a, pa;
        lv_obj_get_coords(o, &a);
        lv_obj_get_coords(lv_obj_get_parent(o), &pa);
        lv_point_t sz = { 0 };
        bool wrap = lv_label_get_long_mode(o) == LV_LABEL_LONG_MODE_WRAP;
        lv_text_get_size(&sz, lv_label_get_text(o), lv_obj_get_style_text_font(o, 0),
                         lv_obj_get_style_text_letter_space(o, 0), 0,
                         wrap ? lv_obj_get_content_width(o) : LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        int32_t w = lv_obj_get_content_width(o);
        /* below a scrolling column's end is not cut: it scrolls there */
        lv_obj_t *par = lv_obj_get_parent(o);
        bool scrolls = lv_obj_get_scroll_bottom(par) > 0 || lv_obj_get_scroll_top(par) > 0;
        bool cut = sz.x > w + 1 || a.x1 < pa.x1 || a.x2 > pa.x2 ||
                   (!scrolls && (a.y1 < pa.y1 || a.y2 > pa.y2));
        (*labels)++;
        if (cut) (*bad)++;
        /* the Relays page names servers: its texts are not logged */
        // log-ok: fixed texts of the security pages, no names or keys
        ESP_LOGI(TAG, "measure: %s \"%s\" text %ld box %ld at %ld..%ld,%ld..%ld", cut ? "CUT" : "ok",
                 quiet ? "" : lv_label_get_text(o), (long)sz.x, (long)w, (long)a.x1, (long)a.x2, (long)a.y1, (long)a.y2);
    }
    uint32_t n = lv_obj_get_child_count(o);
    /* a key-value row: the two labels keep apart */
    if (n >= 2) {
        lv_obj_t *l = lv_obj_get_child(o, 0), *r = lv_obj_get_child(o, 1);
        if (lv_obj_check_type(l, &lv_label_class) && lv_obj_check_type(r, &lv_label_class)) {
            lv_area_t la, ra;
            lv_obj_get_coords(l, &la);
            lv_obj_get_coords(r, &ra);
            bool same_line = la.y1 < ra.y2 && ra.y1 < la.y2;
            if (same_line && ra.x1 - la.x2 < 8) {
                (*bad)++;
                ESP_LOGI(TAG, "measure: TOUCH, gap %ld px", (long)(ra.x1 - la.x2));
            }
        }
    }
    for (uint32_t i = 0; i < n; i++) measure_obj(lv_obj_get_child(o, (int32_t)i), quiet, labels, bad);
}

void ui_security_measure(void)
{
    ui_page_t *p = ui_nav_top();
    if (!p || (p->def != &ui_pg_security && p->def != &ui_pg_security_tor && p->def != &ui_pg_security_relays &&
               p->def != &ui_pg_security_info)) {
        ESP_LOGI(TAG, "measure: no security page");
        return;
    }
    int labels = 0, bad = 0;
    lv_obj_update_layout(p->root);
    measure_obj(p->root, p->def == &ui_pg_security_relays, &labels, &bad);
    ESP_LOGI(TAG, "measure: %s, %d labels, %d bad", p->def->name, labels, bad);
}

#endif
