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
#include "ui_apps.h"
#include "widgets/ui_keyboard.h"
#include "widgets/ui_fx.h"
#include "widgets/ui_emoji.h"
#include "widgets/ui_emoji_pal.h"
#include "widgets/ui_statusbar.h"
#include "ui_msg_menu.h"
#include "ui_bubbles.h"
#include "widgets/ui_bcache.h"
#include "widgets/ui_rich.h"
#include "widgets/ui_clip.h"
#include "sg_files.h"
#include "ui_spring.h"
#include "p4_memwatch.h"
#include "p4_files.h"

#include <string.h>
#include <stdio.h>
#include <time.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "UI_CONV";

#define TRACK_MAX       16
#define SEND_MAX_BYTES  SG_TEXT_MAX     /* Phone 27: the core's limit, bytes as sent */

/* Phone 17: the field. Main layout: a strip above the dock, the keyboard
 * and the palette between them, the attachment tiles above the strip.
 * GO in the field: a pill with GO 52 in its end cap, the keyboard under
 * the pill's bar, tiles and palette inside the pill over a dim. */
#define DOCK_H          UI_DOCK_H
#define HEAD_H          76      /* Phone 17b: the header (ConvSky), Back at its left */
#define FIELD_H         64      /* one line */
#define PANEL_H         UI_KB_CHAT_H    /* the keyboard, the palette */
#define TRAY_H          136
#define TILE_H          112
#define BAR_M           16      /* the pill in its bar */
#define PILL_H          60      /* one line */
#define PILL_TRAY_H     192
#define PILL_EMOJI_H    464
#define IN_BANDS        4               /* in_slide's bands */
#define PAL_ALT_TOP     14              /* the palette in the pill */
#define PAL_ALT_IN      12
#define PAL_ALT_H       356             /* its sections and tabs (ConvEmoji) */
#define DIM_OPA         153     /* rgba(5,5,6,.6) */
#define MAX_LINES       4
#define COUNT_FROM      500     /* bytes left when the counter shows (Phone 27) */
#define SLIDE_MS        360
#define GO52_HOLD_MS    420
#define GO52_DOUBLE_MS  280

typedef enum { CS_REST = 0, CS_KB, CS_EMOJI, CS_TRAY } cs_t;

/* Phone 23b: what a bubble shows besides its text */
typedef struct {
    const char *quote;          /* a reply's quoted text, NULL: none */
    bool quote_mine;            /* the quoted message is the device's */
    const char *own;            /* the device's reactions (emoji, as the batch has them) */
    const char *quote_id;       /* Phone 24: the quoted message's id (the shield's arrow leads to it) */
} bubble_x_t;

/* Phone 23b: the field writes a reply or an edit */
typedef enum { MODE_NONE = 0, MODE_REPLY, MODE_EDIT } conv_mode_t;
#define STRIP_H         56      /* the line over the field: whom it answers, what it edits */
#define ACT_SEQ_MAX     4

typedef struct {
    uint32_t seq;
    lv_obj_t *grp;              /* Phone 24: the group (list row) the message stands in */
    int64_t ts;
} track_t;

#define SEEN_MAX        48      /* messages whose reactions are known */
#define REVEAL_MAX      16      /* messages with a secret shown */

typedef struct {
    int64_t ts;
    uint32_t react;             /* hash of the reactions, 0: none */
    uint16_t set;               /* which of them: react_set() */
} seen_t;

typedef struct {
    int idx;
    lv_obj_t *list, *spacer, *ta, *kb, *enc, *sheet, *join_sheet;
    lv_obj_t *empty;            /* "No messages yet": goes with the first message */
    /* the field (main: field, tray; alternative: dim, bar, pill, go52) */
    lv_obj_t *field, *tray, *tiles, *tile[4], *count, *pal;
    lv_obj_t *sky;              /* the chat background (ui_bg_chat) */
    lv_obj_t *dim, *bar, *pill, *row, *go52, *go52_img;
    bool alt;
    cs_t cs, next;
    uint8_t lines;
    bool link_wait;             /* an invitation for the chat is being made */
    int64_t link_t0;
    lv_timer_t *go_hold, *go_tap;
    int64_t go_last_tap;
    bool go_held;
    /* messages coming in (in_slide): the new rows, their kinds, the bands */
    lv_obj_t *in_row[UI_SLIDE_EL_MAX];
    uint8_t in_kind[UI_SLIDE_EL_MAX];
    int n_in;
    ui_band_t in_band[IN_BANDS];
    int32_t in_lb0;             /* the list's bottom before */
    bool in_bottom;             /* the list was at its end */
    void (*in_build)(ui_page_t *p);
    const char *send_text;      /* send_build's message */
    uint32_t send_seq;
    bool send_clear;
    track_t track[TRACK_MAX];
    int32_t last_day;
    /* Phone 24: the group at the list's end (lg: its row, ts, sender, whether
     * it takes no more) and the one still being built (og) */
    lv_obj_t *lg;
    ui_bub_t *og;
    int64_t lg_ts, og_ts;
    bool lg_out, lg_solo;
    int lg_n;
    ui_bub_st_t og_st;
    int32_t in_rh0;             /* the rows' height before an incoming message (in_slide) */
    lv_timer_t *reload;
    lv_timer_t *files;          /* Phone 18: the attachment bubbles follow their files */
    bool can_send;
    /* what the last batch showed: a later batch animates what is new */
    bool rendered;
    int64_t newest_in;          /* newest received message shown */
    seen_t seen[SEEN_MAX];
    int n_seen;
    /* Phone 18s: the rendered rows by their message's id (a hash), so a
     * disappearing message can leave with the delete motion */
    struct {
        lv_obj_t *row;
        uint32_t id;
    } rid[32];                  /* a batch holds 20 */
    int n_rid;
    char name[40];
    bool stale;                 /* Phone 19: a message came on standby, not loaded */
    /* Phone 19j: the secrets tapped, shown until the chat is left */
    struct {
        uint32_t key, shown;    /* the message, one bit per secret */
    } reveal[REVEAL_MAX];
    int n_reveal;
    char *link_url;             /* the address of the link sheet */
    /* Phone 23b: a reply or an edit in the field, the line over it */
    conv_mode_t mode;
    char mode_id[HISTORY_MSG_ID_MAX];
    bool mode_mine;
    char *mode_quote;           /* PSRAM, HISTORY_QUOTE_MAX: the quoted text (zeroed when it goes) */
    lv_obj_t *strip, *strip_title, *strip_text;
    const bubble_x_t *send_x;   /* send_build's reply */
    uint32_t act_seq[ACT_SEQ_MAX];  /* actions whose failure is shown */
    int act_n;
} conv_ctx_t;

/* top-level rows of the list, for the fly-in (lv_obj user data) */
#define ROW_MSG     ((void *)1)
#define ROW_FADE    ((void *)2)
#define ROW_MSG_OUT ((void *)3)         /* an own message */
#define ROW_FILE    ((void *)4)         /* Phone 18: an attachment (rises unscaled: it is large) */

/* above the serial test hook's own numbers ("msg N text") */
static uint32_t s_seq = 0x10000;

/* ======================================================================
 * sheets
 * ====================================================================*/

#define SHEET_FADES 8

typedef struct {
    ui_sheet_cb_t on_main;
    void *user;
    lv_obj_t *title, *text, *main, *cancel;
    lv_obj_t *panel;            /* Phone 24b: the panel (layers of its own may lie over it in the backdrop) */
    bool closing;
    /* Phone 24b: layers that fade with the dim (a lifted message), a page
     * hole, and a call just before it rises (ui_menu.c, the message menu) */
    lv_obj_t *fade[SHEET_FADES];
    int n_fade;
    lv_area_t hole;
    bool has_hole;
    void (*pre)(void *user);
    void *pre_user;
    void (*pre_close)(void *user);
    void *pre_close_user;
    bool want_dock;             /* Phone 24b: a menu out of the dock (ui_menu) */
    bool dm;                    /* ... and the page has a dock: it rises out of it */
} sheet_t;

static lv_obj_t *s_dm;          /* the menu out of the dock that shows, if any */

typedef struct {
    lv_obj_t *backdrop;
    ui_sheet_cb_t cb;
    void *user;
} sheet_opt_t;

/* Phone 17: the sheet rises in the composer (ui_nav_sheet): the dim, the
 * panel with its shadow, its parts one by one from the right and the left
 * in turn (Phone 15b) */
#define SHEET_MS            320

/* the page the sheet is on */
static ui_page_t *sheet_page(lv_obj_t *backdrop)
{
    return ui_nav_page_of(lv_obj_get_parent(backdrop));
}

static void sheet_free(void *arg)
{
    lv_obj_delete(arg);
}

void ui_sheet_close(lv_obj_t *sheet)
{
    if (!sheet) return;
    sheet_t *s = lv_obj_get_user_data(sheet);
    if (s->closing) return;
    s->closing = true;
    lv_obj_set_clickable(sheet, false);
    if (s->pre_close) s->pre_close(s->pre_close_user);
    if (!lv_obj_is_hidden(sheet))
        ui_nav_sheet_ex(sheet_page(sheet), sheet, s->panel, NULL, 0, s->fade, s->n_fade,
                        s->has_hole ? &s->hole : NULL, s->dm, false, SHEET_MS);
    lv_obj_set_hidden(sheet, true);
    /* not now: the press that closes it may be one of its own */
    lv_async_call(sheet_free, sheet);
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

/* after the options of the same call are in: it shows, rising */
static void sheet_open(void *arg)
{
    lv_obj_t *bd = arg;
    sheet_t *s = lv_obj_get_user_data(bd);
    if (s->closing) return;
    lv_obj_t *pn = s->panel;
    lv_obj_set_hidden(bd, false);
    lv_obj_update_layout(bd);
    int32_t floor = UI_H;
    if (s->want_dock) {
        floor = ui_nav_dock_top(sheet_page(bd));
        s->dm = floor < UI_H;
        if (s->dm) s_dm = bd;
    }
    lv_obj_set_y(pn, floor - lv_obj_get_height(pn) + UI_RADIUS_SHEET);
    lv_obj_update_layout(bd);
    if (s->pre) s->pre(s->pre_user);
    /* its parts; the grabber stays with the panel */
    lv_obj_t *parts[UI_RISE_MAX - 1];
    int n = 0;
    for (uint32_t i = 1; i < lv_obj_get_child_count(pn) && n < (int)LV_ARRAYLEN(parts); i++) {
        lv_obj_t *o = lv_obj_get_child(pn, (int32_t)i);
        if (lv_obj_is_hidden(o) || lv_obj_get_height(o) <= 1) continue;
        parts[n++] = o;
    }
    ui_nav_sheet_ex(sheet_page(bd), bd, pn, parts, n, s->fade, s->n_fade, s->has_hole ? &s->hole : NULL, s->dm, true,
                    SHEET_MS);
}

static void sheet_deleted(lv_event_t *e)
{
    lv_obj_t *backdrop = lv_event_get_current_target(e);
    sheet_t *s = lv_obj_get_user_data(backdrop);
    lv_async_call_cancel(sheet_open, backdrop);
    lv_async_call_cancel(sheet_free, backdrop);
    /* gone while it showed (its page rebuilt): the dock it covered is back */
    if (s_dm == backdrop) s_dm = NULL;
    if (s && !s->closing && !lv_obj_is_hidden(backdrop)) ui_nav_sheet_gone(sheet_page(backdrop), s->dm);
    lv_free(s);
}

lv_obj_t *ui_sheet(lv_obj_t *page_root, const lv_image_dsc_t *icon, const char *title, const char *text,
                   const char *main_label, bool danger, ui_sheet_cb_t on_main, void *user)
{
    sheet_t *s = lv_malloc_zeroed(sizeof(*s));
    s->on_main = on_main;
    s->user = user;
    /* the dim over the page takes every touch */
    lv_obj_t *bd = ui_box(page_root);
    lv_obj_set_clickable(bd, true);
    lv_obj_set_ignore_layout(bd, true);
    lv_obj_set_size(bd, UI_W, UI_H);
    lv_obj_set_pos(bd, 0, 0);
    lv_obj_set_style_bg_color(bd, UI_COL(UI_C_DIM), 0);
    lv_obj_set_style_bg_opa(bd, UI_C_DIM_OPA, 0);
    lv_obj_set_user_data(bd, s);
    lv_obj_add_event_cb(bd, sheet_deleted, LV_EVENT_DELETE, NULL);
    /* hidden until it rises (sheet_open) */
    lv_obj_set_hidden(bd, true);

    /* the panel: sheet colour, radius 32 (its lower corners below the
     * screen edge), the sheet shadow 0 -12px 48px */
    lv_obj_t *pn = ui_box(bd);
    s->panel = pn;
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

    lv_async_call(sheet_open, bd);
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

/* the sheet's height changed: its bottom stays at the screen edge (a
 * sheet that has not risen yet is placed when it does) */
static void sheet_relayout(lv_obj_t *sheet)
{
    sheet_t *s = lv_obj_get_user_data(sheet);
    if (s->closing || lv_obj_is_hidden(sheet)) return;
    lv_obj_t *pn = ((sheet_t *)lv_obj_get_user_data(sheet))->panel;
    lv_obj_update_layout(sheet);
    lv_obj_set_y(pn, UI_H - lv_obj_get_height(pn) + UI_RADIUS_SHEET);
}

lv_obj_t *ui_sheet_option(lv_obj_t *sheet, const char *label, ui_sheet_style_t style, ui_sheet_cb_t cb, void *user)
{
    sheet_t *s = lv_obj_get_user_data(sheet);
    sheet_opt_t *o = lv_malloc_zeroed(sizeof(*o));
    if (!o) return NULL;
    o->backdrop = sheet;
    o->cb = cb;
    o->user = user;
    lv_obj_t *pn = ((sheet_t *)lv_obj_get_user_data(sheet))->panel;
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

/* Phone 18f: the send sheet's pieces */
void ui_sheet_hide_text(lv_obj_t *sheet)
{
    sheet_t *s = lv_obj_get_user_data(sheet);
    lv_obj_set_hidden(s->text, true);
    sheet_relayout(sheet);
}

lv_obj_t *ui_sheet_main_plate(lv_obj_t *sheet)
{
    sheet_t *s = lv_obj_get_user_data(sheet);
    return s->main;
}

static void sheet_dim_tapped(lv_event_t *e)
{
    lv_obj_t *bd = lv_event_get_current_target_obj(e);
    if (lv_event_get_target_obj(e) != bd) return;           /* the panel's own taps */
    sheet_t *s = lv_obj_get_user_data(bd);
    s->on_main = NULL;
    lv_obj_send_event(bd, LV_EVENT_CANCEL, NULL);
    ui_sheet_close(bd);
}

void ui_sheet_dim_closes(lv_obj_t *sheet)
{
    lv_obj_add_event_cb(sheet, sheet_dim_tapped, LV_EVENT_CLICKED, NULL);
}

void ui_sheet_relayout(lv_obj_t *sheet)
{
    sheet_relayout(sheet);
}

void ui_sheet_layers(lv_obj_t *sheet, lv_obj_t *const *fades, int nf, const lv_area_t *hole)
{
    sheet_t *s = lv_obj_get_user_data(sheet);
    s->n_fade = LV_MIN(nf, SHEET_FADES);
    for (int i = 0; i < s->n_fade; i++) s->fade[i] = fades[i];
    s->has_hole = hole != NULL;
    if (hole) s->hole = *hole;
}

void ui_sheet_on_show(lv_obj_t *sheet, void (*pre)(void *user), void *user)
{
    sheet_t *s = lv_obj_get_user_data(sheet);
    s->pre = pre;
    s->pre_user = user;
}

lv_obj_t *ui_sheet_panel(lv_obj_t *sheet)
{
    sheet_t *s = sheet ? lv_obj_get_user_data(sheet) : NULL;
    return s ? s->panel : NULL;
}

void ui_sheet_on_close(lv_obj_t *sheet, void (*pre)(void *user), void *user)
{
    sheet_t *s = lv_obj_get_user_data(sheet);
    s->pre_close = pre;
    s->pre_close_user = user;
}

void ui_sheet_dock(lv_obj_t *sheet)
{
    sheet_t *s = lv_obj_get_user_data(sheet);
    s->want_dock = true;
    lv_obj_set_hidden(s->cancel, true);
    sheet_relayout(sheet);
}

bool ui_sheet_dock_gesture(bool tap)
{
    if (!s_dm) return false;
    if (tap && !ui_nav_busy()) ui_sheet_close(s_dm);
    return true;
}

void ui_sheet_hide_title(lv_obj_t *sheet)
{
    sheet_t *s = lv_obj_get_user_data(sheet);
    lv_obj_set_hidden(s->title, true);
    sheet_relayout(sheet);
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
    sheet_relayout(sheet);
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

/* the peer's reactions and (Phone 23b) the device's own, as one hash */
static uint32_t react_hash2(const char *r, const char *own)
{
    if ((!r || !r[0]) && (!own || !own[0])) return 0;
    uint32_t h = 2166136261u;
    for (; r && *r; r++) h = (h ^ (uint8_t)*r) * 16777619u;
    h = (h ^ '|') * 16777619u;
    for (; own && *own; own++) h = (h ^ (uint8_t)*own) * 16777619u;
    return h ? h : 1;
}

/* Phone 23b: SimpleX's eight reactions as Fluent emoji (the partition's
 * index of each, found once; UI_EMOJI_NONE without the partition) */
static uint16_t react_emoji(size_t i)
{
    static uint16_t idx[8];
    static bool done;
    if (!done && ui_emoji_count() > 0) {
        for (size_t k = 0; k < 8; k++) {
            const unsigned char *u = (const unsigned char *)s_react[k].e;
            uint32_t cp = u[0] >= 0xF0 ? ((uint32_t)(u[0] & 7) << 18) | ((uint32_t)(u[1] & 63) << 12) |
                                             ((uint32_t)(u[2] & 63) << 6) | (u[3] & 63)
                                       : ((uint32_t)(u[0] & 15) << 12) | ((uint32_t)(u[1] & 63) << 6) | (u[2] & 63);
            idx[k] = ui_emoji_find(&cp, 1);
        }
        done = true;
    }
    return done && i < 8 ? idx[i] : UI_EMOJI_NONE;
}

const lv_image_dsc_t *ui_conv_react_img(size_t i, int px)
{
    uint16_t e = react_emoji(i);
    if (e != UI_EMOJI_NONE) return ui_emoji_img(e, px);
    return i < sizeof(s_react) / sizeof(s_react[0]) ? s_react[i].img : &ui_img_r_up;
}

const char *ui_conv_react_utf8(size_t i)
{
    return i < sizeof(s_react) / sizeof(s_react[0]) ? s_react[i].e : NULL;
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

/* the one-time link sent from this chat (Phone 17): the gold bubble holds
 * a dark panel (#18181B, radius 10, 5 px in) with the link's Leuchtring,
 * its name and what it is (from the demo's sent-file card) */
static void link_card(lv_obj_t *b)
{
    lv_obj_t *pn = ui_box(b);
    lv_obj_set_size(pn, 250, LV_SIZE_CONTENT);
    lv_obj_set_style_radius(pn, 10, 0);
    lv_obj_set_style_bg_color(pn, UI_COL(0x18181B), 0);
    lv_obj_set_style_bg_opa(pn, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(pn, 12, 0);
    lv_obj_set_flex_flow(pn, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(pn, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(pn, 12, 0);
    ui_overflow(pn, 16);
    ui_icon(pn, &ui_img_lr_link_46, 46);
    lv_obj_t *col = ui_box(pn);
    lv_obj_set_flex_grow(col, 1);
    lv_obj_set_height(col, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col, 2, 0);
    lv_obj_t *t = ui_label(col, UI_F_ROW, UI_C_TEXT, 22, ui_str(S_TILE_LINK));
    lv_obj_set_width(t, lv_pct(100));
    lv_obj_t *d = ui_label(col, UI_F_SMALL, UI_C_TEXT_SECONDARY, 16, ui_str(S_LINK_SENT_SUB));
    lv_obj_set_width(d, lv_pct(100));
    lv_label_set_long_mode(d, LV_LABEL_LONG_MODE_WRAP);
}

/* upper case: ASCII and the Latin-1 letters (text-transform) */
static void upper_utf8(const char *in, char *out, size_t cap)
{
    size_t n = 0;
    for (const unsigned char *c = (const unsigned char *)in; *c && n + 2 < cap; c++) {
        if (c[0] == 0xC3 && c[1] >= 0xA0 && c[1] <= 0xBE && c[1] != 0xB7) {
            out[n++] = (char)0xC3;
            out[n++] = (char)(c[1] - 0x20);
            c++;
        } else {
            out[n++] = (char)((*c >= 'a' && *c <= 'z') ? *c - 32 : *c);
        }
    }
    out[n] = '\0';
}

static void list_break(conv_ctx_t *c);

/* Phone 24: the day line: Inter 600 11, upper case, letter spacing 1, #6E6E76
 * between two #26262A lines */
static void day_separator(conv_ctx_t *c, int64_t ts)
{
    int32_t day = ui_day_of(ts);
    if (day == c->last_day) return;
    c->last_day = day;
    list_break(c);
    char t[40], up[48];
    ui_time_day(ts, t, sizeof(t));
    upper_utf8(t, up, sizeof(up));
    lv_obj_t *row = ui_box(c->list);
    lv_obj_set_user_data(row, ROW_FADE);
    lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_style_pad_hor(row, 16, 0);
    lv_obj_set_style_pad_ver(row, 6, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, 12, 0);
    for (int i = 0; i < 2; i++) {
        if (i == 1) {
            lv_obj_t *l = ui_label(row, &ui_font_inter_600_11, 0x6E6E76, 0, up);
            lv_obj_set_style_text_letter_space(l, 1, 0);
        }
        lv_obj_t *ln = ui_box(row);
        lv_obj_set_size(ln, 1, 1);
        lv_obj_set_flex_grow(ln, 1);
        lv_obj_set_style_bg_color(ln, UI_COL(0x26262A), 0);
        lv_obj_set_style_bg_opa(ln, LV_OPA_COVER, 0);
    }
}

static lv_obj_t *info_line(conv_ctx_t *c, const char *text)
{
    list_break(c);
    lv_obj_t *l = ui_label_center(c->list, UI_F_SMALL, UI_C_TEXT_SECONDARY, 19, lv_pct(100), text);
    lv_obj_set_user_data(l, ROW_FADE);
    lv_obj_set_style_pad_ver(l, 4, 0);
    lv_obj_set_style_pad_hor(l, 16, 0);
    return l;
}

/* Phone 17c: the hint of an empty chat stays only while it is empty */
static void empty_gone(conv_ctx_t *c)
{
    if (c->empty) {
        ui_page_t *tp = ui_nav_top();
        if (tp && tp->ctx == c) ui_nav_rise_forget(tp, c->empty);
        lv_obj_delete(c->empty);
    }
    c->empty = NULL;
}

/* ---- Phone 19j: secrets and links of formatted messages ---- */

/* a message's mark across reloads */
static uint32_t msg_key(const char *text, int64_t ts, bool out)
{
    uint32_t h = 2166136261u;
    for (; *text; text++) h = (h ^ (uint8_t)*text) * 16777619u;
    for (int i = 0; i < 8; i++) h = (h ^ (uint8_t)((uint64_t)ts >> (8 * i))) * 16777619u;
    return (h ^ (uint8_t)out) * 16777619u;
}

static uint32_t reveal_of(const conv_ctx_t *c, uint32_t key)
{
    for (int i = 0; i < REVEAL_MAX; i++)
        if (i < c->n_reveal && c->reveal[i].key == key) return c->reveal[i].shown;
    return 0;
}

static void secret_shown(uint32_t key, uint32_t shown, void *user)
{
    conv_ctx_t *c = user;
    int n = c->n_reveal < REVEAL_MAX ? c->n_reveal : REVEAL_MAX, i = 0;
    while (i < n && c->reveal[i].key != key) i++;
    if (i == n) {
        i = c->n_reveal % REVEAL_MAX;       /* full: the oldest goes */
        c->n_reveal++;
    }
    c->reveal[i].key = key;
    c->reveal[i].shown = shown;
}

static void cs_set(ui_page_t *p, cs_t to);

static void link_url_drop(conv_ctx_t *c)
{
    if (!c->link_url) return;
    memset(c->link_url, 0, strlen(c->link_url));
    lv_free(c->link_url);
    c->link_url = NULL;
}

static void link_copy(void *user)
{
    conv_ctx_t *c = user;
    if (c->link_url && ui_clip_set(c->link_url)) ui_toast(ui_str(S_LINK_COPIED));
    else ui_toast(ui_str(S_NOT_COPIED));
}

static void link_sheet_gone(lv_event_t *e)
{
    conv_ctx_t *c = lv_event_get_user_data(e);
    if (c->sheet == lv_event_get_current_target(e)) c->sheet = NULL;
}

/* a link of a message: its full address and Copy (the Phone has no
 * browser) */
static void link_tapped(const char *url, void *user)
{
    conv_ctx_t *c = user;
    ui_page_t *p = ui_nav_top();
    if (!p || p->ctx != c) return;
    link_url_drop(c);
    size_t n = strlen(url);
    c->link_url = lv_malloc(n + 1);
    if (!c->link_url) return;
    memcpy(c->link_url, url, n + 1);
    cs_set(p, CS_REST);
    /* what the sheet can show of a very long one; Copy takes it whole */
    char shown[420];
    size_t k = n < sizeof(shown) - 4 ? n : sizeof(shown) - 4;
    while (k && k < n && ((uint8_t)url[k] & 0xC0) == 0x80) k--;
    snprintf(shown, sizeof(shown), "%.*s%s", (int)k, url, k < n ? "\xE2\x80\xA6" : "");
    c->sheet = ui_sheet(p->root, &ui_img_lr_link_56, ui_str(S_MSG_LINK), shown, ui_str(S_COPY), false,
                        link_copy, c);
    lv_obj_add_event_cb(c->sheet, link_sheet_gone, LV_EVENT_DELETE, c);
}

/* Phone 27: what the field's display text costs as sent: each emoji as its
 * sequence (ui_emoji_expand), then escaped as the core counts it
 * (simplego_core_text_cost); an emoji sequence has nothing to escape */
static size_t field_cost(const char *disp)
{
    if (!disp) return 0;
    size_t n = ui_emoji_expand(disp, NULL, 0);
    for (const unsigned char *s = (const unsigned char *)disp; *s; s++) {
        if (*s == '"' || *s == '\\' || *s == '\n') n += 1;
        else if (*s < 0x20) n += 5;
    }
    return n;
}

/* holding the field pastes the copied address */
static void field_held(lv_event_t *e)
{
    ui_page_t *p = lv_event_get_user_data(e);
    conv_ctx_t *c = p->ctx;
    const char *clip = ui_clip_get();
    if (!clip || !c->can_send) return;
    if (field_cost(lv_textarea_get_text(c->ta)) + simplego_core_text_cost(clip) > SEND_MAX_BYTES) {
        ui_toast(ui_str(S_PASTE_TOO_LONG));
        return;
    }
    char *disp = ui_emoji_display_dup(clip);
    if (!disp) return;
    lv_textarea_add_text(c->ta, disp);
    memset(disp, 0, strlen(disp));
    lv_free(disp);
}

/* text without the SimpleX link at off (len bytes) into out, trimmed; a
 * "<link>" or "[words](link)" around it goes too, the words stay */
static const char *without_link(const char *text, size_t off, size_t len, char *out, size_t cap)
{
    size_t pre = off, end = off + len;
    size_t words = 0, words_n = 0;
    if (off && text[off - 1] == '<' && text[end] == '>') {
        pre--;
        end++;
    } else if (off >= 3 && text[off - 1] == '(' && text[off - 2] == ']' && text[end] == ')') {
        size_t open = off - 2;
        while (open && text[open - 1] != '[' && text[open - 1] != '\n') open--;
        if (open && text[open - 1] == '[') {
            pre = open - 1;
            words = open;
            words_n = off - 2 - open;
            end++;
        }
    }
    snprintf(out, cap, "%.*s%.*s%s", (int)pre, text, (int)words_n, text + words, text + end);
    size_t n = strlen(out);
    while (n && (out[n - 1] == ' ' || out[n - 1] == '\n')) out[--n] = '\0';
    const char *p = out;
    while (*p == ' ' || *p == '\n') p++;
    return p;
}

/* ======================================================================
 * Phone 24: the messages as groups (ui_bubbles.c). Messages of one sender
 * less than 5 minutes apart stand in one block; a reply, a deleted message
 * and an own link start (and end) one of their own. Whatever else the list
 * gets (a date line, a note, an attachment) closes the open group first.
 * ====================================================================*/

#define GROUP_S         300         /* seconds: messages this close share a block */
#define GROUP_MAX       24          /* messages of one block */

static ui_bub_st_t st_hist(uint8_t s)
{
    switch (s) {
    case HISTORY_STATUS_SENT:      return UI_BUB_ST_SENT;
    case HISTORY_STATUS_DELIVERED: return UI_BUB_ST_DELIVERED;
    case HISTORY_STATUS_PENDING:   return UI_BUB_ST_PENDING;
    default:                       return UI_BUB_ST_FAILED;
    }
}

static ui_bub_st_t st_live(int s)
{
    switch (s) {
    case MSG_STATUS_SENDING:   return UI_BUB_ST_PENDING;
    case MSG_STATUS_SENT:      return UI_BUB_ST_SENT;
    case MSG_STATUS_DELIVERED: return UI_BUB_ST_DELIVERED;
    default:                   return UI_BUB_ST_FAILED;
    }
}

/* the open group is complete: its bar, shields and avatar */
static void group_close(conv_ctx_t *c)
{
    if (!c->og) return;
    lv_obj_t *row = ui_bub_end(c->og, c->og_ts, c->og_st);
    c->lg = row;
    c->og = NULL;
}

/* what comes next in the list is not a message of the group before it */
static void list_break(conv_ctx_t *c)
{
    group_close(c);
    c->lg = NULL;
}

static int32_t label_w(const char *t, const lv_font_t *f, int32_t max_w)
{
    lv_point_t sz;
    lv_text_get_size(&sz, t, f, 0, 0, max_w, LV_TEXT_FLAG_NONE);
    return sz.x;
}

/* Phone 24d: the last cell_fill showed only the start of its text */
static bool s_cell_cut;

/* One message's words, forwarded mark, "Tap to join" and edited tag into its
 * cell; the width its content needs (without the cell's padding). */
static int32_t cell_fill(conv_ctx_t *c, lv_obj_t *cell, const char *text, bool out, int64_t ts, uint8_t flags)
{
    int32_t w = 0;
    bool deleted = flags & HISTORY_FLAG_DELETED;
    lv_obj_t *blk = ui_bub_block(cell);
    s_cell_cut = false;
    /* Phone 23b: "Forwarded" over the text */
    if ((flags & HISTORY_FLAG_FORWARDED) && !deleted) {
        lv_obj_t *f = ui_label(cell, UI_F_CAPTION, UI_C_TEXT_SECONDARY, 16, ui_str(S_FORWARDED));
        lv_obj_set_style_pad_bottom(f, 4, 0);
        w = LV_MAX(w, label_w(ui_str(S_FORWARDED), UI_F_CAPTION, LV_COORD_MAX));
    }

    char shown[HISTORY_DISPLAY_TEXT + 8];
    const char *body_txt = text;
    char *cut = NULL;           /* the text without its SimpleX link */
    size_t cut_n = strlen(text) + 1;
    join_ud_t *ud = NULL;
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
        cut = heap_caps_malloc(cut_n, MALLOC_CAP_SPIRAM);
        body_txt = "";
        if (cut) body_txt = without_link(text, off, len, cut, cut_n);
    }
    if (deleted) body_txt = ui_str(S_MSG_DELETED);
    bool card = out && ud && ud->link;
    int32_t max_w = UI_BUB_TEXT_W;
    if (card) {
        /* 5 px around the panel; the words and the time 9 px further in */
        lv_obj_set_style_pad_all(cell, 5, 0);
        link_card(cell);
        w = LV_MAX(w, 250);
    }
    lv_obj_t *rich = NULL;
    if (body_txt[0] && !deleted) {
        /* Phone 19j: SimpleX's formatting, if the message has any */
        ui_rich_cfg_t rc = {
            .max_w = max_w, .own = false, .fg = 0xF2F2F2, .cached = blk,
            .key = msg_key(text, ts, out), .on_reveal = secret_shown, .on_link = link_tapped, .user = c,
        };
        rc.revealed = reveal_of(c, rc.key);
        bool failed = false;
        rich = ui_rich_create(cell, body_txt, &rc, &failed);
        /* never a secret as it was written */
        if (!rich && failed && strchr(body_txt, '#')) body_txt = "\xE2\x80\xA6";
        if (rich) {
            s_cell_cut = ui_rich_cut(rich);
            if (card) lv_obj_set_style_margin_hor(rich, 9, 0);
            /* a press on a link or a secret still swipes and holds */
            lv_obj_add_flag(rich, LV_OBJ_FLAG_EVENT_BUBBLE);
            w = LV_MAX(w, lv_obj_get_width(rich) + (card ? 18 : 0));
        }
    }
    if (body_txt[0] && !rich) {
        if (strlen(body_txt) > HISTORY_DISPLAY_TEXT) {
            size_t n = HISTORY_DISPLAY_TEXT;
            while (n && ((uint8_t)body_txt[n] & 0xC0) == 0x80) n--;
            snprintf(shown, sizeof(shown), "%.*s\xE2\x80\xA6", (int)n, body_txt);
            body_txt = shown;
            s_cell_cut = !deleted;
        }
        /* emoji as Fluent images (their text images made now, before
         * the bubble moves in) */
        char *disp = deleted ? NULL : ui_emoji_display_dup(body_txt);
        const lv_font_t *font = ui_emoji_font(deleted ? &ui_font_inter_400i_15 : &ui_font_inter_400_15);
        const char *shown_txt = disp ? disp : body_txt;
        lv_obj_t *t = ui_label(cell, font, deleted ? UI_C_TEXT_SECONDARY : 0xF2F2F2, 20, shown_txt);
        int32_t tw = LV_MIN(label_w(shown_txt, font, max_w), max_w) + 1;
        if (disp) lv_free(disp);
        lv_obj_set_width(t, tw);
        lv_label_set_long_mode(t, LV_LABEL_LONG_MODE_WRAP);
        if (deleted) lv_obj_set_style_text_opa(t, LV_OPA_60, 0);
        if (card) lv_obj_set_style_margin_hor(t, 9, 0);
        w = LV_MAX(w, tw + (card ? 18 : 0));
    }
    if (cut) {
        memset(cut, 0, cut_n);
        heap_caps_free(cut);
    }
    if (card) {
        lv_free(ud->link);
        lv_free(ud);
        ud = NULL;
    } else if (ud && ud->link) {
        lv_obj_t *j = ui_label(cell, UI_F_LABEL, UI_C_ACC, 22, ui_str(S_TAP_TO_JOIN));
        lv_obj_set_style_text_decor(j, LV_TEXT_DECOR_UNDERLINE, 0);
        lv_obj_set_clickable(j, true);
        lv_obj_add_flag(j, LV_OBJ_FLAG_EVENT_BUBBLE);
        lv_obj_add_event_cb(j, bubble_tapped, LV_EVENT_CLICKED, ud);
        lv_obj_add_event_cb(j, bubble_deleted, LV_EVENT_DELETE, ud);
        w = LV_MAX(w, label_w(ui_str(S_TAP_TO_JOIN), UI_F_LABEL, LV_COORD_MAX));
    } else if (ud) {
        lv_free(ud);
    }
    /* "edited" under the words, at the right */
    if ((flags & HISTORY_FLAG_EDITED) && !deleted) {
        lv_obj_t *e = ui_label(cell, UI_F_CAPTION, UI_C_TEXT_SECONDARY, 16, ui_str(S_EDITED));
        lv_obj_set_width(e, LV_PCT(100));
        lv_obj_set_style_text_align(e, LV_TEXT_ALIGN_RIGHT, 0);
        lv_obj_set_style_text_opa(e, 166, 0);
        lv_obj_set_style_pad_top(e, 2, 0);
        w = LV_MAX(w, 60);
    }
    return w;
}

/* One message into the list: day line, the group it belongs to (or a new
 * one). The cell is returned for the caller to give its menu; the group's
 * row is the list child (NULL for a note or when memory is short). The
 * group stays open (group_close) so that its next message can join it. */
static lv_obj_t *message(conv_ctx_t *c, const char *text, bool out, int64_t ts, ui_bub_st_t st, uint8_t flags,
                         const char *reactions, const bubble_x_t *x, lv_obj_t **cell_out)
{
    if (cell_out) *cell_out = NULL;
    if (ts > 0) day_separator(c, ts);
    if (flags & HISTORY_FLAG_INFO) {
        /* an info record in the UI's language; an older line as it is */
        char *words = lv_malloc(HISTORY_DISPLAY_TEXT + 8);
        bool rec = words && ui_info_text(flags, text, strlen(text), words, HISTORY_DISPLAY_TEXT + 8);
        info_line(c, rec ? words : text);
        if (words) lv_free(words);
        return NULL;
    }
    bool deleted = flags & HISTORY_FLAG_DELETED;
    bool reply = x && x->quote && !deleted;
    size_t off = 0, len = 0;
    bool solo = deleted || (out && sl_find(text, &off, &len));
    if (!c->og && c->lg && (!lv_obj_is_valid(c->lg) || lv_obj_get_child(c->list, -1) != c->lg)) c->lg = NULL;
    bool join = !reply && !solo && (c->og || c->lg) && !c->lg_solo && c->lg_out == out && ts >= c->lg_ts &&
                ts - c->lg_ts < GROUP_S && c->lg_n < GROUP_MAX;
    ui_bub_t *g = NULL;
    if (join) {
        g = c->og ? c->og : ui_bub_resume(c->lg);
        c->og = g;
        if (!g) join = false;
    }
    if (!g) {
        list_break(c);
        char me[40];
        storage_get_display_name(me, sizeof(me));
        g = ui_bub_begin(c->list, out, out ? ui_str(S_YOU) : c->name, out ? me : c->name);
        if (!g) return NULL;
        c->og = g;
        c->lg_n = 0;
        lv_obj_set_user_data(ui_bub_row(g), out ? ROW_MSG_OUT : ROW_MSG);
        if (reply) ui_bub_reply(g, x->quote_mine ? ui_str(S_YOU) : c->name, x->quote, x->quote_id);
    }
    lv_obj_t *cell = ui_bub_cell(g);
    int32_t w = cell_fill(c, cell, text, out, ts, flags);
    ui_bub_cell_width(cell, w + 2 * (lv_obj_get_style_pad_left(cell, LV_PART_MAIN)));
    ui_bub_react(g, reactions, x ? x->own : NULL);
    c->og_ts = ts;
    c->og_st = st;
    c->lg_ts = ts;
    c->lg_out = out;
    c->lg_solo = solo;
    c->lg_n++;
    if (cell_out) *cell_out = cell;
    return ui_bub_row(g);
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
 * spring. Composed (ui_nav_slide): the rows as they were move up by the
 * new rows' height over the page as it is now, the new rows rise in. */
/* the height of the rows (the spacer aside), the gaps between them included */
static int32_t rows_h(conv_ctx_t *c)
{
    int32_t h = 0, gap = lv_obj_get_style_pad_row(c->list, LV_PART_MAIN);
    uint32_t n = lv_obj_get_child_count(c->list);
    for (uint32_t i = 0; i < n; i++) {
        lv_obj_t *o = lv_obj_get_child(c->list, (int32_t)i);
        if (o == c->spacer) continue;
        h += lv_obj_get_height(o) + gap;
    }
    return h;
}

static void in_change(ui_page_t *p)
{
    conv_ctx_t *c = p->ctx;
    c->n_in = 0;
    memset(c->in_row, 0, sizeof(c->in_row));
    c->in_build(p);
    lv_obj_update_layout(p->root);
    /* how much the rows grew: the new rows, or the last group taking one more message */
    int32_t d = rows_h(c) - c->in_rh0;
    lv_area_t la;
    lv_obj_get_coords(c->list, &la);
    int16_t H = HEAD_H, lb = (int16_t)(la.y2 + 1), bot = (int16_t)(c->alt ? UI_H : UI_H - DOCK_H);
    ui_band_t *b = c->in_band;
    memset(b, 0, sizeof(c->in_band));
    b[0] = (ui_band_t){ .y0 = 0, .y1 = H, .clip0 = 0, .clip1 = H, .from_new = true };
    /* the rows as they were move up over the background, which holds still
     * (addendum 3: the old picture moved the sky behind them with them);
     * the layer's band draws the background under them itself */
    if (c->in_bottom && d > 0 && d < lb - H)
        b[1] = (ui_band_t){ .y0 = H, .y1 = (int16_t)c->in_lb0, .dy1 = (int16_t)-d, .clip0 = H, .clip1 = lb,
                            .curve = UI_BAND_MSG, .layer = true };
    else
        b[1] = (ui_band_t){ .y0 = H, .y1 = lb, .clip0 = H, .clip1 = lb, .from_new = true };
    b[3] = (ui_band_t){ .y0 = lb, .y1 = bot, .clip0 = lb, .clip1 = bot, .from_new = true };
}

/* build() adds rows (in_row, in_kind) to the list at its end; they come
 * in as messages if they can (else they are just there) */
static void in_slide(ui_page_t *p, void (*build)(ui_page_t *p))
{
    conv_ctx_t *c = p->ctx;
    lv_area_t la;
    lv_obj_update_layout(c->list);
    lv_obj_get_coords(c->list, &la);
    c->in_lb0 = la.y2 + 1;
    c->in_rh0 = rows_h(c);
    c->in_bottom = lv_obj_get_scroll_bottom(c->list) <= 1;
    c->in_build = build;
    memset(c->in_band, 0, sizeof(c->in_band));
    ui_nav_slide_layer(c->list);
    ui_nav_slide(p, in_change, c->in_band, IN_BANDS, c->in_row, NULL, c->in_kind, UI_SLIDE_EL_MAX,
                 ui_spring_ms(UI_SPRING_MSG));
}

/* ---- a row goes ("Delete from this chat", a disappearing message) ----
 * The page as it was is kept; the row is deleted and the list laid out
 * anew. Phone 18s: only the list moves, the background (the starry sky)
 * holds still, as when a message comes in (addendum 3, section 5). The
 * list's own pixels as they were (ui_nav_slide_layer) are drawn over the
 * new picture taken without the list: the row fades where it was, the
 * rows above and below it move to where they are now on the item spring
 * and close the gap; rows that come into view at the list's top or bottom
 * (the list scrolled to keep its end) fade in. */
#define OUT_BANDS 7
#define OUT_ROWS  64
static struct {
    lv_obj_t *row;
    lv_timer_t *t;
    uint32_t t0;
    ui_band_t band[OUT_BANDS];
    lv_obj_t *el[UI_SLIDE_EL_MAX];
    uint8_t kind[UI_SLIDE_EL_MAX];
} s_out;

/* the screen rows of o, -1 if none */
static void row_span(lv_obj_t *o, int32_t *y0, int32_t *y1)
{
    *y0 = *y1 = -1;
    if (!o) return;
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    *y0 = a.y1;
    *y1 = a.y2 + 1;
}

static void out_change(ui_page_t *p)
{
    conv_ctx_t *c = p->ctx;
    lv_obj_t *row = s_out.row;
    s_out.row = NULL;
    memset(s_out.band, 0, sizeof(s_out.band));
    memset(s_out.el, 0, sizeof(s_out.el));
    /* nothing moves: the page as it is */
    s_out.band[0] = (ui_band_t){ .y0 = 0, .y1 = UI_H, .clip0 = 0, .clip1 = UI_H, .from_new = true };
    if (!row || !lv_obj_is_valid(row) || lv_obj_get_parent(row) != c->list) return;
    lv_obj_update_layout(p->root);
    lv_area_t la;
    lv_obj_get_coords(c->list, &la);
    int32_t H = HEAD_H, lb = la.y2 + 1, bot = c->alt ? UI_H : UI_H - DOCK_H;
    int32_t idx = lv_obj_get_index(row), n = (int32_t)lv_obj_get_child_count(c->list);
    lv_obj_t *above = idx > 0 ? lv_obj_get_child(c->list, idx - 1) : NULL;
    lv_obj_t *below = idx + 1 < n ? lv_obj_get_child(c->list, idx + 1) : NULL;
    /* which rows the list showed (to find those that come into view) */
    lv_obj_t *kid[OUT_ROWS];
    bool shown[OUT_ROWS];
    int nk = 0;
    /* a row cut by the list's top or bottom edge has only its visible part
     * in the layer: it fades in where it is now instead, and the moving
     * bands start below it (end above it) */
    int32_t top = H, end = lb;
    for (int32_t i = 0; i < n && nk < OUT_ROWS; i++) {
        lv_obj_t *o = lv_obj_get_child(c->list, i);
        if (o == row) continue;
        int32_t y0, y1;
        row_span(o, &y0, &y1);
        kid[nk] = o;
        bool cut_top = y0 < H && y1 > H, cut_bot = y0 < lb && y1 > lb;
        shown[nk] = y1 > H && y0 < lb && !cut_top && !cut_bot;
        if (cut_top && y1 > top) top = y1;
        if (cut_bot && y0 < end) end = y0;
        nk++;
    }
    int32_t ry0, ry1, a0, a1, b0, b1;
    row_span(row, &ry0, &ry1);
    row_span(above, &a0, &a1);
    row_span(below, &b0, &b1);
    ui_nav_rise_forget(p, row);
    lv_obj_delete(row);
    lv_obj_update_layout(p->root);
    int32_t na0, na1, nb0, nb1;
    row_span(above, &na0, &na1);
    row_span(below, &nb0, &nb1);
    /* how far each side moves: down (da >= 0) above, up (db <= 0) below */
    int32_t gap = lv_obj_get_style_pad_row(c->list, LV_PART_MAIN), d = ry1 - ry0 + gap;
    int32_t da = above ? na1 - a1 : 0, db = below ? nb0 - b0 : 0;
    if (!above) da = d + db;
    if (!below) db = da - d;
    if (da < 0) da = 0;
    if (db > 0) db = 0;
    /* only what the list shows */
    ry0 = LV_CLAMP(H, ry0, lb);
    ry1 = LV_CLAMP(H, ry1, lb);
    ui_band_t *b = s_out.band;
    int k = 0;
    b[k++] = (ui_band_t){ .y0 = 0, .y1 = (int16_t)H, .clip0 = 0, .clip1 = (int16_t)H, .from_new = true };
    /* the list's rows as they are now (the background where none was
     * shown before the delete; the new picture is taken without the list) */
    b[k++] = (ui_band_t){ .y0 = (int16_t)H, .y1 = (int16_t)lb, .clip0 = (int16_t)H, .clip1 = (int16_t)lb,
                          .from_new = true };
    if (ry1 > ry0) {
        /* the row where it was, fading under what closes over it */
        b[k++] = (ui_band_t){ .y0 = (int16_t)ry0, .y1 = (int16_t)ry1, .clip0 = (int16_t)H, .clip1 = (int16_t)lb,
                              .veil1 = 255, .curve = UI_BAND_ITEM, .layer = true, .over = true };
        if (ry0 > top)
            b[k++] = (ui_band_t){ .y0 = (int16_t)top, .y1 = (int16_t)ry0, .dy1 = (int16_t)da, .clip0 = (int16_t)H,
                                  .clip1 = (int16_t)lb, .curve = UI_BAND_ITEM, .layer = true, .over = true };
        if (end > ry1)
            b[k++] = (ui_band_t){ .y0 = (int16_t)ry1, .y1 = (int16_t)end, .dy1 = (int16_t)db, .clip0 = (int16_t)H,
                                  .clip1 = (int16_t)lb, .curve = UI_BAND_ITEM, .layer = true, .over = true };
        /* rows that come into view fade in */
        int ne = 0;
        for (int i = 0; i < nk && ne < UI_SLIDE_EL_MAX; i++) {
            if (shown[i] || !lv_obj_is_valid(kid[i])) continue;
            int32_t y0, y1;
            row_span(kid[i], &y0, &y1);
            if (y1 > H && y0 < lb) {
                s_out.el[ne] = kid[i];
                s_out.kind[ne] = UI_RISE_FADE;
                ne++;
            }
        }
    } else {
        /* not on the screen: no layer, the new picture with its list */
        k = 1;
        b[k++] = (ui_band_t){ .y0 = (int16_t)H, .y1 = (int16_t)lb, .clip0 = (int16_t)H, .clip1 = (int16_t)lb,
                              .from_new = true };
    }
    b[k++] = (ui_band_t){ .y0 = (int16_t)lb, .y1 = (int16_t)bot, .clip0 = (int16_t)lb, .clip1 = (int16_t)bot,
                          .from_new = true };
}

static void out_stop(void)
{
    if (s_out.t) lv_timer_delete(s_out.t);
    s_out.t = NULL;
    s_out.row = NULL;
}

/* waits for the page to be still (the sheet goes down first), then the
 * row goes */
static void out_poll(lv_timer_t *t)
{
    (void)t;
    ui_page_t *p = ui_nav_top();
    lv_obj_t *row = s_out.row;
    if (!row || !lv_obj_is_valid(row) || !p || p->def != &ui_pg_conv) {
        out_stop();
        return;
    }
    if (ui_nav_busy() && lv_tick_elaps(s_out.t0) < 1500) return;
    lv_timer_delete(s_out.t);
    s_out.t = NULL;
    /* Phone 18s: the list as a layer over a sky that holds still */
    conv_ctx_t *c = p->ctx;
    ui_nav_slide_layer(c->list);
    if (!ui_nav_slide(p, out_change, s_out.band, OUT_BANDS, s_out.el, NULL, s_out.kind, UI_SLIDE_EL_MAX,
                      ui_spring_ms(UI_SPRING_ITEM))) {
        /* it cannot move: out_change has run (the row is gone) */
    }
    s_out.row = NULL;
}

void ui_conv_remove_row(lv_obj_t *row)
{
    ui_page_t *p = ui_nav_top();
    if (!row || !p || p->def != &ui_pg_conv) return;
    if (s_out.t) {
        /* one is still waiting: it goes now */
        lv_obj_t *prev = s_out.row;
        out_stop();
        if (prev && lv_obj_is_valid(prev)) {
            ui_nav_rise_forget(p, prev);
            lv_obj_delete(prev);
        }
    }
    s_out.row = row;
    s_out.t0 = lv_tick_get();
    s_out.t = lv_timer_create(out_poll, 16, NULL);
}

static void in_add(conv_ctx_t *c, lv_obj_t *row, bool out)
{
    if (!row || c->n_in >= UI_SLIDE_EL_MAX) return;
    c->in_row[c->n_in] = row;
    c->in_kind[c->n_in] = lv_obj_get_user_data(row) == ROW_FILE ? UI_RISE_ITEM : out ? UI_RISE_MSG_OUT : UI_RISE_MSG;
    c->n_in++;
}

static void clear_list(conv_ctx_t *c)
{
    lv_obj_clean(c->list);
    c->empty = NULL;
    c->spacer = ui_box(c->list);
    lv_obj_set_width(c->spacer, 1);
    lv_obj_set_flex_grow(c->spacer, 1);
    c->last_day = INT32_MIN;
    memset(c->track, 0, sizeof(c->track));
    c->n_rid = 0;
    c->lg = NULL;
    c->og = NULL;
    c->lg_solo = false;
    c->lg_n = 0;
    ui_bub_quick_close_now();
}

static uint32_t id_hash(const char *id)
{
    uint32_t h = 2166136261u;
    for (; id && *id; id++) h = (h ^ (uint8_t)*id) * 16777619u;
    return h ? h : 1;
}

/* a message's cell (or an attachment's row) leaves: a group's only message
 * takes its group along, else the cell alone closes */
static void remove_msg_obj(lv_obj_t *o)
{
    lv_obj_t *grp = ui_bub_group(o);
    if (!grp) {
        ui_conv_remove_row(o);
        return;
    }
    if (!ui_bub_cell_remove(o)) ui_conv_remove_row(grp);
}

/* the arrow of a reply shield: the quoted message comes into view, a short
 * glow on it; one that is not in this batch says so */
static void quote_go(lv_obj_t *from, const char *id)
{
    (void)from;
    ui_page_t *p = ui_nav_top();
    if (!p || p->def != &ui_pg_conv || !id || !id[0]) return;
    conv_ctx_t *c = p->ctx;
    uint32_t h = id_hash(id);
    for (int i = 0; i < c->n_rid; i++) {
        if (c->rid[i].id != h) continue;
        lv_obj_t *o = c->rid[i].row;
        if (!o || !lv_obj_is_valid(o)) break;
        ui_bub_quick_close_now();
        ui_bub_reveal(o);
        return;
    }
    ui_toast(ui_str(S_QUOTE_GONE));
}

static void rid_note(conv_ctx_t *c, lv_obj_t *row, const char *id)
{
    if (!row || !id || !id[0] || c->n_rid >= (int)(sizeof(c->rid) / sizeof(c->rid[0]))) return;
    c->rid[c->n_rid].row = row;
    c->rid[c->n_rid].id = id_hash(id);
    c->n_rid++;
}

/* Phone 18s: a disappearing message's time is up: its row leaves as a
 * deleted one does (the list closes the gap; the sky stays) */
static void expired(conv_ctx_t *c, const char *id)
{
    uint32_t h = id_hash(id);
    for (int i = 0; i < c->n_rid; i++) {
        if (c->rid[i].id != h) continue;
        lv_obj_t *row = c->rid[i].row;
        c->n_rid--;
        memmove(&c->rid[i], &c->rid[i + 1], (size_t)(c->n_rid - i) * sizeof(c->rid[0]));
        if (row && lv_obj_is_valid(row)) remove_msg_obj(row);
        ESP_LOGI(TAG, "a disappearing message of [%d] left the chat", c->idx);
        return;
    }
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
        if (kind == ROW_MSG || kind == ROW_MSG_OUT || kind == ROW_FILE) {
            /* an attachment rises like an item: scaling its large image in
             * every frame would cost frames */
            ui_nav_rise(p, o, delay, kind == ROW_FILE ? UI_RISE_ITEM : kind == ROW_MSG_OUT ? UI_RISE_MSG_OUT : UI_RISE_MSG);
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

static void render_rows(ui_page_t *p);
static void group_close(conv_ctx_t *c);
static lv_obj_t *message(conv_ctx_t *c, const char *text, bool out, int64_t ts, ui_bub_st_t st, uint8_t flags,
                         const char *reactions, const bubble_x_t *x, lv_obj_t **cell_out);

/* received messages since the last batch: they come in (in_slide) */
static void render_batch(ui_page_t *p)
{
    conv_ctx_t *c = p->ctx;
    int n = smp_history_batch_count, k = 0;
    const history_message_t *m = smp_history_batch;
    for (int i = 0; c->rendered && m && i < n; i++) {
        if (m[i].direction != HISTORY_DIR_SENT && m[i].timestamp > c->newest_in) k++;
    }
    if (k > 0) in_slide(p, render_rows);
    else render_rows(p);
}

static void render_rows(ui_page_t *p)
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
        if (sg_contact_state(c->idx) == SG_CONTACT_READY) c->empty = info_line(c, ui_str(S_CHAT_EMPTY));
    } else {
        bool reversed = n > 1 && m[0].timestamp > m[n - 1].timestamp;
        for (int k = 0; k < n; k++) {
            const history_message_t *h = &m[reversed ? n - 1 - k : k];
            bool out = h->direction == HISTORY_DIR_SENT;
            lv_obj_t *row;
            if (!out && (h->flags & HISTORY_FLAG_INFO_REC) && h->text[0] == 'F' && h->msg_id[0] &&
                !(h->flags & HISTORY_FLAG_DELETED)) {
                /* deleted from this chat: gone, even from a batch read
                 * before the history knew it */
                if (ui_files_removed(c->idx, h->msg_id)) continue;
                /* Phone 18: a picture, file or voice message */
                if (h->timestamp > 0) day_separator(c, h->timestamp);
                list_break(c);
                ui_rich_cfg_t rc = {
                    .fg = UI_C_TEXT, .key = msg_key(h->msg_id, h->timestamp, false),
                    .on_reveal = secret_shown, .on_link = link_tapped, .user = c,
                };
                rc.revealed = reveal_of(c, rc.key);
                ui_file_bubble_line(h);
                row = ui_file_bubble(c->list, c->idx, c->name, h->msg_id, h->text, h->text_len, h->timestamp, &rc);
                if (row) lv_obj_set_user_data(row, ROW_FILE);
            } else if (out && (h->flags & HISTORY_FLAG_INFO_REC) && h->text[0] == 'F' && h->msg_id[0]) {
                /* Phone 18f: a file the device sends or sent */
                if (ui_files_removed(c->idx, h->msg_id)) continue;
                if (h->timestamp > 0) day_separator(c, h->timestamp);
                list_break(c);
                ui_file_bubble_line(h);
                row = ui_file_bubble_out(c->list, c->idx, c->name, h->msg_id, h->text, h->text_len, h->timestamp,
                                         st_hist(h->delivery_status));
                if (row) lv_obj_set_user_data(row, ROW_FILE);
            } else {
                bubble_x_t x = {
                    .quote = h->quote_id[0] ? h->quote_text : NULL, .quote_mine = h->quote_dir == HISTORY_DIR_SENT,
                    .own = h->own_reactions, .quote_id = h->quote_id,
                };
                lv_obj_t *cell = NULL;
                row = message(c, h->text, out, h->timestamp, out ? st_hist(h->delivery_status) : UI_BUB_ST_NONE,
                              h->flags, h->reactions, &x, &cell);
                if (cell) {
                    bool cut = s_cell_cut;
                    ui_msg_menu_attach(cell, c->idx, h);
                    if (cut) ui_msg_menu_set_cut(cell);
                    rid_note(c, cell, h->msg_id);
                }
                if (!cell) continue;
            }
            if (!row) continue;
            if (!lv_obj_is_valid(row)) continue;
            if (lv_obj_get_user_data(row) == ROW_FILE) rid_note(c, row, h->msg_id);
            /* what is new since the last batch: a received message enters
             * (own ones entered when they were sent), a reaction pops in */
            uint32_t rh = react_hash2(h->reactions, h->own_reactions);
            uint16_t rs = react_set(h->reactions);
            if (c->rendered) {
                if (!out && h->timestamp > c->newest_in && n_enter < 4) {
                    enter_out[n_enter] = out;
                    enter[n_enter++] = row;
                }
                int si = seen_find(c, h->timestamp);
                if (rh && (si < 0 ? h->timestamp <= c->newest_in : c->seen[si].react != rh) && n_pop < 4) {
                    lv_obj_t *pill = ui_bub_shield(row);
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
    group_close(c);
    state_note(c);
    scroll_bottom(c);
    ui_msg_menu_rendered(p);
    memcpy(c->seen, seen, sizeof(seen_t) * (size_t)n_seen);
    c->n_seen = n_seen;
    c->newest_in = newest_in;
    if (!c->rendered) {
        c->rendered = true;
        fly_in(p);
        ui_nav_ready(p);
    } else {
        for (int i = 0; i < n_enter; i++) in_add(c, enter[i], enter_out[i]);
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

/* Phone 18: the attachment bubbles as their files load (a bubble that
 * grows keeps the list at its end if it was there) */
static void files_cb(lv_timer_t *t)
{
    ui_page_t *p = lv_timer_get_user_data(t);
    conv_ctx_t *c = p->ctx;
    if (!c->list || ui_nav_busy()) return;
    bool bottom = lv_obj_get_scroll_bottom(c->list) <= 1;
    if (ui_files_tick(c->list) && bottom) scroll_bottom(c);
    /* a file of this chat on a server not known: the warning comes up by
     * itself, once (Phone 18 addendum) */
    char id[SG_XFTP_MSGID_MAX + 1];
    if (ui_nav_top() == p && ui_nav_calm() && !c->sheet && p4_files_take_ask(c->idx, id))
        ui_files_warn(c->idx, id, c->name);
}

/* ======================================================================
 * the field (Phone 17)
 * ====================================================================*/

static void cs_set(ui_page_t *p, cs_t to);

static bool has_text(const conv_ctx_t *c)
{
    const char *t = c->ta ? lv_textarea_get_text(c->ta) : NULL;
    return t && t[0];
}

static const lv_font_t *field_font(const conv_ctx_t *c)
{
    return ui_emoji_font(c->alt ? UI_F_BODY : &ui_font_inter_400_17);
}

static int32_t line_h(const conv_ctx_t *c)
{
    return lv_font_get_line_height(field_font(c));
}

/* GO's look: the smiley with the palette, lit with the tiles, gold with
 * text to send, at rest otherwise */
static ui_go_look_t go_look_now(const conv_ctx_t *c)
{
    if (c->cs == CS_EMOJI) return UI_GO_LOOK_SMILEY;
    if (c->cs == CS_TRAY) return UI_GO_LOOK_LIT;
    return has_text(c) ? UI_GO_LOOK_GOLD : UI_GO_LOOK_REST;
}

static void look_update(ui_page_t *p)
{
    conv_ctx_t *c = p->ctx;
    ui_go_look_t look = go_look_now(c);
    if (c->alt) {
        static const lv_image_dsc_t *const img[] = {
            [UI_GO_LOOK_REST] = &ui_img_go52_rest, [UI_GO_LOOK_GOLD] = &ui_img_go52_gold,
            [UI_GO_LOOK_SMILEY] = &ui_img_go52_smiley, [UI_GO_LOOK_LIT] = &ui_img_go52_lit,
        };
        if (c->go52_img && lv_image_get_src(c->go52_img) != img[look]) lv_image_set_src(c->go52_img, img[look]);
        return;
    }
    if (p->go_look == look) return;
    p->go_look = look;
    if (ui_nav_top() == p) ui_go_set_look(look);
}

/* where things are in a state: the list's bottom, the field's top (main)
 * or the bar's top (alternative) */
typedef struct {
    int32_t list_b, field_y, bar_y, pill_h;
} geom_t;

static geom_t geom(const conv_ctx_t *c, cs_t cs)
{
    geom_t g = { 0 };
    int32_t ex = (c->lines - 1) * line_h(c);
    if (!c->alt) {
        int32_t panel = (cs == CS_KB || cs == CS_EMOJI) ? PANEL_H : 0;
        g.field_y = UI_H - DOCK_H - ui_statusbar_lift() - panel - FIELD_H - ex;
        g.list_b = cs == CS_TRAY ? g.field_y - TRAY_H : g.field_y;
    } else {
        int32_t kb = cs == CS_KB ? PANEL_H : 0;
        g.pill_h = (cs == CS_TRAY ? PILL_TRAY_H : cs == CS_EMOJI ? PILL_EMOJI_H : PILL_H) + ex;
        g.bar_y = UI_H - kb - g.pill_h - 2 * BAR_M;
        g.list_b = g.bar_y;
    }
    return g;
}

/* everything where the state puts it; the list keeps its bottom row */
static void lay_out(ui_page_t *p)
{
    conv_ctx_t *c = p->ctx;
    lv_obj_update_layout(c->list);
    int32_t old_sb = lv_obj_get_scroll_bottom(c->list);
    geom_t g = geom(c, c->cs);
    int32_t ex = (c->lines - 1) * line_h(c);
    if (!c->can_send) {
        /* no field until the contact is ready */
        lv_obj_set_hidden(c->alt ? c->bar : c->field, true);
        if (c->tray) lv_obj_set_hidden(c->tray, true);
        if (c->dim) lv_obj_set_hidden(c->dim, true);
        lv_obj_set_height(c->list, (c->alt ? UI_H : UI_H - DOCK_H) - HEAD_H);
        return;
    }
    if (!c->alt) {
        lv_obj_set_pos(c->field, 0, g.field_y);
        lv_obj_set_height(c->field, FIELD_H + ex);
        lv_obj_set_y(c->tray, g.field_y - TRAY_H);
        lv_obj_set_hidden(c->tray, c->cs != CS_TRAY);
        int32_t lift = ui_statusbar_lift();     /* Phone 19: the status bar under the panel */
        if (c->kb) lv_obj_align(c->kb, LV_ALIGN_TOP_LEFT, 0, UI_H - DOCK_H - lift - PANEL_H);
        if (c->pal) lv_obj_align(c->pal, LV_ALIGN_TOP_LEFT, 0, UI_H - DOCK_H - lift - PANEL_H);
    } else {
        lv_obj_set_pos(c->bar, 0, g.bar_y);
        lv_obj_set_height(c->bar, g.pill_h + 2 * BAR_M);
        lv_obj_set_height(c->pill, g.pill_h);
        lv_obj_set_height(c->row, PILL_H + ex);
        lv_obj_set_hidden(c->tiles, c->cs != CS_TRAY);
        lv_obj_set_hidden(c->dim, c->cs != CS_TRAY && c->cs != CS_EMOJI);
        lv_obj_set_height(c->dim, g.bar_y);
        if (c->kb) lv_obj_align(c->kb, LV_ALIGN_TOP_LEFT, 0, UI_H - PANEL_H);
    }
    lv_obj_set_height(c->ta, c->lines * line_h(c));
    if (c->kb) lv_obj_set_hidden(c->kb, c->cs != CS_KB);
    if (c->pal) lv_obj_set_hidden(c->pal, c->cs != CS_EMOJI);
    /* Phone 23b: the reply's or the edit's line over the field */
    int32_t strip = c->mode != MODE_NONE && c->strip && c->cs != CS_TRAY && c->cs != CS_EMOJI ? STRIP_H : 0;
    if (c->strip) {
        lv_obj_set_hidden(c->strip, !strip);
        if (strip) lv_obj_set_y(c->strip, g.list_b - STRIP_H);
    }
    lv_obj_set_height(c->list, g.list_b - HEAD_H - strip);
    /* Phone 19: the tray's slide moves the sky up with the list; it stays
     * there while the tray is open (it jumped back down) */
    if (c->sky) {
        int32_t up = c->cs == CS_TRAY ? geom(c, CS_REST).list_b - g.list_b : 0;
        lv_obj_set_y(c->sky, HEAD_H - up);
    }
    lv_obj_update_layout(p->root);
    int32_t sb = lv_obj_get_scroll_bottom(c->list);
    if (sb != old_sb) lv_obj_scroll_by_bounded(c->list, 0, old_sb - sb, LV_ANIM_OFF);
    /* the cursor stays in view as the field changes its height (from the
     * top: a scroll of the shorter field would leave rows empty) */
    lv_obj_scroll_to_y(c->ta, 0, LV_ANIM_OFF);
    lv_textarea_set_cursor_pos(c->ta, lv_textarea_get_cursor_pos(c->ta));
}

/* Phone 19: the status bar came or went: the field moves with it */
void ui_conv_status_bar_changed(void)
{
    ui_page_t *p = ui_nav_top();
    if (!p || p->def != &ui_pg_conv || !p->ctx) return;
    conv_ctx_t *c = p->ctx;
    if (c->alt) return;                 /* the alternative layout has no dock */
    lay_out(p);
}

/* the field grows with its text up to four lines, then scrolls; the
 * counter shows near the core's limit (SG_TEXT_MAX bytes as sent) and below
 * zero past it: the text stays as typed, sending it is refused */
static void field_measure(ui_page_t *p)
{
    conv_ctx_t *c = p->ctx;
    lv_obj_t *lbl = lv_textarea_get_label(c->ta);
    lv_obj_update_layout(c->ta);
    int32_t lh = line_h(c);
    int32_t h = lv_obj_get_height(lbl);
    uint8_t lines = (uint8_t)LV_CLAMP(1, (h + lh / 2) / lh, MAX_LINES);
    size_t used = field_cost(lv_textarea_get_text(c->ta));   /* as sent */
    int left = SEND_MAX_BYTES - (int)used;
    if (left <= COUNT_FROM) {
        lv_label_set_text_fmt(c->count, "%d", left);
        lv_obj_set_style_text_color(c->count, UI_COL(left <= 0 ? UI_C_ACC : UI_C_TEXT_SECONDARY), 0);
    }
    lv_obj_set_hidden(c->count, left > COUNT_FROM);
    if (lines != c->lines) {
        c->lines = lines;
        lay_out(p);
    }
}

/* ---- the emoji palette ---- */

/* a tap on an emoji: it goes in at the cursor */
static void emoji_pick(uint16_t idx, void *user)
{
    ui_page_t *p = user;
    conv_ctx_t *c = p->ctx;
    char u[5];
    ui_emoji_img(idx, UI_EMOJI_PX_TEXT);        /* its image in the text, before it is drawn */
    ui_emoji_utf8(idx, u);
    lv_textarea_add_text(c->ta, u);
}

static void pal_new(ui_page_t *p)
{
    conv_ctx_t *c = p->ctx;
    if (!c->alt) {
        c->pal = ui_epal_create(p->root, UI_W, PANEL_H, emoji_pick, p);
        if (c->pal) lv_obj_move_to_index(c->pal, lv_obj_get_index(c->field));
    } else {
        /* the pill's top: 14 down, 12 in (ConvEmoji) */
        c->pal = ui_epal_create_alt(c->pill, UI_W - 2 * BAR_M - 2 * PAL_ALT_IN, PAL_ALT_H, emoji_pick, p);
        if (c->pal) lv_obj_set_pos(c->pal, PAL_ALT_IN, PAL_ALT_TOP);
    }
}

/* the state's own parts, made when first needed (before any movement) */
static void cs_apply(ui_page_t *p)
{
    conv_ctx_t *c = p->ctx;
    c->cs = c->next;
    if (c->cs == CS_KB && !c->kb) {
        c->kb = ui_kb_create_chat(p->root, c->ta);
        if (c->alt) lv_obj_move_foreground(c->kb);
        else lv_obj_move_to_index(c->kb, lv_obj_get_index(c->field));
    }
    if (c->cs == CS_EMOJI) {
        if (!c->pal) pal_new(p);
        ui_epal_prepare(c->pal);
    } else if (c->pal) {
        ui_emoji_recent_flush();
        ui_epal_hidden(c->pal);         /* its images go once nothing moves */
    }
    lay_out(p);
    look_update(p);
}

/* the bands of the movement from one state to the next (ui_nav_slide);
 * 0: no movement, the change is at once */
static int bands(const conv_ctx_t *c, cs_t from, cs_t to, ui_band_t *b, lv_obj_t **els, uint16_t *dl,
                 int *n_els)
{
    geom_t g0 = geom(c, from), g1 = geom(c, to);
    int n = 0;
    *n_els = 0;
    const int16_t H = HEAD_H;
#define BAND(...) (b[n++] = (ui_band_t){ __VA_ARGS__ })
    bool panel0 = from == CS_KB || from == CS_EMOJI, panel1 = to == CS_KB || to == CS_EMOJI;
    if (!c->alt) {
        const int16_t bot = UI_H - DOCK_H, py = UI_H - DOCK_H - PANEL_H;
        BAND(.y0 = 0, .y1 = H, .clip0 = 0, .clip1 = H);
        if (!panel0 && panel1 && from == CS_REST) {
            /* the list and the field move up, the panel comes up below */
            BAND(.y0 = H, .y1 = bot, .dy1 = -PANEL_H, .clip0 = H, .clip1 = bot);
            BAND(.y0 = py, .y1 = bot, .dy0 = PANEL_H, .clip0 = H, .clip1 = bot, .from_new = true);
        } else if (panel0 && !panel1 && to == CS_REST) {
            BAND(.y0 = py, .y1 = bot, .dy1 = PANEL_H, .clip0 = H, .clip1 = bot);
            BAND(.y0 = H, .y1 = bot, .dy0 = -PANEL_H, .clip0 = H, .clip1 = bot, .from_new = true);
        } else if (from == CS_KB && to == CS_EMOJI) {
            /* the palette slides over the keyboard */
            BAND(.y0 = H, .y1 = bot, .clip0 = H, .clip1 = bot);
            BAND(.y0 = py, .y1 = bot, .dy0 = PANEL_H, .clip0 = py, .clip1 = bot, .from_new = true);
        } else if (from == CS_EMOJI && to == CS_KB) {
            BAND(.y0 = H, .y1 = bot, .clip0 = H, .clip1 = bot, .from_new = true);
            BAND(.y0 = py, .y1 = bot, .dy1 = PANEL_H, .clip0 = py, .clip1 = bot);
        } else if (from == CS_REST && to == CS_TRAY) {
            /* the list moves up, the tiles come in one after the other */
            BAND(.y0 = g1.list_b, .y1 = bot, .clip0 = H, .clip1 = bot, .from_new = true);
            BAND(.y0 = H, .y1 = g0.list_b, .dy1 = g1.list_b - g0.list_b, .clip0 = H, .clip1 = g0.list_b);
        } else if (from == CS_TRAY && to == CS_REST) {
            BAND(.y0 = g0.list_b, .y1 = bot, .clip0 = H, .clip1 = bot);
            BAND(.y0 = H, .y1 = g1.list_b, .dy0 = g0.list_b - g1.list_b, .clip0 = H, .clip1 = g1.list_b,
                 .from_new = true);
        } else {
            return 0;
        }
    } else {
        const int16_t kb_y = UI_H - PANEL_H;
        int16_t row_y = (int16_t)(UI_H - BAR_M - (PILL_H + (c->lines - 1) * line_h(c)));
        bool dim0 = from == CS_TRAY || from == CS_EMOJI, dim1 = to == CS_TRAY || to == CS_EMOJI;
        uint8_t v0 = dim0 ? DIM_OPA : 0, v1 = dim1 ? DIM_OPA : 0;
        if (from == CS_REST && to == CS_KB) {
            BAND(.y0 = 0, .y1 = H, .clip0 = 0, .clip1 = H);
            BAND(.y0 = H, .y1 = UI_H, .dy1 = -PANEL_H, .clip0 = H, .clip1 = UI_H);
            BAND(.y0 = kb_y, .y1 = UI_H, .dy0 = PANEL_H, .clip0 = H, .clip1 = UI_H, .from_new = true);
        } else if (from == CS_KB && to == CS_REST) {
            BAND(.y0 = 0, .y1 = H, .clip0 = 0, .clip1 = H);
            BAND(.y0 = kb_y, .y1 = UI_H, .dy1 = PANEL_H, .clip0 = H, .clip1 = UI_H);
            BAND(.y0 = H, .y1 = UI_H, .dy0 = -PANEL_H, .clip0 = H, .clip1 = UI_H, .from_new = true);
        } else if ((from == CS_REST && to == CS_TRAY) || (from == CS_TRAY && to == CS_REST)) {
            /* the pill grows from its row, the page dims and moves up */
            bool open = to == CS_TRAY;
            const geom_t *gl = open ? &g0 : &g1;            /* the long list */
            int16_t d = (int16_t)(g0.list_b - g1.list_b);   /* > 0 opening */
            int16_t top = (int16_t)(open ? g1.bar_y : g0.bar_y);
            BAND(.y0 = 0, .y1 = H, .clip0 = 0, .clip1 = H, .veil0 = v0, .veil1 = v1, .from_new = !open);
            BAND(.y0 = H, .y1 = (int16_t)gl->list_b, .dy0 = open ? 0 : d, .dy1 = open ? -d : 0, .clip0 = H,
                 .clip1 = UI_H, .veil0 = v0, .veil1 = v1, .from_new = !open);
            BAND(.y0 = row_y, .y1 = UI_H, .clip0 = row_y, .clip1 = UI_H, .from_new = true);
            BAND(.y0 = top, .y1 = row_y, .dy0 = open ? (int16_t)d : 0, .dy1 = open ? 0 : (int16_t)-d, .clip0 = 0,
                 .clip1 = row_y, .from_new = open);
        } else if (to == CS_EMOJI || from == CS_EMOJI) {
            /* the palette's pill rises over the field like a sheet */
            bool open = to == CS_EMOJI;
            const geom_t *gs = open ? &g0 : &g1;            /* the state with the field */
            const geom_t *ge = open ? &g1 : &g0;            /* the palette */
            int16_t d = (int16_t)(gs->list_b - ge->list_b);
            int16_t rise = (int16_t)(UI_H - ge->bar_y);
            BAND(.y0 = 0, .y1 = H, .clip0 = 0, .clip1 = H, .veil0 = v0, .veil1 = v1, .from_new = !open);
            BAND(.y0 = H, .y1 = (int16_t)gs->list_b, .dy0 = open ? 0 : d, .dy1 = open ? -d : 0, .clip0 = H,
                 .clip1 = UI_H, .veil0 = v0, .veil1 = v1, .from_new = !open);
            BAND(.y0 = (int16_t)gs->list_b, .y1 = UI_H, .clip0 = 0, .clip1 = UI_H, .from_new = !open);
            BAND(.y0 = (int16_t)ge->bar_y, .y1 = UI_H, .dy0 = open ? rise : 0, .dy1 = open ? 0 : rise, .clip0 = 0,
                 .clip1 = UI_H, .from_new = open);
        } else {
            return 0;
        }
    }
#undef BAND
    if (to == CS_TRAY) {
        /* in one after the other: 80 ms, then 50 ms apart */
        for (int i = 0; i < 4; i++) {
            els[i] = c->tile[i];
            dl[i] = (uint16_t)(80 + 50 * i);
        }
        *n_els = 4;
    }
    return n;
}

static void cs_set(ui_page_t *p, cs_t to)
{
    conv_ctx_t *c = p->ctx;
    if (c->cs == to) return;
    if (to != CS_REST && !c->can_send) return;
    ui_band_t b[UI_BAND_MAX];
    lv_obj_t *els[4];
    uint16_t dl[4];
    int n_els = 0;
    int n = bands(c, c->cs, to, b, els, dl, &n_els);
    c->next = to;
    if (n > 0) ui_nav_slide(p, cs_apply, b, n, els, dl, NULL, n_els, SLIDE_MS);
    else cs_apply(p);
}

/* the sent message's row (in_slide); the field empties with it. It joins
 * the group at the list's end when that is an own one less than 5 minutes
 * old (the whole group then rises as one row: its height grows) */
static void send_build(ui_page_t *p)
{
    conv_ctx_t *c = p->ctx;
    empty_gone(c);
    int64_t now = (int64_t)time(NULL);
    lv_obj_t *cell = NULL;
    lv_obj_t *row = message(c, c->send_text, true, now, UI_BUB_ST_PENDING, 0, NULL, c->send_x, &cell);
    group_close(c);
    if (cell) {
        bool cut = s_cell_cut;
        ui_msg_menu_attach_new(cell, c->idx, c->send_text, now);
        if (cut) ui_msg_menu_set_cut(cell);
    }
    for (int i = 0; i < TRACK_MAX; i++) {
        if (!c->track[i].seq) {
            c->track[i].seq = c->send_seq;
            c->track[i].grp = row;
            c->track[i].ts = now;
            break;
        }
    }
    if (c->send_clear) lv_textarea_set_text(c->ta, "");
    scroll_bottom(c);
    in_add(c, row, true);
}

#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
bool ui_conv_test_remove(int where, bool pic)
{
    ui_page_t *p = ui_nav_top();
    if (!p || p->def != &ui_pg_conv) return false;
    conv_ctx_t *c = p->ctx;
    lv_area_t la;
    lv_obj_update_layout(c->list);
    lv_obj_get_coords(c->list, &la);
    lv_obj_t *vis[64];
    int n = 0;
    for (int32_t i = 0; i < (int32_t)lv_obj_get_child_count(c->list) && n < 64; i++) {
        lv_obj_t *o = lv_obj_get_child(c->list, i);
        void *k = lv_obj_get_user_data(o);
        bool is_pic = k == ROW_FILE, is_msg = k == ROW_MSG || k == ROW_MSG_OUT;
        if (pic ? !is_pic : !is_msg) continue;
        lv_area_t a;
        lv_obj_get_coords(o, &a);
        if (a.y1 >= la.y1 && a.y2 <= la.y2) vis[n++] = o;     /* wholly in view */
    }
    if (!n) return false;
    lv_obj_t *row = vis[where <= 0 ? 0 : where == 1 ? n / 2 : n - 1];
    lv_area_t a;
    lv_obj_get_coords(row, &a);
    ESP_LOGI(TAG, "test: the %s %s of %d visible goes (rows %ld..%ld)", where <= 0 ? "top" : where == 1 ? "middle" : "bottom",
             pic ? "attachment" : "message", n, (long)a.y1, (long)a.y2);
    ui_conv_remove_row(row);
    return true;
}

static const char *s_test_text;
static bool s_test_out;
static int s_test_ago;
static lv_obj_t *s_test_row;        /* the last test message's block (msgst) */

static void test_row_gone(lv_event_t *e)
{
    if (s_test_row == lv_event_get_target_obj(e)) s_test_row = NULL;
}

static void test_build(ui_page_t *p)
{
    conv_ctx_t *c = p->ctx;
    empty_gone(c);
    lv_obj_t *cell = NULL;
    int64_t now = (int64_t)time(NULL) - s_test_ago;
    lv_obj_t *row = message(c, s_test_text, s_test_out, now, s_test_out ? UI_BUB_ST_PENDING : UI_BUB_ST_NONE, 0, NULL,
                            NULL, &cell);
    group_close(c);
    if (cell) {
        bool cut = s_cell_cut;
        ui_msg_menu_attach_new(cell, c->idx, s_test_text, now);
        if (cut) ui_msg_menu_set_cut(cell);
    }
    scroll_bottom(c);
    in_add(c, row, s_test_out);
    s_test_row = row;
    if (row) lv_obj_add_event_cb(row, test_row_gone, LV_EVENT_DELETE, NULL);
}

/* tests (Phone 24c): the last test message of the open conversation takes a state (1 sending .. 4 failed) */
bool ui_conv_test_status(int st)
{
    if (!s_test_row || st < UI_BUB_ST_PENDING || st > UI_BUB_ST_FAILED) return false;
    ui_bub_set_status(s_test_row, (ui_bub_st_t)st);
    return true;
}

bool ui_conv_test_in(const char *text, bool out)
{
    return ui_conv_test_in_ago(text, out, 0);
}

bool ui_conv_test_in_ago(const char *text, bool out, int ago)
{
    ui_page_t *p = ui_nav_top();
    if (!p || p->def != &ui_pg_conv || !text) return false;
    s_test_text = text;
    s_test_out = out;
    s_test_ago = ago;
    empty_gone(p->ctx);         /* before the page as it was is taken */
    in_slide(p, test_build);
    return true;
}

/* Phone 19h: parts of the open conversation left out, to measure what a
 * scroll frame costs per part (restored with mask 0) */
static lv_style_t s_parts_style;
static bool s_parts_style_ok;

static void parts_walk(lv_obj_t *o, int mask, int *n)
{
    uint32_t cnt = lv_obj_get_child_count(o);
    for (uint32_t i = 0; i < cnt; i++) {
        lv_obj_t *ch = lv_obj_get_child(o, (int32_t)i);
        bool img = lv_obj_check_type(ch, &lv_image_class);
        bool lbl = lv_obj_check_type(ch, &lv_label_class) || lv_obj_check_type(ch, &lv_spangroup_class);
        if (img) {
            if (mask & UI_CONV_PART_PICS) lv_obj_add_flag(ch, LV_OBJ_FLAG_HIDDEN);
            else lv_obj_remove_flag(ch, LV_OBJ_FLAG_HIDDEN);
            (*n)++;
        } else if (lbl) {
            if (mask & UI_CONV_PART_TEXT) lv_obj_add_flag(ch, LV_OBJ_FLAG_HIDDEN);
            else lv_obj_remove_flag(ch, LV_OBJ_FLAG_HIDDEN);
            (*n)++;
        } else {
            lv_obj_remove_style(ch, &s_parts_style, 0);
            if (mask & UI_CONV_PART_BUBBLES) lv_obj_add_style(ch, &s_parts_style, 0);
            parts_walk(ch, mask, n);
        }
    }
}

bool ui_conv_test_parts(int mask)
{
    ui_page_t *p = ui_nav_top();
    if (!p || p->def != &ui_pg_conv) return false;
    conv_ctx_t *c = p->ctx;
    if (!s_parts_style_ok) {
        lv_style_init(&s_parts_style);
        lv_style_set_bg_opa(&s_parts_style, LV_OPA_TRANSP);
        lv_style_set_bg_image_opa(&s_parts_style, LV_OPA_TRANSP);
        lv_style_set_border_width(&s_parts_style, 0);
        lv_style_set_shadow_width(&s_parts_style, 0);
        lv_style_set_outline_width(&s_parts_style, 0);
        s_parts_style_ok = true;
    }
    if (c->sky) {
        if (mask & UI_CONV_PART_SKY) lv_obj_add_flag(c->sky, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_remove_flag(c->sky, LV_OBJ_FLAG_HIDDEN);
    }
    int n = 0;
    parts_walk(c->list, mask, &n);
    lv_obj_invalidate(p->root);
    ESP_LOGI(TAG, "parts: mask %d (sky %s, pictures %s, text %s, bubbles %s), %d objects", mask,
             (mask & UI_CONV_PART_SKY) ? "off" : "on", (mask & UI_CONV_PART_PICS) ? "off" : "on",
             (mask & UI_CONV_PART_TEXT) ? "off" : "on", (mask & UI_CONV_PART_BUBBLES) ? "off" : "on", n);
    return true;
}
#endif

/* t is sent and rises out of the field (clear: the field's text, it
 * empties); false: not sent */
static void mode_clear(ui_page_t *p);

/* t is sent and rises out of the field (clear: the field's text, it
 * empties, and a reply written there quotes its message); false: not sent */
static bool send_now(ui_page_t *p, const char *t, bool clear)
{
    conv_ctx_t *c = p->ctx;
    if (!t || !t[0] || !c->can_send) return false;
    if (simplego_core_text_cost(t) > SEND_MAX_BYTES) {
        ui_toast(ui_str(S_MSG_TOO_LONG));
        return false;
    }
    bool reply = clear && c->mode == MODE_REPLY && c->mode_id[0];
    uint32_t seq = ++s_seq;
    int rc = simplego_core_send_msg(-1, t, seq, reply ? c->mode_id : NULL, false);
    if (rc != SG_SEND_OK) {
        ui_toast(ui_str(rc == SG_SEND_E_TOO_LONG ? S_MSG_TOO_LONG : S_ST_FAILED));
        return false;
    }
    /* the quote for the new bubble: the line (and its copy) goes before
     * the page is taken */
    char q[HISTORY_QUOTE_MAX] = "";
    if (reply && c->mode_quote) memcpy(q, c->mode_quote, sizeof(q));
    bubble_x_t x = { .quote = reply ? q : NULL, .quote_mine = c->mode_mine };
    c->send_text = t;
    c->send_seq = seq;
    c->send_clear = clear;
    c->send_x = reply ? &x : NULL;
    if (reply) mode_clear(p);
    empty_gone(p->ctx);         /* before the page as it was is taken */
    in_slide(p, send_build);
    c->send_text = NULL;
    c->send_x = NULL;
    memset(q, 0, sizeof(q));
    return true;
}

/* ---- Phone 23b: the line over the field (a reply, an edit) ---- */

static void act_note(conv_ctx_t *c, uint32_t seq)
{
    c->act_seq[c->act_n++ % ACT_SEQ_MAX] = seq;
}

uint32_t ui_conv_act_seq(ui_page_t *p)
{
    conv_ctx_t *c = p->ctx;
    uint32_t seq = ++s_seq;
    act_note(c, seq);
    return seq;
}

static void strip_x_tapped(lv_event_t *e)
{
    ui_page_t *p = lv_event_get_user_data(e);
    if (ui_nav_busy()) return;
    conv_ctx_t *c = p->ctx;
    bool edit = c->mode == MODE_EDIT;
    mode_clear(p);
    if (edit) lv_textarea_set_text(c->ta, "");
}

static void strip_new(ui_page_t *p)
{
    conv_ctx_t *c = p->ctx;
    lv_obj_t *st = ui_box(p->root);
    c->strip = st;
    lv_obj_set_ignore_layout(st, true);
    lv_obj_set_size(st, UI_W, STRIP_H);
    lv_obj_set_pos(st, 0, 0);
    lv_obj_set_style_bg_color(st, UI_COL(0x141416), 0);
    lv_obj_set_style_bg_opa(st, LV_OPA_COVER, 0);
    lv_obj_set_style_border_side(st, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_border_width(st, 1, 0);
    lv_obj_set_style_border_color(st, UI_COL(UI_C_LINE), 0);
    lv_obj_set_style_pad_left(st, 16, 0);
    lv_obj_set_style_pad_right(st, 6, 0);
    lv_obj_set_style_pad_column(st, 12, 0);
    lv_obj_set_flex_flow(st, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(st, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_clickable(st, true);             /* a press on it is not the list's */
    lv_obj_t *bar = ui_box(st);
    lv_obj_set_size(bar, 3, 36);
    lv_obj_set_style_radius(bar, 2, 0);
    lv_obj_set_style_bg_color(bar, UI_COL(UI_C_ACC), 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    lv_obj_t *col = ui_box(st);
    lv_obj_set_flex_grow(col, 1);
    lv_obj_set_height(col, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col, 2, 0);
    c->strip_title = ui_label(col, UI_F_CAPTION, UI_C_ACC, 16, "");
    lv_obj_set_width(c->strip_title, lv_pct(100));
    ui_label_one_line(c->strip_title);
    c->strip_text = ui_label(col, ui_emoji_font(UI_F_SMALL), UI_C_TEXT_SECONDARY, 16, "");
    lv_obj_set_width(c->strip_text, lv_pct(100));
    ui_label_one_line(c->strip_text);
    lv_obj_t *x = ui_box(st);
    lv_obj_set_size(x, 44, 44);
    lv_obj_set_clickable(x, true);
    lv_obj_set_style_radius(x, 22, 0);
    lv_obj_set_style_bg_color(x, UI_COL(UI_C_SURFACE), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(x, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_obj_add_event_cb(x, strip_x_tapped, LV_EVENT_CLICKED, p);
    lv_obj_t *xi = lv_image_create(x);
    lv_image_set_src(xi, &ui_img_x_22);
    lv_obj_center(xi);
    ui_a11y_name(x, ui_str(S_CANCEL));
}

static void mode_clear(ui_page_t *p)
{
    conv_ctx_t *c = p->ctx;
    c->mode = MODE_NONE;
    c->mode_id[0] = '\0';
    if (c->mode_quote) memset(c->mode_quote, 0, HISTORY_QUOTE_MAX);
    if (c->strip_text) lv_label_set_text(c->strip_text, "");
    lay_out(p);
}

/* the line shows whom the field answers or that it edits; text: the
 * message's words (cut to one line) */
static bool mode_set(ui_page_t *p, conv_mode_t mode, const char *id, const char *text, bool mine)
{
    conv_ctx_t *c = p->ctx;
    if (!c->can_send || !id || !id[0] || strlen(id) >= sizeof(c->mode_id)) return false;
    if (!c->mode_quote) c->mode_quote = heap_caps_calloc(1, HISTORY_QUOTE_MAX, MALLOC_CAP_SPIRAM);
    if (!c->mode_quote) return false;
    if (!c->strip) strip_new(p);
    c->mode = mode;
    c->mode_mine = mine;
    memcpy(c->mode_id, id, strlen(id) + 1);
    /* the quote as the history keeps it: one line, cut at a character */
    size_t n = strlen(text ? text : "");
    if (n > HISTORY_QUOTE_MAX - 1) {
        n = HISTORY_QUOTE_MAX - 1;
        while (n && ((uint8_t)text[n] & 0xC0) == 0x80) n--;
    }
    memset(c->mode_quote, 0, HISTORY_QUOTE_MAX);
    for (size_t i = 0; i < n; i++) c->mode_quote[i] = (uint8_t)text[i] < 0x20 ? ' ' : text[i];
    char t[64];
    if (mode == MODE_REPLY) snprintf(t, sizeof(t), ui_str(S_REPLY_TO), mine ? ui_str(S_YOU) : c->name);
    else snprintf(t, sizeof(t), "%s", ui_str(S_EDITING));
    lv_label_set_text(c->strip_title, t);
    char *disp = ui_emoji_display_dup(c->mode_quote);
    lv_label_set_text(c->strip_text, disp ? disp : c->mode_quote);
    if (disp) lv_free(disp);
    lay_out(p);
    scroll_bottom(c);
    return true;
}

void ui_conv_reply(ui_page_t *p, const char *id, const char *text, bool mine)
{
    conv_ctx_t *c = p->ctx;
    if (c->mode == MODE_EDIT) lv_textarea_set_text(c->ta, "");
    if (!mode_set(p, MODE_REPLY, id, text, mine)) return;
    cs_set(p, CS_KB);
}

void ui_conv_edit(ui_page_t *p, const char *id, const char *text)
{
    conv_ctx_t *c = p->ctx;
    if (!mode_set(p, MODE_EDIT, id, text, true)) return;
    char *disp = ui_emoji_display_dup(text);
    lv_textarea_set_text(c->ta, disp ? disp : text);
    if (disp) lv_free(disp);
    cs_set(p, CS_KB);
}

/* the field's text replaces the edited message's */
static void edit_send(ui_page_t *p, const char *t)
{
    conv_ctx_t *c = p->ctx;
    uint32_t seq = ++s_seq;
    if (!sg_msg_edit(c->idx, c->mode_id, t, seq)) {
        ui_toast(ui_str(simplego_core_text_cost(t) > SEND_MAX_BYTES ? S_MSG_TOO_LONG : S_ST_FAILED));
        return;
    }
    act_note(c, seq);
    lv_textarea_set_text(c->ta, "");
    mode_clear(p);
}

static void send_field(ui_page_t *p)
{
    conv_ctx_t *c = p->ctx;
    if (!has_text(c)) return;
    const char *disp = lv_textarea_get_text(c->ta);
    /* Phone 27: over the limit the text stays in the field, as typed */
    if (field_cost(disp) > SEND_MAX_BYTES) {
        ui_toast(ui_str(S_MSG_TOO_LONG));
        return;
    }
    size_t n = ui_emoji_expand(disp, NULL, 0) + 1;
    char *t = heap_caps_malloc(n, MALLOC_CAP_SPIRAM);
    if (!t) {
        ui_toast(ui_str(S_ST_FAILED));
        return;
    }
    ui_emoji_expand(disp, t, n);
    if (t[0]) {
        if (c->mode == MODE_EDIT) edit_send(p, t);
        else send_now(p, t, true);
    }
    memset(t, 0, n);
    heap_caps_free(t);
}

static void ta_changed(lv_event_t *e)
{
    ui_page_t *p = lv_event_get_user_data(e);
    /* Phone 27: nothing typed is taken away; the counter shows the limit
     * (as sent: an emoji counts its sequence) and GO refuses past it */
    field_measure(p);
    look_update(p);
}

static void field_tapped(lv_event_t *e)
{
    ui_page_t *p = lv_event_get_user_data(e);
    conv_ctx_t *c = p->ctx;
    if (c->can_send && c->cs != CS_KB) cs_set(p, CS_KB);
}

/* Phone 17c (EmojiField): the smiley at the field's start opens the
 * palette, also with an empty field and no keyboard; in the palette it
 * goes back to the keyboard */
static void smiley_tapped(lv_event_t *e)
{
    ui_page_t *p = lv_event_get_user_data(e);
    conv_ctx_t *c = p->ctx;
    if (!c->can_send || ui_nav_busy()) return;
    if (c->cs == CS_EMOJI) cs_set(p, CS_KB);
    else if (ui_emoji_count() > 0) cs_set(p, CS_EMOJI);
}

/* a 44 x 44 place for the smiley (26 px, the accent) */
static void smiley_new(ui_page_t *p, lv_obj_t *parent)
{
    lv_obj_t *b = ui_box(parent);
    lv_obj_set_size(b, 44, 44);
    lv_obj_set_style_radius(b, 22, 0);
    lv_obj_set_clickable(b, true);
    lv_obj_set_ext_click_area(b, 6);
    lv_obj_t *i = lv_image_create(b);
    lv_image_set_src(i, &ui_img_field_smiley);
    lv_obj_center(i);
    lv_obj_add_event_cb(b, smiley_tapped, LV_EVENT_CLICKED, p);
}

static void list_tapped(lv_event_t *e)
{
    ui_page_t *p = lv_event_get_user_data(e);
    ui_bub_quick_close();
    cs_set(p, CS_REST);
}

/* ---- the attachment tiles ---- */

static void tile_note(lv_event_t *e)
{
    ui_toast(ui_str((ui_str_t)(intptr_t)lv_event_get_user_data(e)));
}

/* One-time link: an invitation for a new contact (the Link screen's
 * backend), sent into this chat once the core has made it */
static void tile_link(lv_event_t *e)
{
    ui_page_t *p = lv_event_get_user_data(e);
    conv_ctx_t *c = p->ctx;
    int64_t now = esp_timer_get_time();
    if (!c->can_send || (c->link_wait && now - c->link_t0 < 30000000LL)) return;
    if (ui_net_state() != UI_NET_CONNECTED) {
        ui_toast(ui_str(S_LINK_OFFLINE));
        return;
    }
    char name[32];
    ui_contact_name_new(name, sizeof(name));
    if (smp_request_add_contact(name) != 0) {
        ui_toast(ui_str(S_LINK_NOT_CREATED));
        return;
    }
    p4_mem_state(P4_MEM_INVITATION);
    c->link_wait = true;
    c->link_t0 = now;
    ui_toast(ui_str(S_LINK_MAKING));
    cs_set(p, CS_REST);
}

/* Phone 18f: the vault's files for this contact (Gallery: Photos, File: All) */
static void tile_pick(lv_event_t *e)
{
    ui_page_t *p = lv_event_get_user_data(e);
    conv_ctx_t *c = p->ctx;
    if (!c->can_send || ui_nav_busy()) return;
    if (!sg_files_ready()) {
        ui_toast(ui_str(S_FILE_NO_CARD));
        return;
    }
    int tab = lv_event_get_current_target_obj(e) == c->tile[0] ? 0 : 3;
    cs_set(p, CS_REST);
    /* Phone 37: what is sent comes from the Vault */
    if (!ui_app_active(UI_APP_VAULT)) {
        ui_toast(ui_str(S_NEED_VAULT));
        return;
    }
    ui_nav_push(&ui_pg_pick, (intptr_t)(c->idx | (tab << 8)), UI_TR_PUSH);
}

static lv_obj_t *tile_new(lv_obj_t *row, const lv_image_dsc_t *img, ui_str_t label)
{
    /* flex 1, 112 high, padding 12 4 0, radius 18, #1F1F23, gap 7 */
    lv_obj_t *t = ui_box(row);
    lv_obj_set_height(t, TILE_H);
    lv_obj_set_flex_grow(t, 1);
    lv_obj_set_style_pad_top(t, 12, 0);
    lv_obj_set_style_pad_hor(t, 4, 0);
    lv_obj_set_style_radius(t, 18, 0);
    lv_obj_set_style_bg_color(t, UI_COL(0x1F1F23), 0);
    lv_obj_set_style_bg_opa(t, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(t, UI_COL(0x2A2A2E), LV_STATE_PRESSED);
    lv_obj_set_flex_flow(t, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(t, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(t, 7, 0);
    lv_obj_set_clickable(t, true);
    ui_overflow(t, 16);
    ui_icon(t, img, 46);
    lv_obj_t *l = ui_label_center(t, &ui_font_inter_500_14, 0xEDEDEF, 16, lv_pct(100), ui_str(label));
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
    return t;
}

/* the four tiles in a row of parent (left, right and top inset) */
static void tiles_build(ui_page_t *p, lv_obj_t *parent, int32_t inset, int32_t top)
{
    conv_ctx_t *c = p->ctx;
    c->tiles = ui_box(parent);
    lv_obj_set_pos(c->tiles, inset, top);
    lv_obj_set_size(c->tiles, lv_obj_get_style_width(parent, 0) - 2 * inset, TILE_H);
    lv_obj_set_flex_flow(c->tiles, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(c->tiles, 8, 0);
    ui_overflow(c->tiles, 16);
    c->tile[0] = tile_new(c->tiles, &ui_img_lr_gallery_46, S_TILE_GALLERY);
    c->tile[1] = tile_new(c->tiles, &ui_img_lr_camera_46, S_TILE_CAMERA);
    c->tile[2] = tile_new(c->tiles, &ui_img_lr_file_46, S_TILE_FILE);
    c->tile[3] = tile_new(c->tiles, &ui_img_lr_link_46, S_TILE_LINK);
    /* Phone 18f: Gallery opens the picker on Photos, File on All; the
     * camera keeps its note until it works */
    lv_obj_add_event_cb(c->tile[0], tile_pick, LV_EVENT_CLICKED, p);
    lv_obj_add_event_cb(c->tile[1], tile_note, LV_EVENT_CLICKED, (void *)(intptr_t)S_NOTE_CAMERA);
    lv_obj_add_event_cb(c->tile[2], tile_pick, LV_EVENT_CLICKED, p);
    lv_obj_add_event_cb(c->tile[3], tile_link, LV_EVENT_CLICKED, p);
}

/* ---- GO ---- */

void ui_conv_go(ui_page_t *p, ui_go_gesture_t g)
{
    if (!p || p->def != &ui_pg_conv) return;
    conv_ctx_t *c = p->ctx;
    /* a message's menu or the selection: GO puts it away, nothing is sent */
    if (ui_msg_menu_shows()) {
        if (g == UI_GO_TAP) ui_msg_menu_escape();
        return;
    }
    if (!c->can_send) return;
    bool text = has_text(c);
    if (g == UI_GO_TAP) {
        if (c->cs == CS_EMOJI) cs_set(p, CS_KB);           /* back to the keyboard */
        else if (text) send_field(p);
        else cs_set(p, c->cs == CS_TRAY ? CS_REST : CS_TRAY);
    } else if (g == UI_GO_HOLD) {
        if (!text) ui_toast(ui_str(S_NOTE_VOICE));
        else if (ui_emoji_count() > 0) cs_set(p, c->cs == CS_EMOJI ? CS_KB : CS_EMOJI);
    }
}

/* GO 52 in the field: a tap (after DOUBLE_MS without a second one), a
 * hold of 420 ms, the double tap that locks */
static void go52_tap_cb(lv_timer_t *t)
{
    ui_page_t *p = lv_timer_get_user_data(t);
    conv_ctx_t *c = p->ctx;
    lv_timer_pause(t);
    if (!c->go_last_tap) return;
    c->go_last_tap = 0;
    if (!ui_nav_busy()) ui_conv_go(p, UI_GO_TAP);
}

static void go52_hold_cb(lv_timer_t *t)
{
    ui_page_t *p = lv_timer_get_user_data(t);
    conv_ctx_t *c = p->ctx;
    lv_timer_pause(t);
    c->go_held = true;
    c->go_last_tap = 0;
    lv_timer_pause(c->go_tap);
    if (!ui_nav_busy()) ui_conv_go(p, UI_GO_HOLD);
}

static void go52_event(lv_event_t *e)
{
    ui_page_t *p = lv_event_get_user_data(e);
    conv_ctx_t *c = p->ctx;
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_PRESSED) {
        c->go_held = false;
        lv_obj_set_style_transform_scale(c->go52_img, 240, 0);
        lv_timer_set_period(c->go_hold, ui_ms(GO52_HOLD_MS));
        lv_timer_reset(c->go_hold);
        lv_timer_resume(c->go_hold);
    } else if (code == LV_EVENT_PRESS_LOST) {
        lv_timer_pause(c->go_hold);
        lv_obj_remove_local_style_prop(c->go52_img, LV_STYLE_TRANSFORM_SCALE_X, 0);
        lv_obj_remove_local_style_prop(c->go52_img, LV_STYLE_TRANSFORM_SCALE_Y, 0);
    } else if (code == LV_EVENT_RELEASED) {
        lv_timer_pause(c->go_hold);
        lv_obj_remove_local_style_prop(c->go52_img, LV_STYLE_TRANSFORM_SCALE_X, 0);
        lv_obj_remove_local_style_prop(c->go52_img, LV_STYLE_TRANSFORM_SCALE_Y, 0);
        if (c->go_held) return;
        int64_t now = esp_timer_get_time();
        if (c->go_last_tap && now - c->go_last_tap < (int64_t)ui_ms(GO52_DOUBLE_MS) * 1000) {
            c->go_last_tap = 0;
            lv_timer_pause(c->go_tap);
            ui_go_gesture(UI_GO_DOUBLE, 0, 0);
            return;
        }
        c->go_last_tap = now;
        lv_timer_set_period(c->go_tap, ui_ms(GO52_DOUBLE_MS));
        lv_timer_reset(c->go_tap);
        lv_timer_resume(c->go_tap);
    }
}

/* ---- building the field ---- */

static void ta_new(ui_page_t *p, lv_obj_t *parent)
{
    conv_ctx_t *c = p->ctx;
    c->ta = lv_textarea_create(parent);
    lv_obj_remove_style_all(c->ta);
    lv_obj_set_flex_grow(c->ta, 1);
    lv_obj_set_height(c->ta, line_h(c));
    lv_textarea_set_placeholder_text(c->ta, ui_str(S_MESSAGE_HINT));
    lv_obj_set_style_text_font(c->ta, field_font(c), 0);
    lv_obj_set_style_text_color(c->ta, UI_COL(UI_C_TEXT), 0);
    lv_obj_set_style_text_color(c->ta, UI_COL(UI_C_TEXT_SECONDARY), LV_PART_TEXTAREA_PLACEHOLDER);
    lv_obj_set_style_border_side(c->ta, LV_BORDER_SIDE_LEFT, LV_PART_CURSOR);
    lv_obj_set_style_border_width(c->ta, 2, LV_PART_CURSOR);
    lv_obj_set_style_border_color(c->ta, UI_COL(UI_C_ACC), LV_PART_CURSOR);
    lv_obj_set_style_anim_duration(c->ta, 500, LV_PART_CURSOR);
    lv_obj_set_scrollbar_mode(c->ta, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_state(c->ta, LV_STATE_FOCUSED);
    lv_obj_add_event_cb(c->ta, field_tapped, LV_EVENT_CLICKED, p);
    lv_obj_add_event_cb(c->ta, field_held, LV_EVENT_LONG_PRESSED, p);
    lv_obj_add_event_cb(c->ta, ta_changed, LV_EVENT_VALUE_CHANGED, p);
}

static lv_obj_t *count_new(lv_obj_t *parent)
{
    lv_obj_t *l = ui_label(parent, UI_F_CAPTION, UI_C_TEXT_SECONDARY, 16, "");
    lv_obj_set_ignore_layout(l, true);
    lv_obj_set_hidden(l, true);
    return l;
}

/* main layout: the strip above the dock (bottom 104, 64 high, padding
 * 0 24, #141416, a line on top), the tiles' area above it */
static void field_main(ui_page_t *p)
{
    conv_ctx_t *c = p->ctx;
    c->tray = ui_box(p->root);
    lv_obj_set_size(c->tray, UI_W, TRAY_H);
    lv_obj_set_style_bg_color(c->tray, UI_COL(UI_C_BACKGROUND), 0);
    lv_obj_set_style_bg_opa(c->tray, LV_OPA_COVER, 0);
    lv_obj_set_style_border_side(c->tray, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_border_width(c->tray, 1, 0);
    lv_obj_set_style_border_color(c->tray, UI_COL(UI_C_LINE), 0);
    lv_obj_set_style_width(c->tray, UI_W, 0);
    ui_overflow(c->tray, 16);
    tiles_build(p, c->tray, 12, 12);

    c->field = ui_box(p->root);
    lv_obj_set_size(c->field, UI_W, FIELD_H);
    lv_obj_set_style_bg_color(c->field, UI_COL(0x141416), 0);
    lv_obj_set_style_bg_opa(c->field, LV_OPA_COVER, 0);
    lv_obj_set_style_border_side(c->field, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_border_width(c->field, 1, 0);
    lv_obj_set_style_border_color(c->field, UI_COL(UI_C_LINE), 0);
    /* Phone 17c (EmojiField): padding 0 24 0 12, the smiley, 10 px, the text */
    lv_obj_set_style_pad_left(c->field, 12, 0);
    lv_obj_set_style_pad_right(c->field, 24, 0);
    lv_obj_set_style_pad_column(c->field, 10, 0);
    lv_obj_set_flex_flow(c->field, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(c->field, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_clickable(c->field, true);
    lv_obj_add_event_cb(c->field, field_tapped, LV_EVENT_CLICKED, p);
    smiley_new(p, c->field);
    ta_new(p, c->field);
    c->count = count_new(c->field);
    lv_obj_align(c->count, LV_ALIGN_TOP_RIGHT, 14, 4);
}

/* GO in the field: the bar (#0A0A0B, a line on top) holds the pill (16
 * in, radius 30, #18181B) with its row (padding 0 4 0 22) at the bottom:
 * the text and GO 52; the tiles at the pill's top (10 in). Over the page
 * a dim (rgba(5,5,6,.6)) while the tiles or the palette show. */
static void field_alt(ui_page_t *p)
{
    conv_ctx_t *c = p->ctx;
    c->dim = ui_box(p->root);
    lv_obj_set_size(c->dim, UI_W, UI_H);
    lv_obj_set_style_bg_color(c->dim, UI_COL(UI_C_DIM), 0);
    lv_obj_set_style_bg_opa(c->dim, DIM_OPA, 0);
    lv_obj_set_clickable(c->dim, true);
    lv_obj_add_event_cb(c->dim, list_tapped, LV_EVENT_CLICKED, p);

    c->bar = ui_box(p->root);
    lv_obj_set_size(c->bar, UI_W, PILL_H + 2 * BAR_M);
    /* Phone 33: the bar stands in the Dock's place and takes its ground */
    lv_obj_set_style_bg_color(c->bar, UI_COL(UI_BG_DOCK_GROUND), 0);
    lv_obj_set_style_bg_opa(c->bar, LV_OPA_COVER, 0);
    lv_obj_set_style_border_side(c->bar, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_border_width(c->bar, 1, 0);
    lv_obj_set_style_border_color(c->bar, UI_COL(UI_C_LINE), 0);
    lv_obj_set_clickable(c->bar, true);         /* a press on it is not the list's */

    c->pill = ui_box(c->bar);
    lv_obj_set_pos(c->pill, BAR_M, BAR_M);
    lv_obj_set_size(c->pill, UI_W - 2 * BAR_M, PILL_H);
    lv_obj_set_style_width(c->pill, UI_W - 2 * BAR_M, 0);
    lv_obj_set_style_radius(c->pill, 30, 0);
    lv_obj_set_style_bg_color(c->pill, UI_COL(0x18181B), 0);
    lv_obj_set_style_bg_opa(c->pill, LV_OPA_COVER, 0);
    lv_obj_set_style_clip_corner(c->pill, true, 0);
    tiles_build(p, c->pill, 10, 10);

    c->row = ui_box(c->pill);
    lv_obj_set_size(c->row, lv_pct(100), PILL_H);
    lv_obj_align(c->row, LV_ALIGN_BOTTOM_LEFT, 0, 0);
    /* Phone 17c: the smiley first (8 in, as GO 52 sits 4 in with its
     * larger disc), then the text */
    lv_obj_set_style_pad_left(c->row, 8, 0);
    lv_obj_set_style_pad_right(c->row, 4, 0);
    lv_obj_set_flex_flow(c->row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(c->row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_END);
    lv_obj_set_style_pad_column(c->row, 8, 0);
    lv_obj_set_clickable(c->row, true);
    lv_obj_add_event_cb(c->row, field_tapped, LV_EVENT_CLICKED, p);
    ui_overflow(c->row, 28);
    smiley_new(p, c->row);
    ta_new(p, c->row);
    lv_obj_set_style_align(c->ta, LV_ALIGN_LEFT_MID, 0);
    c->count = count_new(c->row);
    lv_obj_align(c->count, LV_ALIGN_TOP_RIGHT, -60, 4);

    /* GO 52 at the row's bottom (4 px in): its looks are images with
     * their glow (108 x 108) */
    c->go52 = ui_box(c->row);
    lv_obj_set_size(c->go52, 52, 52);
    lv_obj_set_style_margin_bottom(c->go52, 4, 0);
    lv_obj_set_clickable(c->go52, true);
    lv_obj_set_ext_click_area(c->go52, 8);
    ui_overflow(c->go52, 28);
    c->go52_img = lv_image_create(c->go52);
    lv_image_set_src(c->go52_img, &ui_img_go52_rest);
    lv_obj_center(c->go52_img);
    lv_obj_set_clickable(c->go52_img, false);
    lv_obj_set_style_transform_pivot_x(c->go52_img, lv_pct(50), 0);
    lv_obj_set_style_transform_pivot_y(c->go52_img, lv_pct(50), 0);
    lv_obj_add_event_cb(c->go52, go52_event, LV_EVENT_PRESSED, p);
    lv_obj_add_event_cb(c->go52, go52_event, LV_EVENT_RELEASED, p);
    lv_obj_add_event_cb(c->go52, go52_event, LV_EVENT_PRESS_LOST, p);
    c->go_hold = lv_timer_create(go52_hold_cb, GO52_HOLD_MS, p);
    lv_timer_pause(c->go_hold);
    c->go_tap = lv_timer_create(go52_tap_cb, GO52_DOUBLE_MS, p);
    lv_timer_pause(c->go_tap);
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
    cs_set(p, CS_REST);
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

/* Phone 18f: the conversation's bubbles back in the picture cache (the
 * picker used it for its own rows) */
void ui_conv_bcache_view(void)
{
    ui_page_t *p = ui_nav_find(&ui_pg_conv);
    if (!p) {
        ui_bcache_view(NULL);
        return;
    }
    conv_ctx_t *c = p->ctx;
    ui_bcache_view(c->list);
}

static void contact_tapped(lv_event_t *e)
{
    ui_page_t *p = lv_event_get_user_data(e);
    conv_ctx_t *c = p->ctx;
    if (ui_nav_busy()) return;
    cs_set(p, CS_REST);
    ui_nav_push(&ui_pg_contact, c->idx, UI_TR_PUSH);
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

    /* Phone 17: GO in the dock (main layout) or in the field (no dock) */
    c->alt = ui_go_in_field();
    p->go = c->alt ? UI_GO_OFF : UI_GO_CHAT;
    c->lines = 1;
    c->cs = c->next = CS_REST;
    ui_bub_on_quote(quote_go);

    /* messages: top 76, down to the field; the groups hold their own sides
     * (10 u), 5 u between them (Phone 24) */
    c->list = ui_box(p->root);
    lv_obj_set_pos(c->list, 0, HEAD_H);
    lv_obj_set_size(c->list, UI_W, UI_H - HEAD_H - DOCK_H - FIELD_H);
    lv_obj_set_style_pad_top(c->list, 14, 0);
    lv_obj_set_style_pad_hor(c->list, 0, 0);
    lv_obj_set_style_pad_bottom(c->list, 0, 0);
    lv_obj_set_flex_flow(c->list, LV_FLEX_FLOW_COLUMN);
    ui_bcache_view(c->list);
    p4_files_slots_open();              /* Phone 19u: the bubble pictures' places, taken by the first */
    lv_obj_set_style_pad_row(c->list, 5, 0);
    ui_scroll_ver(c->list);
    lv_obj_add_event_cb(c->list, list_tapped, LV_EVENT_CLICKED, p);
    clear_list(c);
    /* Phone 17b: the chat background behind the messages, as tall as the
     * list can grow; redrawn only where the list shows it (the field, the
     * keyboard and the header are opaque above it) */
    c->sky = ui_bg_chat(p->root, HEAD_H, (c->alt ? UI_H : UI_H - DOCK_H) - HEAD_H, c->list);

    /* header (Phone 17b, ConvSky): 76 px, gap 14, 16 right (the menu's
     * button); the addendum: Back at the left (its chevron where the old
     * one was), then the avatar and the name */
    lv_obj_t *hd = ui_box(p->root);
    lv_obj_set_size(hd, UI_W, HEAD_H);
    lv_obj_set_style_bg_color(hd, UI_COL(UI_C_BACKGROUND), 0);
    lv_obj_set_style_bg_opa(hd, LV_OPA_COVER, 0);
    lv_obj_set_style_border_side(hd, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_width(hd, 1, 0);
    lv_obj_set_style_border_color(hd, UI_COL(UI_C_LINE), 0);
    lv_obj_set_style_pad_left(hd, 10, 0);
    lv_obj_set_style_pad_right(hd, 16, 0);
    lv_obj_set_flex_flow(hd, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(hd, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(hd, 14, 0);
    lv_obj_t *bk = ui_back_button(hd, back, NULL);
    lv_obj_set_style_margin_right(bk, -12, 0);      /* the glow's margin */
    lv_obj_t *av = ui_initial(hd, name, 38, &ui_font_sg_600_15);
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
    /* Phone 18f: the initial and the name open the contact's page */
    lv_obj_set_clickable(av, true);
    lv_obj_set_clickable(col, true);
    lv_obj_add_event_cb(av, contact_tapped, LV_EVENT_CLICKED, p);
    lv_obj_add_event_cb(col, contact_tapped, LV_EVENT_CLICKED, p);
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

    if (c->alt) field_alt(p);
    else field_main(p);
    lay_out(p);

    c->reload = lv_timer_create(reload_cb, 250, p);
    c->files = lv_timer_create(files_cb, 100, p);
    lv_timer_pause(c->reload);
    state_note(c);
    smp_set_active_contact(c->idx);
    smp_request_load_history(c->idx);
}

static void conv_destroy(ui_page_t *p)
{
    conv_ctx_t *c = p->ctx;
    ui_msg_menu_drop();
    ui_bub_drop();
    ui_bcache_view(NULL);               /* Phone 19i: every bubble picture freed and zeroed */
    p4_files_slots_close();             /* Phone 19u: their places given back once the pictures went */
    if (c->reload) lv_timer_delete(c->reload);
    c->reload = NULL;
    if (c->files) lv_timer_delete(c->files);
    c->files = NULL;
    if (c->go_hold) lv_timer_delete(c->go_hold);
    if (c->go_tap) lv_timer_delete(c->go_tap);
    c->go_hold = c->go_tap = NULL;
    /* an invitation for the chat that was not made yet goes with it */
    if (c->link_wait) smp_abort_pending_contact();
    c->link_wait = false;
    if (c->join_sheet) smp_request_link_cancel();
    link_url_drop(c);
    memset(c->reveal, 0, sizeof(c->reveal));
    c->n_reveal = 0;
    if (c->mode_quote) {
        memset(c->mode_quote, 0, HISTORY_QUOTE_MAX);
        heap_caps_free(c->mode_quote);
        c->mode_quote = NULL;
    }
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
        /* Phone 19: on standby nothing is read (a reload marks it read):
         * the chat loads once it shows again */
        if (e->contact_idx == c->idx && !e->is_outgoing) {
            if (ui_lock_standby_on()) c->stale = true;
            else reload_soon(c);
        }
        break;
    case SG_EVT_MSG_EXPIRED:
        if (e->contact_idx == c->idx) expired(c, e->text);
        break;
    case SG_EVT_DELIVERY_STATUS: {
        bool found = false;
        /* Phone 23b: an edit, a deletion or a reaction that did not go */
        for (int i = 0; i < ACT_SEQ_MAX; i++) {
            if (!c->act_seq[i] || c->act_seq[i] != e->msg_seq) continue;
            c->act_seq[i] = 0;
            if (e->status == MSG_STATUS_FAILED && ui_nav_top() == p) ui_toast(ui_str(S_ACT_FAILED));
        }
        for (int i = 0; i < TRACK_MAX; i++) {
            track_t *t = &c->track[i];
            if (t->seq != e->msg_seq || !t->grp) continue;
            /* the bar's ticks tell the group's newest message */
            bool newest = true;
            for (int k = 0; k < TRACK_MAX; k++)
                if (c->track[k].grp == t->grp && c->track[k].seq > t->seq) newest = false;
            if (newest && lv_obj_is_valid(t->grp)) ui_bub_set_status(t->grp, st_live(e->status));
            found = true;
            /* stored by now: read again, the message gets its id (its menu
             * needs it for Delete) */
            if ((e->status == MSG_STATUS_SENT || e->status == MSG_STATUS_DELIVERED) && !ui_lock_standby_on() &&
                !ui_msg_menu_shows())
                reload_soon(c);
        }
        /* a reload since: the history has it with its state */
        if (!found && ui_nav_top() == p) {
            if (ui_lock_standby_on()) c->stale = true;
            else reload_soon(c);
        }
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
    case SG_EVT_SHOW_QR:
        if (c->link_wait) {
            c->link_wait = false;
            size_t n = strlen(e->text);
            if (n > 0 && n <= SEND_MAX_BYTES) {
                send_now(p, e->text, false);
            } else {
                ui_toast(ui_str(S_ST_FAILED));
                smp_abort_pending_contact();
            }
        }
        break;
    case SG_EVT_LINK_DONE:
        if (ui_nav_top() == p) ui_toast(ui_str(S_JOIN_SENT));
        break;
    default:
        break;
    }
}

static bool conv_back(ui_page_t *p)
{
    (void)p;
    return ui_msg_menu_escape();
}

/* ---- Phone 23: for the messages' menu (ui_msg_menu.h) ---- */

lv_obj_t *ui_conv_list(ui_page_t *p)
{
    conv_ctx_t *c = p->ctx;
    return c->list;
}

int32_t ui_conv_bottom(ui_page_t *p)
{
    conv_ctx_t *c = p->ctx;
    return c->alt ? UI_H : UI_H - DOCK_H;
}

void ui_conv_rest(ui_page_t *p)
{
    cs_set(p, CS_REST);
}

void ui_conv_remove_msg(ui_page_t *p, const char *id)
{
    conv_ctx_t *c = p->ctx;
    uint32_t h = id_hash(id);
    for (int i = 0; i < c->n_rid; i++) {
        if (c->rid[i].id != h) continue;
        lv_obj_t *row = c->rid[i].row;
        c->n_rid--;
        memmove(&c->rid[i], &c->rid[i + 1], (size_t)(c->n_rid - i) * sizeof(c->rid[0]));
        if (row && lv_obj_is_valid(row)) remove_msg_obj(row);
        return;
    }
}

static void conv_tick(ui_page_t *p)
{
    enc_paint(p->ctx);
}

/* Phone 19: back from standby, what arrived meanwhile loads (and is read) */
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
/* Phone 24f, tests "convscroll N": the open conversation's list N px above
 * its end (the same place for screenshots before and after a change) */
bool ui_conv_test_scroll(int from_end)
{
    ui_page_t *p = ui_nav_top();
    if (!p || p->def != &ui_pg_conv || !p->ctx) return false;
    conv_ctx_t *c = p->ctx;
    if (!c->list) return false;
    lv_obj_update_layout(c->list);
    if (from_end < 0) {                 /* "convscroll -1": where it is */
        ESP_LOGI(TAG, "convscroll: %ld px above the end", (long)lv_obj_get_scroll_bottom(c->list));
        return true;
    }
    int32_t y = lv_obj_get_scroll_y(c->list) + lv_obj_get_scroll_bottom(c->list) - from_end;
    lv_obj_scroll_to_y(c->list, LV_MAX(0, y), LV_ANIM_OFF);
    lv_obj_update_layout(c->list);
    lv_obj_invalidate(p->root);         /* drawn again even where it was (a frame to take) */
    return true;
}
#endif

static void conv_shown(ui_page_t *p)
{
    conv_ctx_t *c = p->ctx;
    /* Phone 24f: a conversation shown again after another one over it went
     * (whose end freed the bubble pictures): its bubbles back in the cache */
    if (c->list) ui_bcache_view(c->list);
    if (!c->stale) return;
    c->stale = false;
    reload_soon(c);
}

const ui_page_def_t ui_pg_conv = {
    .name = "conversation",
    .build = conv_build,
    .destroy = conv_destroy,
    .shown = conv_shown,
    .back = conv_back,
    .event = conv_event,
    .tick = conv_tick,
    .ctx_size = sizeof(conv_ctx_t),
    .wait_ready = true,
};
