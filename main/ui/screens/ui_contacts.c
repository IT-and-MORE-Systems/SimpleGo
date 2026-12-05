/**
 * @file ui_contacts.c
 * @brief Contacts Screen
 *
 * Layout (320x240):
 *   Statusbar  26px  [Contacts 2/128]  [HH:MM] [WiFi] [Bat]
 *   Glow Line   1px
 *   Contact rows    177px (scrollable)
 *   Bottom Bar       36px
 *   Total: 26+1+177+36 = 240
 *
 * Session 48: Migrated to shared ui_statusbar (FULL variant).
 *
 * Session 39f: Split into 3 modules:
 *   - ui_contacts.c      (this file - screen, header, bar, search, events)
 *   - ui_contacts_row.c  (6-object row rendering)
 *   - ui_contacts_popup.c (delete/info popups)
 *
 * SimpleGo UI
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_contacts.h"
#include "ui_contacts_row.h"
#include "ui_contacts_popup.h"
#include "ui_theme.h"
#include "ui_statusbar.h"
#include "ui_manager.h"
#include "ui_chat.h"
#include "ui_connect.h"
#include "smp_types.h"
#include "smp_tasks.h"
#include "smp_contacts.h"
#include "smp_storage.h"
#include "smp_history.h"
#include "smp_rotation.h"      // Session 49: Queue Rotation status per contact
#include <string.h>
#include <stdio.h>
#include <time.h>
#include <inttypes.h>          // Session 47: PRId64 for timing
#include "esp_log.h"
#include "esp_timer.h"         // Session 47: Timing analysis

/* Session 47 2d: RAM-backed connection status (survives screen rebuilds) */
typedef struct {
    uint8_t state;        /* CONN_ST_* */
    time_t  timestamp;    /* When state was set (for timeout) */
    char    text[24];     /* Status display text */
} connect_state_t;

static connect_state_t s_connect[128] = {0};


/* ============== Layout (Session 48: shared statusbar) ============== */

#define BAR_H           36
#define BAR_Y           (UI_SCREEN_H - BAR_H)
#define LIST_Y          (UI_STATUSBAR_HEIGHT + 1)         /* 27 */
#define SG_LIST_H       (BAR_Y - LIST_Y)                  /* 177 */

/* Row styling */
#define ROW_GAP         2
#define BTN_W           78
#define BTN_GAP         2

/* ============== State ============== */

static lv_obj_t *screen = NULL;
static lv_obj_t *list_container = NULL;
static lv_obj_t *empty_label = NULL;
static lv_obj_t *s_count_lbl = NULL;  /* Small count label on statusbar */
static lv_obj_t *bottom_bar = NULL;

/* Search state (37d) */
static lv_obj_t *search_input = NULL;
static lv_obj_t *search_x_btn = NULL;
static lv_group_t *search_group = NULL;
static bool search_active = false;
static char search_query[32] = {0};

/* The list is built one page at a time: a row costs about 1.9 KB of the
 * 64 KB LVGL pool, and a full pool halts LVGL (with 20 contacts the
 * screen froze). s_page_start: first row of the page in the list of
 * matching contacts. s_show_idx: a contact that is connecting, its page
 * is shown. */
#define PAGE_ROWS             8
#define LIST_POOL_RESERVE     12000   /* LVGL pool left for popups, QR, lock */
static int s_page_start = 0;
static int s_show_idx = -1;

/* Session 49: Auto-refresh during rotation (1 second interval) */
static lv_timer_t *s_rot_refresh_tmr = NULL;

/* ============== Forward Declarations ============== */

static void on_bar_back(lv_event_t *e);
static void on_bar_new(lv_event_t *e);
static void on_bar_join(lv_event_t *e);
static void on_bar_search(lv_event_t *e);
static void on_search_cancel(lv_event_t *e);
static void on_search_input_changed(lv_event_t *e);
static void on_contact_click(lv_event_t *e);
static void on_contact_long_press(lv_event_t *e);
static void rebuild_bottom_bar(void);

/* Session 49: Auto-refresh contacts during active rotation */
static void rot_refresh_cb(lv_timer_t *t)
{
    (void)t;
    /* Stop timer if we navigated away from contacts screen */
    if (ui_manager_get_current() != UI_SCREEN_CONTACTS || !list_container) {
        if (s_rot_refresh_tmr) {
            lv_timer_del(s_rot_refresh_tmr);
            s_rot_refresh_tmr = NULL;
        }
        return;
    }
    if (rotation_is_active() || rotation_has_pending()) {
        ui_contacts_refresh();
    } else {
        /* Rotation done - stop timer and do final refresh */
        if (s_rot_refresh_tmr) {
            lv_timer_del(s_rot_refresh_tmr);
            s_rot_refresh_tmr = NULL;
        }
        ui_contacts_refresh();
    }
}

/* ============== Style Helpers (from ui_chat.c) ============== */

static void style_black(lv_obj_t *obj)
{
    lv_obj_set_style_bg_color(obj, UI_COLOR_BG, 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(obj, 0, 0);
    lv_obj_set_style_radius(obj, 0, 0);
    lv_obj_set_style_pad_all(obj, 0, 0);
    lv_obj_clear_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
}

/* ============== Helpers ============== */

static void generate_contact_name(char *buf, size_t buf_len)
{
    int highest = 0;
    for (int i = 0; i < MAX_CONTACTS; i++) {
        if (contacts_db.contacts[i].active) {
            int n = 0;
            if (sscanf(contacts_db.contacts[i].name, "Contact %d", &n) == 1) {
                if (n > highest) highest = n;
            }
        }
    }
    snprintf(buf, buf_len, "Contact %d", highest + 1);
}

static int count_active(void)
{
    int c = 0;
    for (int i = 0; i < MAX_CONTACTS; i++) {
        if (contacts_db.contacts[i].active) c++;
    }
    return c;
}

static void update_count_label(void)
{
    if (!s_count_lbl) return;
    int n = count_active();
    if (n > 0) {
        char buf[16];
        snprintf(buf, sizeof(buf), "%d/%d", n, MAX_CONTACTS);
        lv_label_set_text(s_count_lbl, buf);
    } else {
        lv_label_set_text(s_count_lbl, "");
    }
}

/* ============== Header (same structure as chat) ============== */

/* Session 48: Header merged into ui_statusbar FULL variant */

/* Thin vertical separator between nav buttons */
static void create_bar_separator(lv_obj_t *parent, lv_coord_t x)
{
    lv_obj_t *sep = lv_obj_create(parent);
    lv_obj_set_size(sep, 1, BAR_H - 10);
    lv_obj_set_pos(sep, x, 5);
    lv_obj_set_style_bg_color(sep, UI_COLOR_PRIMARY, 0);
    lv_obj_set_style_bg_opa(sep, (lv_opa_t)50, 0);
    lv_obj_set_style_border_width(sep, 0, 0);
    lv_obj_set_style_radius(sep, 0, 0);
    lv_obj_clear_flag(sep, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
}

/* ============== Bottom Bar (37d: proper buttons + search) ============== */

/* One button of the bottom bar: index 0..3, BTN_W wide */
static void add_bar_button(int index, const char *text, lv_event_cb_t cb)
{
    lv_obj_t *btn = lv_btn_create(bottom_bar);
    lv_obj_set_size(btn, BTN_W, BAR_H);
    lv_obj_set_pos(btn, index * (BTN_W + BTN_GAP), 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_20, LV_STATE_PRESSED);
    lv_obj_set_style_bg_color(btn, UI_COLOR_PRIMARY, LV_STATE_PRESSED);
    lv_obj_set_style_border_width(btn, 0, 0);
    lv_obj_set_style_radius(btn, 0, 0);
    lv_obj_set_style_shadow_width(btn, 0, 0);
    lv_obj_set_style_pad_all(btn, 0, 0);

    lv_obj_t *lbl = lv_label_create(btn);
    lv_label_set_text(lbl, text);
    lv_obj_set_style_text_color(lbl, UI_COLOR_PRIMARY, 0);
    lv_obj_set_style_text_font(lbl, UI_FONT, 0);
    lv_obj_center(lbl);
    lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, NULL);
    if (index > 0) create_bar_separator(bottom_bar, index * (BTN_W + BTN_GAP) - 2);
}

/* Back | Search | Join | New */
static void add_bar_buttons(void)
{
    add_bar_button(0, LV_SYMBOL_LEFT " Back", on_bar_back);
    add_bar_button(1, "Search", on_bar_search);
    add_bar_button(2, "Join", on_bar_join);
    add_bar_button(3, "New " LV_SYMBOL_RIGHT, on_bar_new);
}


static void create_bottom_bar(lv_obj_t *parent)
{
    bottom_bar = lv_obj_create(parent);
    lv_obj_set_width(bottom_bar, LV_PCT(100));
    lv_obj_set_height(bottom_bar, BAR_H);
    lv_obj_set_pos(bottom_bar, 0, BAR_Y);
    style_black(bottom_bar);

    lv_obj_set_style_border_width(bottom_bar, 1, 0);
    lv_obj_set_style_border_color(bottom_bar, UI_COLOR_PRIMARY, 0);
    lv_obj_set_style_border_opa(bottom_bar, (lv_opa_t)38, 0);
    lv_obj_set_style_border_side(bottom_bar, LV_BORDER_SIDE_TOP, 0);

    add_bar_buttons();
}

/* ============== Inline Search (37d v2) ============== */

static bool name_matches(const char *name, const char *query)
{
    if (!query[0]) return true;
    size_t qlen = strlen(query);
    for (size_t j = 0; name[j]; j++) {
        bool match = true;
        for (size_t k = 0; k < qlen && match; k++) {
            char nc = name[j + k];
            char qc = query[k];
            if (nc >= 'A' && nc <= 'Z') nc += 32;
            if (qc >= 'A' && qc <= 'Z') qc += 32;
            if (nc != qc) match = false;
        }
        if (match) return true;
    }
    return false;
}

static void build_rows(void);

/* The search shows every matching contact, page by page */
static void filter_contact_list(void)
{
    s_page_start = 0;
    build_rows();
}

static void rebuild_bottom_bar(void)
{
    if (!bottom_bar) return;

    /* Restore keyboard to chat group */
    lv_indev_t *kb = ui_chat_get_keyboard_indev();
    if (kb && search_group) {
        lv_indev_set_group(kb, NULL);
    }

    if (search_group) {
        lv_group_delete(search_group);
        search_group = NULL;
    }

    search_active = false;
    search_query[0] = '\0';
    search_input = NULL;
    search_x_btn = NULL;

    lv_obj_clean(bottom_bar);

    add_bar_buttons();
}

static void on_search_input_changed(lv_event_t *e)
{
    lv_obj_t *ta = lv_event_get_target(e);
    const char *text = lv_textarea_get_text(ta);
    if (text) {
        strncpy(search_query, text, sizeof(search_query) - 1);
        search_query[sizeof(search_query) - 1] = '\0';
    }
    filter_contact_list();
}

static void on_search_cancel(lv_event_t *e)
{
    (void)e;
    rebuild_bottom_bar();
    filter_contact_list();
}

static void on_bar_search(lv_event_t *e)
{
    (void)e;
    if (ui_contacts_popup_active() || !bottom_bar) return;
    search_active = true;

    lv_obj_clean(bottom_bar);

    /* Full-width textarea */
    search_input = lv_textarea_create(bottom_bar);
    lv_obj_set_size(search_input, UI_SCREEN_W, BAR_H);
    lv_obj_align(search_input, LV_ALIGN_CENTER, 0, 0);
    lv_textarea_set_one_line(search_input, true);
    lv_textarea_set_placeholder_text(search_input, "Search contacts...");
    lv_textarea_set_max_length(search_input, 24);
    lv_obj_set_style_bg_color(search_input, lv_color_hex(0x000818), 0);
    lv_obj_set_style_bg_opa(search_input, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(search_input, UI_COLOR_TEXT_WHITE, 0);
    lv_obj_set_style_text_font(search_input, UI_FONT, 0);
    lv_obj_set_style_border_width(search_input, 0, 0);
    lv_obj_set_style_radius(search_input, 0, 0);
    lv_obj_set_style_pad_left(search_input, 6, 0);
    lv_obj_set_style_pad_right(search_input, 28, 0);
    lv_obj_add_event_cb(search_input, on_search_input_changed,
                        LV_EVENT_VALUE_CHANGED, NULL);

    /* Neon X button */
    search_x_btn = lv_label_create(bottom_bar);
    lv_label_set_text(search_x_btn, LV_SYMBOL_CLOSE);
    lv_obj_set_style_text_color(search_x_btn, lv_color_hex(0xFF0040), 0);
    lv_obj_set_style_text_font(search_x_btn, UI_FONT, 0);
    lv_obj_align(search_x_btn, LV_ALIGN_RIGHT_MID, -12, 0);
    lv_obj_add_flag(search_x_btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(search_x_btn, 14);
    lv_obj_add_event_cb(search_x_btn, on_search_cancel, LV_EVENT_CLICKED, NULL);

    /* Input group for T-Deck keyboard */
    search_group = lv_group_create();
    lv_group_add_obj(search_group, search_input);
    lv_group_focus_obj(search_input);

    lv_indev_t *kb = ui_chat_get_keyboard_indev();
    if (kb) {
        lv_indev_set_group(kb, search_group);
    }
    lv_obj_add_state(search_input, LV_STATE_FOCUSED);
}

/* ============== Event Handlers ============== */

static void on_bar_back(lv_event_t *e)
{
    (void)e;
    if (ui_contacts_popup_active()) { ui_contacts_popup_close(); return; }
    if (search_active) rebuild_bottom_bar();
    ui_manager_go_back();
}

static void on_bar_new(lv_event_t *e)
{
    (void)e;
    if (ui_contacts_popup_active()) return;

    char name[32];
    generate_contact_name(name, sizeof(name));

    ui_connect_reset();

    int ret = smp_request_add_contact(name);
    if (ret == 0) {
        ui_manager_show_screen(UI_SCREEN_CONNECT, LV_SCR_LOAD_ANIM_NONE);
    }
}

static void on_bar_join(lv_event_t *e)
{
    (void)e;
    if (ui_contacts_popup_active()) return;
    if (search_active) rebuild_bottom_bar();
    ui_manager_show_screen(UI_SCREEN_JOIN, LV_SCR_LOAD_ANIM_NONE);
}

static void on_contact_click(lv_event_t *e)
{
    if (ui_contacts_popup_active()) return;
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (idx >= 0 && idx < MAX_CONTACTS && contacts_db.contacts[idx].active) {
        /* Session 49: Block chat for contacts being migrated */
        if (rotation_is_active() || rotation_has_pending()) {
            rotation_contact_state_t rs = rotation_get_contact_state(idx);
            if (rs != ROT_IDLE && rs != ROT_DONE) {
                ESP_LOGI("UI_CONT", "Contact [%d] blocked: migration state %d", idx, rs);
                /* TODO: Show info popup "Kontakt wird migriert. Chat verfuegbar nach Abschluss." */
                return;  /* Ignore click - contact not yet migrated */
            }
        }
        if (search_active) rebuild_bottom_bar();
        smp_set_active_contact(idx);
        ui_chat_set_contact(contacts_db.contacts[idx].name);
        smp_request_load_history(idx);
        ui_manager_show_screen(UI_SCREEN_CHAT, LV_SCR_LOAD_ANIM_NONE);
        ui_chat_show_loading();
    }
}

static void on_contact_long_press(lv_event_t *e)
{
    if (ui_contacts_popup_active()) return;
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (idx >= 0 && idx < MAX_CONTACTS && contacts_db.contacts[idx].active) {
        ui_contacts_popup_show(screen, idx);
    }
}

/* ============== Screen Creation ============== */

lv_obj_t *ui_contacts_create(void)
{
    screen = lv_obj_create(NULL);
    ui_theme_apply(screen);

    /* Register popup refresh callback */
    ui_contacts_popup_set_refresh_cb(ui_contacts_refresh);

    /* Session 48: Shared status bar (26px, live clock + WiFi + battery) */
    ui_statusbar_create(screen, "Contacts", NULL);

    /* Contact count: small dim label after title */
    s_count_lbl = lv_label_create(screen);
    lv_label_set_text(s_count_lbl, "");
    lv_obj_set_style_text_color(s_count_lbl, UI_COLOR_TEXT_DIM, 0);
    lv_obj_set_style_text_font(s_count_lbl, UI_FONT_SM, 0);
    lv_obj_set_pos(s_count_lbl, 78, 8);

    /* List area */
    list_container = lv_obj_create(screen);
    lv_obj_set_width(list_container, LV_PCT(100));
    lv_obj_set_height(list_container, SG_LIST_H);
    lv_obj_set_pos(list_container, 0, LIST_Y);
    style_black(list_container);
    lv_obj_set_style_pad_left(list_container, 0, 0);
    lv_obj_set_style_pad_right(list_container, 0, 0);
    lv_obj_set_style_pad_top(list_container, 4, 0);
    lv_obj_set_style_pad_bottom(list_container, 2, 0);
    lv_obj_set_style_pad_row(list_container, ROW_GAP, 0);
    lv_obj_set_flex_flow(list_container, LV_FLEX_FLOW_COLUMN);
    lv_obj_add_flag(list_container, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(list_container, LV_SCROLLBAR_MODE_OFF);

    /* Empty state */
    empty_label = lv_label_create(list_container);
    lv_label_set_text(empty_label, "No contacts yet");
    lv_obj_set_style_text_color(empty_label, UI_COLOR_TEXT_DIM, 0);
    lv_obj_set_style_text_font(empty_label, UI_FONT, 0);
    lv_obj_set_style_text_align(empty_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_pad_top(empty_label, 50, 0);
    lv_obj_set_width(empty_label, LV_PCT(100));

    /* Bottom bar (36px) */
    create_bottom_bar(screen);

    /* Populate */
    ui_contacts_refresh();

    /* Session 49: Start auto-refresh timer during active rotation */
    if (rotation_is_active() || rotation_has_pending()) {
        if (!s_rot_refresh_tmr) {
            s_rot_refresh_tmr = lv_timer_create(rot_refresh_cb, 1000, NULL);
            ESP_LOGI("UI_CONT", "Rotation refresh timer started (1s interval)");
        }
    }

    return screen;
}

/* ============== Refresh ============== */

static void build_rows_async(void *arg)
{
    (void)arg;
    if (ui_manager_get_current() == UI_SCREEN_CONTACTS) build_rows();
}

static void on_page_click(lv_event_t *e)
{
    if (ui_contacts_popup_active()) return;
    int delta = (int)(intptr_t)lv_event_get_user_data(e);
    s_page_start += delta;
    if (s_page_start < 0) s_page_start = 0;
    /* rebuild after this event: the clicked row is deleted */
    lv_async_call(build_rows_async, NULL);
}

/* "Earlier" or "More" row: delta moves the page */
static void add_page_row(const char *text, int delta)
{
    lv_obj_t *row = lv_label_create(list_container);
    lv_label_set_text(row, text);
    lv_obj_set_width(row, LV_PCT(100));
    lv_obj_set_style_text_color(row, UI_COLOR_PRIMARY, 0);
    lv_obj_set_style_text_font(row, UI_FONT_SM, 0);
    lv_obj_set_style_text_align(row, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_pad_ver(row, 6, 0);
    lv_obj_set_clickable(row, true);
    lv_obj_set_user_data(row, (void *)(intptr_t)-1);
    lv_obj_add_event_cb(row, on_page_click, LV_EVENT_CLICKED, (void *)(intptr_t)delta);
}

static const char *row_status(int i, const char **name_override)
{
    /* Session 47 2d: Determine connection status text and name override */
    const char *status_text = NULL;
    *name_override = NULL;
    if (s_connect[i].state > CONN_ST_NONE && s_connect[i].state < CONN_ST_DONE) {
        status_text = s_connect[i].text;
        /* Show "Neuer Kontakt" if name is still auto-generated */
        int dummy;
        if (sscanf(contacts_db.contacts[i].name, "Contact %d", &dummy) == 1) {
            *name_override = "Knock, knock, NEO";
        }
    } else if (s_connect[i].state == CONN_ST_FAILED) {
        status_text = s_connect[i].text;
    }

    /* Session 49: Queue Rotation status overrides connection status */
    if (rotation_is_active() || rotation_has_pending()) {
        rotation_contact_state_t rs = rotation_get_contact_state(i);
        switch (rs) {
            case ROT_IDLE:            status_text = "1/5 Waiting...";         break;
            case ROT_QUEUE_CREATED:   status_text = "2/5 Queue created";      break;
            case ROT_QADD_SENT:       status_text = "3/5 Asked contact";      break;
            case ROT_QEND_RECEIVED:   status_text = "4/5 Contact switched";   break;
            case ROT_QKEY_RECEIVED:
            case ROT_KEY_SENT:
            case ROT_QUSE_SENT:
            case ROT_QTEST_SENT:      status_text = "Switching...";           break;
            case ROT_DONE:            status_text = "5/5 Migrated";           break;
            case ROT_ERROR:           status_text = "ERROR";                  break;
            case ROT_WAITING:         status_text = "Waiting (offline)";      break;
            default:                                                          break;
        }
    }
    return status_text;
}

/* The rows of the current page of the contacts that match the search */
static void build_rows(void)
{
    if (!list_container) return;

    /* Remove old rows (keep empty_label) */
    uint32_t cnt = lv_obj_get_child_count(list_container);
    for (int i = cnt - 1; i >= 0; i--) {
        lv_obj_t *child = lv_obj_get_child(list_container, i);
        if (child != empty_label) {
            lv_obj_delete(child);
        }
    }

    update_count_label();
    if (count_active() == 0) {
        lv_obj_set_hidden(empty_label, false);
        return;
    }
    lv_obj_set_hidden(empty_label, true);

    uint8_t list[MAX_CONTACTS];
    int n = 0;
    for (int i = 0; i < MAX_CONTACTS; i++) {
        if (!contacts_db.contacts[i].active) continue;
        if (!name_matches(contacts_db.contacts[i].name, search_query)) continue;
        if (i == s_show_idx) s_page_start = (n / PAGE_ROWS) * PAGE_ROWS;
        list[n++] = (uint8_t)i;
    }
    s_show_idx = -1;
    if (s_page_start >= n) s_page_start = n > 0 ? ((n - 1) / PAGE_ROWS) * PAGE_ROWS : 0;

    if (s_page_start > 0) {
        char t[32];
        snprintf(t, sizeof(t), LV_SYMBOL_UP " Earlier (%d)", s_page_start);
        add_page_row(t, -PAGE_ROWS);
    }

    int shown = 0;
    for (int k = s_page_start; k < n && shown < PAGE_ROWS; k++) {
        lv_mem_monitor_t mon;
        lv_mem_monitor(&mon);
        if (shown > 0 && mon.free_size < LIST_POOL_RESERVE) {
            ESP_LOGW("UI_CONT", "LVGL pool low (%u free): page ends after %d rows",
                     (unsigned)mon.free_size, shown);
            break;
        }
        int i = list[k];
        /* SD card counts before the LVGL objects of the row */
        uint16_t total = 0, unread = 0;
        smp_history_get_counts(i, &total, &unread);
        const char *name_override;
        const char *status_text = row_status(i, &name_override);
        ui_contacts_row_create(list_container, i, &contacts_db.contacts[i],
                               total, unread,
                               name_override, status_text,
                               on_contact_click, on_contact_long_press);
        shown++;
    }

    int rest = n - s_page_start - shown;
    if (rest > 0) {
        char t[32];
        snprintf(t, sizeof(t), LV_SYMBOL_DOWN " More (%d)", rest);
        add_page_row(t, shown);
    }
    lv_obj_scroll_to_y(list_container, 0, LV_ANIM_OFF);
}

void ui_contacts_refresh(void)
{
    if (!list_container) return;

    int64_t t4 = esp_timer_get_time();
    ESP_LOGI("TIMING", "[4] ui_contacts_refresh() START at %" PRId64 " us", t4);

    if (search_active && bottom_bar) {
        rebuild_bottom_bar();
    }
    build_rows();

    int64_t t5 = esp_timer_get_time();
    lv_mem_monitor_t mon;
    lv_mem_monitor(&mon);
    ESP_LOGI("TIMING", "[5] ui_contacts_refresh() DONE at %" PRId64 " us (refresh took %" PRId64 " ms), LVGL pool free %u",
             t5, (t5 - t4) / 1000, (unsigned)mon.free_size);
}

/* ============== Session 47 2d: Connection Status API ============== */

void ui_contacts_set_connect_status(int idx, uint8_t state, const char *text)
{
    if (idx < 0 || idx >= 128) return;
    s_connect[idx].state = state;
    s_connect[idx].timestamp = time(NULL);
    if (text) {
        strncpy(s_connect[idx].text, text, sizeof(s_connect[idx].text) - 1);
        s_connect[idx].text[sizeof(s_connect[idx].text) - 1] = '\0';
    } else {
        s_connect[idx].text[0] = '\0';
    }
    if (state > CONN_ST_NONE && state < CONN_ST_DONE) s_show_idx = idx;
    // log-ok: fixed status strings ("SCANNED", "EXCHANGING KEYS")
    ESP_LOGI("CONN_ST", "Contact [%d] state=%d text='%s'", idx, state,
             s_connect[idx].text);
}

void ui_contacts_clear_connect_status(int idx)
{
    if (idx < 0 || idx >= 128) return;
    s_connect[idx].state = CONN_ST_NONE;
    s_connect[idx].timestamp = 0;
    s_connect[idx].text[0] = '\0';
}

void ui_contacts_check_connect_timeouts(void)
{
    time_t now = time(NULL);
    bool changed = false;

    for (int i = 0; i < 128; i++) {
        if (s_connect[i].state == CONN_ST_NONE) continue;

        /* Active handshake: timeout after 60s */
        if (s_connect[i].state >= CONN_ST_SCANNED &&
            s_connect[i].state < CONN_ST_DONE &&
            s_connect[i].state != CONN_ST_FAILED) {
            if (now - s_connect[i].timestamp > 60) {
                s_connect[i].state = CONN_ST_FAILED;
                strncpy(s_connect[i].text, "Timeout",
                        sizeof(s_connect[i].text) - 1);
                s_connect[i].timestamp = now;
                changed = true;
                ESP_LOGW("CONN_ST", "Contact [%d] connection timeout (60s)", i);
            }
        }

        /* Failed: clear after 10s display */
        if (s_connect[i].state == CONN_ST_FAILED) {
            if (now - s_connect[i].timestamp > 10) {
                s_connect[i].state = CONN_ST_NONE;
                s_connect[i].text[0] = '\0';
                changed = true;
                ESP_LOGI("CONN_ST", "Contact [%d] timeout cleared", i);
            }
        }
    }

    if (changed && ui_manager_get_current() == UI_SCREEN_CONTACTS) {
        ui_contacts_refresh();
    }
}

void ui_contacts_update_connecting_status(const char *text)
{
    if (!text || !text[0]) return;

    /* Convert to uppercase and strip trailing dots/exclamation */
    char upper[24];
    int len = 0;
    for (int j = 0; text[j] && len < (int)sizeof(upper) - 1; j++) {
        char ch = text[j];
        if (ch >= 'a' && ch <= 'z') ch -= 32;
        upper[len++] = ch;
    }
    upper[len] = '\0';
    /* Strip trailing dots and exclamation marks */
    while (len > 0 && (upper[len - 1] == '.' || upper[len - 1] == '!')) {
        upper[--len] = '\0';
    }

    bool updated = false;
    for (int i = 0; i < 128; i++) {
        if (s_connect[i].state == CONN_ST_SCANNED ||
            s_connect[i].state == CONN_ST_NAME) {
            strncpy(s_connect[i].text, upper, sizeof(s_connect[i].text) - 1);
            s_connect[i].text[sizeof(s_connect[i].text) - 1] = '\0';
            s_connect[i].timestamp = time(NULL);
            updated = true;
            ESP_LOGI("CONN_ST", "Contact [%d] status updated: '%s'", i, upper);
        }
    }
    if (updated && ui_manager_get_current() == UI_SCREEN_CONTACTS) {
        ui_contacts_refresh();
    }
}
