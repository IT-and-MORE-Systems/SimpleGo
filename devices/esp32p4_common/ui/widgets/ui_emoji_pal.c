/**
 * SimpleGo - ui_emoji_pal.c
 * The emoji palette (Phone 17); see ui_emoji_pal.h.
 *
 * Main layout (ConvMainEmoji): the panel (#111113, a line on top,
 * padding 12 12 0) holds the sections (title 12/600 gold, letter spacing
 * .08em, padding 0 8 6; rows of 48 in eight columns, emoji 34) and below
 * them the tab row (margin 8, a line #26262A, padding 8, circles 44 with
 * icons 26; the active one on the accent's surface with a 2 px ring;
 * Phone 17c: nine tabs with Flags, spread evenly over the row).
 * Alternative (ConvEmoji): the same in the pill's top (14 down, 12 in),
 * titles padded 0 8 4, every section after Recent below a line (margin 6,
 * padding 10).
 *
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_emoji_pal.h"
#include "ui_emoji.h"
#include "theme/ui_theme.h"
#include "ui_strings.h"

#include <string.h>

#define COLS            8
#define ROW_H           48
#define EMO_PX          UI_EMOJI_PX_PAL
#define TITLE_LH        15
#define TAB_D           44
#define TAB_ICON        UI_EMOJI_PX_TAB
#define TAB_GAP         8               /* margin and padding around its line */
#define TABS_H          (TAB_GAP + 1 + TAB_GAP + TAB_D)
#define LINE_C          0x26262A
#define SECS            (1 + UI_EMOJI_SECTIONS)
#define RECENT_ROWS_MAIN 2
#define RECENT_ROWS_ALT 1

typedef struct {
    bool alt;
    ui_epal_pick_cb_t cb;
    void *user;
    lv_obj_t *list, *tab[SECS], *tim[SECS];
    lv_obj_t *sec[SECS], *grid[SECS];
    const uint16_t *items[SECS];
    int n[SECS];
    uint16_t recent[UI_EMOJI_RECENT_N];
    int cell_w;
    int active;
    lv_point_t press;
    bool opened;
    bool shown;                 /* its images are kept (ui_emoji_pal_view) */
} epal_t;

static const ui_str_t s_title[SECS] = {
    S_EMO_RECENT, S_EMO_SMILEYS, S_EMO_PEOPLE, S_EMO_SYMBOLS,
    S_EMO_OBJECTS, S_EMO_ANIMALS, S_EMO_FOOD, S_EMO_ACTIVITIES, S_EMO_FLAGS,
};

static int rows_of(int n)
{
    return (n + COLS - 1) / COLS;
}

/* ---- the cells ---- */

static void grid_draw(lv_event_t *e)
{
    lv_obj_t *g = lv_event_get_current_target(e);
    epal_t *pl = lv_event_get_user_data(e);
    int s = (int)(intptr_t)lv_obj_get_user_data(g);
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t a;
    lv_obj_get_coords(g, &a);
    const lv_area_t *clip = &layer->_clip_area;
    int n = pl->n[s];
    int r0 = (clip->y1 - a.y1) / ROW_H, r1 = (clip->y2 - a.y1) / ROW_H;
    if (r0 < 0) r0 = 0;
    for (int r = r0; r <= r1; r++) {
        for (int col = 0; col < COLS; col++) {
            int i = r * COLS + col;
            if (i >= n) return;
            const lv_image_dsc_t *img = ui_emoji_img_ready(pl->items[s][i], EMO_PX);
            if (!img) img = ui_emoji_placeholder(EMO_PX);
            int32_t w = (int32_t)img->header.w, h = (int32_t)img->header.h;
            lv_area_t to;
            to.x1 = a.x1 + col * pl->cell_w + (pl->cell_w - w) / 2;
            to.y1 = a.y1 + r * ROW_H + (ROW_H - h) / 2;
            to.x2 = to.x1 + w - 1;
            to.y2 = to.y1 + h - 1;
            lv_draw_image_dsc_t d;
            lv_draw_image_dsc_init(&d);
            d.src = img;
            lv_draw_image(layer, &d, &to);
        }
    }
}

static void grid_event(lv_event_t *e)
{
    lv_obj_t *g = lv_event_get_current_target(e);
    epal_t *pl = lv_event_get_user_data(e);
    lv_event_code_t code = lv_event_get_code(e);
    lv_indev_t *in = lv_indev_active();
    if (code == LV_EVENT_PRESSED) {
        if (in) lv_indev_get_point(in, &pl->press);
        return;
    }
    if (code != LV_EVENT_CLICKED) return;
    int s = (int)(intptr_t)lv_obj_get_user_data(g);
    lv_area_t a;
    lv_obj_get_coords(g, &a);
    int col = (pl->press.x - a.x1) / pl->cell_w, r = (pl->press.y - a.y1) / ROW_H;
    if (col < 0 || col >= COLS || r < 0) return;
    int i = r * COLS + col;
    if (i >= pl->n[s]) return;
    uint16_t idx = pl->items[s][i];
    ui_emoji_recent_push(idx);
    if (pl->cb) pl->cb(idx, pl->user);
}

/* ---- the sections ---- */

/* the sections one below the other (Recent's rows as it holds now) */
static void sections_place(epal_t *pl)
{
    int32_t y = 0;
    for (int s = 0; s < SECS; s++) {
        int rows = rows_of(pl->n[s]);
        if (s == 0) {
            int max = pl->alt ? RECENT_ROWS_ALT : RECENT_ROWS_MAIN;
            if (rows > max) rows = max;
            if (pl->n[0] > rows * COLS) pl->n[0] = rows * COLS;
        }
        lv_obj_set_height(pl->grid[s], rows * ROW_H);
        if (pl->alt && s > 0) y += 6;
        lv_obj_set_y(pl->sec[s], y);
        lv_obj_update_layout(pl->sec[s]);
        y += lv_obj_get_height(pl->sec[s]);
    }
}

static void section_new(epal_t *pl, int s, int w)
{
    lv_obj_t *sec = ui_box(pl->list);
    pl->sec[s] = sec;
    lv_obj_set_size(sec, w, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(sec, LV_FLEX_FLOW_COLUMN);
    if (pl->alt && s > 0) {
        lv_obj_set_style_pad_top(sec, 10, 0);     /* 6 above it: sections_place */
        lv_obj_set_style_border_side(sec, LV_BORDER_SIDE_TOP, 0);
        lv_obj_set_style_border_width(sec, 1, 0);
        lv_obj_set_style_border_color(sec, UI_COL(LINE_C), 0);
    }
    lv_obj_t *t = ui_label(sec, &ui_font_inter_600_12, UI_C_ACC, TITLE_LH, ui_str(s_title[s]));
    lv_obj_set_style_text_letter_space(t, 1, 0);
    lv_obj_set_style_pad_left(t, 8, 0);
    lv_obj_set_style_pad_bottom(t, pl->alt ? 4 : 6, 0);

    lv_obj_t *g = ui_box(sec);
    pl->grid[s] = g;
    lv_obj_set_size(g, w, ROW_H);
    lv_obj_set_user_data(g, (void *)(intptr_t)s);
    lv_obj_set_clickable(g, true);
    lv_obj_set_scroll_chain_hor(g, true);
    lv_obj_set_scroll_chain_ver(g, true);
    lv_obj_add_event_cb(g, grid_draw, LV_EVENT_DRAW_MAIN, pl);
    lv_obj_add_event_cb(g, grid_event, LV_EVENT_PRESSED, pl);
    lv_obj_add_event_cb(g, grid_event, LV_EVENT_CLICKED, pl);
}

/* ---- the tabs ---- */

static void tab_paint(epal_t *pl, int t, bool on)
{
    lv_obj_t *o = pl->tab[t];
    lv_obj_set_style_bg_opa(o, on ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_color(o, UI_COL(UI_C_ACC_SURFACE), 0);
    lv_obj_set_style_border_width(o, on ? 2 : 0, 0);
    lv_obj_set_style_border_color(o, UI_COL(UI_C_ACC), 0);
}

static void tab_set(epal_t *pl, int t)
{
    if (pl->shown) ui_emoji_pal_view(t);
    if (t == pl->active) return;
    if (pl->active >= 0) tab_paint(pl, pl->active, false);
    pl->active = t;
    tab_paint(pl, t, true);
}

/* the images in view now (made at once: about 0.3 ms each) */
static void in_view(epal_t *pl)
{
    int32_t top = lv_obj_get_scroll_y(pl->list), bot = top + lv_obj_get_height(pl->list);
    bool any = false;
    for (int s = 0; s < SECS; s++) {
        int32_t gy = lv_obj_get_y(pl->sec[s]) + lv_obj_get_y(pl->grid[s]);
        for (int i = 0; i < pl->n[s]; i++) {
            int32_t ry = gy + (i / COLS) * ROW_H;
            if (ry + ROW_H <= top || ry >= bot) continue;
            if (!ui_emoji_img_ready(pl->items[s][i], EMO_PX)) any = true;
            ui_emoji_pal_img(pl->items[s][i], s);
        }
    }
    if (any) lv_obj_invalidate(pl->list);
}

/* the section at the list's top (the alternative layout: Recent shows
 * above the first section, that one's tab is ringed) */
static void tab_follow(epal_t *pl)
{
    int32_t y = lv_obj_get_scroll_y(pl->list);
    int t = 0;
    if (lv_obj_get_scroll_bottom(pl->list) <= 0) y += lv_obj_get_height(pl->list) - ROW_H;
    for (int s = 0; s < SECS; s++) {
        if (lv_obj_get_y(pl->sec[s]) <= y + 1) t = s;
    }
    if (pl->alt && t == 0) t = 1;
    tab_set(pl, t);
}

static void list_scrolled(lv_event_t *e)
{
    tab_follow(lv_event_get_user_data(e));
}

static void list_scroll_end(lv_event_t *e)
{
    epal_t *pl = lv_event_get_user_data(e);
    if (pl->shown) in_view(pl);
}

static void tab_tapped(lv_event_t *e)
{
    epal_t *pl = lv_event_get_user_data(e);
    int t = (int)(intptr_t)lv_obj_get_user_data(lv_event_get_current_target(e));
    /* a jump: no movement, the images there are made ahead of time */
    int32_t y = lv_obj_get_y(pl->sec[t]);
    if (pl->alt && t > 0) y += 11;          /* the title at the top, its line above */
    lv_obj_scroll_to_y(pl->list, y, LV_ANIM_OFF);
    if (!pl->alt || t > 0) tab_set(pl, t);
    else tab_follow(pl);
    if (pl->shown) in_view(pl);
}

static void tabs_new(epal_t *pl, lv_obj_t *root, int w)
{
    lv_obj_t *row = ui_box(root);
    lv_obj_set_size(row, w, TABS_H - TAB_GAP);
    lv_obj_align(row, LV_ALIGN_BOTTOM_LEFT, 0, 0);
    lv_obj_set_style_border_side(row, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_border_width(row, 1, 0);
    lv_obj_set_style_border_color(row, UI_COL(LINE_C), 0);
    /* the tabs' own columns (nine, not the grid's eight), the row centred */
    int pitch = w / SECS, x0 = (w - pitch * SECS) / 2;
    for (int t = 0; t < SECS; t++) {
        lv_obj_t *o = ui_box(row);
        pl->tab[t] = o;
        lv_obj_set_size(o, TAB_D, TAB_D);
        lv_obj_set_pos(o, x0 + t * pitch + (pitch - TAB_D) / 2, 1 + TAB_GAP);
        lv_obj_set_style_radius(o, TAB_D / 2, 0);
        lv_obj_set_clickable(o, true);
        lv_obj_set_ext_click_area(o, (pitch - TAB_D) / 2);
        lv_obj_set_user_data(o, (void *)(intptr_t)t);
        lv_obj_add_event_cb(o, tab_tapped, LV_EVENT_CLICKED, pl);
        tab_paint(pl, t, false);
        uint16_t icon = ui_emoji_tab_icon(t);
        lv_obj_t *im = lv_image_create(o);
        pl->tim[t] = im;
        lv_image_set_src(im, icon != UI_EMOJI_NONE ? ui_emoji_img(icon, TAB_ICON) : ui_emoji_placeholder(TAB_ICON));
        lv_obj_center(im);
        lv_obj_set_clickable(im, false);
    }
}

/* ---- building ---- */

static void pal_deleted(lv_event_t *e)
{
    epal_t *pl = lv_event_get_user_data(e);
    ui_emoji_watch(NULL);
    ui_emoji_recent_flush();
    ui_emoji_pal_release(true);
    lv_free(pl);
}

static lv_obj_t *pal_new(lv_obj_t *parent, bool alt, int w, int h, ui_epal_pick_cb_t cb, void *user)
{
    epal_t *pl = lv_malloc_zeroed(sizeof(*pl));
    if (!pl) return NULL;
    pl->alt = alt;
    pl->cb = cb;
    pl->user = user;
    pl->active = -1;
    int cw = alt ? w : w - 24;          /* the main panel: padding 12 12 0 */

    lv_obj_t *root = ui_box(parent);
    lv_obj_set_size(root, w, h);
    lv_obj_set_user_data(root, pl);
    if (!alt) {
        lv_obj_set_style_bg_color(root, UI_COL(0x111113), 0);
        lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
        lv_obj_set_style_border_side(root, LV_BORDER_SIDE_TOP, 0);
        lv_obj_set_style_border_width(root, 1, 0);
        lv_obj_set_style_border_color(root, UI_COL(UI_C_LINE), 0);
        lv_obj_set_style_pad_top(root, 12, 0);
        lv_obj_set_style_pad_hor(root, 12, 0);
    }
    lv_obj_set_clickable(root, true);           /* a press on it is not the page's */
    lv_obj_add_event_cb(root, pal_deleted, LV_EVENT_DELETE, pl);
    pl->cell_w = cw / COLS;

    /* the sections: main 3 rows under the title (to the tab row's
     * margin), alternative 4 rows under Recent */
    int bottom = alt ? (h - TABS_H) : (h - 12 - TABS_H - 10);
    pl->list = ui_box(root);
    lv_obj_set_size(pl->list, cw, bottom);
    lv_obj_set_scrollable(pl->list, true);
    lv_obj_set_scroll_dir(pl->list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(pl->list, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_event_cb(pl->list, list_scrolled, LV_EVENT_SCROLL, pl);
    lv_obj_add_event_cb(pl->list, list_scroll_end, LV_EVENT_SCROLL_END, pl);

    pl->n[0] = ui_emoji_recent(pl->recent);
    pl->items[0] = pl->recent;
    for (int s = 1; s < SECS; s++) pl->items[s] = ui_emoji_section(s - 1, &pl->n[s]);
    for (int s = 0; s < SECS; s++) section_new(pl, s, cw);
    sections_place(pl);

    lv_obj_t *tabs_area = ui_box(root);
    lv_obj_set_size(tabs_area, cw, TABS_H);
    lv_obj_align(tabs_area, LV_ALIGN_TOP_LEFT, 0, bottom);
    tabs_new(pl, tabs_area, cw);

    /* the main layout opens on the first section (ConvMainEmoji) */
    lv_obj_update_layout(root);
    if (!alt) lv_obj_scroll_to_y(pl->list, lv_obj_get_y(pl->sec[1]), LV_ANIM_OFF);
    tab_follow(pl);
    return root;
}

lv_obj_t *ui_epal_create(lv_obj_t *parent, int w, int h, ui_epal_pick_cb_t cb, void *user)
{
    return pal_new(parent, false, w, h, cb, user);
}

lv_obj_t *ui_epal_create_alt(lv_obj_t *parent, int w, int h, ui_epal_pick_cb_t cb, void *user)
{
    return pal_new(parent, true, w, h, cb, user);
}

void ui_epal_prepare(lv_obj_t *pal)
{
    epal_t *pl = pal ? lv_obj_get_user_data(pal) : NULL;
    if (!pl) return;
    /* Recent as it is now (not while the palette shows: nothing moves
     * under the finger) */
    int32_t y = lv_obj_get_scroll_y(pl->list);
    int32_t at1 = lv_obj_get_y(pl->sec[1]);
    pl->n[0] = ui_emoji_recent(pl->recent);
    sections_place(pl);
    lv_obj_update_layout(pl->list);
    if (!pl->opened && !pl->alt) y = lv_obj_get_y(pl->sec[1]);
    else if (y >= at1) y += lv_obj_get_y(pl->sec[1]) - at1;
    lv_obj_scroll_to_y(pl->list, y, LV_ANIM_OFF);
    pl->opened = true;
    pl->shown = true;
    pl->active = -1;            /* tab_follow tells the emoji which section shows */
    for (int t = 0; t < SECS; t++) tab_paint(pl, t, false);
    tab_follow(pl);
    /* the tabs' images (gone while the palette was hidden), and the
     * images in view now, before the palette moves in */
    for (int t = 0; t < SECS; t++) {
        uint16_t icon = ui_emoji_tab_icon(t);
        if (icon != UI_EMOJI_NONE) lv_image_set_src(pl->tim[t], ui_emoji_img(icon, TAB_ICON));
    }
    in_view(pl);
    ui_emoji_watch(pl->list);
    lv_obj_invalidate(pal);
}

void ui_epal_hidden(lv_obj_t *pal)
{
    epal_t *pl = pal ? lv_obj_get_user_data(pal) : NULL;
    if (!pl || !pl->shown) return;
    pl->shown = false;
    ui_emoji_pal_release(false);
}
