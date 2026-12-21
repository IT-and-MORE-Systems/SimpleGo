/**
 * SimpleGo - ui_pick.c
 * Phone 18f (P18f-1-Picker): "Choose for {Name}". The vault's files by
 * area: Photos and Videos in a grid of three, Documents and All as a list
 * (All: every area but Notes). A tap selects (gold ring and tick), up to
 * P4_SEND_PICK_MAX files. Below: "n selected · size", the green shield
 * and "Metadata removed" when the rule cleans for this contact, and
 * "Send n to {Name}"; then the files are read (p4_send_prepare) and the
 * send sheet, the warnings or the chat follow (ui_send.c).
 *
 * Only the cells near the screen hold their pictures (as the vault does).
 * Nothing here logs a name.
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
#include "widgets/ui_bcache.h"
#include "p4_files.h"
#include "p4_send.h"
#include "sg_files.h"
#include "sg_send.h"
#include "sg_ftype.h"

#include <stdio.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "sodium.h"

static const char *TAG = "UI_PICK";

#define NODES_MAX   400
#define GRID_GAP    8
#define TILE        144
#define TABS_H      56
#define SHEET_H     137
#define ROW_H       72
#define BUILD_FIRST 36          /* cells built at once; more as the list nears its end */
#define BUILD_MORE  24

enum { TAB_PHOTOS = 0, TAB_VIDEOS, TAB_DOCS, TAB_ALL, TAB_N };

typedef struct {
    uint32_t item;
    lv_obj_t *box, *img, *mark;
    int pic;
    bool grid;
} cell_t;

typedef struct {
    int slot;
    char name[40];
    int tab;
    bool strip;
    sg_files_node_t *nodes;
    int n_nodes;
    cell_t *cells;
    int n_cells;
    uint32_t sel[P4_SEND_PICK_MAX];
    int n_sel;
    lv_obj_t *tabs[TAB_N], *tab_lab[TAB_N];
    lv_obj_t *body, *sheet, *sum, *clean, *send, *empty;
    lv_timer_t *timer;
    bool preparing;
    int next_node;              /* the next node of the tab to build a cell for */
} pick_ctx_t;

static void body_build(ui_page_t *p);
static int cells_more(pick_ctx_t *c, int max);

/* ---- small pieces ---- */

static bool in_tab(const sg_files_node_t *n, int tab)
{
    if (n->folder || n->area == SG_AREA_NOTES || n->note) return false;
    switch (tab) {
    case TAB_PHOTOS: return n->area == SG_AREA_PHOTOS;
    case TAB_VIDEOS: return n->area == SG_AREA_VIDEOS;
    case TAB_DOCS:   return n->area == SG_AREA_DOCUMENTS;
    default:         return true;
    }
}

static int sel_index(const pick_ctx_t *c, uint32_t item)
{
    for (int i = 0; i < c->n_sel; i++)
        if (c->sel[i] == item) return i;
    return -1;
}

static const sg_files_node_t *node_of(const pick_ctx_t *c, uint32_t item)
{
    for (int i = 0; i < c->n_nodes; i++)
        if (c->nodes[i].id == item) return &c->nodes[i];
    return NULL;
}

/* the round mark: 26 px, gold with a tick when chosen, else a dark ring */
static void mark_paint(lv_obj_t *m, bool on)
{
    lv_obj_clean(m);
    if (on) {
        lv_obj_set_style_bg_color(m, UI_COL(UI_C_ACC), 0);
        lv_obj_set_style_bg_opa(m, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(m, 0, 0);
        lv_obj_t *t = lv_image_create(m);
        lv_image_set_src(t, &ui_img_check_dark_16);
        lv_obj_center(t);
    } else {
        /* opaque (as the vault's mark): no blending over the picture while it scrolls */
        lv_obj_set_style_bg_color(m, UI_COL(0x2A2A2E), 0);
        lv_obj_set_style_bg_opa(m, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(m, 2, 0);
        lv_obj_set_style_border_color(m, UI_COL(0x8A8A92), 0);
        lv_obj_set_style_border_opa(m, LV_OPA_COVER, 0);
    }
}

static lv_obj_t *mark_new(lv_obj_t *parent, bool on)
{
    lv_obj_t *m = ui_box(parent);
    lv_obj_set_size(m, 26, 26);
    lv_obj_set_style_radius(m, 13, 0);
    lv_obj_set_clickable(m, false);
    mark_paint(m, on);
    return m;
}

static void cell_paint(cell_t *k, bool on)
{
    if (k->grid) {
        lv_obj_set_style_border_width(k->box, on ? 3 : 0, 0);
        lv_obj_set_style_border_color(k->box, UI_COL(UI_C_ACC), 0);
    }
    mark_paint(k->mark, on);
    if (!k->grid) ui_bcache_dirty(k->box);      /* the row's finished picture is old */
}

/* ---- the sheet below ---- */

static void sheet_paint(ui_page_t *p)
{
    pick_ctx_t *c = p->ctx;
    uint64_t bytes = 0;
    for (int i = 0; i < c->n_sel; i++) {
        const sg_files_node_t *n = node_of(c, c->sel[i]);
        if (n) bytes += n->size;
    }
    char sz[16], t[64];
    ui_size_text(bytes, sz, sizeof(sz));
    snprintf(t, sizeof(t), ui_str(S_PICK_SELECTED), c->n_sel, sz);
    lv_label_set_text(c->sum, t);
    lv_obj_set_hidden(c->clean, !c->strip);
    if (c->preparing) snprintf(t, sizeof(t), "%s", ui_str(S_PICK_PREPARING));
    else snprintf(t, sizeof(t), ui_str(S_PICK_SEND), c->n_sel, c->name);
    ui_plate_set_text(c->send, t);
    bool show = c->n_sel > 0;
    if (show == lv_obj_is_hidden(c->sheet)) {
        lv_obj_set_hidden(c->sheet, !show);
        /* the list keeps its last rows above the sheet */
        lv_obj_set_height(c->body, UI_H - UI_TOPBAR_H - TABS_H - (show ? SHEET_H - 24 : 0));
    }
}

static void cell_tapped(lv_event_t *e)
{
    ui_page_t *p = ui_nav_top();
    if (!p || p->def != &ui_pg_pick) return;
    pick_ctx_t *c = p->ctx;
    if (c->preparing) return;
    cell_t *k = lv_event_get_user_data(e);
    int i = sel_index(c, k->item);
    if (i >= 0) {
        memmove(&c->sel[i], &c->sel[i + 1], sizeof(uint32_t) * (size_t)(c->n_sel - i - 1));
        c->n_sel--;
        cell_paint(k, false);
    } else if (c->n_sel >= P4_SEND_PICK_MAX) {
        ui_toast(ui_str(S_PICK_MAX));
        return;
    } else {
        c->sel[c->n_sel++] = k->item;
        cell_paint(k, true);
    }
    sheet_paint(p);
}

/* ---- the cells ---- */

static cell_t *cell_add(pick_ctx_t *c, uint32_t item, lv_obj_t *box, lv_obj_t *img_parent, bool grid)
{
    cell_t *k = &c->cells[c->n_cells++];
    memset(k, 0, sizeof(*k));
    k->item = item;
    k->box = box;
    k->grid = grid;
    k->img = img_parent ? lv_image_create(img_parent) : NULL;
    if (k->img) lv_obj_center(k->img);
    return k;
}

static void grid_cell(pick_ctx_t *c, lv_obj_t *grid, const sg_files_node_t *n)
{
    /* no clip_corner (it halved the scroll's frames): the picture comes
     * with its corners rounded into the page's ground (P4_PIC_PICK); the
     * ring of a chosen one is drawn over it (border_post) */
    lv_obj_t *b = ui_box(grid);
    lv_obj_set_size(b, TILE, TILE);
    lv_obj_set_style_radius(b, 14, 0);
    lv_obj_set_style_border_post(b, true, 0);
    lv_obj_set_style_bg_color(b, UI_COL(UI_C_SURFACE), 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_clickable(b, true);
    /* a picture's file, a video message's preview; a video sent as a
     * file has no picture to show (its own bytes are no image) */
    bool pic = n->area == SG_AREA_PHOTOS || n->kind == SG_XFTP_KIND_VIDEO;
    cell_t *k = cell_add(c, n->id, b, pic ? b : NULL, true);
    if (!pic) {
        lv_obj_t *ic = lv_image_create(b);
        lv_image_set_src(ic, &ui_img_lr_video_44);
        lv_obj_center(ic);
    }
    if (n->area == SG_AREA_VIDEOS) {
        lv_obj_t *pl = lv_image_create(b);
        lv_image_set_src(pl, &ui_img_play_32);
        lv_obj_align(pl, LV_ALIGN_BOTTOM_LEFT, 8, -8);
    }
    k->mark = mark_new(b, sel_index(c, n->id) >= 0);
    lv_obj_align(k->mark, LV_ALIGN_TOP_RIGHT, -10, 10);
    cell_paint(k, sel_index(c, n->id) >= 0);
    lv_obj_add_event_cb(b, cell_tapped, LV_EVENT_CLICKED, k);
}

static void list_cell(pick_ctx_t *c, lv_obj_t *list, const sg_files_node_t *n)
{
    lv_obj_t *r = ui_box(list);
    lv_obj_set_size(r, lv_pct(100), ROW_H);
    lv_obj_set_style_radius(r, 18, 0);
    lv_obj_set_style_bg_color(r, UI_COL(UI_C_SURFACE), 0);     /* the ground a row picture is rounded into */
    lv_obj_set_style_bg_opa(r, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_hor(r, 12, 0);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(r, 12, 0);
    lv_obj_set_clickable(r, true);
    /* nothing drawn outside it: the picture cache takes only such rows */
    bool pic = n->area == SG_AREA_PHOTOS || n->kind == SG_XFTP_KIND_VIDEO;
    lv_obj_t *tile = ui_box(r);
    lv_obj_set_size(tile, 48, 48);
    lv_obj_set_style_radius(tile, 12, 0);
    lv_obj_set_style_bg_color(tile, UI_COL(UI_C_DISC), 0);
    lv_obj_set_style_bg_opa(tile, LV_OPA_COVER, 0);
    cell_t *k = cell_add(c, n->id, r, pic ? tile : NULL, false);
    if (!pic) {
        lv_obj_t *ic = lv_image_create(tile);
        lv_image_set_src(ic, n->kind == SG_XFTP_KIND_VOICE || n->area == SG_AREA_AUDIO ? &ui_img_mic_26
                                                                                       : &ui_img_doc_26);
        lv_obj_center(ic);
    }
    lv_obj_t *col = ui_box(r);
    lv_obj_set_flex_grow(col, 1);
    lv_obj_set_height(col, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col, 3, 0);
    /* Phone 24d: one line, the middle of a long name out, its extension kept
     * (the row: 448 wide, 12 in, the tile 48 and the mark 26, gaps of 12) */
    char nm[SG_FILES_NAME_MAX + 8];
    ui_file_name_fit(n->name, UI_F_ROW, UI_W - 32 - 24 - 48 - 26 - 2 * 12, nm, sizeof(nm));
    lv_obj_t *t = ui_label(col, UI_F_ROW, UI_C_TEXT, 22, nm);
    lv_obj_set_width(t, lv_pct(100));
    lv_label_set_long_mode(t, LV_LABEL_LONG_MODE_CLIP);
    char sz[16], ty[16], sub[48];
    ui_size_text(n->size, sz, sizeof(sz));
    const char *l = sg_ftype_label((sg_ftype_t)n->ftype);
    if (l) snprintf(ty, sizeof(ty), "%s", l);
    else ui_file_type(n->name, ty, sizeof(ty));
    snprintf(sub, sizeof(sub), "%s · %s", ty, sz);
    lv_obj_t *s = ui_label(col, UI_F_SUB, UI_C_TEXT_SECONDARY, 19, sub);
    lv_obj_set_width(s, lv_pct(100));
    lv_label_set_long_mode(s, LV_LABEL_LONG_MODE_DOTS);
    k->mark = mark_new(r, sel_index(c, n->id) >= 0);
    lv_obj_add_event_cb(r, cell_tapped, LV_EVENT_CLICKED, k);
    /* a row is drawn once, then copied while the list moves (its text and
     * rounded ground cost a frame half its time) */
    ui_bcache_attach(r, NULL);
}

static void cells_free(pick_ctx_t *c)
{
    for (int i = 0; i < c->n_cells; i++) {
        if (c->cells[i].img) lv_image_set_src(c->cells[i].img, NULL);
        if (c->cells[i].pic) p4_files_pic_release(c->cells[i].pic);
        c->cells[i].pic = 0;
    }
    c->n_cells = 0;
}

/* the pictures of the cells near the screen, decoded while they are */
static void pick_tick(lv_timer_t *t)
{
    ui_page_t *p = lv_timer_get_user_data(t);
    pick_ctx_t *c = p->ctx;
    if (c->preparing) {
        /* Phone 24d: on the heap (PSRAM), only while it is handed on */
        p4_prep_t *out = heap_caps_calloc(P4_SEND_PICK_MAX, sizeof(*out), MALLOC_CAP_SPIRAM);
        int n = 0;
        if (!out) return;
        if (!p4_send_prepared(out, &n)) {
            heap_caps_free(out);
            return;
        }
        c->preparing = false;
        char name[40];
        snprintf(name, sizeof(name), "%s", c->name);
        int slot = c->slot;
        ui_nav_pop();                       /* back into the chat */
        ui_send_flow(slot, name, out, n);
        sodium_memzero(out, P4_SEND_PICK_MAX * sizeof(*out));
        heap_caps_free(out);
        return;
    }
    if (!c->body || ui_nav_busy()) return;
    /* the next cells once the end is near and no finger is down */
    if (c->next_node < c->n_nodes && lv_obj_get_scroll_bottom(c->body) < 600 &&
        lv_display_get_inactive_time(NULL) > 150)
        cells_more(c, BUILD_MORE);
    lv_area_t va;
    lv_obj_get_coords(c->body, &va);
    int32_t margin = lv_obj_get_height(c->body) / 2;
    for (int i = 0; i < c->n_cells; i++) {
        cell_t *k = &c->cells[i];
        if (!k->img) continue;
        lv_area_t a;
        lv_obj_get_coords(k->box, &a);
        bool near = a.y2 >= va.y1 - margin && a.y1 <= va.y2 + margin;
        if (near && !k->pic) {
            k->pic = p4_files_pic_item(k->item, k->grid ? P4_PIC_PICK : P4_PIC_ROW);
        } else if (!near && k->pic) {
            lv_image_set_src(k->img, NULL);
            p4_files_pic_release(k->pic);
            k->pic = 0;
            if (k->grid) lv_obj_set_style_bg_opa(k->box, LV_OPA_COVER, 0);
            else ui_bcache_dirty(k->box);
        }
        if (k->pic && !lv_image_get_src(k->img)) {
            const lv_image_dsc_t *img = NULL;
            if (p4_files_pic_state(k->pic, &img) == P4_PIC_READY && img) {
                lv_image_set_src(k->img, img);
                lv_obj_center(k->img);
                /* the picture covers its tile: no rounded ground drawn under it */
                if (k->grid) lv_obj_set_style_bg_opa(k->box, LV_OPA_TRANSP, 0);
                else ui_bcache_dirty(k->box);
            }
        }
    }
}

/* ---- the tabs ---- */

static void tabs_paint(pick_ctx_t *c)
{
    for (int i = 0; i < TAB_N; i++) {
        bool on = i == c->tab;
        lv_obj_set_style_bg_color(c->tabs[i], UI_COL(on ? UI_C_ACC_SURFACE : 0x1C1C1F), 0);
        lv_obj_set_style_border_width(c->tabs[i], on ? 2 : 0, 0);
        lv_obj_set_style_border_color(c->tabs[i], UI_COL(UI_C_ACC), 0);
        lv_obj_set_style_text_color(c->tab_lab[i], UI_COL(on ? UI_C_ACC_LIGHT : 0xD0D0D6), 0);
    }
}

static void tab_tapped(lv_event_t *e)
{
    ui_page_t *p = ui_nav_top();
    if (!p || p->def != &ui_pg_pick) return;
    pick_ctx_t *c = p->ctx;
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    if (i == c->tab || c->preparing) return;
    c->tab = i;
    tabs_paint(c);
    body_build(p);
}

static void send_tapped(lv_event_t *e)
{
    ui_page_t *p = lv_event_get_user_data(e);
    pick_ctx_t *c = p->ctx;
    if (c->preparing || !c->n_sel) return;
    if (!p4_send_prepare(c->slot, c->sel, c->n_sel)) {
        ui_toast(ui_str(S_ST_FAILED));
        return;
    }
    ESP_LOGI(TAG, "%d file(s) chosen for contact [%d]", c->n_sel, c->slot);
    c->preparing = true;
    sheet_paint(p);
}

static void back(lv_event_t *e)
{
    (void)e;
    ui_nav_pop();
}

/* up to max more cells of the tab; returns how many were built. A long
 * list costs every frame of a scroll (LVGL moves every cell), so only the
 * first ones are built, the rest as the list nears its end. */
static int cells_more(pick_ctx_t *c, int max)
{
    bool grid = c->tab == TAB_PHOTOS || c->tab == TAB_VIDEOS;
    int built = 0;
    while (c->next_node < c->n_nodes && built < max) {
        const sg_files_node_t *n = &c->nodes[c->next_node++];
        if (!in_tab(n, c->tab)) continue;
        if (grid) grid_cell(c, c->body, n);
        else list_cell(c, c->body, n);
        built++;
    }
    return built;
}

static void body_build(ui_page_t *p)
{
    pick_ctx_t *c = p->ctx;
    cells_free(c);
    lv_obj_clean(c->body);
    c->empty = NULL;
    bool grid = c->tab == TAB_PHOTOS || c->tab == TAB_VIDEOS;
    lv_obj_set_flex_flow(c->body, grid ? LV_FLEX_FLOW_ROW_WRAP : LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(c->body, GRID_GAP, 0);
    lv_obj_set_style_pad_column(c->body, GRID_GAP, 0);
    lv_obj_scroll_to_y(c->body, 0, LV_ANIM_OFF);
    c->next_node = 0;
    int shown = cells_more(c, BUILD_FIRST);
    if (!shown) {
        c->empty = ui_label_center(c->body, UI_F_BODY, UI_C_TEXT_SECONDARY, 23, UI_W - 48, ui_str(S_PICK_EMPTY));
        lv_obj_set_style_margin_top(c->empty, 40, 0);
    }
    int total = 0;
    for (int i = 0; i < c->n_nodes; i++) total += in_tab(&c->nodes[i], c->tab);
    ESP_LOGI(TAG, "tab %d: %d file(s), %d built", c->tab, total, shown);
}

static void pick_build(ui_page_t *p)
{
    pick_ctx_t *c = p->ctx;
    c->slot = (int)(p->arg & 0xFF);
    c->tab = (int)((p->arg >> 8) & 0xFF);
    if (c->tab >= TAB_N) c->tab = TAB_PHOTOS;
    ui_contact_name(c->slot, c->name, sizeof(c->name));
    c->strip = sg_send_strip_for(c->slot);
    char t[80];
    snprintf(t, sizeof(t), ui_str(S_PICK_TITLE), c->name);
    ui_topbar(p->root, t, back, NULL);

    /* the vault's items, newest first */
    c->nodes = heap_caps_calloc(NODES_MAX, sizeof(sg_files_node_t), MALLOC_CAP_SPIRAM);
    c->cells = heap_caps_calloc(NODES_MAX, sizeof(cell_t), MALLOC_CAP_SPIRAM);
    if (c->nodes && sg_files_ready()) {
        int n = sg_files_recent(c->nodes, NODES_MAX);
        c->n_nodes = n < 0 ? 0 : n > NODES_MAX ? NODES_MAX : n;
    }

    /* the tabs: pills 40 high, 16 in, gap 8 */
    lv_obj_t *row = ui_box(p->root);
    lv_obj_set_pos(row, 0, UI_TOPBAR_H);
    lv_obj_set_size(row, UI_W, TABS_H);
    lv_obj_set_style_pad_hor(row, 16, 0);
    lv_obj_set_style_pad_top(row, 14, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(row, 8, 0);
    static const ui_str_t TL[TAB_N] = { S_AREA_PHOTOS, S_AREA_VIDEOS, S_AREA_DOCUMENTS, S_ALL };
    for (int i = 0; i < TAB_N; i++) {
        lv_obj_t *b = ui_box(row);
        lv_obj_set_size(b, LV_SIZE_CONTENT, 40);
        lv_obj_set_style_pad_hor(b, 16, 0);
        lv_obj_set_style_radius(b, 20, 0);
        lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
        lv_obj_set_clickable(b, true);
        c->tab_lab[i] = ui_label(b, UI_F_LABEL, 0xD0D0D6, 0, ui_str(TL[i]));
        lv_obj_center(c->tab_lab[i]);
        c->tabs[i] = b;
        lv_obj_add_event_cb(b, tab_tapped, LV_EVENT_CLICKED, (void *)(intptr_t)i);
    }
    tabs_paint(c);

    /* the files */
    c->body = ui_box(p->root);
    lv_obj_set_pos(c->body, 0, UI_TOPBAR_H + TABS_H);
    lv_obj_set_size(c->body, UI_W, UI_H - UI_TOPBAR_H - TABS_H);
    lv_obj_set_style_pad_hor(c->body, 16, 0);
    lv_obj_set_style_pad_top(c->body, 12, 0);
    lv_obj_set_style_pad_bottom(c->body, 24, 0);
    ui_scroll_ver(c->body);
    ui_bcache_view(c->body);                    /* the list's rows as finished pictures */
    body_build(p);

    /* the sheet: #141416, top radius 28; the line, the shield; Send */
    c->sheet = ui_box(p->root);
    lv_obj_set_size(c->sheet, UI_W, SHEET_H + 28);
    lv_obj_set_pos(c->sheet, 0, UI_H - SHEET_H);
    lv_obj_set_style_radius(c->sheet, 28, 0);
    lv_obj_set_style_bg_color(c->sheet, UI_COL(0x141416), 0);
    lv_obj_set_style_bg_opa(c->sheet, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(c->sheet, 1, 0);
    lv_obj_set_style_border_side(c->sheet, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_border_color(c->sheet, UI_COL(UI_C_LINE), 0);
    lv_obj_set_clickable(c->sheet, true);
    ui_overflow(c->sheet, 24);
    c->sum = ui_label(c->sheet, UI_F_BODY_S, UI_C_TEXT_SECONDARY, 20, "");
    lv_obj_set_pos(c->sum, 24, 18);
    c->clean = ui_box(c->sheet);
    lv_obj_set_size(c->clean, LV_SIZE_CONTENT, 20);
    lv_obj_set_flex_flow(c->clean, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(c->clean, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(c->clean, 8, 0);
    lv_image_set_src(lv_image_create(c->clean), &ui_img_shield_clean_14);
    ui_label(c->clean, UI_F_BODY_S, 0xCDEBD8, 20, ui_str(S_PICK_CLEANED));
    lv_obj_align(c->clean, LV_ALIGN_TOP_RIGHT, -24, 18);
    c->send = ui_plate(c->sheet, "", send_tapped, p);
    lv_obj_set_ignore_layout(c->send, true);
    lv_obj_set_width(c->send, UI_W - 48);
    lv_obj_set_align(c->send, LV_ALIGN_TOP_LEFT);       /* a plate sits at the screen's bottom by itself */
    lv_obj_set_pos(c->send, 24, 51);
    lv_obj_set_hidden(c->sheet, true);
    sheet_paint(p);

    c->timer = lv_timer_create(pick_tick, 100, p);
}

static void pick_destroy(ui_page_t *p)
{
    pick_ctx_t *c = p->ctx;
    ui_conv_bcache_view();                      /* the conversation's bubbles again */
    if (c->timer) lv_timer_delete(c->timer);
    c->timer = NULL;
    if (c->cells) {
        cells_free(c);
        heap_caps_free(c->cells);
    }
    if (c->nodes) {
        sodium_memzero(c->nodes, sizeof(sg_files_node_t) * NODES_MAX);
        heap_caps_free(c->nodes);
    }
    c->cells = NULL;
    c->nodes = NULL;
}

const ui_page_def_t ui_pg_pick = {
    .name = "pick",
    .build = pick_build,
    .destroy = pick_destroy,
    .ctx_size = sizeof(pick_ctx_t),
};
