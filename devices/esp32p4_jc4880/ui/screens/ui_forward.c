/**
 * SimpleGo - ui_forward.c
 * Phone 23b: "Forward to". The contacts a message can go to (connected),
 * the latest chat first; a tap sends the message there marked forwarded,
 * as SimpleX forwards a text (simplego_core_send_msg), and the page goes
 * back to the chat it came from. Opened from a message's menu
 * (ui_msg_menu.c).
 *
 * The text waits in PSRAM while the page shows and is zeroed when it
 * goes. Nothing of it, and no name, is logged.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_screens.h"
#include "ui_nav.h"
#include "ui_strings.h"
#include "ui_main.h"
#include "theme/ui_theme.h"
#include "ui_images.h"
#include "ui_msg_menu.h"
#include "simplego_core.h"

#include <stdio.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"

static const char *TAG = "UI_FWD";

#define ROW_H       68
#define TEXT_MAX    (HISTORY_MAX_TEXT + 1)  /* Phone 27: a stored message's text (NUL included) */

static char *s_text;            /* PSRAM, TEXT_MAX, zeroed when it goes */
static int s_from = -1;

static void text_drop(void)
{
    if (!s_text) return;
    memset(s_text, 0, TEXT_MAX);
    heap_caps_free(s_text);
    s_text = NULL;
}

static void back(lv_event_t *e)
{
    (void)e;
    ui_nav_pop();
}

static void forward_to(int slot)
{
    if (ui_nav_busy() || !s_text || !s_text[0]) return;
    int rc = simplego_core_send_msg(slot, s_text, 0, NULL, true);
    if (rc != SG_SEND_OK) {
        ui_toast(ui_str(rc == SG_SEND_E_TOO_LONG ? S_FWD_TOO_LONG : S_ST_FAILED));
        return;
    }
    ESP_LOGI(TAG, "a message of [%d] forwarded to [%d]", s_from, slot);
    char name[40], t[96];
    ui_contact_name(slot, name, sizeof(name));
    snprintf(t, sizeof(t), ui_str(S_FWD_DONE), name);
    text_drop();
    ui_toast(t);
    ui_nav_pop();
}

static void row_tapped(lv_event_t *e)
{
    forward_to((int)(intptr_t)lv_event_get_user_data(e));
}

#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
bool ui_forward_test(int slot)
{
    ui_page_t *p = ui_nav_top();
    if (!p || p->def != &ui_pg_forward || sg_contact_state(slot) != SG_CONTACT_READY) return false;
    forward_to(slot);
    return true;
}
#endif

/* the connected contacts, the latest chat first */
static int order(int *slots)
{
    int n = 0;
    int64_t ts[SG_MAX_CONTACTS];
    for (int i = 0; i < SG_MAX_CONTACTS; i++) {
        if (sg_contact_state(i) != SG_CONTACT_READY) continue;
        sg_chat_summary_t sum;
        int64_t t = sg_chat_summary(i, &sum) ? sum.timestamp : 0;
        int k = n++;
        while (k > 0 && ts[k - 1] < t) {
            ts[k] = ts[k - 1];
            slots[k] = slots[k - 1];
            k--;
        }
        ts[k] = t;
        slots[k] = i;
    }
    return n;
}

static void fwd_build(ui_page_t *p)
{
    ui_topbar(p->root, ui_str(S_FWD_T), back, NULL);
    lv_obj_t *col = ui_box(p->root);
    lv_obj_set_pos(col, 0, UI_TOPBAR_H);
    lv_obj_set_size(col, UI_W, UI_H - UI_TOPBAR_H - UI_DOCK_H);
    lv_obj_set_style_pad_top(col, 8, 0);
    lv_obj_set_style_pad_hor(col, 16, 0);
    lv_obj_set_style_pad_bottom(col, 16, 0);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col, 4, 0);
    ui_scroll_ver(col);
    lv_obj_move_background(col);

    static int slots[SG_MAX_CONTACTS];
    int n = order(slots);
    if (!n) {
        lv_obj_t *l = ui_label(col, UI_F_BODY, UI_C_TEXT_SECONDARY, 22, ui_str(S_FWD_NONE));
        lv_obj_set_style_pad_top(l, 24, 0);
    }
    for (int k = 0; k < n; k++) {
        char name[40];
        ui_contact_name(slots[k], name, sizeof(name));
        lv_obj_t *r = ui_box(col);
        lv_obj_set_size(r, lv_pct(100), ROW_H);
        lv_obj_set_style_radius(r, 16, 0);
        lv_obj_set_style_pad_hor(r, 10, 0);
        lv_obj_set_style_pad_column(r, 14, 0);
        lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_clickable(r, true);
        lv_obj_set_style_bg_color(r, UI_COL(UI_C_SURFACE), LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(r, LV_OPA_COVER, LV_STATE_PRESSED);
        lv_obj_add_event_cb(r, row_tapped, LV_EVENT_CLICKED, (void *)(intptr_t)slots[k]);
        lv_obj_t *av = ui_initial(r, name, 44, &ui_font_sg_600_18);
        lv_obj_set_clickable(av, false);
        lv_obj_t *l = ui_label(r, UI_F_LABEL, UI_C_TEXT, 22, name);
        lv_obj_set_flex_grow(l, 1);
        ui_label_one_line(l);
    }
    ui_nav_rows(p, col);
}

static void fwd_destroy(ui_page_t *p)
{
    (void)p;
    text_drop();
}

const ui_page_def_t ui_pg_forward = {
    .name = "forward",
    .build = fwd_build,
    .destroy = fwd_destroy,
};

void ui_forward_open(int from, const char *text)
{
    if (!text || !text[0] || strlen(text) >= TEXT_MAX || ui_nav_busy()) {
        ui_toast(ui_str(S_ST_FAILED));
        return;
    }
    /* Phone 27: a received text can be longer than one sent message may
     * be: said before a contact is chosen, nothing is cut */
    if (simplego_core_text_cost(text) > SG_TEXT_MAX) {
        ui_toast(ui_str(S_FWD_TOO_LONG));
        return;
    }
    text_drop();
    s_text = heap_caps_calloc(1, TEXT_MAX, MALLOC_CAP_SPIRAM);
    if (!s_text) {
        ui_toast(ui_str(S_ST_FAILED));
        return;
    }
    memcpy(s_text, text, strlen(text) + 1);
    s_from = from;
    ui_nav_push(&ui_pg_forward, 0, UI_TR_PUSH);
}
