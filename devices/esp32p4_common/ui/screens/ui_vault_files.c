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
 * to the card and deleting destroys files: they run on the UI worker.
 * Pictures come from the file service (p4_files.h), decoded only while
 * their cells are near the screen. Names are never logged.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_screens.h"
#include "ui_apps.h"
#include "ui_menu.h"
#include "widgets/ui_keyboard.h"
#include "fonts/ui_fonts.h"
#include "p4_files.h"
#include "sg_files.h"
#include "sg_ftype.h"
#include "sg_meta.h"
#include "sg_vault.h"
#include "ui_spaces.h"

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

static const ui_str_t s_area_name[SG_AREA_COUNT] = { S_AREA_PHOTOS, S_AREA_NOTES, S_AREA_FILES, S_AREA_VOICE,
                                                      S_AREA_VIDEOS, S_AREA_DOCUMENTS, S_AREA_AUDIO };

const char *ui_vault_area_name(int area)
{
    return ui_str(s_area_name[area >= 0 && area < SG_AREA_COUNT ? area : SG_AREA_FILES]);
}

/* "24 photos", "1 note" */
void ui_vault_count(int area, int n, char *out, size_t cap)
{
    static const ui_str_t one[] = { S_N_PHOTOS_1, S_N_NOTES_1, S_N_FILES_1, S_N_VOICE_1, S_N_VIDEOS_1, S_N_DOCS_1,
                                    S_N_FILES_1 };
    static const ui_str_t many[] = { S_N_PHOTOS, S_N_NOTES, S_N_FILES, S_N_VOICE, S_N_VIDEOS, S_N_DOCS, S_N_FILES };
    int a = area >= 0 && area < SG_AREA_COUNT ? area : -1;
    if (n == 1) snprintf(out, cap, "%s", ui_str(a >= 0 ? one[a] : S_N_ITEMS_1));
    else snprintf(out, cap, ui_str(a >= 0 ? many[a] : S_N_ITEMS), n);
}

/* what an area (folder 0) or a folder holds */
void ui_vault_count_in(int area, uint32_t folder, char *out, size_t cap)
{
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
    lv_obj_t *view, *view_img;  /* the view switch (addendum 3) */
    lv_obj_t *items;            /* the first card or grid of items (their rows come in) */
    bool located;               /* VaultSelect over the items with a location */
    lv_obj_t *progress;         /* VaultSelect: "Cleaning 3 of 12" */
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
    bool located;                   /* addendum 4: the items with a location (VaultHome's card) */
    ui_page_t *inplace;             /* the area or folder page choosing on itself (Sascha: no new page) */
} s_sel;

/* Clean on several (addendum 4): how far it is, for the progress line */
static volatile int s_clean_cur, s_clean_total;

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
    /* VaultSelectMeta: 26 px, the accent's gradient with a dark tick, or a
     * grey ring */
    lv_obj_t *m = ui_box(parent);
    lv_obj_set_size(m, 26, 26);
    lv_obj_set_style_radius(m, 13, 0);
    if (on) {
        lv_obj_set_style_bg_color(m, UI_COL(UI_C_ACC), 0);
        lv_obj_set_style_bg_grad_color(m, lv_color_darken(UI_COL(UI_C_ACC), 48), 0);
        lv_obj_set_style_bg_grad_dir(m, LV_GRAD_DIR_VER, 0);
        lv_obj_set_style_bg_opa(m, LV_OPA_COVER, 0);
        lv_obj_set_style_shadow_color(m, UI_COL(UI_C_ACC), 0);
        lv_obj_set_style_shadow_width(m, 10, 0);
        lv_obj_set_style_shadow_opa(m, 120, 0);
        lv_obj_t *c = lv_image_create(m);
        lv_image_set_src(c, &ui_img_check_dark_16);
        lv_obj_center(c);
    } else {
        lv_obj_set_style_border_width(m, 2, 0);
        lv_obj_set_style_border_color(m, UI_COL(0x8A8A92), 0);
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
    else if (sg_ftype_label((sg_ftype_t)n->ftype)) snprintf(ty, sizeof(ty), "%s", sg_ftype_label((sg_ftype_t)n->ftype));
    else ui_file_type(n->name, ty, sizeof(ty));      /* what its bytes are (addendum 4), else its name */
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
    if (c->progress && s_clean_total && !lv_obj_is_hidden(c->progress)) {
        char t[48];
        snprintf(t, sizeof(t), ui_str(S_CLEAN_PROGRESS), s_clean_cur ? s_clean_cur : 1, s_clean_total);
        lv_label_set_text(c->progress, t);
    }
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
    if (p->def == &ui_pg_vault_select || s_sel.inplace == p) {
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

/* choosing several on the page itself: it is built again with the boxes,
 * no transition, no new page (first: the item a long press chose, or 0) */
static void sel_enter(ui_page_t *p, uint32_t first)
{
    list_ctx_t *c = p->ctx;
    memset(&s_sel, 0, sizeof(s_sel));
    s_sel.area = c->area;
    s_sel.parent = c->parent;
    s_sel.origin = p->def;          /* Move and Copy come back here */
    s_sel.inplace = p;
    if (first) s_sel.ids[s_sel.n++] = first;
    ui_nav_rebuild(p);
}

static ui_page_t *s_hold_page;
static uint32_t s_hold_id;

static void hold_async(void *arg)
{
    (void)arg;
    ui_page_t *p = s_hold_page;
    s_hold_page = NULL;
    if (p && ui_nav_top() == p && !ui_nav_busy()) sel_enter(p, s_hold_id);
}

/* a long press on an item in an area or folder: choosing several starts
 * with it (VaultSelectMeta) */
static void copy_to_folders(uint32_t item, const ui_page_def_t *origin);

/* template release 1, section 10: a long press on a file offers "Copy to
 * my folders" and "Copy to Space" (both make links: the main copy stays
 * where it is), and choosing several as before */
static uint32_t s_ctx_item;
static const ui_page_def_t *s_ctx_page;

static void ctx_copy_folders(void *u)
{
    (void)u;
    copy_to_folders(s_ctx_item, s_ctx_page);
}

static void ctx_copy_space(void *u)
{
    (void)u;
    ui_spaces_add_file_sheet(s_ctx_item);
}

static void ctx_several(void *u)
{
    (void)u;
    ui_page_t *p = ui_nav_top();
    if (!p || p->def != s_ctx_page) return;
    s_hold_page = p;
    s_hold_id = s_ctx_item;
    lv_async_call(hold_async, NULL);
}

static void hold_node(lv_event_t *e)
{
    uint32_t id = (uint32_t)(uintptr_t)lv_event_get_user_data(e);
    ui_page_t *p = ui_nav_top();
    if (!p || ui_nav_busy() || p->def == &ui_pg_vault_select || s_sel.inplace == p) return;
    if (p->def != &ui_pg_vault_area && p->def != &ui_pg_vault_folder) return;
    sg_files_node_t n;
    if (sg_files_get(id, &n) == SG_FILES_OK && !n.folder) {
        s_ctx_item = id;
        s_ctx_page = p->def;
        /* Phone 24b: the menu component (ui_menu.c) */
        char sub[96];
        item_sub(&n, sub, sizeof(sub));
        lv_obj_t *s = ui_menu(p->root, n.name, sub);
        /* Phone 24b: one name for each action in every menu (the chat file menu's) */
        ui_menu_item(s, &ui_img_lr_folder_44, ui_str(S_VF_COPY_FOLDERS), ui_str(S_FS_SAVE_SUB), UI_MENU_CHEVRON,
                     ctx_copy_folders, NULL);
        ui_menu_item(s, &ui_img_lr_space_44, ui_str(S_VF_COPY_SPACE), ui_str(S_FS_SPACE_SUB), UI_MENU_CHEVRON,
                     ctx_copy_space, NULL);
        ui_menu_item(s, &ui_img_lr_select_44, ui_str(S_VF_SEVERAL), NULL, 0, ctx_several, NULL);
        ESP_LOGI(TAG, "vault: a file's long press");
        return;
    }
    ESP_LOGI(TAG, "vault: choosing several, from a long press");
    /* after this event: the rebuild deletes the pressed item (no click
     * follows it then) */
    s_hold_page = p;
    s_hold_id = id;
    lv_async_call(hold_async, NULL);
}

/* the shield of a stored file's details, at the bottom right of its
 * picture or icon (VaultSelectMeta) */
static void mark_badge(lv_obj_t *parent, const sg_files_node_t *f, int32_t dx, int32_t dy)
{
    /* template release 1: a file linked into a Space shows a link mark
     * at its top right */
    if (!f->folder && ui_spaces_file_linked(f->id)) {
        lv_obj_t *lk = ui_box(parent);
        lv_obj_set_size(lk, 22, 22);
        lv_obj_set_style_radius(lk, 11, 0);
        lv_obj_set_style_bg_color(lk, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(lk, 170, 0);
        lv_obj_set_ignore_layout(lk, true);
        lv_obj_set_clickable(lk, false);
        lv_obj_align(lk, LV_ALIGN_TOP_RIGHT, -dx, -dy);
        lv_obj_t *im = lv_image_create(lk);
        lv_image_set_src(im, &ui_img_link_14);
        lv_obj_center(im);
    }
    const lv_image_dsc_t *img = f->mark == SG_MARK_CLEAN ? &ui_img_shield_clean
                              : f->mark == SG_MARK_META ? &ui_img_shield_meta
                              : f->mark == SG_MARK_LOCATION ? &ui_img_shield_loc
                              : f->mark == SG_MARK_UNREADABLE ? &ui_img_shield_unknown : NULL;
    if (f->ttl > 0) {
        /* from a disappearing message: a timer at the top left */
        lv_obj_t *t = ui_box(parent);
        lv_obj_set_size(t, 22, 22);
        lv_obj_set_style_radius(t, 11, 0);
        lv_obj_set_style_bg_color(t, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(t, 170, 0);
        lv_obj_set_ignore_layout(t, true);
        lv_obj_set_clickable(t, false);
        lv_obj_align(t, LV_ALIGN_TOP_LEFT, -dx, -dy);
        lv_obj_t *i = lv_image_create(t);
        lv_image_set_src(i, &ui_img_timer_14);
        lv_obj_center(i);
    }
    if (!img || f->area == SG_AREA_NOTES) return;      /* not read yet, or a note */
    lv_obj_t *b = lv_image_create(parent);
    lv_image_set_src(b, img);
    lv_obj_set_clickable(b, false);
    lv_obj_set_ignore_layout(b, true);
    lv_obj_align(b, LV_ALIGN_BOTTOM_RIGHT, dx, dy);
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

/* an item shown as its picture: a photo, or a video (its preview) */
static bool pictured(const sg_files_node_t *f)
{
    return f->area == SG_AREA_PHOTOS || f->area == SG_AREA_VIDEOS;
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
    lv_obj_add_event_cb(box, hold_node, LV_EVENT_LONG_PRESSED, (void *)(uintptr_t)f->id);
    cell_t *k = NULL;
    if (pictured(f)) {
        k = cell_add(c, f->id, box);
        if (f->kind == SG_XFTP_KIND_VIDEO) video_mark(box, f->duration);
    } else {
        lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(box, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_hor(box, 10, 0);
        lv_obj_set_style_pad_row(box, 4, 0);
        lv_obj_t *mk;
        if (f->area == SG_AREA_NOTES) mk = ui_icon(box, &ui_img_lr_note_44, 44);
        else mk = icon_tile(box, f->area == SG_AREA_VOICE ? &ui_img_mic_22 : f->area == SG_AREA_AUDIO ? &ui_img_music_22 : &ui_img_doc_20, 0x26262A);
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
    mark_badge(box, f, -6, -6);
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
    if (pictured(f)) {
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
        mk = icon_tile_n(r, f->area == SG_AREA_VOICE ? &ui_img_mic_22 : f->area == SG_AREA_AUDIO ? &ui_img_music_22 : &ui_img_doc_20, 0x1E1E21, 48);
    }
    /* the shield over the thumbnail's corner */
    ui_overflow(mk, 10);
    mark_badge(mk, f, 6, 6);
    lv_obj_move_to_index(mk, 0);
    /* choosing several: the round box at the left */
    if (c->select) lv_obj_move_to_index(check_mark(r, sel_has(f->id)), 0);
    lv_obj_add_event_cb(r, tap_node, LV_EVENT_CLICKED, (void *)(uintptr_t)f->id);
    lv_obj_add_event_cb(r, hold_node, LV_EVENT_LONG_PRESSED, (void *)(uintptr_t)f->id);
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
    bool grid_view = !c->located && ui_vault_grid(c->area);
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
    int n = 0;
    if (c->located) {
        /* VaultHome's card: the items that show where they were taken */
        uint32_t *ids = heap_caps_calloc(LIST_MAX, sizeof(uint32_t), MALLOC_CAP_SPIRAM);
        int k = ids ? sg_files_marked(SG_MARK_LOCATION, ids, LIST_MAX) : 0;
        for (int i = 0; i < k && i < LIST_MAX; i++) {
            if (sg_files_get(ids[i], &nodes[n]) == SG_FILES_OK) n++;
        }
        if (ids) heap_caps_free(ids);
    } else {
        n = sg_files_list((sg_area_t)c->area, c->parent, nodes, LIST_MAX);
    }
    if (n > LIST_MAX) n = LIST_MAX;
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

/* the list again in the same column */
static void list_refill(ui_page_t *p)
{
    list_ctx_t *c = p->ctx;
    /* the cells' pictures first: their images go with the rows */
    cells_free(c);
    c->items = NULL;
    lv_obj_clean(c->col);
    list_fill(p, c);
    lv_obj_scroll_to_y(c->col, 0, LV_ANIM_OFF);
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

static void select_build(ui_page_t *p);
static void sel_cancel(lv_event_t *e);

static void area_build(ui_page_t *p)
{
    if (s_sel.inplace == p) {
        select_build(p);
        return;
    }
    list_build(p, (int)p->arg, 0);
}

/* Back while choosing ends the choosing, not the page */
static bool list_back(ui_page_t *p)
{
    if (s_sel.inplace != p) return false;
    sel_cancel(NULL);
    return true;
}

static void folder_build(ui_page_t *p)
{
    if (s_sel.inplace == p) {
        select_build(p);
        return;
    }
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

/* Phone 18s: a disappearing message's file left the vault: the list as it
 * is now (at once if it is in front and still, else when it shows) */
static void list_event(ui_page_t *p, const sg_event_t *e)
{
    if (e->type != SG_EVT_MSG_EXPIRED) return;
    if (s_sel.inplace == p) return;     /* not while choosing several */
    s_vgen++;
    if (ui_nav_top() == p && !ui_nav_busy()) ui_nav_rebuild(p);
}

const ui_page_def_t ui_pg_vault_area = {
    .name = "vault area",
    .build = area_build,
    .destroy = list_destroy,
    .shown = list_shown,
    .event = list_event,
    .back = list_back,
    .ctx_size = sizeof(list_ctx_t),
};

const ui_page_def_t ui_pg_vault_folder = {
    .name = "vault folder",
    .build = folder_build,
    .destroy = list_destroy,
    .shown = list_shown,
    .event = list_event,
    .back = list_back,
    .ctx_size = sizeof(list_ctx_t),
};

/* ======================================================================
 * changes on the worker
 * ====================================================================*/

typedef enum { OP_DELETE, OP_MOVE, OP_COPY, OP_SAVE, OP_RENAME, OP_NEW_FOLDER, OP_CLEAN } op_kind_t;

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
    int done, nothing, not_possible, failed;    /* CLEAN */
    char types[24];             /* CLEAN: the types not possible ("PDF, HEIC") */
} op_t;

static void op_run(void *arg)
{
    op_t *o = arg;
    o->rc = 0;
    switch (o->kind) {
    case OP_DELETE:
        /* Phone 34: a lock ends it before the next file (SG_FILES_ERR_CANCELLED) */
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
    case OP_CLEAN:
        /* each chosen item's details removed (a folder's items are not
         * chosen with it) */
        s_clean_total = o->n;
        for (int i = 0; i < o->n; i++) {
            s_clean_cur = i + 1;
            sg_files_node_t n;
            if (sg_files_get(o->ids[i], &n) != SG_FILES_OK || n.folder) continue;
            sg_files_clean_t r = sg_files_clean(o->ids[i]);
            if (r == SG_CLEAN_DONE) o->done++;
            else if (r == SG_CLEAN_NOTHING) o->nothing++;
            else if (r == SG_CLEAN_NOT_POSSIBLE) {
                o->not_possible++;
                const char *l = sg_ftype_label((sg_ftype_t)n.ftype);
                if (l && !strstr(o->types, l) && strlen(o->types) + strlen(l) + 3 < sizeof(o->types)) {
                    if (o->types[0]) strcat(o->types, ", ");
                    strcat(o->types, l);
                }
            } else {
                o->failed++;
            }
        }
        s_clean_total = 0;
        break;
    }
}

/* "12 cleaned · 2 had nothing · 1 not possible (PDF)" */
static void clean_summary(const op_t *o, char *out, size_t cap)
{
    char a[40];
    out[0] = '\0';
    struct {
        int n;
        ui_str_t s;
    } parts[] = { { o->done, S_CLEAN_SUM_DONE }, { o->nothing, S_CLEAN_SUM_NOTHING },
                  { o->not_possible, S_CLEAN_SUM_NOT }, { o->failed, S_CLEAN_SUM_FAILED } };
    for (size_t i = 0; i < sizeof(parts) / sizeof(parts[0]); i++) {
        if (!parts[i].n) continue;
        snprintf(a, sizeof(a), ui_str(parts[i].s), parts[i].n);
        size_t l = strlen(out);
        snprintf(out + l, cap - l, "%s%s", l ? " · " : "", a);
        if (parts[i].s == S_CLEAN_SUM_NOT && o->types[0]) {
            l = strlen(out);
            snprintf(out + l, cap - l, " (%s)", o->types);
        }
    }
}

static void op_done(void *arg)
{
    op_t *o = arg;
    s_vgen++;
    ESP_LOGI(TAG, "vault change %d of %d item(s): %d", (int)o->kind, o->n, o->rc);
    if (o->kind == OP_CLEAN) {
        char sum[120];
        clean_summary(o, sum, sizeof(sum));
        ESP_LOGI(TAG, "clean: %d cleaned, %d had nothing, %d not possible, %d failed", o->done, o->nothing,
                 o->not_possible, o->failed);
        ui_toast(sum);
    }
    if (o->rc == SG_FILES_ERR_DEPTH) ui_toast(ui_str(S_VAULT_TOO_DEEP));
    else if (o->rc == SG_FILES_ERR_FULL) ui_toast(ui_str(S_VAULT_FULL));
    if (o->back_to) ui_nav_pop_to(o->back_to);
    else for (int i = 0; i < o->pops; i++) ui_nav_pop();
    if (s_sel.inplace) {
        /* chosen on the page itself: the page without the boxes again */
        ui_page_t *ip = s_sel.inplace;
        memset(&s_sel, 0, sizeof(s_sel));
        if (ui_nav_top() == ip) ui_nav_rebuild(ip);
    }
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
    if (cnt == 1) snprintf(t, sizeof(t), "%s", ui_str(S_DEL_FOLDER_1));
    else if (cnt > 0) snprintf(t, sizeof(t), ui_str(S_DEL_FOLDER_N), cnt);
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
    lv_obj_t *s = ui_menu(p->root, n.name, NULL);
    ui_menu_item(s, &ui_img_lr_pencil_44, ui_str(S_RENAME), NULL, 0, folder_rename, (void *)(uintptr_t)c->parent);
    ui_menu_group(s);
    ui_menu_item(s, &ui_img_lr_trash_danger_44, ui_str(S_DELETE), NULL, UI_MENU_DANGER_ROW, folder_delete,
                 (void *)(uintptr_t)c->parent);
}

/* ======================================================================
 * VaultSelect
 * ====================================================================*/

static void select_start(lv_event_t *e)
{
    (void)e;
    ui_page_t *p = ui_nav_top();
    if (!p || ui_nav_busy()) return;
    sel_enter(p, 0);
}

static void sel_cancel(lv_event_t *e)
{
    (void)e;
    if (s_sel.inplace) {
        /* the page as it was, without the boxes */
        ui_page_t *p = s_sel.inplace;
        memset(&s_sel, 0, sizeof(s_sel));
        ui_nav_rebuild(p);
        return;
    }
    s_sel.n = 0;
    ui_nav_pop();
}

static void sel_all(lv_event_t *e)
{
    (void)e;
    sg_files_node_t *nodes = heap_caps_calloc(LIST_MAX, sizeof(sg_files_node_t), MALLOC_CAP_SPIRAM);
    if (!nodes) return;
    s_sel.n = 0;
    if (s_sel.located) {
        s_sel.n = sg_files_marked(SG_MARK_LOCATION, s_sel.ids, SEL_MAX);
        if (s_sel.n > SEL_MAX) s_sel.n = SEL_MAX;
    } else {
        int n = sg_files_list((sg_area_t)s_sel.area, s_sel.parent, nodes, LIST_MAX);
        for (int i = 0; i < n && i < LIST_MAX && s_sel.n < SEL_MAX; i++) s_sel.ids[s_sel.n++] = nodes[i].id;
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

/* VaultSelectMeta's bar: four equal fields, fine lines between */
static void field(lv_obj_t *bar, const lv_image_dsc_t *img, ui_str_t label, lv_event_cb_t cb, bool on)
{
    lv_obj_t *a = ui_box(bar);
    lv_obj_set_size(a, UI_W / 4, 104);
    lv_obj_set_flex_flow(a, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(a, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    if (lv_obj_get_child_count(bar) > 1) {
        lv_obj_set_style_border_side(a, LV_BORDER_SIDE_LEFT, 0);
        lv_obj_set_style_border_width(a, 1, 0);
        lv_obj_set_style_border_color(a, UI_COL(UI_C_LINE), 0);
    }
    /* centred as a whole: the ring 52 px (its own size: a smaller box let
     * it overlap the label), 10 px, the label (Sascha: crammed) */
    lv_obj_set_style_pad_row(a, 10, 0);
    ui_overflow(a, 12);
    ui_icon(a, img, 52);
    ui_label(a, UI_F_LABEL_S, UI_C_TEXT, 19, ui_str(label));
    lv_obj_set_clickable(a, on);
    if (on) ui_style_pressable(a, UI_C_LINE);
    else lv_obj_set_style_opa(a, LV_OPA_40, 0);
    lv_obj_add_event_cb(a, cb, LV_EVENT_CLICKED, NULL);
}

static void sel_clean(lv_event_t *e);

static void select_build(ui_page_t *p)
{
    list_ctx_t *c = p->ctx;
    c->serial = ++s_serial;
    c->area = s_sel.area;
    c->parent = s_sel.parent;
    c->select = true;
    c->located = s_sel.located;
    c->gen = s_vgen;
    /* the header: the place, Back ends the choosing */
    const char *title = ui_str(S_LOCATED_TITLE);
    sg_files_node_t fn;
    if (!c->located) {
        if (c->parent && sg_files_get(c->parent, &fn) == SG_FILES_OK) title = fn.name;
        else title = ui_vault_area_name(c->area);
    }
    ui_topbar(p->root, title, sel_cancel, NULL);
    /* "3 selected" and "Select all" under it */
    lv_obj_t *line = ui_box(p->root);
    lv_obj_set_size(line, UI_W, 48);
    lv_obj_set_pos(line, 0, UI_TOPBAR_H);
    lv_obj_set_style_pad_hor(line, 24, 0);
    char t[48];
    snprintf(t, sizeof(t), ui_str(S_N_SELECTED), s_sel.n);
    c->count = ui_label(line, UI_F_BODY_S, UI_C_TEXT_SECONDARY, 20, t);
    lv_obj_align(c->count, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_t *al = ui_box(line);
    lv_obj_set_size(al, LV_SIZE_CONTENT, 48);
    lv_obj_align(al, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_set_clickable(al, true);
    lv_obj_set_ext_click_area(al, 8);
    lv_obj_center(ui_label(al, UI_F_LABEL, UI_C_ACC, 20, ui_str(S_SELECT_ALL)));
    lv_obj_add_event_cb(al, sel_all, LV_EVENT_CLICKED, NULL);
    /* Clean's progress, over the line while it runs */
    c->progress = ui_label(line, UI_F_LABEL, UI_C_ACC, 20, "");
    lv_obj_align(c->progress, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_set_hidden(c->progress, true);
    /* the list, then the bar: Move, Copy, Clean, Delete */
    c->col = list_col(p, 104);
    lv_obj_set_pos(c->col, 0, UI_TOPBAR_H + 48);
    lv_obj_set_height(c->col, UI_H - UI_TOPBAR_H - 48 - 104);
    list_fill(p, c);
    lv_obj_t *ab = ui_box(p->root);
    lv_obj_set_size(ab, UI_W, 104);
    lv_obj_align(ab, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(ab, UI_COL(0x111113), 0);
    lv_obj_set_style_bg_opa(ab, LV_OPA_COVER, 0);
    lv_obj_set_style_border_side(ab, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_border_width(ab, 1, 0);
    lv_obj_set_style_border_color(ab, UI_COL(UI_C_LINE), 0);
    lv_obj_set_flex_flow(ab, LV_FLEX_FLOW_ROW);
    bool any = s_sel.n > 0;
    /* the located items come from several areas: no moving them together */
    field(ab, &ui_img_lr_move_52, S_MOVE, sel_move, any && !c->located);
    field(ab, &ui_img_lr_copy_52, S_COPY, sel_copy, any && !c->located);
    field(ab, &ui_img_lr_shield_52, S_CLEAN, sel_clean, any);
    field(ab, &ui_img_lr_trash_52, S_DELETE, sel_delete, any);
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
    /* template release 1: the files' links in Spaces go with them */
    for (int i = 0; i < s_sel.n; i++) ui_spaces_drop_file(s_sel.ids[i]);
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
    snprintf(t, sizeof(t), ui_str_n(S_DEL_ITEMS_1, S_DEL_ITEMS, s_sel.n), s_sel.n);
    /* template release 1: the warning names the Spaces they are linked into */
    char names[160] = "", one[96], text[220] = "";
    for (int i = 0; i < s_sel.n; i++) {
        if (!ui_spaces_file_names(s_sel.ids[i], one, sizeof(one))) continue;
        if (!strstr(names, one)) snprintf(names + strlen(names), sizeof(names) - strlen(names), "%s%s",
                                          names[0] ? ", " : "", one);
    }
    if (names[0]) snprintf(text, sizeof(text), ui_str(S_VF_DEL_LINKED), names);
    ui_sheet(p->root, &ui_img_lr_trash_56, t, text[0] ? text : NULL, ui_str(S_DELETE), true, sel_delete_yes, NULL);
}

/* Clean: every chosen item's details removed, with a progress line, then
 * one summary (addendum 4) */
static void sel_clean(lv_event_t *e)
{
    (void)e;
    ui_page_t *p = ui_nav_top();
    if (!p || !s_sel.n || ui_nav_busy() || s_clean_total) return;
    op_t *o = lv_malloc_zeroed(sizeof(*o));
    if (!o) return;
    o->kind = OP_CLEAN;
    memcpy(o->ids, s_sel.ids, sizeof(uint32_t) * (size_t)s_sel.n);
    o->n = s_sel.n;
    o->back_to = s_sel.origin;
    o->pops = s_sel.origin ? 0 : 1;
    s_clean_cur = 0;
    s_clean_total = o->n;
    list_ctx_t *c = p->ctx;
    if (c->progress) {
        lv_obj_set_hidden(c->count, true);
        lv_obj_set_hidden(c->progress, false);
    }
    s_sel.n = 0;
    if (!op_start(o)) s_clean_total = 0;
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
    ui_vault_count(s_mv.area, s_sel.n, count, sizeof(count));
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
    uint32_t serial;            /* its details' read (fm_done finds the page by it) */
    lv_obj_t *meta;             /* where the details go */
} fd_ctx_t;

/* ---- FileMeta (addendum 4): the details, read on the worker ---- */

typedef struct {
    uint32_t item, serial;
    int rc;
    sg_files_clean_t clean;
    sg_meta_t m;
} fm_job_t;

static uint32_t s_fm_serial;

static void fm_run(void *arg)
{
    fm_job_t *j = arg;
    j->rc = sg_files_meta(j->item, &j->m);
}

static void fm_clean_run(void *arg)
{
    fm_job_t *j = arg;
    j->clean = sg_files_clean(j->item);
}

static void fm_free(fm_job_t *j)
{
    sodium_memzero(j, sizeof(*j));
    lv_free(j);
}

static void fm_clean_done(void *arg)
{
    fm_job_t *j = arg;
    static const ui_str_t msg[] = { S_META_DONE, S_META_NOTHING, S_META_NOT_POSSIBLE, S_META_FAILED };
    ESP_LOGI(TAG, "file page: clean %d", (int)j->clean);
    ui_toast(ui_str(msg[j->clean <= SG_CLEAN_FAILED ? j->clean : SG_CLEAN_FAILED]));
    s_vgen++;
    ui_page_t *p = ui_nav_top();
    if (p && p->def == &ui_pg_file_detail) ui_nav_rebuild(p);
    ui_nav_rebuild_kind(&ui_pg_vault_area);
    ui_nav_rebuild_kind(&ui_pg_vault_folder);
    fm_free(j);
}

static void fm_remove(lv_event_t *e)
{
    (void)e;
    if (ui_nav_busy() || !s_fd.item) return;
    fm_job_t *j = lv_malloc_zeroed(sizeof(*j));
    if (!j) return;
    j->item = s_fd.item;
    lv_obj_t *pl = lv_event_get_current_target(e);
    lv_obj_set_clickable(pl, false);
    lv_obj_set_style_opa(pl, LV_OPA_50, 0);
    if (!ui_work(fm_clean_run, fm_clean_done, j)) fm_free(j);
}

static void fm_row(lv_obj_t *card, ui_str_t key, const char *value, uint32_t colour)
{
    lv_obj_t *r = ui_box(card);
    lv_obj_set_size(r, lv_pct(100), 44);
    lv_obj_set_style_pad_hor(r, 16, 0);
    if (lv_obj_get_child_count(card) > 1) {
        lv_obj_set_style_border_side(r, LV_BORDER_SIDE_TOP, 0);
        lv_obj_set_style_border_width(r, 1, 0);
        lv_obj_set_style_border_color(r, UI_COL(UI_C_LINE), 0);
    }
    lv_obj_t *k = ui_label(r, UI_F_BODY_S, UI_C_TEXT_SECONDARY, 20, ui_str(key));
    lv_obj_align(k, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_set_style_max_width(k, 190, 0);
    lv_label_set_long_mode(k, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_t *v = ui_label(r, UI_F_LABEL, colour, 20, value);
    lv_label_set_long_mode(v, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_max_width(v, 210, 0);
    lv_obj_align(v, LV_ALIGN_RIGHT_MID, 0, 0);
}

static void fm_line(lv_obj_t *box, ui_str_t s)
{
    lv_obj_t *l = ui_label(box, UI_F_META, UI_C_META, 19, ui_str(s));
    lv_obj_set_width(l, lv_pct(100));
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
}

static void fm_done(void *arg)
{
    fm_job_t *j = arg;
    ui_page_t *p = ui_nav_top();
    fd_ctx_t *c = p && p->def == &ui_pg_file_detail ? p->ctx : NULL;
    if (!c || c->serial != j->serial || !c->meta) {
        fm_free(j);
        return;
    }
    lv_obj_clean(c->meta);
    const sg_meta_t *m = &j->m;
    int details = 0;
    for (int i = 0; i < m->n; i++) details += m->items[i].field != SG_MF_ORIENTATION;
    if (m->n) {
        lv_obj_t *card = ui_card(c->meta);
        lv_obj_set_width(card, lv_pct(100));
        for (int i = 0; i < m->n; i++) {
            const sg_meta_item_t *it = &m->items[i];
            if (it->field >= SG_MF_COUNT) continue;
            const char *v = it->value[0] ? it->value : ui_str(S_META_PRESENT);
            if (it->field == SG_MF_ORIENTATION) v = ui_str(m->orientation > 1 ? S_OR_TURNED : S_OR_UPRIGHT);
            fm_row(card, (ui_str_t)(S_MF_LOCATION + it->field), v,
                   it->field == SG_MF_LOCATION ? 0xF2645A : UI_C_TEXT);
        }
        if (m->more) fm_row(card, S_META_MORE, ui_str(S_META_PRESENT), UI_C_TEXT);
    }
    if (!m->readable) {
        fm_line(c->meta, S_META_UNREADABLE);
    } else if (!details && !m->more) {
        fm_line(c->meta, S_META_NONE);
    } else if (m->can_clean) {
        fm_line(c->meta, S_META_REMOVE_NOTE);
        lv_obj_t *pl = ui_plate(c->meta, ui_str(S_META_REMOVE), fm_remove, NULL);
        lv_obj_set_width(pl, lv_pct(100));
        lv_obj_t *row = lv_obj_get_child(pl, 0);
        if (row) {
            lv_obj_t *ic = lv_image_create(row);
            lv_image_set_src(ic, &ui_img_shield_dark_20);
            lv_obj_move_to_index(ic, 0);
            lv_obj_set_style_pad_column(row, 8, 0);
        }
    } else {
        fm_line(c->meta, S_META_NOT_POSSIBLE);
    }
    ESP_LOGI(TAG, "file page: %d detail(s), mark %d", details, m->mark);
    fm_free(j);
}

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
    ui_spaces_drop_file(s_fd.item);     /* its links in Spaces go with it */
    op_start(o);
}

static void fd_delete(lv_event_t *e)
{
    (void)e;
    ui_page_t *p = ui_nav_top();
    if (!p || ui_nav_busy()) return;
    /* template release 1: the warning names the Spaces it is linked into */
    char names[160], text[260];
    if (ui_spaces_file_names(s_fd.item, names, sizeof(names))) {
        snprintf(text, sizeof(text), ui_str(S_VF_DEL_LINKED), names);
        ESP_LOGI(TAG, "vault: delete a file linked into Spaces");
    } else {
        snprintf(text, sizeof(text), "%s", ui_str(S_DEL_ITEM_TEXT));
    }
    ui_sheet(p->root, &ui_img_lr_trash_56, ui_str(S_DEL_ITEM_TITLE), text, ui_str(S_DELETE), true,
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
    if (item) mark_badge(t, &n, 6, 6);
    ui_overflow(t, 10);
    char ty[12], sz[16], sub[48];
    const char *dot = strrchr(name, '.');
    if (item && sg_ftype_label((sg_ftype_t)n.ftype)) {
        snprintf(ty, sizeof(ty), "%s", sg_ftype_label((sg_ftype_t)n.ftype));
    } else if (dot && dot[1] && strlen(dot + 1) <= 5) {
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
    if (item && n.ttl > 0) {
        /* addendum 4: the device does not delete it yet (an open point) */
        lv_obj_t *tl = ui_box(col);
        lv_obj_set_size(tl, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(tl, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(tl, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(tl, 6, 0);
        lv_image_set_src(lv_image_create(tl), &ui_img_timer_14);
        ui_label(tl, UI_F_META, UI_C_META, 19, ui_str(S_TTL_FROM));
    }
    lv_obj_t *card = ui_card(col);
    lv_obj_set_style_margin_top(card, 22, 0);
    lv_obj_set_width(card, lv_pct(100));
    char v[SG_FILES_NAME_MAX];      /* Phone 24d: a folder's name, as long as the Vault keeps it */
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
    if (!ui_app_active(UI_APP_VAULT)) {
        /* Phone 37: nothing about the Vault while it is not active */
    } else if (item) {
        char path[96] = "";
        sg_files_folder_path(n.id, path, sizeof(path));
        if (path[0]) snprintf(v, sizeof(v), "%s / %s", ui_vault_area_name(n.area), path);
        else snprintf(v, sizeof(v), "%s", ui_vault_area_name(n.area));
        fd_row(card, S_FD_IN_VAULT, v);
    } else {
        fd_row(card, S_FD_IN_VAULT, ui_str(S_FD_NOT_KEPT));
    }
    /* addendum 4: the details it carries (read on the worker), and
     * removing them */
    fd_ctx_t *fc = p->ctx;
    if (item && n.area != SG_AREA_NOTES) {
        lv_obj_t *cap = ui_cap(col, ui_str(S_CAP_META));
        lv_obj_set_style_margin_top(cap, 18, 0);
        lv_obj_set_width(cap, lv_pct(100));
        fc->meta = ui_box(col);
        lv_obj_set_size(fc->meta, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(fc->meta, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_row(fc->meta, 12, 0);
        fm_line(fc->meta, S_META_READING);
        fm_job_t *j = lv_malloc_zeroed(sizeof(*j));
        if (j) {
            j->item = n.id;
            j->serial = fc->serial = ++s_fm_serial;
            if (!ui_work(fm_run, fm_done, j)) fm_free(j);
        }
    }
    char note[200];
    if (voice) snprintf(note, sizeof(note), "%s", ui_str(S_FD_CANNOT_VOICE));
    else if (item && n.area == SG_AREA_DOCUMENTS) snprintf(note, sizeof(note), "%s", ui_str(S_DOC_LATER));
    else if (item && n.area == SG_AREA_AUDIO) snprintf(note, sizeof(note), "%s", ui_str(S_AUDIO_LATER));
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

/* Phone 18s: its file was a disappearing message's and went: the page
 * goes back (its item is gone) */
static void fd_event(ui_page_t *p, const sg_event_t *e)
{
    if (e->type != SG_EVT_MSG_EXPIRED || !s_fd.item) return;
    sg_files_node_t n;
    if (sg_files_get(s_fd.item, &n) == SG_FILES_OK) return;
    s_vgen++;
    if (ui_nav_top() == p && !ui_nav_busy()) ui_nav_pop();
}

const ui_page_def_t ui_pg_file_detail = {
    .name = "file",
    .build = fd_build,
    .shown = fd_shown,
    .event = fd_event,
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
/* ---- plain text (addendum 4: .txt, .md, .csv show as text) ---- */

#define TEXT_MAX (64u * 1024u)

typedef struct {
    uint32_t serial;
    lv_obj_t *label;
} tx_ctx_t;

typedef struct {
    uint32_t item, serial;
    uint8_t *buf;
    size_t len;
    int rc;
} tx_job_t;

static uint32_t s_tx_item, s_tx_serial;

static void tx_run(void *arg)
{
    tx_job_t *j = arg;
    j->rc = sg_files_load(j->item, 4u * 1024u * 1024u, &j->buf, &j->len);
}

static void tx_done(void *arg)
{
    tx_job_t *j = arg;
    ui_page_t *p = ui_nav_top();
    tx_ctx_t *c = p && p->def == &ui_pg_vault_text ? p->ctx : NULL;
    if (c && c->serial == j->serial && c->label) {
        if (j->rc == SG_FILES_OK && j->buf) {
            /* the start of it (whole characters), as text */
            size_t n = j->len < TEXT_MAX ? j->len : TEXT_MAX;
            while (n && n < j->len && (j->buf[n] & 0xC0) == 0x80) n--;
            char *t = lv_malloc(n + 1);
            if (t) {
                memcpy(t, j->buf, n);
                t[n] = '\0';
                lv_label_set_text(c->label, t);
                sodium_memzero(t, n);
                lv_free(t);
            }
        } else {
            lv_label_set_text(c->label, ui_str(S_FILE_FAILED));
        }
    }
    if (j->buf) sg_files_free(j->buf, j->len);
    sodium_memzero(j, sizeof(*j));
    lv_free(j);
}

static void tx_build(ui_page_t *p)
{
    tx_ctx_t *c = p->ctx;
    sg_files_node_t n;
    if (sg_files_get(s_tx_item, &n) != SG_FILES_OK) memset(&n, 0, sizeof(n));
    ui_topbar(p->root, n.name, back, NULL);
    lv_obj_t *col = list_col(p, 0);
    c->label = ui_label(col, UI_F_BODY, UI_C_TEXT, 24, ui_str(S_META_READING));
    lv_obj_set_width(c->label, lv_pct(100));
    lv_label_set_long_mode(c->label, LV_LABEL_LONG_MODE_WRAP);
    tx_job_t *j = lv_malloc_zeroed(sizeof(*j));
    if (j) {
        j->item = s_tx_item;
        j->serial = c->serial = ++s_tx_serial;
        if (!ui_work(tx_run, tx_done, j)) lv_free(j);
    }
}

const ui_page_def_t ui_pg_vault_text = {
    .name = "vault text",
    .build = tx_build,
    .ctx_size = sizeof(tx_ctx_t),
};

static void open_item(uint32_t id)
{
    sg_files_node_t n;
    if (sg_files_get(id, &n) != SG_FILES_OK) return;
    if (n.area == SG_AREA_DOCUMENTS && n.ftype == SG_FT_TEXT) {
        s_tx_item = id;
        ui_nav_push(&ui_pg_vault_text, 0, UI_TR_PUSH);
        return;
    }
    if (n.area == SG_AREA_PHOTOS || n.area == SG_AREA_VIDEOS) ui_files_view_item(id, n.added);
    else if (n.area == SG_AREA_NOTES && n.note) ui_nav_push(&ui_pg_note, (intptr_t)n.note, UI_TR_PUSH);
    else ui_vault_file_detail(id, -1, NULL, NULL);
}

void ui_vault_open_item(uint32_t id)
{
    open_item(id);
}

/* template release 1: one file copied (a link, no new file) into a folder
 * the picker shows, from the top of its area */
static void copy_to_folders(uint32_t item, const ui_page_def_t *origin)
{
    sg_files_node_t n;
    if (sg_files_get(item, &n) != SG_FILES_OK) return;
    memset(&s_sel, 0, sizeof(s_sel));
    s_sel.ids[s_sel.n++] = item;
    s_sel.origin = origin;
    move_open(OP_COPY, n.area, 0, NULL);
}

/* template release 1: a new folder at the top of an area (the Vault page's
 * New folder) */
void ui_vault_new_folder(int area)
{
    if (area < 0 || area >= SG_AREA_COUNT || ui_nav_busy()) return;
    name_open(OP_NEW_FOLDER, area, 0, "");
}

void ui_vault_located_open(void)
{
    if (ui_nav_busy()) return;
    memset(&s_sel, 0, sizeof(s_sel));
    s_sel.located = true;
    s_sel.area = SG_AREA_PHOTOS;
    s_sel.origin = NULL;
    ui_nav_push(&ui_pg_vault_select, 0, UI_TR_PUSH);
}

void ui_vault_files_wipe(void)
{
    sodium_memzero(&s_fd, sizeof(s_fd));
    sodium_memzero(&s_mv, sizeof(s_mv));
    sodium_memzero(&s_name, sizeof(s_name));
    sodium_memzero(&s_sel, sizeof(s_sel));
}
