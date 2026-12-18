/**
 * SimpleGo - ui_link.c
 * Link.dc.html: the one-time link with its QR code (push GO left).
 *
 * The invitation comes from the core (smp_request_add_contact, then
 * SG_EVT_SHOW_QR with the short link). The QR code is the link in byte
 * mode at error correction level Q (25 %): the SimpleGo mark in the
 * centre covers about 4 % of it. The white plate (360 x 360 at most)
 * shrinks to the code at the largest whole module size plus a quiet zone
 * of 2 modules on each side. Leaving the page drops an invitation nobody has used
 * (smp_abort_pending_contact); when someone uses it, the page goes to
 * the chats, where the new contact appears.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_screens.h"
#include "libs/qrcode/qrcodegen.h"
#include "misc/cache/instance/lv_image_cache.h"    /* lv_image_cache_drop */

#include <string.h>
#include <stdio.h>
#include "esp_log.h"
#include "p4_memwatch.h"

static const char *TAG = "UI_LINK";

#define QR_PLATE    360     /* Link.dc.html: the plate at most */
#define QR_QUIET    2       /* modules of quiet zone on each side */
#define QR_ECC      qrcodegen_Ecc_QUARTILE

typedef struct {
    lv_obj_t *card, *qr, *mark, *link, *text, *plate;
    lv_draw_buf_t *buf;
    bool requested;
    bool scanned;
    bool shown;
} link_ctx_t;

void ui_contact_name_new(char *buf, size_t cap)
{
    int highest = 0;
    for (int i = 0; i < SG_MAX_CONTACTS; i++) {
        if (!sg_contact_is_active(i)) continue;
        int n = 0;
        if (sscanf(sg_contact_name(i), "Contact %d", &n) == 1 && n > highest) highest = n;
    }
    snprintf(buf, cap, "Contact %d", highest + 1);
}

static void qr_free(link_ctx_t *c)
{
    if (c->buf) {
        if (c->qr) lv_image_set_src(c->qr, NULL);
        lv_image_cache_drop(c->buf);
        lv_draw_buf_destroy(c->buf);
        c->buf = NULL;
    }
}

/* simplex.chat/i#Lq7v...k3Wd */
static void short_form(const char *link, char *out, size_t cap)
{
    const char *s = strstr(link, "://");
    s = s ? s + 3 : link;
    const char *hash = strchr(s, '#');
    if (!hash || strlen(hash + 1) <= 10) {
        snprintf(out, cap, "%.*s", (int)cap - 1, s);
        return;
    }
    size_t n = strlen(hash + 1);
    snprintf(out, cap, "%.*s%.4s...%s", (int)(hash + 1 - s), s, hash + 1, hash + 1 + n - 4);
}

static void set_state(link_ctx_t *c, ui_str_t text)
{
    lv_label_set_text(c->text, ui_str(text));
}

static bool qr_draw(link_ctx_t *c, const char *link)
{
    uint8_t *tmp = lv_malloc(qrcodegen_BUFFER_LEN_MAX);
    uint8_t *qr = lv_malloc(qrcodegen_BUFFER_LEN_MAX);
    size_t len = strlen(link);
    /* byte mode (the link has lower case letters: no denser mode fits);
     * the level stays Q, a version with room to spare does not raise it */
    bool ok = tmp && qr && len <= qrcodegen_BUFFER_LEN_MAX;
    if (ok) {
        memcpy(tmp, link, len);
        ok = qrcodegen_encodeBinary(tmp, len, qr, QR_ECC, qrcodegen_VERSION_MIN, qrcodegen_VERSION_MAX,
                                    qrcodegen_Mask_AUTO, false);
    }
    if (ok) {
        int size = qrcodegen_getSize(qr);
        int scale = QR_PLATE / (size + 2 * QR_QUIET);
        if (scale < 1) scale = 1;
        int px = size * scale;
        lv_obj_set_size(c->card, px + 2 * QR_QUIET * scale, px + 2 * QR_QUIET * scale);
        qr_free(c);
        c->buf = lv_draw_buf_create(px, px, LV_COLOR_FORMAT_RGB565, LV_STRIDE_AUTO);
        if (c->buf) {
            uint16_t dark = lv_color_to_u16(UI_COL(UI_C_ON_GOLD));
            uint16_t light = lv_color_to_u16(UI_COL(UI_C_TEXT));
            for (int y = 0; y < px; y++) {
                uint16_t *row = (uint16_t *)(c->buf->data + (size_t)y * c->buf->header.stride);
                int my = y / scale;
                for (int x = 0; x < px; x++) {
                    row[x] = qrcodegen_getModule(qr, x / scale, my) ? dark : light;
                }
            }
            lv_image_set_src(c->qr, c->buf);
            lv_obj_set_hidden(c->qr, false);
            lv_obj_set_hidden(c->mark, false);
            ESP_LOGI(TAG, "QR code: %u bytes, version %d, level Q, %d modules at %d px, plate %d px", (unsigned)len,
                     (size - 17) / 4, size, scale, px + 2 * QR_QUIET * scale);
        } else {
            ok = false;
        }
    } else {
        ESP_LOGW(TAG, "QR code: link too long");
    }
    lv_free(tmp);
    lv_free(qr);
    return ok;
}

/* Phone 23c: a code of digits (the security code) as a picture: the plate
 * (the code and its quiet zone) at most max_px wide, level M; free it with
 * ui_qr_free. NULL if it does not fit. */
lv_draw_buf_t *ui_qr_make(const char *text, int max_px, int *plate_px)
{
    uint8_t *tmp = lv_malloc(qrcodegen_BUFFER_LEN_MAX);
    uint8_t *qr = lv_malloc(qrcodegen_BUFFER_LEN_MAX);
    lv_draw_buf_t *buf = NULL;
    if (tmp && qr && qrcodegen_encodeText(text, tmp, qr, qrcodegen_Ecc_MEDIUM, qrcodegen_VERSION_MIN,
                                          qrcodegen_VERSION_MAX, qrcodegen_Mask_AUTO, true)) {
        int size = qrcodegen_getSize(qr);
        int scale = max_px / (size + 2 * QR_QUIET);
        if (scale >= 1) {
            int px = size * scale;
            buf = lv_draw_buf_create(px, px, LV_COLOR_FORMAT_RGB565, LV_STRIDE_AUTO);
            if (buf) {
                uint16_t dark = lv_color_to_u16(UI_COL(UI_C_ON_GOLD));
                uint16_t light = lv_color_to_u16(UI_COL(UI_C_TEXT));
                for (int y = 0; y < px; y++) {
                    uint16_t *row = (uint16_t *)(buf->data + (size_t)y * buf->header.stride);
                    int my = y / scale;
                    for (int x = 0; x < px; x++) row[x] = qrcodegen_getModule(qr, x / scale, my) ? dark : light;
                }
                if (plate_px) *plate_px = px + 2 * QR_QUIET * scale;
                ESP_LOGI(TAG, "QR code: version %d, %d modules at %d px", (size - 17) / 4, size, scale);
            }
        }
    }
    lv_free(tmp);
    lv_free(qr);
    return buf;
}

void ui_qr_free(lv_obj_t *img, lv_draw_buf_t *buf)
{
    if (!buf) return;
    if (img) lv_image_set_src(img, NULL);
    lv_image_cache_drop(buf);
    lv_draw_buf_destroy(buf);
}

static void request(ui_page_t *p)
{
    link_ctx_t *c = p->ctx;
    if (c->requested) return;
    if (ui_net_state() != UI_NET_CONNECTED) {
        set_state(c, S_LINK_OFFLINE);
        return;
    }
    char name[32];
    ui_contact_name_new(name, sizeof(name));
    if (smp_request_add_contact(name) == 0) {
        p4_mem_state(P4_MEM_INVITATION);
        c->requested = true;
        set_state(c, S_LINK_MAKING);
        ui_plate_set_enabled(c->plate, false);
    }
}

static void new_link(lv_event_t *e)
{
    ui_page_t *p = lv_event_get_user_data(e);
    link_ctx_t *c = p->ctx;
    if (!c->shown) return;
    smp_abort_pending_contact();
    c->requested = false;
    c->shown = false;
    lv_obj_set_hidden(c->qr, true);
    lv_obj_set_hidden(c->mark, true);
    lv_label_set_text(c->link, "");
    qr_free(c);
    request(p);
}

static void back(lv_event_t *e)
{
    (void)e;
    ui_nav_pop();
}

static void link_build(ui_page_t *p)
{
    link_ctx_t *c = p->ctx;
    lv_obj_t *bar = ui_topbar(p->root, ui_str(S_LINK_TITLE), back, NULL);
    lv_obj_t *col = ui_box(p->root);
    lv_obj_set_size(col, UI_W, UI_H - UI_TOPBAR_H);
    lv_obj_set_pos(col, 0, UI_TOPBAR_H);
    lv_obj_set_style_pad_hor(col, 24, 0);
    lv_obj_set_style_pad_bottom(col, 112, 0);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(col, 20, 0);

    /* the plate: 360 px until the code is in (then the code plus its
     * quiet zone), radius 24, #F2F2F2; ring 2px route line and 0 18px
     * 48px gold .18 */
    c->card = ui_box(col);
    lv_obj_set_size(c->card, QR_PLATE, QR_PLATE);
    lv_obj_set_style_radius(c->card, 24, 0);
    lv_obj_set_style_bg_color(c->card, UI_COL(UI_C_TEXT), 0);
    lv_obj_set_style_bg_opa(c->card, LV_OPA_COVER, 0);
    lv_obj_set_style_outline_width(c->card, 2, 0);
    lv_obj_set_style_outline_color(c->card, UI_COL(UI_C_ACC_BORDER), 0);
    lv_obj_set_style_shadow_width(c->card, 48, 0);
    lv_obj_set_style_shadow_offset_y(c->card, 18, 0);
    lv_obj_set_style_shadow_color(c->card, UI_COL(UI_C_ACC), 0);
    lv_obj_set_style_shadow_opa(c->card, 46, 0);
    c->qr = lv_image_create(c->card);
    lv_obj_center(c->qr);
    lv_obj_set_hidden(c->qr, true);
    c->mark = lv_image_create(c->card);
    lv_image_set_src(c->mark, &ui_img_mark_qr);
    lv_obj_center(c->mark);
    lv_obj_set_hidden(c->mark, true);

    lv_obj_t *info = ui_box(col);
    lv_obj_set_size(info, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(info, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(info, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(info, 8, 0);
    c->link = ui_label(info, UI_F_MONO, UI_C_TEXT_SECONDARY_STRONG, 0, "");
    c->text = ui_label_center(info, UI_F_BODY_S, UI_C_TEXT_SECONDARY, 21, UI_W - 48, "");
    c->plate = ui_plate_outline(p->root, ui_str(S_NEW_LINK), new_link, p);
    ui_plate_set_enabled(c->plate, false);
    /* opening with the circle: the parts rise in one after the other */
    ui_nav_rise(p, lv_obj_get_child(bar, 1), 80, UI_RISE_ITEM);
    ui_nav_rise(p, c->card, 130, UI_RISE_ITEM);
    ui_nav_rise(p, info, 180, UI_RISE_ITEM);
    ui_nav_rise(p, c->plate, 230, UI_RISE_ITEM);
    request(p);
}

static void link_destroy(ui_page_t *p)
{
    link_ctx_t *c = p->ctx;
    qr_free(c);
    /* an invitation nobody used goes with the page */
    if (c->requested && !c->scanned) smp_abort_pending_contact();
    c->requested = false;
}

static void link_event(ui_page_t *p, const sg_event_t *e)
{
    link_ctx_t *c = p->ctx;
    if (e->type == SG_EVT_SHOW_QR && c->requested && !c->shown) {
        if (qr_draw(c, e->text)) {
            char s[64];
            short_form(e->text, s, sizeof(s));
            lv_label_set_text(c->link, s);
            set_state(c, S_LINK_TEXT);
            c->shown = true;
            ui_plate_set_enabled(c->plate, true);
        }
    } else if (e->type == SG_EVT_CONNECT_SCANNED && c->requested) {
        c->scanned = true;
        set_state(c, S_LINK_SCANNED);
        if (ui_nav_top() == p) ui_nav_pop_to(&ui_pg_chats);
    }
}

static void link_tick(ui_page_t *p)
{
    link_ctx_t *c = p->ctx;
    if (!c->requested) request(p);
}

const ui_page_def_t ui_pg_link = {
    .name = "link",
    .build = link_build,
    .destroy = link_destroy,
    .event = link_event,
    .tick = link_tick,
    .ctx_size = sizeof(link_ctx_t),
};
