/**
 * SimpleGo - ui_vault_files.c
 * The vault's areas and folders (Phone 18, sg_files.h)
 *
 *  VaultArea    an area: "From contacts" (the contact folders), "My
 *               folders", what is in no folder (photos as a grid, other
 *               items as rows); Select and New folder
 *  VaultFolder  a folder: its folders, its items by day; Select and New
 *               folder; its menu renames or deletes it
 *  VaultSelect  gold checks; Move, Copy, Delete
 *  VaultMove    the folder picker: the path as chips, My folders with
 *               "New folder" in the list, From contacts; Move, Copy, or
 *               Save (an attachment from the chat) to the chosen folder
 *  FileDetail   a file or voice message: what it is, from whom, when,
 *               where in the vault; Move, Copy, Rename, Delete
 *  Name         a folder's or file's name with the keyboard
 *
 * The index is in RAM: lists are read on the LVGL task. Changes write it
 * to the card and deleting overwrites files: they run on the UI worker.
 * Pictures come from the file service (p4_files.h), decoded only while
 * their cells are near the screen. Names are never logged.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_screens.h"
#include "widgets/ui_keyboard.h"
#include "fonts/ui_fonts.h"
#include "p4_files.h"
#include "sg_files.h"
#include "sg_vault.h"

#include <string.h>
#include <stdio.h>
#include <ctype.h>
#include <time.h>
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "sodium.h"

static const char *TAG = "UI_VAULTF";

#define LIST_MAX        512         /* children read at once */
#define CELL            136         /* a grid cell (VaultArea) */
#define CELL_GAP        12
#define SEL_MAX         256
#define TILE_BG         0x1D190E

static const ui_str_t s_area_name[SG_AREA_COUNT] = { S_AREA_PHOTOS, S_AREA_NOTES, S_AREA_FILES, S_AREA_VOICE };

const char *ui_vault_area_name(int area)
{
    return ui_str(s_area_name[area >= 0 && area < SG_AREA_COUNT ? area : SG_AREA_FILES]);
}

/* "24 photos", "1 note" */
void ui_vault_count(int area, int n, char *out, size_t cap)
{
    static const ui_str_t one[] = { S_N_PHOTOS_1, S_N_NOTES_1, S_N_FILES_1, S_N_VOICE_1 };
    static const ui_str_t many[] = { S_N_PHOTOS, S_N_NOTES, S_N_FILES, S_N_VOICE };
    int a = area >= 0 && area < SG_AREA_COUNT ? area : -1;
    if (n == 1) snprintf(out, cap, "%s", ui_str(a >= 0 ? one[a] : S_N_ITEMS_1));
    else snprintf(out, cap, ui_str(a >= 0 ? many[a] : S_N_ITEMS), n);
}

/* "12 photos · 2 videos", "3 photos", "1 video" (Photos & videos) */
static void count_media(int pics, int vids, char *out, size_t cap)
{
    char a[32], b[32];
    if (pics == 1) snprintf(a, sizeof(a), "%s", ui_str(S_N_PHOTOS_1));
    else snprintf(a, sizeof(a), ui_str(S_N_PHOTOS), pics);
    if (vids == 1) snprintf(b, sizeof(b), "%s", ui_str(S_N_VIDEOS_1));
    else snprintf(b, sizeof(b), ui_str(S_N_VIDEOS), vids);
    if (!vids) snprintf(out, cap, "%s", a);
    else if (!pics) snprintf(out, cap, "%s", b);
    else snprintf(out, cap, "%s · %s", a, b);
}

/* what an area (folder 0) or a folder holds: by kind in Photos & videos */
void ui_vault_count_in(int area, uint32_t folder, char *out, size_t cap)
{
    if (area == SG_AREA_PHOTOS) {
        int pics = 0, vids = 0;
        sg_files_count_kinds((sg_area_t)area, folder, &pics, &vids);
        count_media(pics, vids, out, cap);
        return;
    }
    int n = folder ? sg_files_count_in(folder) : sg_files_count_area((sg_area_t)area);
    ui_vault_count(area, n < 0 ? 0 : n, out, cap);
}

static void back(lv_event_t *e)
{
    (void)e;
    ui_nav_pop();
}

/* ======================================================================
 * shared pieces: rows, grid cells with pictures, the list
 * ====================================================================*/

typedef struct {
    uint32_t item;
    int pic;
    lv_obj_t *box, *img, *mark;
} cell_t;

typedef struct {
    uint32_t serial;
    uint32_t gen;               /* ui_vault_gen() when it was built */
    int area;
    uint32_t parent;
    lv_obj_t *col;
    cell_t *cells;
    int n_cells, cap_cells;
    lv_timer_t *t;
    bool select;                /* VaultSelect */
    lv_obj_t *count;            /* VaultSelect: "3 selected" */
    lv_obj_t *seg;              /* Photos & videos: All · Photos · Videos */
    lv_obj_t *view, *view_img;  /* the view switch (addendum 3) */
    lv_obj_t *items;            /* the first card or grid of items (their rows come in) */
    /* the items still to build (the first ITEMS_FIRST at once, the rest
     * ITEMS_MORE a tick once the page is still), and where they go */
    sg_files_node_t *rest;
    int n_rest, i_rest;
    int b_group;
    int32_t b_today;
    bool b_top;
    lv_obj_t *b_grid, *b_card;
} list_ctx_t;

#define ITEMS_FIRST     24          /* more than a screenful (8 rows of tiles, 10 of rows) */
#define ITEMS_MORE      12

/* ---- Photos & videos: which kind a place shows (addendum 3) ----
 * kept per place (the area's top or a folder) while the vault is open, so
 * a rebuild, the selection and the way back show the same; All at first */
enum { KIND_ALL, KIND_PHOTOS, KIND_VIDEOS };
#define KINDS_KEPT 8
static struct {
    uint32_t parent;
    uint8_t kind;
    bool used;
} s_kinds[KINDS_KEPT];
static int s_kind_next;

static int kind_get(int area, uint32_t parent)
{
    if (area != SG_AREA_PHOTOS) return KIND_ALL;
    for (int i = 0; i < KINDS_KEPT; i++) {
        if (s_kinds[i].used && s_kinds[i].parent == parent) return s_kinds[i].kind;
    }
    return KIND_ALL;
}

static void kind_set(uint32_t parent, int kind)
{
    for (int i = 0; i < KINDS_KEPT; i++) {
        if (s_kinds[i].used && s_kinds[i].parent == parent) {
            s_kinds[i].kind = (uint8_t)kind;
            return;
        }
    }
    s_kinds[s_kind_next].used = true;
    s_kinds[s_kind_next].parent = parent;
    s_kinds[s_kind_next].kind = (uint8_t)kind;
    s_kind_next = (s_kind_next + 1) % KINDS_KEPT;
}

static bool kind_shows(int kind, const sg_files_node_t *n)
{
    if (n->folder || kind == KIND_ALL) return true;
    return (n->kind == SG_XFTP_KIND_VIDEO) == (kind == KIND_VIDEOS);
}

static uint32_t s_serial;
static uint32_t s_vgen = 1;     /* every change of the vault made here */

uint32_t ui_vault_gen(void)
{
    return s_vgen;
}

/* the selection (VaultSelect) and what VaultMove moves */
static struct {
    int area;
    uint32_t parent;
    uint32_t ids[SEL_MAX];
    int n;
    const ui_page_def_t *origin;    /* the page to go back to when done */
} s_sel;

static bool sel_has(uint32_t id)
{
    for (int i = 0; i < s_sel.n; i++) {
        if (s_sel.ids[i] == id) return true;
    }
    return false;
}

static void sel_toggle(uint32_t id)
{
    for (int i = 0; i < s_sel.n; i++) {
        if (s_sel.ids[i] == id) {
            s_sel.ids[i] = s_sel.ids[--s_sel.n];
            return;
        }
    }
    if (s_sel.n < SEL_MAX) s_sel.ids[s_sel.n++] = id;
}

static lv_obj_t *icon_tile_n(lv_obj_t *parent, const lv_image_dsc_t *img, uint32_t bg, int32_t size)
{
    lv_obj_t *t = ui_box(parent);
    lv_obj_set_size(t, size, size);
    lv_obj_set_style_radius(t, 12, 0);
    lv_obj_set_style_bg_color(t, UI_COL(bg), 0);
    lv_obj_set_style_bg_opa(t, LV_OPA_COVER, 0);
    if (img) {
        lv_obj_t *i = lv_image_create(t);
        lv_image_set_src(i, img);
        lv_obj_center(i);
    }
    return t;
}

static lv_obj_t *icon_tile(lv_obj_t *parent, const lv_image_dsc_t *img, uint32_t bg)
{
    return icon_tile_n(parent, img, bg, 44);
}

/* a contact folder's mark: the initial (44) with a folder badge */
static lv_obj_t *contact_mark(lv_obj_t *parent, const char *name)
{
    lv_obj_t *w = ui_box(parent);
    lv_obj_set_size(w, 44, 44);
    ui_overflow(w, 4);
    ui_initial(w, name, 44, &ui_font_sg_600_18);
    lv_obj_t *b = ui_box(w);
    lv_obj_set_size(b, 22, 22);
    lv_obj_set_style_radius(b, 11, 0);
    lv_obj_set_style_bg_color(b, UI_COL(UI_C_BACKGROUND), 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_align(b, LV_ALIGN_BOTTOM_RIGHT, 4, 4);
    lv_obj_t *i = lv_image_create(b);
    lv_image_set_src(i, &ui_img_folder_14);
    lv_obj_center(i);
    return w;
}

/* a row of a card: mark, title, subtitle, chevron (or a check) */
static lv_obj_t *row_new(lv_obj_t *card, lv_obj_t **mark_box, const char *title, const char *sub, bool chevron)
{
    lv_obj_t *r = ui_box(card);
    lv_obj_set_size(r, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_style_min_height(r, 72, 0);
    lv_obj_set_style_pad_hor(r, 16, 0);
    lv_obj_set_style_pad_ver(r, 12, 0);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(r, 14, 0);
    if (lv_obj_get_child_count(card) > 1) {
        lv_obj_set_style_border_side(r, LV_BORDER_SIDE_TOP, 0);
        lv_obj_set_style_border_width(r, 1, 0);
        lv_obj_set_style_border_color(r, UI_COL(UI_C_LINE), 0);
    }
    lv_obj_set_clickable(r, true);
    ui_style_pressable(r, UI_C_LINE);
    ui_overflow(r, 8);
    *mark_box = r;
    lv_obj_t *col = ui_box(r);
    lv_obj_set_flex_grow(col, 1);
    lv_obj_set_height(col, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col, 3, 0);
    lv_obj_t *t = ui_label(col, UI_F_ROW, UI_C_TEXT, 22, title);
    lv_obj_set_width(t, lv_pct(100));
    lv_label_set_long_mode(t, LV_LABEL_LONG_MODE_DOTS);
    if (sub && sub[0]) {
        lv_obj_t *s = ui_label(col, UI_F_SUB, UI_C_TEXT_SECONDARY, 19, sub);
        ui_meta(s);
        lv_obj_set_width(s, lv_pct(100));
        lv_label_set_long_mode(s, LV_LABEL_LONG_MODE_DOTS);
    }
    if (chevron) lv_image_set_src(lv_image_create(r), &ui_img_chevron_row);
    return r;
}

/* the gold check (28) or the empty ring of VaultSelect */
static lv_obj_t *check_mark(lv_obj_t *parent, bool on)
{
    lv_obj_t *m = ui_box(parent);
    lv_obj_set_size(m, 28, 28);
    lv_obj_set_style_radius(m, 14, 0);
    if (on) {
        lv_obj_set_style_bg_color(m, UI_COL(UI_C_ACC), 0);
        lv_obj_set_style_bg_opa(m, LV_OPA_COVER, 0);
        lv_obj_set_style_shadow_color(m, UI_COL(UI_C_ACC), 0);
        lv_obj_set_style_shadow_width(m, 10, 0);
        lv_obj_set_style_shadow_opa(m, 153, 0);
        lv_obj_t *c = lv_image_create(m);
        lv_image_set_src(c, &ui_img_check_dark_16);
        lv_obj_center(c);
    } else {
        lv_obj_set_style_border_width(m, 2, 0);
        lv_obj_set_style_border_color(m, UI_COL(0xF2F2F2), 0);
        lv_obj_set_style_border_opa(m, 179, 0);
    }
    return m;
}

/* an item's line: type · (length ·) size · date; a note: its date */
static void item_sub(const sg_files_node_t *n, char *out, size_t cap)
{
    char when[40] = "", sz[16] = "", ty[24] = "", len[16] = "";
    ui_time_list(n->added, when, sizeof(when));
    if (n->area == SG_AREA_NOTES) {
        snprintf(out, cap, "%s", when);
        return;
    }
    ui_size_text(n->size, sz, sizeof(sz));
    if (n->kind == SG_XFTP_KIND_VOICE) snprintf(ty, sizeof(ty), "%s", ui_str(S_FILE_VOICE));
    else ui_file_type(n->name, ty, sizeof(ty));
    if ((n->kind == SG_XFTP_KIND_VOICE || n->kind == SG_XFTP_KIND_VIDEO) && n->duration >= 0)
        snprintf(len, sizeof(len), "%ld:%02ld · ", (long)(n->duration / 60), (long)(n->duration % 60));
    snprintf(out, cap, "%s · %s%s · %s", ty, len, sz, when);
}

static void items_build(list_ctx_t *c, int max);

/* the pictures of the cells near the screen: decoded while they are */
static void cells_tick(lv_timer_t *t)
{
    ui_page_t *p = lv_timer_get_user_data(t);
    list_ctx_t *c = p->ctx;
    if (!c->col || ui_nav_busy()) return;
    /* the rest of the items, once the rows are in and no finger is down */
    if (c->rest && !ui_nav_rows_running(p) && lv_display_get_inactive_time(NULL) > 150) items_build(c, ITEMS_MORE);
    lv_area_t va;
    lv_obj_get_coords(c->col, &va);
    int32_t margin = lv_obj_get_height(c->col) / 2;
    for (int i = 0; i < c->n_cells; i++) {
        cell_t *k = &c->cells[i];
        lv_area_t a;
        lv_obj_get_coords(k->box, &a);
        bool near = a.y2 >= va.y1 - margin && a.y1 <= va.y2 + margin;
        if (near && !k->pic) {
            k->pic = p4_files_pic_item(k->item, lv_obj_get_width(k->box) > 60 ? P4_PIC_THUMB : P4_PIC_ROW);
        } else if (!near && k->pic) {
            lv_image_set_src(k->img, NULL);
            p4_files_pic_release(k->pic);
            k->pic = 0;
        }
        if (k->pic && !lv_image_get_src(k->img)) {
            const lv_image_dsc_t *img = NULL;
            if (p4_files_pic_state(k->pic, &img) == P4_PIC_READY && img) {
                lv_image_set_src(k->img, img);
                lv_obj_center(k->img);
            }
        }
    }
}

static void cells_free(list_ctx_t *c)
{
    for (int i = 0; i < c->n_cells; i++) {
        if (c->cells[i].img) lv_image_set_src(c->cells[i].img, NULL);
        if (c->cells[i].pic) p4_files_pic_release(c->cells[i].pic);
    }
    if (c->cells) heap_caps_free(c->cells);
    c->cells = NULL;
    c->n_cells = c->cap_cells = 0;
}

static cell_t *cell_add(list_ctx_t *c, uint32_t item, lv_obj_t *box)
{
    if (c->n_cells >= c->cap_cells) {
        int cap = c->cap_cells ? c->cap_cells * 2 : 64;
        cell_t *n = heap_caps_realloc(c->cells, (size_t)cap * sizeof(cell_t), MALLOC_CAP_SPIRAM);
        if (!n) return NULL;
        c->cells = n;
        c->cap_cells = cap;
    }
    cell_t *k = &c->cells[c->n_cells++];
    memset(k, 0, sizeof(*k));
    k->item = item;
    k->box = box;
    k->img = lv_image_create(box);
    lv_obj_center(k->img);
    return k;
}

/* ======================================================================
 * taps on items and folders
 * ====================================================================*/

static void open_item(uint32_t id);

static void tap_node(lv_event_t *e)
{
    uint32_t id = (uint32_t)(uintptr_t)lv_event_get_user_data(e);
    ui_page_t *p = ui_nav_top();
    if (!p || ui_nav_busy()) return;
    list_ctx_t *c = p->ctx;
    if (p->def == &ui_pg_vault_select) {
        sel_toggle(id);
        ui_nav_rebuild(p);
        (void)c;
        return;
    }
    sg_files_node_t n;
    if (sg_files_get(id, &n) != SG_FILES_OK) return;
    if (n.folder) ui_nav_push(&ui_pg_vault_folder, (intptr_t)id, UI_TR_PUSH);
    else open_item(id);
}

/* ======================================================================
 * VaultArea and VaultFolder
 * ====================================================================*/

static void new_folder(lv_event_t *e);
static void select_start(lv_event_t *e);

/* a video's tile: a play mark and, if the message carried it, its length */
static void video_mark(lv_obj_t *box, int32_t secs)
{
    lv_obj_t *m = ui_box(box);
    lv_obj_set_size(m, 32, 32);
    lv_obj_set_style_radius(m, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(m, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(m, 150, 0);
    lv_obj_align(m, LV_ALIGN_BOTTOM_LEFT, 8, -8);
    lv_obj_t *pl = lv_image_create(m);
    lv_image_set_src(pl, &ui_img_play);
    lv_obj_align(pl, LV_ALIGN_CENTER, 1, 0);
    if (secs >= 0) {
        char t[16];
        snprintf(t, sizeof(t), "%ld:%02ld", (long)(secs / 60), (long)(secs % 60));
        lv_obj_t *l = ui_label(box, UI_F_LABEL_S, UI_C_TEXT, 0, t);
        lv_obj_set_style_bg_color(l, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(l, 150, 0);
        lv_obj_set_style_radius(l, 8, 0);
        lv_obj_set_style_pad_hor(l, 6, 0);
        lv_obj_set_style_pad_ver(l, 2, 0);
        lv_obj_align(l, LV_ALIGN_BOTTOM_RIGHT, -8, -10);
    }
}

/* the selection's look on a cell: the accent border over it, or dimmed */
static void cell_select(cell_t *k, lv_obj_t *box, uint32_t id)
{
    bool on = sel_has(id);
    if (on) {
        lv_obj_set_style_border_width(box, 3, 0);
        lv_obj_set_style_border_color(box, UI_COL(UI_C_ACC), 0);
        lv_obj_set_style_border_post(box, true, 0);     /* over the picture */
    } else {
        lv_obj_set_style_opa(box, 184, 0);
    }
    lv_obj_t *m = check_mark(box, on);
    lv_obj_align(m, LV_ALIGN_TOP_RIGHT, -8, 8);
    if (k) k->mark = m;
}

/* Thumbnails (addendum 3): a photo or video as its picture (a video with
 * the play mark and its length), any other item as its type's icon, its
 * name in one line and its size (a note: its date) */
static void grid_cell(list_ctx_t *c, lv_obj_t *grid, const sg_files_node_t *f)
{
    /* no clip_corner: a picture comes with its corners rounded into the
     * page's ground (p4_files), the rest stays inside */
    lv_obj_t *box = ui_box(grid);
    lv_obj_set_size(box, CELL, CELL);
    lv_obj_set_style_radius(box, 14, 0);
    lv_obj_set_style_bg_color(box, UI_COL(UI_C_SURFACE), 0);
    lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
    lv_obj_set_clickable(box, true);
    lv_obj_add_event_cb(box, tap_node, LV_EVENT_CLICKED, (void *)(uintptr_t)f->id);
    cell_t *k = NULL;
    if (f->area == SG_AREA_PHOTOS) {
        k = cell_add(c, f->id, box);
        if (f->kind == SG_XFTP_KIND_VIDEO) video_mark(box, f->duration);
    } else {
        lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(box, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_hor(box, 10, 0);
        lv_obj_set_style_pad_row(box, 4, 0);
        lv_obj_t *mk;
        if (f->area == SG_AREA_NOTES) mk = ui_icon(box, &ui_img_lr_note_44, 44);
        else mk = icon_tile(box, f->area == SG_AREA_VOICE ? &ui_img_mic_22 : &ui_img_doc_20, 0x26262A);
        lv_obj_set_style_margin_bottom(mk, 4, 0);
        const char *title = f->area == SG_AREA_VOICE ? ui_str(S_FILE_VOICE) : f->name;
        lv_obj_t *t = ui_label(box, UI_F_LABEL_S, UI_C_TEXT, 19, title);
        lv_obj_set_width(t, lv_pct(100));
        lv_obj_set_style_text_align(t, LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_long_mode(t, LV_LABEL_LONG_MODE_DOTS);
        char s[40];
        if (f->area == SG_AREA_NOTES) ui_time_list(f->added, s, sizeof(s));
        else ui_size_text(f->size, s, sizeof(s));
        lv_obj_t *l = ui_label(box, UI_F_META, UI_C_META, 19, s);
        lv_obj_set_width(l, lv_pct(100));
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
    }
    if (c->select) cell_select(k, box, f->id);
}

/* The detail list (addendum 3): rows of 72 px, a 48 px thumbnail or type
 * icon, the name (16 px, 600, one line) and type · size · date below */
static void list_row(list_ctx_t *c, lv_obj_t *card, const sg_files_node_t *f)
{
    char sub[96];
    item_sub(f, sub, sizeof(sub));
    const char *title = f->area == SG_AREA_VOICE ? ui_str(S_FILE_VOICE) : f->name;
    lv_obj_t *r;
    row_new(card, &r, title, sub, false);
    lv_obj_t *mk;
    if (f->area == SG_AREA_PHOTOS) {
        mk = ui_box(r);
        lv_obj_set_size(mk, 48, 48);
        lv_obj_set_style_radius(mk, 12, 0);       /* the picture comes rounded (p4_files) */
        lv_obj_set_style_bg_color(mk, UI_COL(0x1E1E21), 0);
        lv_obj_set_style_bg_opa(mk, LV_OPA_COVER, 0);
        cell_add(c, f->id, mk);
        if (f->kind == SG_XFTP_KIND_VIDEO) {
            lv_obj_t *pl = lv_image_create(mk);
            lv_image_set_src(pl, &ui_img_play);
            lv_obj_align(pl, LV_ALIGN_CENTER, 1, 0);
        }
    } else if (f->area == SG_AREA_NOTES) {
        mk = ui_icon(r, &ui_img_lr_note_44, 48);
    } else {
        mk = icon_tile_n(r, f->area == SG_AREA_VOICE ? &ui_img_mic_22 : &ui_img_doc_20, 0x1E1E21, 48);
    }
    lv_obj_move_to_index(mk, 0);
    if (c->select) check_mark(r, sel_has(f->id));
    lv_obj_add_event_cb(r, tap_node, LV_EVENT_CLICKED, (void *)(uintptr_t)f->id);
}

static void items_free(list_ctx_t *c)
{
    if (c->rest) {
        sodium_memzero(c->rest, (size_t)c->n_rest * sizeof(sg_files_node_t));
        heap_caps_free(c->rest);
    }
    c->rest = NULL;
    c->n_rest = c->i_rest = 0;
}

/* up to max more items (c->rest from c->i_rest), with their day captions */
static void items_build(list_ctx_t *c, int max)
{
    bool grid_view = ui_vault_grid(c->area);
    for (int k = 0; k < max && c->rest && c->i_rest < c->n_rest; k++) {
        const sg_files_node_t *f = &c->rest[c->i_rest++];
        if (!c->b_top) {
            int32_t d = c->b_today - ui_day_of(f->added);
            int g = d <= 0 ? 0 : d == 1 ? 1 : d <= 7 ? 2 : 3;
            if (g != c->b_group) {
                static const ui_str_t cap[] = { S_CAP_TODAY, S_CAP_YESTERDAY, S_CAP_WEEK, S_CAP_EARLIER };
                ui_cap(c->col, ui_str(cap[g]));
                c->b_group = g;
                c->b_grid = c->b_card = NULL;
            }
        }
        if (grid_view) {
            if (!c->b_grid) {
                c->b_grid = ui_box(c->col);
                lv_obj_set_size(c->b_grid, lv_pct(100), LV_SIZE_CONTENT);
                lv_obj_set_flex_flow(c->b_grid, LV_FLEX_FLOW_ROW_WRAP);
                lv_obj_set_style_pad_column(c->b_grid, CELL_GAP, 0);
                lv_obj_set_style_pad_row(c->b_grid, CELL_GAP, 0);
            }
            if (!c->items) c->items = c->b_grid;
            grid_cell(c, c->b_grid, f);
        } else {
            if (!c->b_card) c->b_card = ui_card(c->col);
            if (!c->items) c->items = c->b_card;
            list_row(c, c->b_card, f);
        }
    }
    if (c->rest && c->i_rest >= c->n_rest) items_free(c);
}

static void list_fill(ui_page_t *p, list_ctx_t *c)
{
    sg_files_node_t *nodes = heap_caps_calloc(LIST_MAX, sizeof(sg_files_node_t), MALLOC_CAP_SPIRAM);
    if (!nodes) return;
    int n = sg_files_list((sg_area_t)c->area, c->parent, nodes, LIST_MAX);
    if (n > LIST_MAX) n = LIST_MAX;
    /* Photos & videos: the kind the segment bar shows */
    int kind = kind_get(c->area, c->parent), k = 0;
    for (int i = 0; i < n; i++) {
        if (kind_shows(kind, &nodes[i])) nodes[k++] = nodes[i];
    }
    n = k;
    bool top = c->parent == 0;
    char sub[96], t[64];
    /* the folders: contact folders and own ones (at the top), or all */
    lv_obj_t *card_c = NULL, *card_f = NULL;
    for (int i = 0; i < n; i++) {
        const sg_files_node_t *f = &nodes[i];
        if (!f->folder) continue;
        bool contact = (f->flags & SG_FILES_FOLDER_CONTACT) && top;
        lv_obj_t **card = contact ? &card_c : &card_f;
        if (!*card) {
            ui_cap(c->col, ui_str(contact ? S_CAP_CONTACTS : top ? S_CAP_MY_FOLDERS : S_CAP_FOLDERS));
            *card = ui_card(c->col);
        }
        ui_vault_count_in(c->area, f->id, sub, sizeof(sub));
        lv_obj_t *r;
        row_new(*card, &r, f->name, sub, !c->select);
        lv_obj_t *mk = (f->flags & SG_FILES_FOLDER_CONTACT) ? contact_mark(r, f->name)
                                                           : icon_tile(r, &ui_img_folder_22, TILE_BG);
        lv_obj_move_to_index(mk, 0);
        if (c->select) check_mark(r, sel_has(f->id));
        lv_obj_add_event_cb(r, tap_node, LV_EVENT_CLICKED, (void *)(uintptr_t)f->id);
    }
    /* the items: at the top "not in a folder", in a folder by day */
    int items = 0;
    for (int i = 0; i < n; i++) items += !nodes[i].folder;
    if (items && top) {
        snprintf(t, sizeof(t), ui_str(S_CAP_LOOSE), items);
        ui_cap(c->col, t);
    }
    /* the first screenfuls now, the rest after (items_more): a view
     * switch or a page shows at once (addendum 3: 100 entries took 460 to
     * 740 ms to build and lay out) */
    items_free(c);
    if (items) c->rest = heap_caps_malloc((size_t)items * sizeof(sg_files_node_t), MALLOC_CAP_SPIRAM);
    for (int i = 0; c->rest && i < n; i++) {
        if (!nodes[i].folder) c->rest[c->n_rest++] = nodes[i];
    }
    c->b_today = ui_day_of((int64_t)time(NULL));
    c->b_group = -1;
    c->b_top = top;
    c->b_grid = c->b_card = NULL;
    items_build(c, ITEMS_FIRST);
    sodium_memzero(nodes, LIST_MAX * sizeof(sg_files_node_t));
    heap_caps_free(nodes);
}

static void plates(ui_page_t *p)
{
    int w = (UI_W - 48 - 12) / 2;
    lv_obj_t *add = ui_plate(p->root, ui_str(S_NEW_FOLDER), new_folder, NULL);
    lv_obj_t *row = lv_obj_get_child(add, 0);
    lv_obj_t *plus = lv_image_create(row);
    lv_image_set_src(plus, &ui_img_plus_dark);
    lv_obj_move_to_index(plus, 0);
    lv_obj_set_style_pad_column(row, 8, 0);
    lv_obj_set_width(add, w);
    lv_obj_align(add, LV_ALIGN_BOTTOM_RIGHT, -24, -32);
    lv_obj_t *sel = ui_plate_outline(p->root, ui_str(S_SELECT), select_start, NULL);
    lv_obj_set_width(sel, w);
    lv_obj_align(sel, LV_ALIGN_BOTTOM_LEFT, 24, -32);
}

static lv_obj_t *list_col(ui_page_t *p, int32_t bottom)
{
    lv_obj_t *col = ui_box(p->root);
    lv_obj_set_pos(col, 0, UI_TOPBAR_H);
    lv_obj_set_size(col, UI_W, UI_H - UI_TOPBAR_H - bottom);
    lv_obj_set_style_pad_top(col, 14, 0);
    lv_obj_set_style_pad_hor(col, 24, 0);
    lv_obj_set_style_pad_bottom(col, 16, 0);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col, 10, 0);
    ui_scroll_ver(col);
    ui_nav_pace_scroll(col);
    lv_obj_move_background(col);
    return col;
}

/* the folder page's title with a second line ("Photos · from the chat") */
static void title_two(lv_obj_t *bar, const char *title, const char *sub)
{
    lv_obj_t *h = lv_obj_get_child(bar, 1);
    if (h) lv_obj_set_hidden(h, true);
    /* room for Back on the left, the view switch and a folder's menu on
     * the right (addendum 3) */
    lv_obj_t *box = ui_box(bar);
    lv_obj_set_size(box, UI_W - 2 * 124, LV_SIZE_CONTENT);
    lv_obj_center(box);
    lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(box, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_t *t = ui_label(box, UI_F_TITLE, UI_C_TEXT, 28, title);
    lv_label_set_long_mode(t, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_max_width(t, UI_W - 2 * 124, 0);
    ui_meta(ui_label(box, UI_F_SMALL, UI_C_TEXT_SECONDARY, 16, sub));
}

static void folder_menu(lv_event_t *e);

/* the list again in the same column (the segment bar stays) */
static void list_refill(ui_page_t *p)
{
    list_ctx_t *c = p->ctx;
    /* the cells' pictures first: their images go with the rows */
    cells_free(c);
    c->items = NULL;
    for (int i = (int)lv_obj_get_child_count(c->col) - 1; i >= 0; i--) {
        lv_obj_t *o = lv_obj_get_child(c->col, i);
        if (o != c->seg) lv_obj_delete(o);
    }
    list_fill(p, c);
    lv_obj_scroll_to_y(c->col, 0, LV_ANIM_OFF);
}

static void kind_changed(lv_event_t *e)
{
    ui_page_t *p = lv_event_get_user_data(e);
    list_ctx_t *c = p->ctx;
    int k = ui_segment_get(lv_event_get_current_target(e));
    kind_set(c->parent, k);
    ESP_LOGI(TAG, "photos & videos: showing %s", k == KIND_VIDEOS ? "videos" : k == KIND_PHOTOS ? "photos" : "all");
    list_refill(p);
}

/* the view switch shows the view it switches to */
static void view_paint(list_ctx_t *c)
{
    if (!c->view) return;
    bool grid = ui_vault_grid(c->area);
    lv_image_set_src(c->view_img, grid ? &ui_img_view_list : &ui_img_view_grid);
    ui_a11y_name(c->view, ui_str(grid ? S_VIEW_LIST : S_VIEW_GRID));
}

static void view_switch(lv_event_t *e)
{
    ui_page_t *p = lv_event_get_user_data(e);
    if (!p || ui_nav_top() != p || ui_nav_busy()) return;
    list_ctx_t *c = p->ctx;
    bool grid = !ui_vault_grid(c->area);
    ui_vault_grid_set(c->area, grid);
    ESP_LOGI(TAG, "vault area %d: %s", c->area, grid ? "thumbnails" : "the detail list");
    view_paint(c);
    list_refill(p);
    /* at once, with the list rows' motion: the rows or tiles in view (not
     * the card of all of them as one) */
    ui_nav_rows_play(p, c->items ? c->items : c->col);
}

/* round, 44 px, its tap area 60 x 60, at the header's right (left of a
 * folder's menu) */
static void view_button(ui_page_t *p, lv_obj_t *bar, bool folder)
{
    list_ctx_t *c = p->ctx;
    lv_obj_t *b = ui_box(bar);
    lv_obj_set_size(b, 44, 44);
    lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(b, UI_COL(UI_C_SURFACE), 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_clickable(b, true);
    lv_obj_set_ext_click_area(b, 8);
    ui_style_pressable(b, UI_C_LINE);
    lv_obj_align(b, LV_ALIGN_RIGHT_MID, folder ? -12 - 48 - 6 : -16, 0);
    c->view = b;
    c->view_img = lv_image_create(b);
    lv_obj_center(c->view_img);
    lv_obj_add_event_cb(b, view_switch, LV_EVENT_CLICKED, p);
    view_paint(c);
}

/* Photos & videos: All · Photos · Videos under the title */
static void kind_bar(ui_page_t *p)
{
    list_ctx_t *c = p->ctx;
    if (c->area != SG_AREA_PHOTOS) return;
    const char *segs[3] = { ui_str(S_KIND_ALL), ui_str(S_KIND_PHOTOS), ui_str(S_KIND_VIDEOS) };
    c->seg = ui_segment(c->col, segs, 3, kind_get(c->area, c->parent), kind_changed, p);
    lv_obj_set_width(c->seg, lv_pct(100));
}

static void list_build(ui_page_t *p, int area, uint32_t parent)
{
    list_ctx_t *c = p->ctx;
    c->serial = ++s_serial;
    c->gen = s_vgen;
    c->area = area;
    c->parent = parent;
    sg_files_node_t fn;
    bool folder = parent && sg_files_get(parent, &fn) == SG_FILES_OK;
    lv_obj_t *bar = ui_topbar(p->root, folder ? fn.name : ui_vault_area_name(area), back, NULL);
    if (!folder && area == SG_AREA_PHOTOS) {
        /* the counts per kind in the header line */
        char sub[64];
        ui_vault_count_in(area, 0, sub, sizeof(sub));
        title_two(bar, ui_vault_area_name(area), sub);
    }
    if (folder) {
        char sub[64];
        if (fn.flags & SG_FILES_FOLDER_CONTACT) snprintf(sub, sizeof(sub), ui_str(S_FROM_CHAT), ui_vault_area_name(area));
        else snprintf(sub, sizeof(sub), "%s", ui_vault_area_name(area));
        title_two(bar, fn.name, sub);
        /* the folder's menu: rename, delete */
        lv_obj_t *d = ui_box(bar);
        lv_obj_set_size(d, 48, 48);
        lv_obj_align(d, LV_ALIGN_RIGHT_MID, -12, 0);
        lv_obj_set_clickable(d, true);
        lv_image_set_src(lv_image_create(d), &ui_img_dots);
        lv_obj_center(lv_obj_get_child(d, 0));
        lv_obj_add_event_cb(d, folder_menu, LV_EVENT_CLICKED, p);
    }
    view_button(p, bar, folder);
    c->col = list_col(p, 32 + 58 + 18);
    kind_bar(p);
    list_fill(p, c);
    plates(p);
    c->t = lv_timer_create(cells_tick, 100, p);
}

static void list_destroy(ui_page_t *p)
{
    list_ctx_t *c = p->ctx;
    if (c->t) lv_timer_delete(c->t);
    c->t = NULL;
    cells_free(c);
    items_free(c);
}

static void area_build(ui_page_t *p)
{
    list_build(p, (int)p->arg, 0);
}

static void folder_build(ui_page_t *p)
{
    sg_files_node_t n;
    int area = sg_files_get((uint32_t)p->arg, &n) == SG_FILES_OK ? n.area : SG_AREA_FILES;
    list_build(p, area, (uint32_t)p->arg);
}

static void list_shown(ui_page_t *p)
{
    /* back from a change elsewhere: the list as it is now (not after a
     * sheet of its own rose: that would take the sheet with it) */
    list_ctx_t *c = p->ctx;
    if (c->gen != s_vgen) ui_nav_rebuild(p);
}

const ui_page_def_t ui_pg_vault_area = {
    .name = "vault area",
    .build = area_build,
    .destroy = list_destroy,
    .shown = list_shown,
    .ctx_size = sizeof(list_ctx_t),
};

const ui_page_def_t ui_pg_vault_folder = {
    .name = "vault folder",
    .build = folder_build,
    .destroy = list_destroy,
    .shown = list_shown,
    .ctx_size = sizeof(list_ctx_t),
};

/* ======================================================================
 * changes on the worker
 * ====================================================================*/

typedef enum { OP_DELETE, OP_MOVE, OP_COPY, OP_SAVE, OP_RENAME, OP_NEW_FOLDER } op_kind_t;

typedef struct {
    op_kind_t kind;
    uint32_t ids[SEL_MAX];
    int n;
    uint32_t dest;              /* MOVE, COPY, SAVE: the folder; NEW_FOLDER: the parent */
    int area;
    int8_t slot;                /* SAVE */
    char msg_id[SG_XFTP_MSGID_MAX + 1];
    char name[SG_FILES_NAME_MAX];
    int rc;
    uint32_t made;              /* NEW_FOLDER: its id */
    const ui_page_def_t *back_to;
    int pops;
} op_t;

static void op_run(void *arg)
{
    op_t *o = arg;
    o->rc = 0;
    switch (o->kind) {
    case OP_DELETE:
        for (int i = 0; i < o->n && !o->rc; i++) o->rc = sg_files_delete(o->ids[i]);
        break;
    case OP_MOVE:
        for (int i = 0; i < o->n && !o->rc; i++) o->rc = sg_files_move(o->ids[i], o->dest);
        break;
    case OP_COPY:
        for (int i = 0; i < o->n && !o->rc; i++) o->rc = sg_files_copy(o->ids[i], o->dest, NULL);
        break;
    case OP_SAVE:
        o->rc = sg_files_chat_save(o->slot, o->msg_id, o->dest, NULL);
        break;
    case OP_RENAME:
        o->rc = sg_files_rename(o->ids[0], o->name);
        break;
    case OP_NEW_FOLDER:
        o->rc = sg_files_folder_new((sg_area_t)o->area, o->dest, o->name, &o->made);
        break;
    }
}

static void op_done(void *arg)
{
    op_t *o = arg;
    s_vgen++;
    ESP_LOGI(TAG, "vault change %d of %d item(s): %d", (int)o->kind, o->n, o->rc);
    if (o->rc == SG_FILES_ERR_DEPTH) ui_toast(ui_str(S_VAULT_TOO_DEEP));
    else if (o->rc == SG_FILES_ERR_FULL) ui_toast(ui_str(S_VAULT_FULL));
    if (o->back_to) ui_nav_pop_to(o->back_to);
    else for (int i = 0; i < o->pops; i++) ui_nav_pop();
    ui_nav_rebuild_kind(&ui_pg_vault_area);
    ui_nav_rebuild_kind(&ui_pg_vault_folder);
    sodium_memzero(o, sizeof(*o));
    lv_free(o);
}

static bool op_start(op_t *o)
{
    if (!ui_work(op_run, op_done, o)) {
        lv_free(o);
        return false;
    }
    return true;
}

/* ======================================================================
 * the name page (new folder, rename)
 * ====================================================================*/

static struct {
    op_kind_t kind;
    int area;
    uint32_t id;                /* RENAME: the node; NEW_FOLDER: the parent */
    char name[SG_FILES_NAME_MAX];
    bool for_move;              /* NEW_FOLDER from VaultMove: it is chosen there */
} s_name;

typedef struct {
    lv_obj_t *ta, *kb;
} name_ctx_t;

static void name_save(void *user)
{
    ui_page_t *p = user;
    name_ctx_t *c = p->ctx;
    const char *t = lv_textarea_get_text(c->ta);
    while (*t == ' ') t++;
    if (!t[0] || ui_nav_busy()) return;
    op_t *o = lv_malloc_zeroed(sizeof(*o));
    if (!o) return;
    o->kind = s_name.kind;
    o->area = s_name.area;
    o->dest = s_name.id;
    o->ids[0] = s_name.id;
    o->n = 1;
    snprintf(o->name, sizeof(o->name), "%s", t);
    o->pops = 1;
    op_start(o);
}

static void name_save_ev(lv_event_t *e)
{
    name_save(lv_event_get_user_data(e));
}

static void name_build(ui_page_t *p)
{
    name_ctx_t *c = p->ctx;
    lv_obj_t *bar = ui_topbar(p->root, ui_str(s_name.kind == OP_RENAME ? S_RENAME : S_NEW_FOLDER), back, NULL);
    lv_obj_t *sv = ui_box(bar);
    lv_obj_set_size(sv, LV_SIZE_CONTENT, 48);
    lv_obj_set_style_pad_hor(sv, 6, 0);
    lv_obj_align(sv, LV_ALIGN_RIGHT_MID, -UI_SPACE_4, 0);
    lv_obj_set_clickable(sv, true);
    lv_obj_center(ui_label(sv, UI_F_HEAD, UI_C_ACC, 0, ui_str(S_SAVE)));
    lv_obj_add_event_cb(sv, name_save_ev, LV_EVENT_CLICKED, p);
    lv_obj_t *col = ui_box(p->root);
    lv_obj_set_pos(col, 0, UI_TOPBAR_H);
    lv_obj_set_size(col, UI_W, UI_H - UI_TOPBAR_H - UI_KB_H);
    lv_obj_set_style_pad_top(col, 20, 0);
    lv_obj_set_style_pad_hor(col, 24, 0);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col, 10, 0);
    lv_obj_move_background(col);
    ui_cap(col, ui_str(s_name.kind == OP_RENAME ? S_FILE_NAME : S_FOLDER_NAME));
    lv_obj_t *f = ui_box(col);
    lv_obj_set_size(f, lv_pct(100), 56);
    lv_obj_set_style_radius(f, 14, 0);
    lv_obj_set_style_bg_color(f, UI_COL(UI_C_SURFACE), 0);
    lv_obj_set_style_bg_opa(f, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(f, 2, 0);
    lv_obj_set_style_border_color(f, UI_COL(UI_C_ACC_BORDER), 0);
    lv_obj_set_style_pad_hor(f, 18, 0);
    c->ta = lv_textarea_create(f);
    lv_obj_remove_style_all(c->ta);
    lv_obj_set_width(c->ta, lv_pct(100));
    lv_textarea_set_one_line(c->ta, true);
    lv_obj_set_style_text_font(c->ta, &ui_font_sg_600_19, 0);
    lv_obj_set_style_text_color(c->ta, UI_COL(UI_C_TEXT), 0);
    lv_obj_set_style_border_side(c->ta, LV_BORDER_SIDE_LEFT, LV_PART_CURSOR);
    lv_obj_set_style_border_width(c->ta, 2, LV_PART_CURSOR);
    lv_obj_set_style_border_color(c->ta, UI_COL(UI_C_ACC), LV_PART_CURSOR);
    lv_obj_set_style_anim_duration(c->ta, 500, LV_PART_CURSOR);
    lv_obj_set_height(c->ta, LV_SIZE_CONTENT);
    lv_obj_center(c->ta);
    lv_textarea_set_max_length(c->ta, 40);
    lv_textarea_set_text(c->ta, s_name.name);
    lv_obj_add_state(c->ta, LV_STATE_FOCUSED);
    c->kb = ui_kb_create(p->root, c->ta, S_SAVE, true, name_save, p);
}

static void name_destroy(ui_page_t *p)
{
    name_ctx_t *c = p->ctx;
    if (c->ta) lv_textarea_set_text(c->ta, "");
}

const ui_page_def_t ui_pg_vault_name = {
    .name = "vault name",
    .build = name_build,
    .destroy = name_destroy,
    .ctx_size = sizeof(name_ctx_t),
};

static void name_open(op_kind_t kind, int area, uint32_t id, const char *initial)
{
    sodium_memzero(&s_name, sizeof(s_name));
    s_name.kind = kind;
    s_name.area = area;
    s_name.id = id;
    snprintf(s_name.name, sizeof(s_name.name), "%s", initial ? initial : "");
    ui_nav_push(&ui_pg_vault_name, 0, UI_TR_PUSH);
}

static void new_folder(lv_event_t *e)
{
    (void)e;
    ui_page_t *p = ui_nav_top();
    if (!p || ui_nav_busy()) return;
    list_ctx_t *c = p->ctx;
    if (sg_files_depth(c->parent) >= SG_FILES_DEPTH_MAX && c->parent) {
        ui_toast(ui_str(S_VAULT_TOO_DEEP));
        return;
    }
    name_open(OP_NEW_FOLDER, c->area, c->parent, "");
}

/* ---- the folder's menu ---- */

static void folder_rename(void *user)
{
    uint32_t id = (uint32_t)(uintptr_t)user;
    sg_files_node_t n;
    if (sg_files_get(id, &n) == SG_FILES_OK) name_open(OP_RENAME, n.area, id, n.name);
}

static void folder_delete_yes(void *user)
{
    op_t *o = lv_malloc_zeroed(sizeof(*o));
    if (!o) return;
    o->kind = OP_DELETE;
    o->ids[0] = (uint32_t)(uintptr_t)user;
    o->n = 1;
    o->pops = 1;
    op_start(o);
}

static void folder_delete(void *user)
{
    uint32_t id = (uint32_t)(uintptr_t)user;
    ui_page_t *p = ui_nav_top();
    sg_files_node_t n;
    if (!p || sg_files_get(id, &n) != SG_FILES_OK) return;
    int cnt = sg_files_count_in(id);
    char t[64];
    if (cnt > 0) snprintf(t, sizeof(t), ui_str(S_DEL_FOLDER_N), cnt);
    else snprintf(t, sizeof(t), "%s", ui_str(S_DEL_FOLDER));
    ui_sheet(p->root, &ui_img_lr_trash_56, t,
             (n.flags & SG_FILES_FOLDER_CONTACT) ? ui_str(S_DEL_CONTACT_FOLDER_TEXT) : NULL, ui_str(S_DELETE), true,
             folder_delete_yes, user);
}

static void folder_menu(lv_event_t *e)
{
    ui_page_t *p = lv_event_get_user_data(e);
    list_ctx_t *c = p->ctx;
    if (ui_nav_busy()) return;
    sg_files_node_t n;
    if (sg_files_get(c->parent, &n) != SG_FILES_OK) return;
    lv_obj_t *s = ui_sheet(p->root, NULL, n.name, NULL, NULL, false, NULL, NULL);
    ui_sheet_option(s, ui_str(S_RENAME), UI_SHEET_OUTLINE, folder_rename, (void *)(uintptr_t)c->parent);
    ui_sheet_option(s, ui_str(S_DELETE), UI_SHEET_DANGER, folder_delete, (void *)(uintptr_t)c->parent);
}

/* ======================================================================
 * VaultSelect
 * ====================================================================*/

static void select_start(lv_event_t *e)
{
    (void)e;
    ui_page_t *p = ui_nav_top();
    if (!p || ui_nav_busy()) return;
    list_ctx_t *c = p->ctx;
    memset(&s_sel, 0, sizeof(s_sel));
    s_sel.area = c->area;
    s_sel.parent = c->parent;
    s_sel.origin = p->def;
    ui_nav_push(&ui_pg_vault_select, 0, UI_TR_PUSH);
}

static void sel_cancel(lv_event_t *e)
{
    (void)e;
    s_sel.n = 0;
    ui_nav_pop();
}

static void sel_all(lv_event_t *e)
{
    (void)e;
    sg_files_node_t *nodes = heap_caps_calloc(LIST_MAX, sizeof(sg_files_node_t), MALLOC_CAP_SPIRAM);
    if (!nodes) return;
    int n = sg_files_list((sg_area_t)s_sel.area, s_sel.parent, nodes, LIST_MAX);
    int kind = kind_get(s_sel.area, s_sel.parent);
    s_sel.n = 0;
    for (int i = 0; i < n && i < LIST_MAX && s_sel.n < SEL_MAX; i++) {
        if (kind_shows(kind, &nodes[i])) s_sel.ids[s_sel.n++] = nodes[i].id;    /* what is shown */
    }
    heap_caps_free(nodes);
    ui_page_t *p = ui_nav_top();
    if (p) ui_nav_rebuild(p);
}

static void sel_move(lv_event_t *e);
static void sel_copy(lv_event_t *e);
static void sel_delete(lv_event_t *e);

static lv_obj_t *action(lv_obj_t *bar, const lv_image_dsc_t *img, ui_str_t label, lv_event_cb_t cb, bool on)
{
    lv_obj_t *a = ui_box(bar);
    lv_obj_set_size(a, 96, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(a, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(a, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(a, 8, 0);
    ui_overflow(a, 16);
    ui_icon(a, img, 52);
    ui_label(a, UI_F_LABEL, UI_C_TEXT, 20, ui_str(label));
    lv_obj_set_clickable(a, on);
    if (!on) lv_obj_set_style_opa(a, LV_OPA_40, 0);
    lv_obj_add_event_cb(a, cb, LV_EVENT_CLICKED, NULL);
    return a;
}

static void select_build(ui_page_t *p)
{
    list_ctx_t *c = p->ctx;
    c->serial = ++s_serial;
    c->area = s_sel.area;
    c->parent = s_sel.parent;
    c->select = true;
    c->gen = s_vgen;
    /* the top: Cancel, "3 selected", All */
    lv_obj_t *bar = ui_box(p->root);
    lv_obj_set_size(bar, UI_W, UI_TOPBAR_H);
    lv_obj_set_style_bg_color(bar, UI_COL(UI_C_BACKGROUND), 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    lv_obj_set_style_border_side(bar, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_width(bar, 1, 0);
    lv_obj_set_style_border_color(bar, UI_COL(UI_C_LINE), 0);
    lv_obj_t *cn = ui_box(bar);
    lv_obj_set_size(cn, LV_SIZE_CONTENT, 48);
    lv_obj_set_style_pad_hor(cn, 16, 0);
    lv_obj_align(cn, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_set_clickable(cn, true);
    lv_obj_center(ui_label(cn, UI_F_HEAD, UI_C_ACC, 0, ui_str(S_CANCEL)));
    lv_obj_add_event_cb(cn, sel_cancel, LV_EVENT_CLICKED, NULL);
    char t[32];
    snprintf(t, sizeof(t), ui_str(S_N_SELECTED), s_sel.n);
    c->count = ui_label(bar, UI_F_TITLE, UI_C_TEXT, 28, t);
    lv_obj_center(c->count);
    lv_obj_t *al = ui_box(bar);
    lv_obj_set_size(al, LV_SIZE_CONTENT, 48);
    lv_obj_set_style_pad_hor(al, 16, 0);
    lv_obj_align(al, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_set_clickable(al, true);
    lv_obj_center(ui_label(al, UI_F_HEAD, UI_C_ACC, 0, ui_str(S_ALL)));
    lv_obj_add_event_cb(al, sel_all, LV_EVENT_CLICKED, NULL);
    /* the list, then the bar: Move, Copy, Delete */
    c->col = list_col(p, 120);
    kind_bar(p);
    list_fill(p, c);
    lv_obj_t *ab = ui_box(p->root);
    lv_obj_set_size(ab, UI_W, 120);
    lv_obj_align(ab, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(ab, UI_COL(0x111113), 0);
    lv_obj_set_style_bg_opa(ab, LV_OPA_COVER, 0);
    lv_obj_set_style_border_side(ab, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_border_width(ab, 1, 0);
    lv_obj_set_style_border_color(ab, UI_COL(UI_C_LINE), 0);
    lv_obj_set_flex_flow(ab, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(ab, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    bool any = s_sel.n > 0;
    action(ab, &ui_img_lr_move_52, S_MOVE, sel_move, any);
    action(ab, &ui_img_lr_copy_52, S_COPY, sel_copy, any);
    action(ab, &ui_img_lr_trash_52, S_DELETE, sel_delete, any);
    c->t = lv_timer_create(cells_tick, 100, p);
}

const ui_page_def_t ui_pg_vault_select = {
    .name = "vault select",
    .build = select_build,
    .destroy = list_destroy,
    .ctx_size = sizeof(list_ctx_t),
};

static void sel_delete_yes(void *user)
{
    (void)user;
    op_t *o = lv_malloc_zeroed(sizeof(*o));
    if (!o) return;
    o->kind = OP_DELETE;
    memcpy(o->ids, s_sel.ids, sizeof(uint32_t) * (size_t)s_sel.n);
    o->n = s_sel.n;
    o->back_to = s_sel.origin;
    o->pops = s_sel.origin ? 0 : 1;
    s_sel.n = 0;
    op_start(o);
}

static void sel_delete(lv_event_t *e)
{
    (void)e;
    ui_page_t *p = ui_nav_top();
    if (!p || !s_sel.n || ui_nav_busy()) return;
    char t[64];
    snprintf(t, sizeof(t), ui_str(S_DEL_ITEMS), s_sel.n);
    ui_sheet(p->root, &ui_img_lr_trash_56, t, NULL, ui_str(S_DELETE), true, sel_delete_yes, NULL);
}

/* ======================================================================
 * VaultMove
 * ====================================================================*/

static struct {
    op_kind_t kind;             /* MOVE, COPY, SAVE */
    int area;
    uint32_t cur;               /* the folder shown (0: the area's top) */
    uint32_t chosen;            /* the folder chosen (0: none, the one shown) */
    int8_t slot;                /* SAVE */
    char msg_id[SG_XFTP_MSGID_MAX + 1];
    const ui_page_def_t *back_to;
} s_mv;

static void move_open(op_kind_t kind, int area, uint32_t cur, const ui_page_def_t *back_to)
{
    s_mv.kind = kind;
    s_mv.area = area;
    s_mv.cur = cur;
    s_mv.chosen = 0;
    s_mv.back_to = back_to;
    ui_nav_push(&ui_pg_vault_move, 0, UI_TR_PUSH);
}

static void sel_move(lv_event_t *e)
{
    (void)e;
    if (s_sel.n && !ui_nav_busy()) move_open(OP_MOVE, s_sel.area, s_sel.parent, NULL);
}

static void sel_copy(lv_event_t *e)
{
    (void)e;
    if (s_sel.n && !ui_nav_busy()) move_open(OP_COPY, s_sel.area, s_sel.parent, NULL);
}

void ui_vault_save_chat(int slot, const char *msg_id, int area)
{
    memset(&s_sel, 0, sizeof(s_sel));
    s_mv.slot = (int8_t)slot;
    snprintf(s_mv.msg_id, sizeof(s_mv.msg_id), "%s", msg_id);
    move_open(OP_SAVE, area, 0, &ui_pg_conv);
}

static void mv_pick(lv_event_t *e)
{
    uint32_t id = (uint32_t)(uintptr_t)lv_event_get_user_data(e);
    if (ui_nav_busy()) return;
    if (s_mv.chosen == id) {
        /* chosen twice: into it */
        s_mv.cur = id;
        s_mv.chosen = 0;
    } else {
        s_mv.chosen = id;
    }
    ui_page_t *p = ui_nav_top();
    if (p) ui_nav_rebuild(p);
}

static void mv_chip(lv_event_t *e)
{
    s_mv.cur = (uint32_t)(uintptr_t)lv_event_get_user_data(e);
    s_mv.chosen = 0;
    ui_page_t *p = ui_nav_top();
    if (p && !ui_nav_busy()) ui_nav_rebuild(p);
}

static void mv_new_folder(lv_event_t *e)
{
    (void)e;
    if (ui_nav_busy()) return;
    if (s_mv.cur && sg_files_depth(s_mv.cur) >= SG_FILES_DEPTH_MAX) {
        ui_toast(ui_str(S_VAULT_TOO_DEEP));
        return;
    }
    name_open(OP_NEW_FOLDER, s_mv.area, s_mv.cur, "");
}

static void mv_go(lv_event_t *e)
{
    (void)e;
    if (ui_nav_busy()) return;
    op_t *o = lv_malloc_zeroed(sizeof(*o));
    if (!o) return;
    o->kind = s_mv.kind;
    o->dest = s_mv.chosen ? s_mv.chosen : s_mv.cur;
    memcpy(o->ids, s_sel.ids, sizeof(uint32_t) * (size_t)s_sel.n);
    o->n = s_sel.n;
    o->slot = s_mv.slot;
    snprintf(o->msg_id, sizeof(o->msg_id), "%s", s_mv.msg_id);
    /* back to where it started: the chat (Save), the list or the file */
    o->back_to = s_mv.back_to ? s_mv.back_to : s_sel.origin;
    o->pops = o->back_to ? 0 : 1;
    s_sel.n = 0;
    op_start(o);
}

static void chip_add(lv_obj_t *row, const char *text, uint32_t id, bool on)
{
    if (lv_obj_get_child_count(row)) lv_image_set_src(lv_image_create(row), &ui_img_chevron_14);
    lv_obj_t *c = ui_box(row);
    lv_obj_set_size(c, LV_SIZE_CONTENT, 32);
    lv_obj_set_style_pad_hor(c, 14, 0);
    lv_obj_set_style_radius(c, UI_RADIUS_PILL, 0);
    lv_obj_set_style_bg_color(c, UI_COL(on ? UI_C_DISC : UI_C_SURFACE), 0);
    lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
    lv_obj_t *l = ui_label(c, on ? UI_F_LABEL : UI_F_BODY_S, on ? UI_C_ACC : UI_C_TEXT_SECONDARY, 19, text);
    lv_obj_center(l);
    lv_obj_set_clickable(c, !on);
    lv_obj_add_event_cb(c, mv_chip, LV_EVENT_CLICKED, (void *)(uintptr_t)id);
}

static void move_build(ui_page_t *p)
{
    list_ctx_t *c = p->ctx;
    c->area = s_mv.area;
    c->gen = s_vgen;
    char count[48], t[96];
    if (s_mv.area == SG_AREA_PHOTOS) {
        /* "Move 3 photos · 1 video" */
        int pics = 0, vids = 0;
        for (int i = 0; i < s_sel.n; i++) {
            sg_files_node_t sn;
            bool v = sg_files_get(s_sel.ids[i], &sn) == SG_FILES_OK && !sn.folder && sn.kind == SG_XFTP_KIND_VIDEO;
            if (v) vids++;
            else pics++;
        }
        count_media(pics, vids, count, sizeof(count));
    } else {
        ui_vault_count(s_mv.area, s_sel.n, count, sizeof(count));
    }
    if (s_mv.kind == OP_SAVE) snprintf(t, sizeof(t), "%s", ui_str(S_SAVE_TITLE));
    else snprintf(t, sizeof(t), ui_str(s_mv.kind == OP_COPY ? S_COPY_TITLE : S_MOVE_TITLE), count);
    ui_topbar(p->root, t, back, NULL);
    c->col = list_col(p, 32 + 58 + 18);
    /* the path: the area, then each folder down to the one shown */
    lv_obj_t *path = ui_box(c->col);
    lv_obj_set_size(path, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(path, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(path, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(path, 8, 0);
    uint32_t chain[SG_FILES_DEPTH_MAX + 1];
    int depth = 0;
    for (uint32_t f = s_mv.cur; f && depth <= SG_FILES_DEPTH_MAX;) {
        chain[depth++] = f;
        sg_files_node_t n;
        if (sg_files_get(f, &n) != SG_FILES_OK) break;
        f = n.parent;
    }
    chip_add(path, ui_vault_area_name(s_mv.area), 0, depth == 0);
    for (int i = depth - 1; i >= 0; i--) {
        sg_files_node_t n;
        if (sg_files_get(chain[i], &n) == SG_FILES_OK) chip_add(path, n.name, chain[i], i == 0);
    }
    /* My folders (with New folder), From contacts */
    sg_files_node_t *nodes = heap_caps_calloc(LIST_MAX, sizeof(sg_files_node_t), MALLOC_CAP_SPIRAM);
    int n = nodes ? sg_files_list((sg_area_t)s_mv.area, s_mv.cur, nodes, LIST_MAX) : 0;
    if (n > LIST_MAX) n = LIST_MAX;
    lv_obj_t *mine = NULL, *theirs = NULL;
    char sub[64];
    ui_cap(c->col, ui_str(s_mv.cur ? S_CAP_FOLDERS : S_CAP_MY_FOLDERS));
    mine = ui_card(c->col);
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < n; i++) {
            const sg_files_node_t *f = &nodes[i];
            if (!f->folder || sel_has(f->id)) continue;
            bool contact = (f->flags & SG_FILES_FOLDER_CONTACT) != 0;
            if (contact != (pass == 1)) continue;
            if (contact && !theirs) {
                ui_cap(c->col, ui_str(S_CAP_CONTACTS));
                theirs = ui_card(c->col);
            }
            ui_vault_count_in(s_mv.area, f->id, count, sizeof(count));
            if (contact) snprintf(sub, sizeof(sub), ui_str(S_FROM_CHAT_N), count);
            else snprintf(sub, sizeof(sub), "%s", count);
            lv_obj_t *r;
            row_new(contact ? theirs : mine, &r, f->name, sub, false);
            lv_obj_t *mk = contact ? contact_mark(r, f->name) : icon_tile(r, &ui_img_folder_22, TILE_BG);
            lv_obj_move_to_index(mk, 0);
            if (s_mv.chosen == f->id) {
                lv_obj_set_style_radius(r, 16, 0);
                lv_obj_set_style_border_side(r, LV_BORDER_SIDE_FULL, 0);
                lv_obj_set_style_border_width(r, 2, 0);
                lv_obj_set_style_border_color(r, UI_COL(UI_C_ACC), 0);
                lv_obj_set_style_bg_color(r, UI_COL(UI_C_ROW_SELECTED), 0);
                lv_obj_set_style_bg_opa(r, LV_OPA_COVER, 0);
            }
            lv_obj_add_event_cb(r, mv_pick, LV_EVENT_CLICKED, (void *)(uintptr_t)f->id);
        }
        if (pass == 0) {
            /* New folder, in the list */
            lv_obj_t *r;
            snprintf(sub, sizeof(sub), ui_str(S_IN_FOLDER),
                     s_mv.cur ? (sg_files_get(s_mv.cur, &nodes[LIST_MAX - 1]) == SG_FILES_OK ? nodes[LIST_MAX - 1].name : "")
                              : ui_str(S_CAP_MY_FOLDERS));
            if (!s_mv.cur) snprintf(sub, sizeof(sub), ui_str(S_IN_FOLDER), ui_str(S_MY_FOLDERS));
            row_new(mine, &r, ui_str(S_NEW_FOLDER), sub, false);
            lv_obj_t *mk = ui_icon(r, &ui_img_lr_plus_44, 44);
            lv_obj_move_to_index(mk, 0);
            lv_obj_add_event_cb(r, mv_new_folder, LV_EVENT_CLICKED, NULL);
        }
    }
    if (nodes) {
        sodium_memzero(nodes, LIST_MAX * sizeof(sg_files_node_t));
        heap_caps_free(nodes);
    }
    /* the plate: Move to (the chosen folder, or the one shown) */
    const char *dest = ui_vault_area_name(s_mv.area);
    sg_files_node_t dn;
    uint32_t d = s_mv.chosen ? s_mv.chosen : s_mv.cur;
    if (d && sg_files_get(d, &dn) == SG_FILES_OK) dest = dn.name;
    snprintf(t, sizeof(t), ui_str(s_mv.kind == OP_COPY ? S_COPY_TO : s_mv.kind == OP_SAVE ? S_SAVE_TO : S_MOVE_TO),
             dest);
    ui_plate(p->root, t, mv_go, NULL);
}

static void move_shown(ui_page_t *p)
{
    list_ctx_t *c = p->ctx;
    if (c->gen != s_vgen) ui_nav_rebuild(p);
}

const ui_page_def_t ui_pg_vault_move = {
    .name = "vault move",
    .build = move_build,
    .shown = move_shown,
    .ctx_size = sizeof(list_ctx_t),
};

/* ======================================================================
 * FileDetail
 * ====================================================================*/

static struct {
    uint32_t item;              /* the vault item, 0: a file only in the chat */
    int8_t slot;
    char msg_id[SG_XFTP_MSGID_MAX + 1];
    char from[40];
} s_fd;

typedef struct {
    uint32_t gen;
} fd_ctx_t;

static void fd_move(lv_event_t *e)
{
    (void)e;
    sg_files_node_t n;
    if (ui_nav_busy() || sg_files_get(s_fd.item, &n) != SG_FILES_OK) return;
    memset(&s_sel, 0, sizeof(s_sel));
    s_sel.ids[s_sel.n++] = s_fd.item;
    s_sel.origin = &ui_pg_file_detail;
    move_open(OP_MOVE, n.area, n.parent, NULL);
}

static void fd_copy(lv_event_t *e)
{
    (void)e;
    sg_files_node_t n;
    if (ui_nav_busy() || sg_files_get(s_fd.item, &n) != SG_FILES_OK) return;
    memset(&s_sel, 0, sizeof(s_sel));
    s_sel.ids[s_sel.n++] = s_fd.item;
    s_sel.origin = &ui_pg_file_detail;
    move_open(OP_COPY, n.area, n.parent, NULL);
}

static void fd_rename(lv_event_t *e)
{
    (void)e;
    sg_files_node_t n;
    if (!ui_nav_busy() && sg_files_get(s_fd.item, &n) == SG_FILES_OK) name_open(OP_RENAME, n.area, s_fd.item, n.name);
}

static void fd_delete_yes(void *user)
{
    (void)user;
    op_t *o = lv_malloc_zeroed(sizeof(*o));
    if (!o) return;
    o->kind = OP_DELETE;
    o->ids[0] = s_fd.item;
    o->n = 1;
    o->pops = 1;
    op_start(o);
}

static void fd_delete(lv_event_t *e)
{
    (void)e;
    ui_page_t *p = ui_nav_top();
    if (!p || ui_nav_busy()) return;
    ui_sheet(p->root, &ui_img_lr_trash_56, ui_str(S_DEL_ITEM_TITLE), ui_str(S_DEL_ITEM_TEXT), ui_str(S_DELETE), true,
             fd_delete_yes, NULL);
}

static void fd_row(lv_obj_t *card, ui_str_t key, const char *value)
{
    lv_obj_t *r = ui_box(card);
    lv_obj_set_size(r, lv_pct(100), 56);
    lv_obj_set_style_pad_hor(r, 16, 0);
    if (lv_obj_get_child_count(card) > 1) {
        lv_obj_set_style_border_side(r, LV_BORDER_SIDE_TOP, 0);
        lv_obj_set_style_border_width(r, 1, 0);
        lv_obj_set_style_border_color(r, UI_COL(UI_C_LINE), 0);
    }
    lv_obj_t *k = ui_label(r, UI_F_BODY_S, UI_C_TEXT_SECONDARY, 20, ui_str(key));
    lv_obj_align(k, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_t *v = ui_label(r, UI_F_LABEL, UI_C_TEXT, 20, value);
    lv_label_set_long_mode(v, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_max_width(v, 260, 0);
    lv_obj_align(v, LV_ALIGN_RIGHT_MID, 0, 0);
}

static void fd_build(ui_page_t *p)
{
    ((fd_ctx_t *)p->ctx)->gen = s_vgen;
    sg_files_node_t n;
    memset(&n, 0, sizeof(n));
    n.duration = -1;
    bool item = s_fd.item && sg_files_get(s_fd.item, &n) == SG_FILES_OK;
    p4_file_t f;
    bool chat = !item && s_fd.msg_id[0] && p4_files_get(s_fd.slot, s_fd.msg_id, &f);
    bool voice = item ? n.area == SG_AREA_VOICE : chat && f.kind == SG_XFTP_KIND_VOICE;
    const char *name = item ? n.name : chat ? f.name : "";
    uint64_t size = item ? n.size : chat ? f.size : 0;
    ui_topbar(p->root, ui_str(voice ? S_FILE_VOICE : S_FILE_FILE), back, NULL);
    lv_obj_t *col = ui_box(p->root);
    lv_obj_set_pos(col, 0, UI_TOPBAR_H);
    lv_obj_set_size(col, UI_W, UI_H - UI_TOPBAR_H - 140);
    lv_obj_set_style_pad_top(col, 26, 0);
    lv_obj_set_style_pad_hor(col, 24, 0);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(col, 8, 0);
    ui_scroll_ver(col);
    lv_obj_move_background(col);
    /* the tile: 104, radius 30, #2A2416, 0 0 30px gold .18 */
    lv_obj_t *t = ui_box(col);
    lv_obj_set_size(t, 104, 104);
    lv_obj_set_style_radius(t, 30, 0);
    lv_obj_set_style_bg_color(t, UI_COL(UI_C_DISC), 0);
    lv_obj_set_style_bg_opa(t, LV_OPA_COVER, 0);
    lv_obj_set_style_shadow_color(t, UI_COL(UI_C_ACC), 0);
    lv_obj_set_style_shadow_width(t, 30, 0);
    lv_obj_set_style_shadow_opa(t, 46, 0);
    lv_obj_t *ic = lv_image_create(t);
    lv_image_set_src(ic, voice ? &ui_img_mic_48 : &ui_img_doc_48);
    lv_obj_center(ic);
    lv_obj_t *nm = ui_label_center(col, UI_F_TITLE, UI_C_TEXT, 28, UI_W - 48,
                                   voice ? ui_str(S_FILE_VOICE) : name);
    lv_obj_set_style_pad_top(nm, 10, 0);
    char ty[12], sz[16], sub[48];
    const char *dot = strrchr(name, '.');
    if (dot && dot[1] && strlen(dot + 1) <= 5) {
        size_t k = 0;
        for (const char *s = dot + 1; *s && k + 1 < sizeof(ty); s++) ty[k++] = (char)toupper((unsigned char)*s);
        ty[k] = '\0';
    } else {
        snprintf(ty, sizeof(ty), "%s", ui_str(S_FILE_FILE));
    }
    ui_size_text(size, sz, sizeof(sz));
    if (voice && n.duration >= 0) snprintf(sub, sizeof(sub), "%ld:%02ld · %s", (long)(n.duration / 60),
                                           (long)(n.duration % 60), sz);
    else snprintf(sub, sizeof(sub), "%s · %s", ty, sz);
    ui_label(col, UI_F_BODY_S, UI_C_TEXT_SECONDARY, 20, sub);
    lv_obj_t *card = ui_card(col);
    lv_obj_set_style_margin_top(card, 22, 0);
    lv_obj_set_width(card, lv_pct(100));
    char v[96];
    /* from: the contact folder it lies in, else the chat's contact */
    v[0] = '\0';
    if (item) {
        sg_files_node_t up = n;
        for (int i = 0; i <= SG_FILES_DEPTH_MAX && up.parent; i++) {
            if (sg_files_get(up.parent, &up) != SG_FILES_OK) break;
            if (up.flags & SG_FILES_FOLDER_CONTACT) {
                snprintf(v, sizeof(v), "%s", up.name);
                break;
            }
        }
    }
    if (!v[0]) snprintf(v, sizeof(v), "%s", s_fd.from);
    if (v[0]) fd_row(card, S_FD_FROM, v);
    char d[40], tm[8];
    int64_t when = item ? n.added : 0;
    if (when > 0) {
        ui_time_day(when, d, sizeof(d));
        ui_time_clock(when, tm, sizeof(tm));
        snprintf(v, sizeof(v), "%s, %s", d, tm);
        fd_row(card, S_FD_RECEIVED, v);
    }
    if (item) {
        char path[96] = "";
        sg_files_folder_path(n.id, path, sizeof(path));
        if (path[0]) snprintf(v, sizeof(v), "%s / %s", ui_vault_area_name(n.area), path);
        else snprintf(v, sizeof(v), "%s", ui_vault_area_name(n.area));
        fd_row(card, S_FD_IN_VAULT, v);
    } else {
        fd_row(card, S_FD_IN_VAULT, ui_str(S_FD_NOT_KEPT));
    }
    char note[200];
    if (voice) snprintf(note, sizeof(note), "%s", ui_str(S_FD_CANNOT_VOICE));
    else snprintf(note, sizeof(note), ui_str(S_FD_CANNOT), ty);
    lv_obj_t *nt = ui_label_center(col, UI_F_SUB, UI_C_TEXT_SECONDARY, 20, UI_W - 48, note);
    lv_obj_set_style_pad_top(nt, 16, 0);
    if (!item) return;
    lv_obj_t *ab = ui_box(p->root);
    lv_obj_set_size(ab, UI_W, 110);
    lv_obj_align(ab, LV_ALIGN_BOTTOM_MID, 0, -20);
    lv_obj_set_flex_flow(ab, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(ab, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_hor(ab, 40, 0);
    action(ab, &ui_img_lr_move_52, S_MOVE, fd_move, true);
    action(ab, &ui_img_lr_copy_52, S_COPY, fd_copy, true);
    action(ab, &ui_img_lr_pencil_52, S_RENAME, fd_rename, true);
    action(ab, &ui_img_lr_trash_52, S_DELETE, fd_delete, true);
}

static void fd_shown(ui_page_t *p)
{
    if (((fd_ctx_t *)p->ctx)->gen != s_vgen) ui_nav_rebuild(p);
}

const ui_page_def_t ui_pg_file_detail = {
    .name = "file",
    .build = fd_build,
    .shown = fd_shown,
    .ctx_size = sizeof(fd_ctx_t),
};

void ui_vault_file_detail(uint32_t item, int slot, const char *msg_id, const char *from)
{
    sodium_memzero(&s_fd, sizeof(s_fd));
    s_fd.item = item;
    s_fd.slot = (int8_t)slot;
    snprintf(s_fd.msg_id, sizeof(s_fd.msg_id), "%s", msg_id ? msg_id : "");
    snprintf(s_fd.from, sizeof(s_fd.from), "%s", from ? from : "");
    ui_nav_push(&ui_pg_file_detail, 0, UI_TR_PUSH);
}

/* an item tapped: a photo in the viewer, a note on its page, else its details */
static void open_item(uint32_t id)
{
    sg_files_node_t n;
    if (sg_files_get(id, &n) != SG_FILES_OK) return;
    if (n.area == SG_AREA_PHOTOS) ui_files_view_item(id, n.added);
    else if (n.area == SG_AREA_NOTES && n.note) ui_nav_push(&ui_pg_note, (intptr_t)n.note, UI_TR_PUSH);
    else ui_vault_file_detail(id, -1, NULL, NULL);
}

void ui_vault_open_item(uint32_t id)
{
    open_item(id);
}

void ui_vault_files_wipe(void)
{
    sodium_memzero(&s_fd, sizeof(s_fd));
    sodium_memzero(&s_mv, sizeof(s_mv));
    sodium_memzero(&s_name, sizeof(s_name));
    sodium_memzero(&s_sel, sizeof(s_sel));
    memset(s_kinds, 0, sizeof(s_kinds));
    s_kind_next = 0;
}
