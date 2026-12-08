/**
 * SimpleGo - ui_conv.c
 * Conversation.dc.html, and the sheets built from the tokens (delete a
 * contact, join a link from a message).
 *
 * Messages come from the history batches of the core (newest at the
 * bottom): received bubbles left, own bubbles gold on the right, time and
 * delivery state as the core reports it, date separators, "edited",
 * deleted messages, the peer's reactions, the one-line notes the core
 * stores for files, calls and group invitations, and "Tap to join" for a
 * message with a SimpleX link. A new message from the contact reloads the
 * batch (it also marks the chat read); an own message shows at once and
 * follows its delivery events.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_screens.h"
#include "widgets/ui_keyboard.h"
#include "widgets/ui_fx.h"
#include "ui_spring.h"

#include <string.h>
#include <stdio.h>
#include <time.h>
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "UI_CONV";

#define BUBBLE_MAX_W    330
#define TRACK_MAX       16
#define SEND_MAX_BYTES  255     /* the core's send queue entry */
#define COMPOSE_H       96

typedef struct {
    uint32_t seq;
    lv_obj_t *meta;
    int64_t ts;
} track_t;

#define SEEN_MAX        48      /* messages whose reactions are known */

typedef struct {
    int64_t ts;
    uint32_t react;             /* hash of the reactions, 0: none */
    uint16_t set;               /* which of them: react_set() */
} seen_t;

typedef struct {
    int idx;
    lv_obj_t *list, *spacer, *compose, *ta, *kb, *enc, *sheet, *join_sheet;
    track_t track[TRACK_MAX];
    int32_t last_day;
    lv_timer_t *reload;
    bool can_send;
    /* what the last batch showed: a later batch animates what is new */
    bool rendered;
    int64_t newest_in;          /* newest received message shown */
    seen_t seen[SEEN_MAX];
    int n_seen;
    char name[40];
} conv_ctx_t;

/* top-level rows of the list, for the fly-in (lv_obj user data) */
#define ROW_MSG     ((void *)1)
#define ROW_FADE    ((void *)2)
#define ROW_MSG_OUT ((void *)3)         /* an own message */

/* above the serial test hook's own numbers ("msg N text") */
static uint32_t s_seq = 0x10000;

/* ======================================================================
 * sheets
 * ====================================================================*/

typedef struct {
    ui_sheet_cb_t on_main;
    void *user;
    lv_obj_t *title, *text, *main, *cancel;
    bool closing;
    int64_t t0;                 /* opened (us), and the frame count then */
    uint32_t frames0;
    int rows;                   /* parts still coming in */
} sheet_t;

typedef struct {
    lv_obj_t *backdrop;
    ui_sheet_cb_t cb;
    void *user;
} sheet_opt_t;

static void sheet_closed_anim(lv_anim_t *a)
{
    lv_obj_delete(a->var);
}

static void sheet_y(void *var, int32_t v)
{
    lv_obj_t *backdrop = var;
    lv_obj_t *panel = lv_obj_get_child(backdrop, 0);
    lv_obj_set_y(panel, v);
    int32_t h = lv_obj_get_height(panel);
    int32_t top = UI_H - h + UI_RADIUS_SHEET;
    int32_t span = UI_H - top;
    lv_opa_t o = span > 0 ? (lv_opa_t)(UI_C_DIM_OPA * (UI_H - v) / span) : UI_C_DIM_OPA;
    lv_obj_set_style_bg_opa(backdrop, LV_MIN(o, UI_C_DIM_OPA), 0);
}

static void sheet_anim(lv_obj_t *backdrop, int32_t from, int32_t to, bool close)
{
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, backdrop);
    lv_anim_set_values(&a, from, to);
    lv_anim_set_duration(&a, 320);
    lv_anim_set_exec_cb(&a, sheet_y);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    if (close) lv_anim_set_completed_cb(&a, sheet_closed_anim);
    lv_anim_start(&a);
}

void ui_sheet_close(lv_obj_t *sheet)
{
    if (!sheet) return;
    lv_obj_t *panel = lv_obj_get_child(sheet, 0);
    sheet_t *s = lv_obj_get_user_data(sheet);
    s->closing = true;
    lv_obj_set_clickable(sheet, false);
    sheet_anim(sheet, lv_obj_get_y(panel), UI_H, true);
}

static void sheet_main(lv_event_t *e)
{
    lv_obj_t *backdrop = lv_event_get_user_data(e);
    sheet_t *s = lv_obj_get_user_data(backdrop);
    ui_sheet_cb_t cb = s->on_main;
    void *user = s->user;
    ui_sheet_close(backdrop);
    if (cb) cb(user);
}

static void sheet_cancel(lv_event_t *e)
{
    lv_obj_t *backdrop = lv_event_get_user_data(e);
    sheet_t *s = lv_obj_get_user_data(backdrop);
    s->on_main = NULL;
    lv_obj_send_event(backdrop, LV_EVENT_CANCEL, NULL);
    ui_sheet_close(backdrop);
}

/* Phone 15b: the sheet's parts come in one by one while it rises, from
 * the right and the left in turn, with the item spring and a fade, 40 ms
 * apart (the list rows of ui_nav_rows; the panel is LVGL's, so are they) */
#define SHEET_ROW_DX        60
#define SHEET_ROW_STAGGER   40
#define SHEET_ROW_FADE      200
#define SHEET_ROW_WAY       400

static void sheet_row_step(lv_anim_t *a, int32_t v)
{
    lv_obj_t *o = a->var;
    int32_t dir = (int32_t)(intptr_t)lv_anim_get_user_data(a);
    int32_t r = v >= (int32_t)ui_ms(SHEET_ROW_WAY) ? 1024 : ui_spring_at(UI_SPRING_ITEM, v);
    int32_t f = v >= (int32_t)ui_ms(SHEET_ROW_FADE) ? 1024 : v * 1024 / (int32_t)ui_ms(SHEET_ROW_FADE);
    lv_obj_set_style_translate_x(o, dir * SHEET_ROW_DX * (1024 - r) / 1024, 0);
    lv_obj_set_style_opa(o, (lv_opa_t)(255 * ui_bezier(f, 0.25f, 0.1f, 0.25f, 1.0f) / 1024), 0);
}

static void sheet_row_end(lv_anim_t *a)
{
    lv_obj_t *o = a->var;
    lv_obj_remove_local_style_prop(o, LV_STYLE_TRANSLATE_X, 0);
    lv_obj_remove_local_style_prop(o, LV_STYLE_OPA, 0);
    sheet_t *s = lv_obj_get_user_data(lv_obj_get_parent(lv_obj_get_parent(o)));
    if (s && --s->rows == 0) {
        uint32_t ms = (uint32_t)((esp_timer_get_time() - s->t0) / 1000);
        uint32_t n = ui_fps_frames() - s->frames0;
        ESP_LOGI(TAG, "sheet: in, %lu frames in %lu ms (%lu fps)", (unsigned long)n, (unsigned long)ms,
                 (unsigned long)(ms ? n * 1000 / ms : 0));
    }
}

/* after the options of the same call are in */
static void sheet_rows(void *arg)
{
    lv_obj_t *bd = arg;
    lv_obj_t *pn = lv_obj_get_child(bd, 0);
    int k = 0;
    /* the grabber stays with the panel */
    for (uint32_t i = 1; pn && i < lv_obj_get_child_count(pn); i++) {
        lv_obj_t *o = lv_obj_get_child(pn, (int32_t)i);
        if (lv_obj_is_hidden(o) || lv_obj_get_height(o) <= 1) continue;
        int32_t dir = (k & 1) ? -1 : 1;
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, o);
        lv_anim_set_user_data(&a, (void *)(intptr_t)dir);
        lv_anim_set_values(&a, 0, (int32_t)ui_ms(SHEET_ROW_WAY));
        lv_anim_set_duration(&a, ui_ms(SHEET_ROW_WAY));
        lv_anim_set_delay(&a, ui_ms((uint32_t)(k * SHEET_ROW_STAGGER)));
        lv_anim_set_early_apply(&a, true);
        lv_anim_set_custom_exec_cb(&a, sheet_row_step);
        lv_anim_set_completed_cb(&a, sheet_row_end);
        lv_anim_start(&a);
        k++;
    }
    sheet_t *s = lv_obj_get_user_data(bd);
    s->rows = k;
}

static void sheet_deleted(lv_event_t *e)
{
    lv_obj_t *backdrop = lv_event_get_current_target(e);
    lv_anim_delete(backdrop, NULL);
    lv_async_call_cancel(sheet_rows, backdrop);
    lv_free(lv_obj_get_user_data(backdrop));
}

lv_obj_t *ui_sheet(lv_obj_t *page_root, const lv_image_dsc_t *icon, const char *title, const char *text,
                   const char *main_label, bool danger, ui_sheet_cb_t on_main, void *user)
{
    sheet_t *s = lv_malloc_zeroed(sizeof(*s));
    s->t0 = esp_timer_get_time();
    s->frames0 = ui_fps_frames();
    s->on_main = on_main;
    s->user = user;
    /* the dim over the page takes every touch */
    lv_obj_t *bd = ui_box(page_root);
    lv_obj_set_clickable(bd, true);
    lv_obj_set_ignore_layout(bd, true);
    lv_obj_set_size(bd, UI_W, UI_H);
    lv_obj_set_pos(bd, 0, 0);
    lv_obj_set_style_bg_color(bd, UI_COL(UI_C_DIM), 0);
    lv_obj_set_style_bg_opa(bd, LV_OPA_TRANSP, 0);
    lv_obj_set_user_data(bd, s);
    lv_obj_add_event_cb(bd, sheet_deleted, LV_EVENT_DELETE, NULL);

    /* the panel: sheet colour, radius 32 (its lower corners below the
     * screen edge), the sheet shadow 0 -12px 48px */
    lv_obj_t *pn = ui_box(bd);
    lv_obj_set_width(pn, UI_W);
    lv_obj_set_height(pn, LV_SIZE_CONTENT);
    lv_obj_set_style_radius(pn, UI_RADIUS_SHEET, 0);
    lv_obj_set_style_bg_color(pn, UI_COL(UI_C_SHEET), 0);
    lv_obj_set_style_bg_opa(pn, LV_OPA_COVER, 0);
    lv_obj_set_style_shadow_width(pn, UI_SHADOW_SHEET_BLUR, 0);
    lv_obj_set_style_shadow_offset_y(pn, UI_SHADOW_SHEET_Y, 0);
    lv_obj_set_style_shadow_color(pn, UI_COL(UI_SHADOW_SHEET_COLOR), 0);
    lv_obj_set_style_shadow_opa(pn, UI_SHADOW_SHEET_OPA, 0);
    lv_obj_set_style_pad_top(pn, UI_SPACE_8, 0);
    lv_obj_set_style_pad_hor(pn, UI_SPACE_6, 0);
    lv_obj_set_style_pad_bottom(pn, UI_SPACE_8 + UI_RADIUS_SHEET, 0);
    lv_obj_set_flex_flow(pn, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(pn, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(pn, UI_SPACE_4, 0);
    lv_obj_set_clickable(pn, true);
    ui_overflow(pn, 16);
    /* the grabber */
    lv_obj_t *g = ui_box(pn);
    lv_obj_set_size(g, 40, 4);
    lv_obj_set_style_radius(g, 2, 0);
    lv_obj_set_style_bg_color(g, UI_COL(UI_C_KEY), 0);
    lv_obj_set_style_bg_opa(g, LV_OPA_COVER, 0);
    if (icon) ui_icon(pn, icon, 56);
    s->title = ui_label_center(pn, UI_F_TITLE, UI_C_TEXT, 28, UI_W - 48, title);
    s->text = ui_label_center(pn, UI_F_BODY, UI_C_TEXT_SECONDARY, 23, UI_W - 48, text ? text : "");
    lv_obj_t *gap = ui_box(pn);
    lv_obj_set_size(gap, 1, UI_SPACE_1);
    /* plates: in the panel's flow, not at the screen bottom */
    s->main = ui_plate(pn, main_label ? main_label : "", sheet_main, bd);
    lv_obj_set_ignore_layout(s->main, false);
    lv_obj_set_width(s->main, lv_pct(100));
    if (danger) {
        lv_obj_set_style_bg_color(s->main, UI_COL(UI_C_WARNING), 0);
        lv_obj_set_style_bg_opa(s->main, LV_OPA_COVER, 0);
        lv_obj_set_style_shadow_opa(s->main, 0, 0);
        lv_obj_set_style_text_color(s->main, UI_COL(UI_C_ON_WARNING), 0);
    }
    if (!main_label) lv_obj_set_hidden(s->main, true);
    lv_obj_t *cancel = ui_plate_outline(pn, ui_str(S_CANCEL), sheet_cancel, bd);
    lv_obj_set_ignore_layout(cancel, false);
    lv_obj_set_width(cancel, lv_pct(100));
    s->cancel = cancel;

    lv_obj_update_layout(bd);
    int32_t h = lv_obj_get_height(pn);
    lv_obj_set_y(pn, UI_H);
    sheet_anim(bd, UI_H, UI_H - h + UI_RADIUS_SHEET, false);
    lv_async_call(sheet_rows, bd);
    return bd;
}

static void sheet_opt_click(lv_event_t *e)
{
    sheet_opt_t *o = lv_event_get_user_data(e);
    ui_sheet_cb_t cb = o->cb;
    void *user = o->user;
    sheet_t *s = lv_obj_get_user_data(o->backdrop);
    s->on_main = NULL;
    ui_sheet_close(o->backdrop);
    if (cb) cb(user);
}

static void sheet_opt_deleted(lv_event_t *e)
{
    lv_free(lv_event_get_user_data(e));
}

/* the sheet's height changed: its bottom stays at the screen edge. An
 * opening animation goes on from where it is to the new top (it was
 * started with the old height); a closing one is left alone */
static void sheet_relayout(lv_obj_t *sheet)
{
    sheet_t *s = lv_obj_get_user_data(sheet);
    lv_obj_t *pn = lv_obj_get_child(sheet, 0);
    lv_obj_update_layout(sheet);
    if (s->closing) return;
    int32_t top = UI_H - lv_obj_get_height(pn) + UI_RADIUS_SHEET;
    if (lv_anim_get(sheet, NULL)) {
        int32_t y = lv_obj_get_y(pn);
        lv_anim_delete(sheet, NULL);
        sheet_anim(sheet, y, top, false);
    } else {
        lv_obj_set_y(pn, top);
    }
}

lv_obj_t *ui_sheet_option(lv_obj_t *sheet, const char *label, ui_sheet_style_t style, ui_sheet_cb_t cb, void *user)
{
    sheet_t *s = lv_obj_get_user_data(sheet);
    sheet_opt_t *o = lv_malloc_zeroed(sizeof(*o));
    if (!o) return NULL;
    o->backdrop = sheet;
    o->cb = cb;
    o->user = user;
    lv_obj_t *pn = lv_obj_get_child(sheet, 0);
    lv_obj_t *b;
    if (style == UI_SHEET_TEXT) {
        /* a text button: 44 px, secondary, 15 px */
        b = ui_box(pn);
        lv_obj_set_size(b, lv_pct(100), 44);
        lv_obj_set_clickable(b, true);
        lv_obj_t *l = ui_label(b, UI_F_BODY_S, UI_C_TEXT_SECONDARY, 0, label);
        lv_obj_center(l);
    } else {
        b = ui_plate_outline(pn, label, NULL, NULL);
        lv_obj_set_ignore_layout(b, false);
        lv_obj_set_width(b, lv_pct(100));
        if (style == UI_SHEET_DANGER) {
            lv_obj_set_style_text_color(b, UI_COL(UI_C_WARNING), 0);
            lv_obj_t *l = lv_obj_get_child(b, 0);
            if (l) lv_obj_set_style_text_color(l, UI_COL(UI_C_WARNING), 0);
        }
    }
    lv_obj_add_event_cb(b, sheet_opt_click, LV_EVENT_CLICKED, o);
    lv_obj_add_event_cb(b, sheet_opt_deleted, LV_EVENT_DELETE, o);
    /* before Cancel */
    lv_obj_move_to_index(b, lv_obj_get_index(s->cancel));
    sheet_relayout(sheet);
    return b;
}

void ui_sheet_hide_cancel(lv_obj_t *sheet)
{
    sheet_t *s = lv_obj_get_user_data(sheet);
    lv_obj_set_hidden(s->cancel, true);
    sheet_relayout(sheet);
}

void ui_sheet_update(lv_obj_t *sheet, const char *title, const char *text, const char *main_label)
{
    sheet_t *s = lv_obj_get_user_data(sheet);
    if (title) lv_label_set_text(s->title, title);
    if (text) lv_label_set_text(s->text, text);
    if (main_label) {
        ui_plate_set_text(s->main, main_label);
        lv_obj_set_hidden(s->main, false);
    } else {
        lv_obj_set_hidden(s->main, true);
    }
    /* keep the panel's bottom at the screen edge */
    lv_obj_t *pn = lv_obj_get_child(sheet, 0);
    lv_obj_update_layout(sheet);
    if (!lv_anim_get(sheet, NULL)) lv_obj_set_y(pn, UI_H - lv_obj_get_height(pn) + UI_RADIUS_SHEET);
}

/* ======================================================================
 * bubbles
 * ====================================================================*/

static const char *status_text(int s, bool live)
{
    if (live) {
        switch (s) {
        case MSG_STATUS_SENDING:   return ui_str(S_ST_SENDING);
        case MSG_STATUS_SENT:      return ui_str(S_ST_SENT);
        case MSG_STATUS_DELIVERED: return ui_str(S_ST_DELIVERED);
        default:                   return ui_str(S_ST_FAILED);
        }
    }
    switch (s) {
    case HISTORY_STATUS_SENT:      return ui_str(S_ST_SENT);
    case HISTORY_STATUS_DELIVERED: return ui_str(S_ST_DELIVERED);
    case HISTORY_STATUS_PENDING:   return ui_str(S_ST_SENDING);
    default:                       return ui_str(S_ST_FAILED);
    }
}

/* The peer's reactions are emoji; the fonts have none. The reference
 * draws SimpleX's reaction set as gold line icons (gen_ui_images.py). */
static const struct {
    const char *e;
    const lv_image_dsc_t *img;
} s_react[] = {
    /* as bytes: the UTF-8 of the reactions (smp_chat.c's table) */
    { "\xF0\x9F\x91\x8D", &ui_img_r_up },     { "\xF0\x9F\x91\x8E", &ui_img_r_down },
    { "\xF0\x9F\x98\x80", &ui_img_r_smile },  { "\xF0\x9F\x98\x82", &ui_img_r_laugh },
    { "\xF0\x9F\x98\xA2", &ui_img_r_sad },    { "\xE2\x9D\xA4", &ui_img_r_heart },
    { "\xF0\x9F\x9A\x80", &ui_img_r_launch }, { "\xE2\x9C\x85", &ui_img_r_check },
};

static uint32_t react_hash(const char *r)
{
    if (!r || !r[0]) return 0;
    uint32_t h = 2166136261u;
    for (; *r; r++) h = (h ^ (uint8_t)*r) * 16777619u;
    return h ? h : 1;
}

/* the reactions of s_react in r as bits (in its order, the order of
 * ui_fx_t), one more bit for a reaction outside SimpleX's set */
#define REACT_OTHER     (1u << 8)

static uint16_t react_set(const char *r)
{
    if (!r || !r[0]) return 0;
    uint16_t set = 0;
    for (size_t i = 0; i < sizeof(s_react) / sizeof(s_react[0]); i++) {
        if (strstr(r, s_react[i].e)) set |= (uint16_t)(1u << i);
    }
    return set ? set : REACT_OTHER;
}

/* a new reaction pops in: 520 ms cubic-bezier(.2,.9,.3,1.2), scale .2 ->
 * 1.18 (60 %) -> 1, opacity 0 -> 1 (60 %); CSS eases each keyframe step */
static void pop_exec(void *var, int32_t v)
{
    lv_obj_t *o = var;
    int32_t sc, op;
    if (v < 614) {
        int32_t e = ui_bezier(v * 1024 / 614, 0.2f, 0.9f, 0.3f, 1.2f);
        sc = 51 + (302 - 51) * e / 1024;
        op = 255 * LV_CLAMP(0, e, 1024) / 1024;
    } else {
        int32_t e = ui_bezier((v - 614) * 1024 / 410, 0.2f, 0.9f, 0.3f, 1.2f);
        sc = 302 + (256 - 302) * e / 1024;
        op = 255;
    }
    lv_obj_set_style_transform_scale(o, sc, 0);
    lv_obj_set_style_opa(o, (lv_opa_t)op, 0);
}

static void pop_done(lv_anim_t *a)
{
    lv_obj_t *o = a->var;
    lv_obj_remove_local_style_prop(o, LV_STYLE_TRANSFORM_SCALE_X, 0);
    lv_obj_remove_local_style_prop(o, LV_STYLE_TRANSFORM_SCALE_Y, 0);
    lv_obj_remove_local_style_prop(o, LV_STYLE_OPA, 0);
}

static void pop_in(lv_obj_t *pill)
{
    lv_obj_update_layout(pill);
    lv_obj_set_style_transform_pivot_x(pill, lv_pct(50), 0);
    lv_obj_set_style_transform_pivot_y(pill, lv_pct(50), 0);
    pop_exec(pill, 0);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, pill);
    lv_anim_set_values(&a, 0, 1024);
    lv_anim_set_duration(&a, ui_ms(520));
    lv_anim_set_exec_cb(&a, pop_exec);
    lv_anim_set_completed_cb(&a, pop_done);
    lv_anim_start(&a);
}

typedef struct {
    char *link;
} join_ud_t;

static void bubble_deleted(lv_event_t *e)
{
    join_ud_t *u = lv_event_get_user_data(e);
    if (u) {
        lv_free(u->link);
        lv_free(u);
    }
}

static void join_cancel(lv_event_t *e)
{
    (void)e;
    smp_request_link_cancel();
}

static void join_confirm(void *user)
{
    ui_page_t *p = user;
    conv_ctx_t *c = p->ctx;
    c->join_sheet = NULL;
    smp_request_link_join();
    ui_toast(ui_str(S_JOIN_CHECKING));
}

static void bubble_tapped(lv_event_t *e)
{
    join_ud_t *u = lv_event_get_user_data(e);
    ui_page_t *p = ui_nav_top();
    if (!u || !p || p->def != &ui_pg_conv) return;
    conv_ctx_t *c = p->ctx;
    if (c->join_sheet) return;
    if (smp_request_link_fetch(u->link) != 0) {
        ui_toast(ui_str(S_JOIN_FAILED));
        return;
    }
    c->join_sheet = ui_sheet(p->root, &ui_img_lr_link_56, ui_str(S_JOIN_CHECKING), "", NULL, false,
                             join_confirm, p);
    lv_obj_add_event_cb(c->join_sheet, join_cancel, LV_EVENT_CANCEL, NULL);
}

static int bubble_corner(lv_obj_t *b, uint32_t bg, bool right)
{
    /* border-radius 18 18 18 6 (received) or 18 18 6 18 (own): LVGL has
     * one radius per object, so a 6 px corner piece covers the 18 px one */
    lv_obj_t *k = ui_box(b);
    lv_obj_set_ignore_layout(k, true);
    lv_obj_set_size(k, 18, 18);
    lv_obj_set_style_radius(k, 6, 0);
    lv_obj_set_style_bg_color(k, UI_COL(bg), 0);
    lv_obj_set_style_bg_opa(k, LV_OPA_COVER, 0);
    lv_obj_align(k, right ? LV_ALIGN_BOTTOM_RIGHT : LV_ALIGN_BOTTOM_LEFT, right ? 14 : -14, 10);
    return 0;
}

static void day_separator(conv_ctx_t *c, int64_t ts)
{
    int32_t day = ui_day_of(ts);
    if (day == c->last_day) return;
    c->last_day = day;
    char t[40];
    ui_time_day(ts, t, sizeof(t));
    lv_obj_t *row = ui_box(c->list);
    lv_obj_set_user_data(row, ROW_FADE);
    lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_style_pad_bottom(row, 6, 0);
    lv_obj_t *pill = ui_box(row);
    lv_obj_set_size(pill, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_pad_hor(pill, 12, 0);
    lv_obj_set_style_pad_ver(pill, 4, 0);
    lv_obj_set_style_radius(pill, UI_RADIUS_PILL, 0);
    lv_obj_set_style_bg_color(pill, UI_COL(UI_C_SURFACE), 0);
    lv_obj_set_style_bg_opa(pill, LV_OPA_COVER, 0);
    ui_label(pill, UI_F_CAPTION, UI_C_TEXT_SECONDARY, 16, t);
    lv_obj_align(pill, LV_ALIGN_CENTER, 0, 0);
}

static void info_line(conv_ctx_t *c, const char *text)
{
    lv_obj_t *l = ui_label_center(c->list, UI_F_SMALL, UI_C_TEXT_SECONDARY, 19, lv_pct(100), text);
    lv_obj_set_user_data(l, ROW_FADE);
    lv_obj_set_style_pad_ver(l, 4, 0);
}

/* One message. Returns the meta label (for delivery updates). */
static lv_obj_t *bubble(conv_ctx_t *c, const char *text, bool out, int64_t ts, const char *status,
                        uint8_t flags, const char *reactions, lv_obj_t **row_out)
{
    if (row_out) *row_out = NULL;
    static const int32_t cols[] = { LV_GRID_CONTENT, LV_GRID_TEMPLATE_LAST };
    static const int32_t rows[] = { LV_GRID_CONTENT, LV_GRID_CONTENT, LV_GRID_CONTENT, LV_GRID_TEMPLATE_LAST };
    if (ts > 0) day_separator(c, ts);
    if (flags & HISTORY_FLAG_INFO) {
        /* an info record in the UI's language; an older line as it is */
        char *words = lv_malloc(HISTORY_DISPLAY_TEXT + 8);
        bool rec = words && ui_info_text(flags, text, strlen(text), words, HISTORY_DISPLAY_TEXT + 8);
        info_line(c, rec ? words : text);
        if (words) lv_free(words);
        return NULL;
    }
    uint32_t bg = out ? UI_C_ACC : UI_C_RECEIVED_BUBBLE;
    uint32_t fg = out ? UI_C_ON_GOLD : UI_C_TEXT;

    lv_obj_t *row = ui_box(c->list);
    if (row_out) *row_out = row;
    lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, out ? LV_FLEX_ALIGN_END : LV_FLEX_ALIGN_START,
                          out ? LV_FLEX_ALIGN_END : LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(row, 4, 0);

    lv_obj_t *b = ui_box(row);
    lv_obj_set_size(b, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_max_width(b, BUBBLE_MAX_W, 0);
    lv_obj_set_style_pad_hor(b, 14, 0);
    lv_obj_set_style_pad_ver(b, 10, 0);
    lv_obj_set_style_radius(b, 18, 0);
    lv_obj_set_style_bg_color(b, UI_COL(bg), 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    ui_overflow(b, 0);
    bubble_corner(b, bg, out);
    lv_obj_set_grid_dsc_array(b, cols, rows);
    int r = 0;

    char shown[HISTORY_DISPLAY_TEXT + 8];
    const char *body_txt = text;
    join_ud_t *ud = NULL;
    bool deleted = flags & HISTORY_FLAG_DELETED;
    size_t off = 0, len = 0;
    if (!deleted && sl_find(text, &off, &len)) {
        /* the words around the link; the link itself becomes "Tap to join" */
        ud = lv_malloc_zeroed(sizeof(*ud));
        if (ud) {
            ud->link = lv_malloc(len + 1);
            if (ud->link) {
                memcpy(ud->link, text + off, len);
                ud->link[len] = '\0';
            }
        }
        size_t n = 0;
        size_t pre = off < sizeof(shown) - 1 ? off : sizeof(shown) - 1;
        memcpy(shown, text, pre);
        n = pre;
        const char *rest = text + off + len;
        n += (size_t)snprintf(shown + n, sizeof(shown) - n, "%s", rest);
        while (n && (shown[n - 1] == ' ' || shown[n - 1] == '\n')) shown[--n] = '\0';
        char *s = shown;
        while (*s == ' ' || *s == '\n') s++;
        body_txt = s;
    } else if (strlen(text) > HISTORY_DISPLAY_TEXT) {
        snprintf(shown, sizeof(shown), "%.*s…", HISTORY_DISPLAY_TEXT, text);
        body_txt = shown;
    }
    if (deleted) body_txt = ui_str(S_MSG_DELETED);
    if (body_txt[0]) {
        lv_obj_t *t = ui_label(b, UI_F_BODY, fg, 22, body_txt);
        lv_obj_set_style_max_width(t, BUBBLE_MAX_W - 28, 0);
        lv_label_set_long_mode(t, LV_LABEL_LONG_MODE_WRAP);
        if (deleted) lv_obj_set_style_text_opa(t, LV_OPA_60, 0);
        lv_obj_set_grid_cell(t, LV_GRID_ALIGN_START, 0, 1, LV_GRID_ALIGN_START, r++, 1);
    }
    if (ud && ud->link) {
        lv_obj_t *j = ui_label(b, UI_F_LABEL, out ? UI_C_ON_GOLD : UI_C_ACC, 22, ui_str(S_TAP_TO_JOIN));
        lv_obj_set_style_text_decor(j, LV_TEXT_DECOR_UNDERLINE, 0);
        lv_obj_set_grid_cell(j, LV_GRID_ALIGN_START, 0, 1, LV_GRID_ALIGN_START, r++, 1);
        lv_obj_set_clickable(b, true);
        lv_obj_add_event_cb(b, bubble_tapped, LV_EVENT_CLICKED, ud);
        lv_obj_add_event_cb(b, bubble_deleted, LV_EVENT_DELETE, ud);
    } else if (ud) {
        lv_free(ud);
    }
    /* meta: 12/16, right; "08:35 · edited · delivered" */
    char meta[64], tm[8] = "";
    if (ts > 0) ui_time_clock(ts, tm, sizeof(tm));
    int n = snprintf(meta, sizeof(meta), "%s", tm);
    if ((flags & HISTORY_FLAG_EDITED) && !deleted)
        n += snprintf(meta + n, sizeof(meta) - (size_t)n, "%s%s", n ? " · " : "", ui_str(S_EDITED));
    if (out && status) snprintf(meta + n, sizeof(meta) - (size_t)n, "%s%s", n ? " · " : "", status);
    lv_obj_t *m = ui_label(b, UI_F_CAPTION, out ? UI_C_ON_GOLD : UI_C_TEXT_SECONDARY, 16, meta);
    if (out) lv_obj_set_style_text_opa(m, 153, 0);      /* rgba(10,10,11,.6) */
    lv_obj_set_style_pad_top(m, 4, 0);
    lv_obj_set_grid_cell(m, LV_GRID_ALIGN_END, 0, 1, LV_GRID_ALIGN_START, r++, 1);

    if (reactions && reactions[0]) {
        /* margin: -6px 10px 2px; padding: 3px 8px; gap 4; #161618 with a
         * 2 px #3A321C border; the icons, then who reacted */
        lv_obj_t *pill = ui_box(row);
        lv_obj_set_size(pill, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(pill, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(pill, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(pill, 4, 0);
        lv_obj_set_style_pad_hor(pill, 8, 0);
        lv_obj_set_style_pad_ver(pill, 3, 0);
        lv_obj_set_style_radius(pill, UI_RADIUS_PILL, 0);
        lv_obj_set_style_bg_color(pill, UI_COL(UI_C_SURFACE), 0);
        lv_obj_set_style_bg_opa(pill, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(pill, 2, 0);
        lv_obj_set_style_border_color(pill, UI_COL(UI_C_ACC_BORDER), 0);
        /* the pill overlaps the bubble by 6 px (LVGL has no negative
         * margin: the row's gap goes, the pill moves up), 10 px in from
         * the bubble's side */
        lv_obj_set_style_pad_row(row, 0, 0);
        lv_obj_set_style_translate_y(pill, -6, 0);
        lv_obj_set_style_translate_x(pill, out ? -10 : 10, 0);
        lv_obj_set_style_pad_bottom(row, 2 - 6, 0);
        int n_img = 0;
        for (size_t i = 0; i < sizeof(s_react) / sizeof(s_react[0]); i++) {
            if (!strstr(reactions, s_react[i].e)) continue;
            lv_obj_t *im = lv_image_create(pill);
            lv_image_set_src(im, s_react[i].img);
            n_img++;
        }
        /* a reaction outside SimpleX's set: the thumbs up stands for it */
        if (!n_img) lv_image_set_src(lv_image_create(pill), &ui_img_r_up);
        ui_label(pill, UI_F_CAPTION, UI_C_TEXT_SECONDARY_STRONG, 16, c->name);
    }
    lv_obj_set_user_data(row, out ? ROW_MSG_OUT : ROW_MSG);
    return m;
}

/* ======================================================================
 * the page
 * ====================================================================*/

static void scroll_bottom(conv_ctx_t *c)
{
    lv_obj_update_layout(c->list);
    lv_obj_scroll_to_y(c->list, LV_COORD_MAX, LV_ANIM_OFF);
}

/* ConversationReference: a new message enters from translateY(28px)
 * scale(.94) and opacity 0 with the msg spring (opacity 200 ms ease),
 * scaled from its tail corner; the list makes room for it with the same
 * spring (the row grows from 0 to its height, the list stays at its end) */
typedef struct {
    lv_obj_t *row, *list;
    int32_t h;
    bool out;
} enter_t;

static void enter_row_deleted(lv_event_t *ev);

static void enter_exec(lv_anim_t *a, int32_t v)
{
    enter_t *e = a->var;
    int32_t t = LV_MAX(0, (int32_t)a->act_time);
    int32_t r = ui_spring_at(UI_SPRING_MSG, t);
    (void)v;
    lv_obj_set_height(e->row, LV_MAX(0, e->h * r / 1024));
    lv_obj_set_style_translate_y(e->row, 28 * (1024 - r) / 1024, 0);
    lv_obj_set_style_transform_scale(e->row, 240 + 16 * r / 1024, 0);
    int32_t o = ui_bezier(LV_CLAMP(0, t * 1024 / (int32_t)ui_ms(200), 1024), 0.25f, 0.1f, 0.25f, 1.0f);
    lv_obj_set_style_opa(e->row, (lv_opa_t)(255 * o / 1024), 0);
    lv_obj_update_layout(e->list);
    lv_obj_scroll_to_y(e->list, LV_COORD_MAX, LV_ANIM_OFF);
}

static void enter_done(lv_anim_t *a)
{
    enter_t *e = a->var;
    lv_obj_set_height(e->row, LV_SIZE_CONTENT);
    lv_obj_remove_local_style_prop(e->row, LV_STYLE_TRANSLATE_Y, 0);
    lv_obj_remove_local_style_prop(e->row, LV_STYLE_TRANSFORM_SCALE_X, 0);
    lv_obj_remove_local_style_prop(e->row, LV_STYLE_TRANSFORM_SCALE_Y, 0);
    lv_obj_remove_local_style_prop(e->row, LV_STYLE_OPA, 0);
    lv_obj_remove_event_cb_with_user_data(e->row, enter_row_deleted, e);
    lv_free(e);
}

/* the list reloaded while the row was entering */
static void enter_row_deleted(lv_event_t *ev)
{
    enter_t *e = lv_event_get_user_data(ev);
    if (lv_anim_delete(e, NULL)) lv_free(e);
}

static void enter_anim(conv_ctx_t *c, lv_obj_t *row, bool out)
{
    if (!row) return;
    enter_t *e = lv_malloc_zeroed(sizeof(*e));
    if (!e) return;
    e->row = row;
    e->list = c->list;
    e->out = out;
    lv_obj_update_layout(c->list);
    e->h = lv_obj_get_height(row);
    ui_overflow(row, 32);
    /* the tail corner: bottom right (own) or bottom left */
    lv_obj_set_style_transform_pivot_x(row, out ? lv_pct(100) : 0, 0);
    lv_obj_set_style_transform_pivot_y(row, e->h, 0);
    lv_obj_add_event_cb(row, enter_row_deleted, LV_EVENT_DELETE, e);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, e);
    lv_anim_set_values(&a, 0, 1024);
    lv_anim_set_duration(&a, ui_spring_ms(UI_SPRING_MSG));
    lv_anim_set_custom_exec_cb(&a, enter_exec);
    lv_anim_set_completed_cb(&a, enter_done);
    lv_anim_t *run = lv_anim_start(&a);
    if (run) enter_exec(run, 0);
}

static void clear_list(conv_ctx_t *c)
{
    lv_obj_clean(c->list);
    c->spacer = ui_box(c->list);
    lv_obj_set_width(c->spacer, 1);
    lv_obj_set_flex_grow(c->spacer, 1);
    c->last_day = INT32_MIN;
    memset(c->track, 0, sizeof(c->track));
}

static void state_note(conv_ctx_t *c)
{
    sg_contact_state_t st = sg_contact_state(c->idx);
    if (st == SG_CONTACT_PENDING) info_line(c, ui_str(S_CHAT_WAITING));
    else if (st == SG_CONTACT_DELETED) info_line(c, ui_str(S_CONTACT_DELETED));
    else if (st == SG_CONTACT_BLOCKED) info_line(c, ui_str(S_CONTACT_BLOCKED));
    else if (st == SG_CONTACT_UNUSABLE) info_line(c, ui_str(S_CONTACT_UNUSABLE));
}

/* Opening: the rows on the first screen fly in while the page pushes in,
 * newest first from the bottom, 40 ms apart, the first 120 ms after the
 * push starts; a date line or note fades in with the message below it */
static void fly_in(ui_page_t *p)
{
    conv_ctx_t *c = p->ctx;
    ui_nav_rise_clear(p);
    lv_area_t la;
    lv_obj_get_coords(c->list, &la);
    uint16_t delay = 120, below = 120;
    for (int i = (int)lv_obj_get_child_count(c->list) - 1; i >= 0 && p->n_rise < UI_RISE_MAX; i--) {
        lv_obj_t *o = lv_obj_get_child(c->list, i);
        void *kind = lv_obj_get_user_data(o);
        if (!kind) continue;
        lv_area_t a;
        lv_obj_get_coords(o, &a);
        if (a.y2 <= la.y1) break;
        if (kind == ROW_MSG || kind == ROW_MSG_OUT) {
            ui_nav_rise(p, o, delay, kind == ROW_MSG_OUT ? UI_RISE_MSG_OUT : UI_RISE_MSG);
            below = delay;
            delay += 40;
        } else {
            ui_nav_rise(p, o, below, UI_RISE_FADE);
        }
    }
}

static int seen_find(const conv_ctx_t *c, int64_t ts)
{
    for (int i = 0; i < c->n_seen; i++) {
        if (c->seen[i].ts == ts) return i;
    }
    return -1;
}

static void render_batch(ui_page_t *p)
{
    conv_ctx_t *c = p->ctx;
    int n = smp_history_batch_count;
    const history_message_t *m = smp_history_batch;
    /* the rising rows go with the list */
    ui_nav_rise_clear(p);
    clear_list(c);
    lv_obj_t *enter[4];
    bool enter_out[4];
    int n_enter = 0;
    lv_obj_t *pop[4];
    int n_pop = 0;
    int fx = -1;
    bool fx_out = false;
    seen_t seen[SEEN_MAX];
    int n_seen = 0;
    int64_t newest_in = c->newest_in;
    if (!m || n <= 0) {
        if (sg_contact_state(c->idx) == SG_CONTACT_READY) info_line(c, ui_str(S_CHAT_EMPTY));
    } else {
        bool reversed = n > 1 && m[0].timestamp > m[n - 1].timestamp;
        for (int k = 0; k < n; k++) {
            const history_message_t *h = &m[reversed ? n - 1 - k : k];
            bool out = h->direction == HISTORY_DIR_SENT;
            lv_obj_t *row;
            bubble(c, h->text, out, h->timestamp, out ? status_text(h->delivery_status, false) : NULL, h->flags,
                   h->reactions, &row);
            if (!row) continue;
            /* what is new since the last batch: a received message enters
             * (own ones entered when they were sent), a reaction pops in */
            uint32_t rh = react_hash(h->reactions);
            uint16_t rs = react_set(h->reactions);
            if (c->rendered) {
                if (!out && h->timestamp > c->newest_in && n_enter < 4) {
                    enter_out[n_enter] = out;
                    enter[n_enter++] = row;
                }
                int si = seen_find(c, h->timestamp);
                if (rh && (si < 0 ? h->timestamp <= c->newest_in : c->seen[si].react != rh) && n_pop < 4) {
                    lv_obj_t *pill = lv_obj_get_child(row, 1);
                    if (pill) pop[n_pop++] = pill;
                    /* a reaction that was not there plays its effect (the
                     * last one of the batch); one taken back does not */
                    uint16_t added = rs & (uint16_t)~(si < 0 ? 0 : c->seen[si].set);
                    if (added) {
                        fx = UI_FX_UP;      /* stands for one outside the set */
                        for (int b = 0; b < UI_FX_COUNT; b++) {
                            if (added & (1u << b)) {
                                fx = b;
                                break;
                            }
                        }
                        fx_out = out;
                    }
                }
            }
            if (!out && h->timestamp > newest_in) newest_in = h->timestamp;
            if (n - k <= SEEN_MAX) seen[n_seen++] = (seen_t){ h->timestamp, rh, rs };
        }
    }
    state_note(c);
    scroll_bottom(c);
    memcpy(c->seen, seen, sizeof(seen_t) * (size_t)n_seen);
    c->n_seen = n_seen;
    c->newest_in = newest_in;
    if (!c->rendered) {
        c->rendered = true;
        fly_in(p);
        ui_nav_ready(p);
    } else {
        for (int i = 0; i < n_enter; i++) enter_anim(c, enter[i], enter_out[i]);
        for (int i = 0; i < n_pop; i++) pop_in(pop[i]);
        if (fx >= 0) ui_fx_play(p->root, (ui_fx_t)fx, fx_out);
    }
    ESP_LOGI(TAG, "history of [%d]: %d message(s)", c->idx, n);
}

static void reload_cb(lv_timer_t *t)
{
    ui_page_t *p = lv_timer_get_user_data(t);
    conv_ctx_t *c = p->ctx;
    lv_timer_pause(t);
    smp_request_load_history(c->idx);
}

static void reload_soon(conv_ctx_t *c)
{
    lv_timer_reset(c->reload);
    lv_timer_resume(c->reload);
}

static void kb_close_async(void *arg)
{
    ui_page_t *p = arg;
    if (ui_nav_top() != p) return;
    conv_ctx_t *c = p->ctx;
    if (!c->kb) return;
    lv_obj_delete(c->kb);
    c->kb = NULL;
    lv_obj_set_y(c->compose, UI_H - COMPOSE_H);
    lv_obj_set_height(c->list, UI_H - UI_TOPBAR_H - COMPOSE_H);
    scroll_bottom(c);
}

static void send_now(void *user)
{
    ui_page_t *p = user;
    conv_ctx_t *c = p->ctx;
    const char *t = lv_textarea_get_text(c->ta);
    if (!t || !t[0] || !c->can_send) return;
    uint32_t seq = ++s_seq;
    if (simplego_core_send_text(t, seq) != 0) {
        ui_toast(ui_str(S_ST_FAILED));
        return;
    }
    lv_obj_t *row;
    lv_obj_t *meta = bubble(c, t, true, (int64_t)time(NULL), ui_str(S_ST_SENDING), 0, NULL, &row);
    for (int i = 0; i < TRACK_MAX; i++) {
        if (!c->track[i].seq) {
            c->track[i].seq = seq;
            c->track[i].meta = meta;
            c->track[i].ts = (int64_t)time(NULL);
            break;
        }
    }
    lv_textarea_set_text(c->ta, "");
    enter_anim(c, row, true);
}

static void ta_changed(lv_event_t *e)
{
    ui_page_t *p = lv_event_get_user_data(e);
    conv_ctx_t *c = p->ctx;
    while (strlen(lv_textarea_get_text(c->ta)) > SEND_MAX_BYTES) lv_textarea_delete_char(c->ta);
}

static void compose_tapped(lv_event_t *e)
{
    ui_page_t *p = lv_event_get_user_data(e);
    conv_ctx_t *c = p->ctx;
    if (c->kb || !c->can_send) return;
    c->kb = ui_kb_create(p->root, c->ta, S_KEY_SEND, false, send_now, p);
    lv_obj_set_y(c->compose, UI_H - UI_KB_H - COMPOSE_H);
    lv_obj_set_height(c->list, UI_H - UI_TOPBAR_H - COMPOSE_H - UI_KB_H);
    lv_obj_move_foreground(c->compose);
    scroll_bottom(c);
}

static void list_tapped(lv_event_t *e)
{
    ui_page_t *p = lv_event_get_user_data(e);
    lv_async_call(kb_close_async, p);
}

static void send_tapped(lv_event_t *e)
{
    send_now(lv_event_get_user_data(e));
}

static void delete_confirmed(void *user)
{
    ui_page_t *p = user;
    conv_ctx_t *c = p->ctx;
    ESP_LOGI(TAG, "delete contact [%d]", c->idx);
    c->sheet = NULL;
    sg_contact_delete(c->idx);
    ui_nav_pop_to(&ui_pg_chats);
}

static void dots_tapped(lv_event_t *e)
{
    ui_page_t *p = lv_event_get_user_data(e);
    conv_ctx_t *c = p->ctx;
    if (c->kb) kb_close_async(p);
    char name[40], t[80];
    ui_contact_name(c->idx, name, sizeof(name));
    snprintf(t, sizeof(t), ui_str(S_DELETE_TITLE), name);
    c->sheet = ui_sheet(p->root, &ui_img_lr_trash_56, t, ui_str(S_DELETE_TEXT), ui_str(S_DELETE), true,
                        delete_confirmed, p);
}

static void back(lv_event_t *e)
{
    (void)e;
    ui_nav_pop();
}

static void enc_paint(conv_ctx_t *c)
{
    lv_label_set_text(c->enc, ui_str(sg_contact_pq_status(c->idx) == SG_PQ_ACTIVE ? S_E2E_PQ : S_E2E));
}

static void conv_build(ui_page_t *p)
{
    conv_ctx_t *c = p->ctx;
    c->idx = (int)p->arg;
    sg_contact_state_t st = sg_contact_state(c->idx);
    c->can_send = st == SG_CONTACT_READY;
    char name[40];
    ui_contact_name(c->idx, name, sizeof(name));
    snprintf(c->name, sizeof(c->name), "%s", name);

    /* messages: top 88, bottom 96, padding 16 16 12, gap 8 */
    c->list = ui_box(p->root);
    lv_obj_set_pos(c->list, 0, UI_TOPBAR_H);
    lv_obj_set_size(c->list, UI_W, UI_H - UI_TOPBAR_H - COMPOSE_H);
    lv_obj_set_style_pad_top(c->list, 16, 0);
    lv_obj_set_style_pad_hor(c->list, 16, 0);
    lv_obj_set_style_pad_bottom(c->list, 12, 0);
    lv_obj_set_flex_flow(c->list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(c->list, 8, 0);
    ui_scroll_ver(c->list);
    lv_obj_add_event_cb(c->list, list_tapped, LV_EVENT_CLICKED, p);
    clear_list(c);

    /* header: 88 px, padding 0 16, gap 12 */
    lv_obj_t *hd = ui_box(p->root);
    lv_obj_set_size(hd, UI_W, UI_TOPBAR_H);
    lv_obj_set_style_bg_color(hd, UI_COL(UI_C_BACKGROUND), 0);
    lv_obj_set_style_bg_opa(hd, LV_OPA_COVER, 0);
    lv_obj_set_style_border_side(hd, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_width(hd, 1, 0);
    lv_obj_set_style_border_color(hd, UI_COL(UI_C_LINE), 0);
    lv_obj_set_style_pad_hor(hd, 16, 0);
    lv_obj_set_flex_flow(hd, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(hd, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(hd, 12, 0);
    ui_back_button(hd, back, NULL);
    ui_initial(hd, name, 44, &ui_font_sg_600_18);
    lv_obj_t *col = ui_box(hd);
    lv_obj_set_flex_grow(col, 1);
    lv_obj_set_height(col, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col, 2, 0);
    lv_obj_t *nl = ui_label(col, UI_F_HEAD, UI_C_TEXT, 22, name);
    lv_obj_set_width(nl, lv_pct(100));
    ui_label_one_line(nl);
    lv_obj_t *er = ui_box(col);
    lv_obj_set_size(er, lv_pct(100), 16);
    lv_obj_set_flex_flow(er, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(er, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(er, 5, 0);
    lv_obj_t *lk = lv_image_create(er);
    lv_image_set_src(lk, &ui_img_lock_small);
    c->enc = ui_label(er, UI_F_SMALL, UI_C_TEXT_SECONDARY, 16, "");
    lv_obj_set_flex_grow(c->enc, 1);
    ui_label_one_line(c->enc);
    enc_paint(c);
    lv_obj_t *dots = ui_box(hd);
    lv_obj_set_size(dots, 48, 48);
    lv_obj_set_clickable(dots, true);
    lv_obj_set_style_radius(dots, 24, 0);
    lv_obj_set_style_bg_color(dots, UI_COL(UI_C_SURFACE), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(dots, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_obj_t *di = lv_image_create(dots);
    lv_image_set_src(di, &ui_img_dots);
    lv_obj_center(di);
    lv_obj_add_event_cb(dots, dots_tapped, LV_EVENT_CLICKED, p);

    /* compose: 96 px, padding 0 16, gap 12; field 52, border 2 route line.
     * The attachment button comes with the file step. */
    c->compose = ui_box(p->root);
    lv_obj_set_size(c->compose, UI_W, COMPOSE_H);
    lv_obj_set_pos(c->compose, 0, UI_H - COMPOSE_H);
    lv_obj_set_style_bg_color(c->compose, UI_COL(UI_C_BACKGROUND), 0);
    lv_obj_set_style_bg_opa(c->compose, LV_OPA_COVER, 0);
    lv_obj_set_style_border_side(c->compose, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_border_width(c->compose, 1, 0);
    lv_obj_set_style_border_color(c->compose, UI_COL(UI_C_LINE), 0);
    lv_obj_set_style_pad_hor(c->compose, 16, 0);
    lv_obj_set_flex_flow(c->compose, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(c->compose, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(c->compose, 12, 0);
    ui_overflow(c->compose, 16);
    if (!c->can_send) lv_obj_set_hidden(c->compose, true);
    lv_obj_t *f = ui_box(c->compose);
    lv_obj_set_height(f, 52);
    lv_obj_set_flex_grow(f, 1);
    lv_obj_set_style_radius(f, 26, 0);
    lv_obj_set_style_bg_color(f, UI_COL(UI_C_SURFACE), 0);
    lv_obj_set_style_bg_opa(f, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(f, 2, 0);
    lv_obj_set_style_border_color(f, UI_COL(UI_C_ACC_BORDER), 0);
    lv_obj_set_style_pad_hor(f, 18, 0);
    lv_obj_set_clickable(f, true);
    lv_obj_add_event_cb(f, compose_tapped, LV_EVENT_CLICKED, p);
    c->ta = lv_textarea_create(f);
    lv_obj_remove_style_all(c->ta);
    lv_obj_set_width(c->ta, lv_pct(100));
    lv_obj_set_height(c->ta, LV_SIZE_CONTENT);
    lv_obj_center(c->ta);
    lv_textarea_set_one_line(c->ta, true);
    lv_textarea_set_placeholder_text(c->ta, ui_str(S_MESSAGE_HINT));
    lv_obj_set_style_text_font(c->ta, UI_F_BODY, 0);
    lv_obj_set_style_text_color(c->ta, UI_COL(UI_C_TEXT), 0);
    lv_obj_set_style_text_color(c->ta, UI_COL(UI_C_TEXT_SECONDARY), LV_PART_TEXTAREA_PLACEHOLDER);
    lv_obj_set_style_border_side(c->ta, LV_BORDER_SIDE_LEFT, LV_PART_CURSOR);
    lv_obj_set_style_border_width(c->ta, 2, LV_PART_CURSOR);
    lv_obj_set_style_border_color(c->ta, UI_COL(UI_C_ACC), LV_PART_CURSOR);
    lv_obj_set_style_anim_duration(c->ta, 500, LV_PART_CURSOR);
    lv_obj_add_state(c->ta, LV_STATE_FOCUSED);
    lv_obj_add_event_cb(c->ta, compose_tapped, LV_EVENT_CLICKED, p);
    lv_obj_add_event_cb(c->ta, ta_changed, LV_EVENT_VALUE_CHANGED, p);
    lv_obj_t *sb = ui_icon(c->compose, &ui_img_lr_send_56, 56);
    lv_obj_set_clickable(sb, true);
    lv_obj_set_ext_click_area(sb, 8);
    lv_obj_add_event_cb(sb, send_tapped, LV_EVENT_CLICKED, p);

    c->reload = lv_timer_create(reload_cb, 250, p);
    lv_timer_pause(c->reload);
    state_note(c);
    smp_set_active_contact(c->idx);
    smp_request_load_history(c->idx);
}

static void conv_destroy(ui_page_t *p)
{
    conv_ctx_t *c = p->ctx;
    lv_async_call_cancel(kb_close_async, p);
    if (c->reload) lv_timer_delete(c->reload);
    c->reload = NULL;
    if (c->join_sheet) smp_request_link_cancel();
}

static void conv_event(ui_page_t *p, const sg_event_t *e)
{
    conv_ctx_t *c = p->ctx;
    switch (e->type) {
    case SG_EVT_HISTORY_BATCH:
        /* the event names the slot; the batch's own slot is -1 when empty */
        if (e->contact_idx == c->idx) render_batch(p);
        break;
    case SG_EVT_MESSAGE:
        if (e->contact_idx == c->idx && !e->is_outgoing) reload_soon(c);
        break;
    case SG_EVT_DELIVERY_STATUS: {
        bool found = false;
        for (int i = 0; i < TRACK_MAX; i++) {
            track_t *t = &c->track[i];
            if (t->seq != e->msg_seq || !t->meta) continue;
            char tm[8], meta[48];
            ui_time_clock(t->ts, tm, sizeof(tm));
            snprintf(meta, sizeof(meta), "%s · %s", tm, status_text(e->status, true));
            lv_label_set_text(t->meta, meta);
            found = true;
        }
        /* a reload since: the history has it with its state */
        if (!found && ui_nav_top() == p) reload_soon(c);
        break;
    }
    case SG_EVT_CONNECT_DONE:
    case SG_EVT_SET_CONTACT:
        if (e->contact_idx == c->idx || e->type == SG_EVT_SET_CONTACT) {
            enc_paint(c);
            if (!c->can_send && sg_contact_state(c->idx) == SG_CONTACT_READY) ui_nav_rebuild(p);
        }
        break;
    case SG_EVT_LINK_PREVIEW:
        if (c->join_sheet) {
            char t[96];
            snprintf(t, sizeof(t), ui_str(S_JOIN_TITLE), e->text[0] ? e->text : "SimpleX");
            ui_sheet_update(c->join_sheet, t,
                            ui_str(e->contact_idx == 'a' ? S_JOIN_TEXT_ADDRESS : S_JOIN_TEXT_INVITE),
                            ui_str(S_CONNECT));
        }
        break;
    case SG_EVT_LINK_ERROR:
        if (c->join_sheet) {
            /* the core's fixed error texts, in the UI's language */
            ui_sheet_update(c->join_sheet, ui_str(S_JOIN_FAILED), ui_core_text(e->text), NULL);
            c->join_sheet = NULL;
        } else if (ui_nav_top() == p) {
            ui_toast(ui_core_text(e->text));
        }
        break;
    case SG_EVT_LINK_DONE:
        if (ui_nav_top() == p) ui_toast(ui_str(S_JOIN_SENT));
        break;
    default:
        break;
    }
}

void ui_conv_go(ui_page_t *p, ui_go_gesture_t g)
{
    /* no conversation has GO in its dock yet */
    (void)p;
    (void)g;
}

static void conv_tick(ui_page_t *p)
{
    enc_paint(p->ctx);
}

const ui_page_def_t ui_pg_conv = {
    .name = "conversation",
    .build = conv_build,
    .destroy = conv_destroy,
    .event = conv_event,
    .tick = conv_tick,
    .ctx_size = sizeof(conv_ctx_t),
    .wait_ready = true,
};
