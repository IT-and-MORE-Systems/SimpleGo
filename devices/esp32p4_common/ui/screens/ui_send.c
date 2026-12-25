/**
 * SimpleGo - ui_send.c
 * Phone 18f: from the picker into the chat. One file: the send sheet
 * (P18s-4-SendClean: its new name, what goes, Send). A file that keeps its
 * metadata (the plan SG_SEND_WARN: PDF, HEIC, a type not read): the
 * warning first (P18s-5-SendWarn: "Send anyway" / "Cancel"), for each such
 * file. Several files: straight into the chat, each its own message.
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
#include "p4_files.h"
#include "p4_send.h"
#include "sg_outfile.h"
#include "sg_ftype.h"

#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "sodium.h"
#include "esp_heap_caps.h"

static const char *TAG = "UI_SEND";

static struct {
    bool on;
    int slot;
    char name[40];
    p4_prep_t *f;                       /* Phone 24d: s_files (PSRAM), not 2 KB of internal RAM */
    bool ok[P4_SEND_PICK_MAX];          /* goes (the user agreed to a warning) */
    int n, at;                          /* at: the file shown now */
    lv_obj_t *sheet;
    int thumb;                          /* the picture handle of the sheet's file row */
    lv_obj_t *thumb_img, *thumb_sub;
    lv_timer_t *timer;
    int refused;                        /* files that cannot be sent */
} s_f;

static void flow_next(void);

/* the files of the flow: made once, zeroed when it ends */
static p4_prep_t *s_files;
#define FILES_BYTES (sizeof(p4_prep_t) * P4_SEND_PICK_MAX)

/* ---- what goes ---- */

void ui_send_categories(uint8_t cats, char *out, size_t cap)
{
    static const struct { uint8_t bit; ui_str_t s; } C[] = {
        { SG_SEND_CAT_LOCATION, S_CAT_LOCATION }, { SG_SEND_CAT_CAMERA, S_CAT_CAMERA },
        { SG_SEND_CAT_TIME, S_CAT_TIME }, { SG_SEND_CAT_AUTHOR, S_CAT_AUTHOR },
        { SG_SEND_CAT_SOFTWARE, S_CAT_SOFTWARE },
    };
    const char *w[5];
    int n = 0;
    for (size_t i = 0; i < sizeof(C) / sizeof(C[0]); i++)
        if (cats & C[i].bit) w[n++] = ui_str(C[i].s);
    out[0] = '\0';
    size_t o = 0;
    for (int i = 0; i < n && o + 1 < cap; i++) {
        const char *sep = i == 0 ? "" : i == n - 1 ? " " : ", ";
        o += (size_t)snprintf(out + o, cap - o, "%s", sep);
        if (i > 0 && i == n - 1 && o < cap) o += (size_t)snprintf(out + o, cap - o, "%s ", ui_str(S_CAT_AND));
        if (o < cap) o += (size_t)snprintf(out + o, cap - o, "%s", w[i]);
    }
    /* the list starts the sentence: its first letter upper case (ASCII) */
    if (out[0] >= 'a' && out[0] <= 'z') out[0] = (char)(out[0] - 'a' + 'A');
}

/* "JPEG · 2.4 MB" (the dimensions are added once the picture is there) */
static void file_sub(const p4_prep_t *f, char *out, size_t cap)
{
    char sz[16], ty[16];
    ui_size_text(f->info.size, sz, sizeof(sz));
    const char *l = sg_ftype_label((sg_ftype_t)f->info.ftype);
    if (l) snprintf(ty, sizeof(ty), "%s", l);
    else ui_file_type(f->info.name, ty, sizeof(ty));
    snprintf(out, cap, "%s · %s", ty, sz);
}

static void thumb_release(void)
{
    /* the sheet may be gone already (lv_async runs the newest call first) */
    if (s_f.thumb_img && lv_obj_is_valid(s_f.thumb_img)) lv_image_set_src(s_f.thumb_img, NULL);
    if (s_f.thumb) p4_files_pic_release(s_f.thumb);
    s_f.thumb = 0;
    s_f.thumb_img = NULL;
    s_f.thumb_sub = NULL;
}

/* the picture of the file row, and its size once known */
static void thumb_poll(void)
{
    if (!s_f.thumb || !s_f.thumb_img) return;
    if (lv_image_get_src(s_f.thumb_img)) return;
    const lv_image_dsc_t *img = NULL;
    if (p4_files_pic_state(s_f.thumb, &img) != P4_PIC_READY || !img) return;
    lv_image_set_src(s_f.thumb_img, img);
    lv_obj_center(s_f.thumb_img);
    uint16_t w, h;
    const p4_prep_t *f = &s_f.f[s_f.at];
    if (s_f.thumb_sub && p4_files_pic_source(s_f.thumb, &w, &h)) {
        char sz[16], ty[16], t[64];
        ui_size_text(f->info.size, sz, sizeof(sz));
        const char *l = sg_ftype_label((sg_ftype_t)f->info.ftype);
        snprintf(ty, sizeof(ty), "%s", l ? l : "");
        snprintf(t, sizeof(t), ui_str(S_SEND_DIMS), ty, (unsigned)w, (unsigned)h, sz);
        lv_label_set_text(s_f.thumb_sub, t);
    }
}

/* the file row: picture (or the document's Leuchtring), the name it goes
 * under, its type and size */
static lv_obj_t *file_row(lv_obj_t *pn, const p4_prep_t *f)
{
    lv_obj_t *card = ui_box(pn);
    lv_obj_set_size(card, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_style_radius(card, 18, 0);
    lv_obj_set_style_bg_color(card, UI_COL(UI_C_SURFACE), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(card, 14, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(card, 14, 0);
    ui_overflow(card, 16);
    sg_files_node_t n;
    bool pic = sg_files_get(f->item, &n) == SG_FILES_OK &&
               (n.area == SG_AREA_PHOTOS || n.kind == SG_XFTP_KIND_VIDEO);
    if (pic) {
        /* 48 px as decoded (no scaling, no clip_corner while the sheet rises) */
        lv_obj_t *box = ui_box(card);
        lv_obj_set_size(box, 48, 48);
        lv_obj_set_style_radius(box, 12, 0);
        lv_obj_set_style_bg_color(box, UI_COL(UI_C_SURFACE), 0);
        lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
        s_f.thumb_img = lv_image_create(box);
        lv_obj_center(s_f.thumb_img);
        s_f.thumb = p4_files_pic_item(f->item, P4_PIC_ROW);
    } else {
        ui_icon(card, &ui_img_lr_doc_44, 44);
    }
    lv_obj_t *col = ui_box(card);
    lv_obj_set_flex_grow(col, 1);
    lv_obj_set_height(col, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col, 3, 0);
    /* Phone 24d: one line, the middle of a long name out, its extension kept
     * (the card: 14 in, the picture 48 and a gap of 14, in the sheet's 432) */
    char nm[SG_FILES_NAME_MAX + 8];
    ui_file_name_fit(f->info.name, UI_F_ROW, UI_W - 48 - 28 - 48 - 14, nm, sizeof(nm));
    lv_obj_t *t = ui_label(col, UI_F_ROW, UI_C_TEXT, 22, nm);
    lv_obj_set_width(t, lv_pct(100));
    lv_label_set_long_mode(t, LV_LABEL_LONG_MODE_CLIP);
    char sub[64];
    file_sub(f, sub, sizeof(sub));
    lv_obj_t *s = ui_label(col, UI_F_SUB, UI_C_TEXT_SECONDARY, 19, sub);
    lv_obj_set_width(s, lv_pct(100));
    lv_label_set_long_mode(s, LV_LABEL_LONG_MODE_DOTS);
    if (pic) s_f.thumb_sub = s;
    return card;
}

/* the green note: what was removed */
static lv_obj_t *clean_note(lv_obj_t *pn, const p4_prep_t *f)
{
    lv_obj_t *box = ui_box(pn);
    lv_obj_set_size(box, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_style_radius(box, 18, 0);
    lv_obj_set_style_bg_color(box, UI_COL(0x10201A), 0);
    lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(box, 1, 0);
    lv_obj_set_style_border_color(box, UI_COL(0x1E3A2C), 0);
    lv_obj_set_style_pad_ver(box, 12, 0);
    lv_obj_set_style_pad_hor(box, 16, 0);
    lv_obj_set_flex_flow(box, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(box, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(box, 12, 0);
    ui_overflow(box, 8);
    lv_obj_t *sh = lv_image_create(box);
    lv_image_set_src(sh, &ui_img_shield_clean_24);
    lv_obj_set_style_margin_hor(sh, -4, 0);         /* the glow's margin */
    char cats[96], t[192];
    uint8_t c = f->info.categories & (uint8_t)~SG_SEND_CAT_OTHER;
    ui_send_categories(c, cats, sizeof(cats));
    if (f->info.plan == SG_SEND_CLEAN && cats[0]) snprintf(t, sizeof(t), ui_str(S_SEND_REMOVED), cats);
    else snprintf(t, sizeof(t), "%s", ui_str(S_SEND_NOTHING));
    lv_obj_t *l = ui_label(box, &ui_font_inter_400_14, 0xCDEBD8, 19, t);
    lv_obj_set_flex_grow(l, 1);
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
    return box;
}

/* ---- the queue ---- */

static void submit_all(void)
{
    int sent = 0;
    for (int i = 0; i < s_f.n; i++) {
        if (!s_f.ok[i]) continue;
        char id[SG_OUTFILE_ID_MAX];
        bool warn = s_f.f[i].info.plan == SG_SEND_WARN;
        if (sg_outfile_submit(s_f.slot, s_f.f[i].item, &s_f.f[i].info, warn, 0, id) == 0) sent++;
        else s_f.refused++;
        sodium_memzero(id, sizeof(id));
    }
    ESP_LOGI(TAG, "%d file(s) queued for contact [%d], %d not", sent, s_f.slot, s_f.refused);
    if (s_f.refused) ui_toast(ui_str(S_SEND_FAILED_PREP));
    p4_send_wake();
}

static void flow_end(void)
{
    thumb_release();
    if (s_f.timer) lv_timer_delete(s_f.timer);
    s_f.timer = NULL;
    s_f.sheet = NULL;
    s_f.on = false;
    if (s_files) sodium_memzero(s_files, FILES_BYTES);
}

static void sheet_gone(lv_event_t *e)
{
    /* the sheet goes after its close (async): only if it is still the one
     * shown, its picture goes with it */
    if (s_f.sheet != lv_event_get_user_data(e)) return;
    thumb_release();
    s_f.sheet = NULL;
}

static void next_async(void *arg)
{
    (void)arg;
    flow_next();
}

/* "Send" or "Send anyway" */
static void main_cb(void *user)
{
    (void)user;
    s_f.sheet = NULL;
    s_f.ok[s_f.at] = true;
    s_f.at++;
    flow_next();
}

/* "Cancel", the dim: this file stays */
static void cancelled(lv_event_t *e)
{
    (void)e;
    thumb_release();                    /* now, while its sheet is there */
    s_f.ok[s_f.at] = false;
    s_f.at++;
    /* after the sheet's own close */
    s_f.sheet = NULL;
    lv_async_call(next_async, NULL);
}

static lv_obj_t *page_root(void)
{
    ui_page_t *p = ui_nav_top();
    return p ? p->root : NULL;
}

static void show_send_sheet(const p4_prep_t *f)
{
    char t[80];
    snprintf(t, sizeof(t), ui_str(S_SEND_TITLE), s_f.name);
    lv_obj_t *sh = ui_sheet(page_root(), NULL, t, "", ui_str(S_SEND), false, main_cb, NULL);
    s_f.sheet = sh;
    ui_sheet_hide_text(sh);
    ui_sheet_hide_cancel(sh);
    ui_sheet_dim_closes(sh);
    lv_obj_t *pn = lv_obj_get_child(sh, 0);
    lv_obj_t *mp = ui_sheet_main_plate(sh);
    lv_obj_t *row = file_row(pn, f);
    lv_obj_move_to_index(row, lv_obj_get_index(mp));
    if (f->info.plan != SG_SEND_ORIGINAL) {
        lv_obj_t *note = clean_note(pn, f);
        lv_obj_move_to_index(note, lv_obj_get_index(mp));
    }
    lv_obj_add_event_cb(sh, cancelled, LV_EVENT_CANCEL, NULL);
    lv_obj_add_event_cb(sh, sheet_gone, LV_EVENT_DELETE, sh);
    ui_sheet_relayout(sh);
}

static void show_warning(const p4_prep_t *f)
{
    char title[80], body[320];
    snprintf(title, sizeof(title), "%s", ui_str(S_WARN_TITLE));
    const char *l = sg_ftype_label((sg_ftype_t)f->info.ftype);
    if (l) snprintf(body, sizeof(body), ui_str(S_WARN_KNOWN), l, s_f.name);
    else snprintf(body, sizeof(body), ui_str(S_WARN_UNKNOWN), s_f.name);
    lv_obj_t *sh = ui_sheet(page_root(), &ui_img_shield_warn_56, title, body, ui_str(S_SEND_ANYWAY), false,
                            main_cb, NULL);
    s_f.sheet = sh;
    ui_sheet_dim_closes(sh);
    lv_obj_t *pn = lv_obj_get_child(sh, 0);
    lv_obj_t *row = file_row(pn, f);
    lv_obj_move_to_index(row, lv_obj_get_index(ui_sheet_main_plate(sh)));
    lv_obj_add_event_cb(sh, cancelled, LV_EVENT_CANCEL, NULL);
    lv_obj_add_event_cb(sh, sheet_gone, LV_EVENT_DELETE, sh);
    ui_sheet_relayout(sh);
}

static void flow_next(void)
{
    if (!s_f.on) return;
    s_f.sheet = NULL;
    thumb_release();
    while (s_f.at < s_f.n) {
        p4_prep_t *f = &s_f.f[s_f.at];
        if (f->rc != SG_FILES_OK) {
            s_f.refused++;
            s_f.at++;
            continue;
        }
        if (f->info.plan == SG_SEND_WARN) {
            show_warning(f);
            return;
        }
        if (s_f.n == 1) {
            show_send_sheet(f);
            return;
        }
        s_f.ok[s_f.at++] = true;            /* several: straight in */
    }
    submit_all();
    flow_end();
}

static void flow_tick(lv_timer_t *t)
{
    (void)t;
    if (!s_f.on) return;
    if (s_f.sheet) {
        thumb_poll();
        return;
    }
    /* the first sheet once the picker's back transition is over */
    if (s_f.at == 0 && !ui_nav_busy()) flow_next();
}

void ui_send_flow(int slot, const char *name, const void *preps, int n)
{
    if (s_f.on || !preps || n <= 0 || n > P4_SEND_PICK_MAX) return;
    if (!s_files) s_files = heap_caps_calloc(1, FILES_BYTES, MALLOC_CAP_SPIRAM);
    if (!s_files) return;
    memset(&s_f, 0, sizeof(s_f));
    s_f.f = s_files;
    s_f.on = true;
    s_f.slot = slot;
    snprintf(s_f.name, sizeof(s_f.name), "%s", name ? name : "");
    memcpy(s_f.f, preps, sizeof(p4_prep_t) * (size_t)n);
    s_f.n = n;
    s_f.timer = lv_timer_create(flow_tick, 50, NULL);
}

void ui_send_wipe(void)
{
    if (s_f.timer) lv_timer_delete(s_f.timer);
    s_f.timer = NULL;
    s_f.sheet = NULL;
    s_f.thumb = 0;
    s_f.thumb_img = NULL;
    sodium_memzero(&s_f, sizeof(s_f));
    if (s_files) sodium_memzero(s_files, FILES_BYTES);
}
