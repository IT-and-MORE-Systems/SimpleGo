/**
 * SimpleGo - ui_connect.c
 * Connect screen with QR code display
 *
 * The QR code shows the short link of the new one-time invitation; the
 * full contact link (still accepted by the apps) is the alternative,
 * switched with the LINK button.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_connect.h"
#include "ui_theme.h"
#include "ui_statusbar.h"
#include "ui_manager.h"
#include "simplego_core.h"     // the core's public API
#include "lvgl.h"
#include "esp_log.h"
#include "sodium.h"
#include "esp_heap_caps.h"
#include <string.h>

static const char *TAG = "UI_CONNECT";

static lv_obj_t *screen = NULL;
static lv_obj_t *qr_code = NULL;
static lv_obj_t *placeholder = NULL;
static lv_obj_t *status_lbl = NULL;
static lv_obj_t *toggle_btn = NULL;
static lv_obj_t *toggle_lbl = NULL;

/* The links of the open invitation, kept while the screen is rebuilt (the
 * lock deletes it): RAM only (PSRAM, allocated on first use), wiped when
 * the invitation is scanned, given up or replaced. s_link: the link shown
 * first (the short link, or the full link if there is no short one);
 * s_full: the full contact link as the alternative. */
#define INVITE_LINK_MAX 1024
static char *s_link;
static char *s_full;
static bool s_showing_full = false;

static void forget_link(void)
{
    if (s_link) sodium_memzero(s_link, INVITE_LINK_MAX);
    if (s_full) sodium_memzero(s_full, INVITE_LINK_MAX);
    s_showing_full = false;
    if (toggle_btn) lv_obj_set_hidden(toggle_btn, true);
}

static bool keep(char **dst, const char *link)
{
    size_t n = strlen(link);
    if (n >= INVITE_LINK_MAX) return false;
    if (!*dst) *dst = heap_caps_calloc(1, INVITE_LINK_MAX, MALLOC_CAP_SPIRAM);
    if (!*dst) return false;
    if (*dst != link) memcpy(*dst, link, n + 1);
    return true;
}

static void show_qr(const char *link)
{
    if (!qr_code || !link || !link[0]) return;
    int qr_chars = (int)strlen(link);
    ESP_LOGI(TAG, "Setting QR code for link (%d chars)", qr_chars);
    lv_result_t res = lv_qrcode_update(qr_code, link, strlen(link));
    if (res == LV_RESULT_OK) {
        lv_obj_set_hidden(qr_code, false);
        lv_obj_set_hidden(placeholder, true);
        lv_label_set_text(status_lbl, "Waiting for connection...");
    } else {
        ESP_LOGE(TAG, "QR code update failed: %d", res);
        lv_label_set_text(placeholder, "QR Error!");
        lv_label_set_text(status_lbl, "Link too long?");
    }
}

static void update_toggle(void)
{
    if (!toggle_btn) return;
    bool both = s_link && s_link[0] && s_full && s_full[0];
    if (both) lv_obj_set_hidden(toggle_btn, false);
    else lv_obj_set_hidden(toggle_btn, true);
    if (toggle_lbl) lv_label_set_text(toggle_lbl, s_showing_full ? "SHORT" : "FULL");
}

static void on_toggle(lv_event_t *e)
{
    (void)e;
    if (!s_link || !s_link[0] || !s_full || !s_full[0]) return;
    s_showing_full = !s_showing_full;
    show_qr(s_showing_full ? s_full : s_link);
    update_toggle();
}

static void on_back(lv_event_t *e)
{
    (void)e;
    smp_abort_pending_contact();  /* Session 48: delete if never scanned */
    forget_link();
    ui_manager_go_back();
}

lv_obj_t *ui_connect_create(void)
{
    ESP_LOGI(TAG, "Creating connect screen...");

    screen = lv_obj_create(NULL);
    ui_theme_apply(screen);

    /* Session 48: Shared status bar (26px) */
    ui_statusbar_create(screen, "Connect", NULL);

    /* Scan instruction */
    lv_obj_t *hint = lv_label_create(screen);
    lv_label_set_text(hint, "Scan with SimpleX App");
    lv_obj_set_style_text_color(hint, UI_COLOR_TEXT_DIM, 0);
    lv_obj_set_style_text_font(hint, UI_FONT_SM, 0);
    lv_obj_set_style_text_align(hint, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(hint, LV_ALIGN_TOP_MID, 0, 30);

    /* QR Code - BLACK on WHITE (ISO 18004) */
    qr_code = lv_qrcode_create(screen);
    lv_qrcode_set_size(qr_code, 140);
    lv_qrcode_set_dark_color(qr_code, lv_color_black());
    lv_qrcode_set_light_color(qr_code, lv_color_white());
    lv_qrcode_set_quiet_zone(qr_code, false);
    lv_obj_set_style_pad_all(qr_code, 0, 0);
    lv_obj_set_style_border_width(qr_code, 0, 0);
    lv_obj_set_style_outline_width(qr_code, 0, 0);
    lv_obj_align(qr_code, LV_ALIGN_CENTER, 0, 10);
    lv_obj_set_hidden(qr_code, true);

    /* Placeholder (hidden when QR is shown) */
    placeholder = lv_label_create(screen);
    lv_label_set_text(placeholder, "Generating...");
    lv_obj_set_style_text_color(placeholder, UI_COLOR_TEXT_DIM, 0);
    lv_obj_align(placeholder, LV_ALIGN_CENTER, 0, 0);

    /* Status Label unter QR */
    status_lbl = lv_label_create(screen);
    lv_label_set_text(status_lbl, "");
    lv_obj_set_style_text_color(status_lbl, UI_COLOR_PRIMARY, 0);
    lv_obj_align(status_lbl, LV_ALIGN_BOTTOM_RIGHT, -5, -8);

    /* Nav Bar */
    ui_create_nav_bar(screen);
    lv_obj_t *back = ui_create_nav_btn(screen, "BACK", 0);
    lv_obj_add_event_cb(back, on_back, LV_EVENT_CLICKED, NULL);
    toggle_btn = ui_create_nav_btn(screen, "FULL", 3);
    toggle_lbl = lv_obj_get_child(toggle_btn, 0);
    lv_obj_add_event_cb(toggle_btn, on_toggle, LV_EVENT_CLICKED, NULL);
    lv_obj_set_hidden(toggle_btn, true);

    /* Rebuilt after the lock: show the open invitation again */
    if (s_link && s_link[0]) {
        if (smp_get_pending_contact_slot() >= 0) {
            show_qr(s_showing_full && s_full && s_full[0] ? s_full : s_link);
            update_toggle();
        } else {
            forget_link();   /* scanned or given up meanwhile */
        }
    }

    return screen;
}

void ui_connect_set_invite_link(const char *link) {
    if (!link) return;
    s_showing_full = false;
    if (s_full) sodium_memzero(s_full, INVITE_LINK_MAX);
    if (!keep(&s_link, link)) return;
    show_qr(s_link);
    update_toggle();
}

void ui_connect_set_full_link(const char *link)
{
    if (!link) return;
    if (!s_link || !s_link[0]) {
        /* no short link: the full one is the only link */
        ui_connect_set_invite_link(link);
        return;
    }
    if (!keep(&s_full, link)) return;
    update_toggle();
}

// Session 33 Phase 4A: Update status text on connect screen
void ui_connect_set_status(const char *text) {
    if (status_lbl && text) {
        lv_label_set_text(status_lbl, text);
    }
}

// 36d: Reset QR code and status for clean state
void ui_connect_reset(void)
{
    forget_link();   /* a new invitation follows, or the contact is gone */

    /* Guard: if screen was deleted, pointers are dangling */
    if (!screen) return;

    if (qr_code) {
        lv_obj_set_hidden(qr_code, true);
    }
    if (placeholder) {
        lv_obj_set_hidden(placeholder, false);
    }
    if (status_lbl) {
        lv_label_set_text(status_lbl, "Generating...");
    }
    ESP_LOGI("UI_CONN", "36d: QR reset");
}

// Session 43: Null all static pointers before screen deletion
void ui_connect_cleanup(void)
{
    screen = NULL;
    qr_code = NULL;
    placeholder = NULL;
    status_lbl = NULL;
    toggle_btn = NULL;
    toggle_lbl = NULL;
}
