/**
 * SimpleGo - ui_reader.c
 * Phone 24d: a long message read in full. A bubble shows the first 512
 * bytes of a text and "…"; a tap on such a bubble opens this page: the
 * sender and the time on top, the whole text below (scrolls), SimpleX's
 * formatting as the bubble draws it (secrets hidden until tapped), Copy
 * when the bubble's menu offers it. Back: the top bar's chevron or the
 * back gesture.
 *
 * A text without formatting is laid out as labels of 8 lines each, cut
 * where LVGL itself breaks the lines (lv_text_get_next_line, the label's
 * font and width), so it wraps exactly as one label would. Measured on the
 * P4: one label of 12,000 bytes scrolled at 46 to 54 fps (a screen of text
 * is one draw task), these labels at 56 to 61 fps (LVGL's two software
 * units draw them side by side and skip the ones out of view).
 *
 * Formatted text draws each of its pieces as a draw task of its own (a
 * bubble keeps it as a picture): here 21 to 39 fps drawn by LVGL. So it
 * stands on the page's own ground in a box the picture cache keeps as
 * finished pictures while the page scrolls, as the conversation's bubbles
 * (the box: rounded 2 px as the cache needs, the text 8 px in at the sides,
 * the column's margin that much smaller, and 6 px at the top and bottom, a
 * label's quarter line of overhang).
 *
 * The text is a copy in PSRAM, zeroed when the next one opens and at the
 * lock (ui_reader_wipe). Nothing of it is logged.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_screens.h"
#include "ui_main.h"
#include "widgets/ui_bcache.h"
#include "widgets/ui_clip.h"
#include "widgets/ui_emoji.h"
#include "widgets/ui_rich.h"
#include "simplego_core.h"
#include "misc/lv_text_private.h"       /* lv_text_get_next_line */

#include <stdio.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "sodium.h"

static const char *TAG = "UI_READ";

#define TEXT_W      (UI_W - 2 * 24)
#define LINE_H      22
#define PIECE_LINES 8               /* lines per label */
#define BOX_R       2
#define BOX_PAD     8
#define BOX_PAD_V   6

static struct {
    char *text;                 /* PSRAM, zeroed on free */
    size_t len;
    int slot;
    bool out;
    bool copy;
    int64_t ts;
} s_rd;

typedef struct {
    lv_obj_t *col;
} rd_ctx_t;

void ui_reader_wipe(void)
{
    if (s_rd.text) {
        sodium_memzero(s_rd.text, s_rd.len + 1);
        heap_caps_free(s_rd.text);
    }
    memset(&s_rd, 0, sizeof(s_rd));
}

static void back(lv_event_t *e)
{
    (void)e;
    ui_nav_pop();
}

static void copy_clicked(lv_event_t *e)
{
    (void)e;
    if (ui_nav_busy()) return;
    if (s_rd.text && ui_clip_set(s_rd.text)) ui_toast(ui_str(S_LINK_COPIED));
    else ui_toast(ui_str(S_ST_FAILED));
}

/* the title and a second line under it (the sender, the time) */
static void title_two(lv_obj_t *bar, const char *title, const char *sub)
{
    lv_obj_t *h = lv_obj_get_child(bar, 1);
    if (h) lv_obj_set_hidden(h, true);
    lv_obj_t *box = ui_box(bar);
    lv_obj_set_size(box, UI_W - 2 * 76, LV_SIZE_CONTENT);
    lv_obj_center(box);
    lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(box, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_t *t = ui_label(box, UI_F_TITLE, UI_C_TEXT, 28, title);
    lv_label_set_long_mode(t, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_max_width(t, UI_W - 2 * 76, 0);
    ui_meta(ui_label(box, UI_F_SMALL, UI_C_TEXT_SECONDARY, 16, sub));
}

/* one label of n bytes of the display text (a line break it ends with is
 * the next label's start: dropped) */
static void piece(lv_obj_t *col, const lv_font_t *font, const char *s, size_t n, char *buf)
{
    if (n && s[n - 1] == '\n') n--;
    memcpy(buf, s, n);
    buf[n] = '\0';
    lv_obj_t *t = ui_label(col, font, 0xF2F2F2, LINE_H, buf);
    lv_obj_set_width(t, TEXT_W);
    lv_label_set_long_mode(t, LV_LABEL_LONG_MODE_WRAP);
    sodium_memzero(buf, n);
}

/* the display text as labels of PIECE_LINES lines, cut where the label
 * would break them */
static void pieces(lv_obj_t *col, const char *t)
{
    const lv_font_t *font = ui_emoji_font(&ui_font_inter_400_15);
    size_t len = strlen(t), start = 0, pos = 0;
    char *buf = heap_caps_malloc(len + 1, MALLOC_CAP_SPIRAM);
    if (!buf) return;
    lv_text_attributes_t at = { .letter_space = 0, .line_space = 0, .max_width = TEXT_W,
                                .text_flags = LV_TEXT_FLAG_NONE };
    int lines = 0;
    while (pos < len) {
        uint32_t n = lv_text_get_next_line(t + pos, (uint32_t)(len - pos), font, NULL, &at);
        if (!n) n = (uint32_t)(len - pos);
        pos += n;
        if (++lines >= PIECE_LINES || pos >= len) {
            piece(col, font, t + start, pos - start, buf);
            start = pos;
            lines = 0;
        }
    }
    heap_caps_free(buf);
}

static void rd_build(ui_page_t *p)
{
    rd_ctx_t *c = p->ctx;
    char who[48], day[40] = "", clock[8] = "", when[56];
    if (s_rd.out) snprintf(who, sizeof(who), "%s", ui_str(S_YOU));
    else ui_contact_name(s_rd.slot, who, sizeof(who));
    if (s_rd.ts > 0) {
        ui_time_day(s_rd.ts, day, sizeof(day));
        ui_time_clock(s_rd.ts, clock, sizeof(clock));
    }
    snprintf(when, sizeof(when), "%s, %s", day, clock);
    lv_obj_t *bar = ui_topbar(p->root, "", back, NULL);
    title_two(bar, who, when);
    if (s_rd.copy && s_rd.text) {
        lv_obj_t *cp = ui_box(bar);
        lv_obj_set_size(cp, 48, 48);
        lv_obj_align(cp, LV_ALIGN_RIGHT_MID, -12, 0);
        lv_obj_set_clickable(cp, true);
        lv_obj_t *ic = lv_image_create(cp);
        lv_image_set_src(ic, &ui_img_m20_copy);
        lv_obj_center(ic);
        lv_obj_add_event_cb(cp, copy_clicked, LV_EVENT_CLICKED, NULL);
    }

    lv_obj_t *col = ui_box(p->root);
    lv_obj_set_pos(col, 0, UI_TOPBAR_H);
    lv_obj_set_size(col, UI_W, UI_H - UI_TOPBAR_H);
    lv_obj_set_style_pad_top(col, 20, 0);
    lv_obj_set_style_pad_hor(col, 24, 0);
    lv_obj_set_style_pad_bottom(col, 40, 0);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    ui_scroll_ver(col);
    ui_nav_pace_scroll(col);
    lv_obj_move_background(col);
    c->col = col;
    if (!s_rd.text) return;

    /* SimpleX's formatting as the bubble draws it, all of it, kept as
     * pictures */
    lv_obj_t *box = ui_box(col);
    lv_obj_set_size(box, TEXT_W + 2 * BOX_PAD, LV_SIZE_CONTENT);
    lv_obj_set_style_margin_hor(box, -BOX_PAD, 0);
    lv_obj_set_style_margin_top(box, -BOX_PAD_V, 0);
    lv_obj_set_style_bg_color(box, UI_COL(UI_C_BACKGROUND), 0);
    lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(box, BOX_R, 0);
    lv_obj_set_style_pad_hor(box, BOX_PAD, 0);
    lv_obj_set_style_pad_ver(box, BOX_PAD_V, 0);
    ui_rich_cfg_t rc = {
        .max_w = TEXT_W, .own = false, .fg = 0xF2F2F2, .cached = box, .show_max = HISTORY_MAX_TEXT,
    };
    bool failed = false;
    if (ui_rich_create(box, s_rd.text, &rc, &failed)) {
        ui_bcache_view(col);
        ui_bcache_attach(box, NULL);
        return;
    }
    lv_obj_delete(box);
    const char *body = s_rd.text;
    /* never a secret as it was written (a text the parser could not take) */
    if (failed && strchr(body, '#')) body = "\xE2\x80\xA6";
    char *disp = ui_emoji_display_dup(body);
    /* a label's height has no line space after its last line: the column
     * puts it between the labels */
    lv_obj_set_style_pad_row(col, LINE_H - (int32_t)lv_font_get_line_height(&ui_font_inter_400_15), 0);
    pieces(col, disp ? disp : body);
    if (disp) {
        sodium_memzero(disp, strlen(disp));
        lv_free(disp);
    }
}

static void rd_destroy(ui_page_t *p)
{
    (void)p;
    ui_conv_bcache_view();          /* the conversation's bubbles in the picture cache again */
}

const ui_page_def_t ui_pg_reader = {
    .name = "reader",
    .build = rd_build,
    .destroy = rd_destroy,
    .ctx_size = sizeof(rd_ctx_t),
};

void ui_reader_open(int slot, bool out, int64_t ts, const char *text, size_t len, bool copy)
{
    if (!text || !len || ui_nav_busy()) return;
    ui_reader_wipe();
    s_rd.text = heap_caps_malloc(len + 1, MALLOC_CAP_SPIRAM);
    if (!s_rd.text) {
        ui_toast(ui_str(S_ST_FAILED));
        return;
    }
    memcpy(s_rd.text, text, len);
    s_rd.text[len] = '\0';
    s_rd.len = len;
    s_rd.slot = slot;
    s_rd.out = out;
    s_rd.ts = ts;
    s_rd.copy = copy;
    ESP_LOGI(TAG, "reader: a message of %u bytes, [%d]", (unsigned)len, slot);
    ui_nav_push(&ui_pg_reader, 0, UI_TR_PUSH);
}
