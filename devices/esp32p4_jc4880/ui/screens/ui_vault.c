/**
 * SimpleGo - ui_vault.c
 * The vault: notes that stay on this device (sg_vault.h), sealed under
 * the open profile's keys on the SD card.
 *
 *  VaultHome   the chat list's Vault tab (Phone 18): the header card, the
 *              areas, "Recently added", Lock now (with the calculator on)
 *              and New note; without the SD card it says the vault needs
 *              it
 *  Note        NoteView.dc.html: edited when, the text, Edit, Delete note
 *              (a sheet asks first)
 *  Note edit   NoteEdit.dc.html: title and text with the keyboard, Save
 *
 * The SD card is read and written on the UI worker task. Note texts are
 * wiped from the buffers that carried them.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_screens.h"
#include "widgets/ui_keyboard.h"
#include "sg_vault.h"
#include "sg_profile.h"
#include "sg_files.h"
#include "p4_files.h"

#include <string.h>
#include <stdio.h>
#include <ctype.h>
#include <time.h>
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "sodium.h"

static const char *TAG = "UI_VAULT";

#define TITLE_CHARS     40      /* fits SG_NOTE_TITLE_MAX in UTF-8 */
#define TEXT_CHARS      2000    /* fits SG_NOTE_TEXT_MAX in UTF-8 */

static uint32_t s_serial;

static void back(lv_event_t *e)
{
    (void)e;
    ui_nav_pop();
}

static void lock_now(lv_event_t *e)
{
    (void)e;
    ui_lock_now();
}

/* every page here starts its context with its serial */
typedef struct {
    uint32_t serial;
} serial_ctx_t;

static bool page_alive(ui_page_t *p, const ui_page_def_t *def, uint32_t serial)
{
    return p && p->def == def && p->ctx && ((serial_ctx_t *)p->ctx)->serial == serial;
}

/* copy at most cap - 1 bytes of UTF-8, never half a character */
static void utf8_copy(char *out, size_t cap, const char *in)
{
    size_t n = strlen(in);
    if (n >= cap) {
        n = cap - 1;
        while (n > 0 && ((unsigned char)in[n] & 0xC0) == 0x80) n--;
    }
    memcpy(out, in, n);
    out[n] = '\0';
}

/* ======================================================================
 * VaultHome (Phone 18), the chat list's Vault tab: the header card, the
 * four areas as tiles, "Recently added", then Lock now (with the
 * calculator on) and New note at the end; without the SD card it says
 * the vault needs it
 * ====================================================================*/

#define RECENT_N    3

struct ui_vault_home {
    uint32_t gen, fgen;         /* the vault's changes and the files' when built */
    int pic[RECENT_N];
    lv_obj_t *pic_img[RECENT_N];
    lv_timer_t *t;
};

static void new_note(lv_event_t *e)
{
    (void)e;
    if (!ui_nav_busy()) ui_nav_push(&ui_pg_note_edit, 0, UI_TR_PUSH);
}

static void open_area(lv_event_t *e)
{
    if (!ui_nav_busy()) ui_nav_push(&ui_pg_vault_area, (intptr_t)lv_event_get_user_data(e), UI_TR_PUSH);
}

static void open_recent(lv_event_t *e)
{
    if (!ui_nav_busy()) ui_vault_open_item((uint32_t)(uintptr_t)lv_event_get_user_data(e));
}

static void recent_tick(lv_timer_t *t)
{
    ui_vault_home_t *h = lv_timer_get_user_data(t);
    for (int i = 0; i < RECENT_N; i++) {
        if (!h->pic[i] || lv_image_get_src(h->pic_img[i])) continue;
        const lv_image_dsc_t *img = NULL;
        if (p4_files_pic_state(h->pic[i], &img) == P4_PIC_READY && img) {
            lv_image_set_src(h->pic_img[i], img);
            lv_obj_center(h->pic_img[i]);
        }
    }
}

static void open_located(lv_event_t *e)
{
    (void)e;
    ui_vault_located_open();
}

/* addendum 4: a red-bordered card when items show where they were taken */
static void located_card(lv_obj_t *col)
{
    int n = sg_files_marked(SG_MARK_LOCATION, NULL, 0);
    if (n <= 0) return;
    lv_obj_t *c = ui_box(col);
    lv_obj_set_size(c, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_style_margin_top(c, 14 - 12, 0);        /* 14 px below the grid */
    lv_obj_set_style_radius(c, UI_RADIUS_CARD, 0);
    lv_obj_set_style_bg_color(c, UI_COL(0x1A1113), 0);
    lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(c, 2, 0);
    lv_obj_set_style_border_color(c, UI_COL(0xF2645A), 0);
    lv_obj_set_style_border_opa(c, 150, 0);
    lv_obj_set_style_pad_hor(c, 18, 0);
    lv_obj_set_style_pad_ver(c, 14, 0);
    lv_obj_set_flex_flow(c, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(c, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(c, 14, 0);
    lv_obj_set_clickable(c, true);
    ui_style_pressable(c, UI_C_LINE);
    ui_overflow(c, 8);
    lv_obj_add_event_cb(c, open_located, LV_EVENT_CLICKED, NULL);
    lv_image_set_src(lv_image_create(c), &ui_img_shield_loc);
    lv_obj_t *t = ui_box(c);
    lv_obj_set_flex_grow(t, 1);
    lv_obj_set_height(t, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(t, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(t, 3, 0);
    char s[96];
    if (n == 1) snprintf(s, sizeof(s), "%s", ui_str(S_LOC_CARD_1));
    else snprintf(s, sizeof(s), ui_str(S_LOC_CARD), n);
    lv_obj_t *a = ui_label(t, UI_F_ROW, UI_C_TEXT, 22, s);
    lv_obj_set_width(a, lv_pct(100));
    lv_label_set_long_mode(a, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_t *b = ui_label(t, UI_F_META, UI_C_META, 19, ui_str(S_LOC_CARD_SUB));
    lv_obj_set_width(b, lv_pct(100));
    lv_label_set_long_mode(b, LV_LABEL_LONG_MODE_WRAP);
}

/* the marks' legend under the areas: clean · metadata · location */
static void legend(lv_obj_t *col)
{
    lv_obj_t *r = ui_box(col);
    lv_obj_set_size(r, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(r, 6, 0);
    static const struct {
        const lv_image_dsc_t *img;
        ui_str_t s;
    } it[] = { { &ui_img_shield_clean_14, S_LEG_CLEAN }, { &ui_img_shield_meta_14, S_LEG_META },
               { &ui_img_shield_loc_14, S_LEG_LOC } };
    for (size_t i = 0; i < sizeof(it) / sizeof(it[0]); i++) {
        lv_image_set_src(lv_image_create(r), it[i].img);
        lv_obj_t *l = ui_label(r, UI_F_META, UI_C_META, 19, ui_str(it[i].s));
        if (i + 1 < sizeof(it) / sizeof(it[0])) lv_obj_set_style_margin_right(l, 14, 0);
    }
}

/* Vault8-B (addendum 5): a tile 76 px high, 2 px border, radius 22, the
 * icon 14 px from its outer left edge, the name and the count beside it;
 * icon and text centred on the tile's vertical centre */
#define TILE_H      76
#define TILE_GAP    12
#define TILE_ICON   40
#define TILE_TEXT_X (TILE_ICON + 10)

static lv_obj_t *s_grid;        /* the page's grid (vaultmeasure) */

/* an odd height cannot sit centred in the tile's 72 px: one more pixel
 * below makes its centre the tile's to the pixel */
static void even_height(lv_obj_t *o)
{
    lv_obj_update_layout(o);
    if (lv_obj_get_height(o) & 1) lv_obj_set_style_pad_bottom(o, 1, 0);
}

static lv_obj_t *tile_box(lv_obj_t *grid)
{
    lv_obj_t *t = ui_box(grid);
    lv_obj_set_size(t, (lv_obj_get_content_width(grid) - TILE_GAP) / 2, TILE_H);
    lv_obj_set_style_radius(t, 22, 0);
    lv_obj_set_style_bg_color(t, UI_COL(0x161618), 0);
    lv_obj_set_style_bg_opa(t, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(t, 2, 0);
    lv_obj_set_style_border_color(t, UI_COL(0x1E1E21), 0);
    lv_obj_set_style_pad_hor(t, 12, 0);
    lv_obj_set_style_pad_ver(t, 0, 0);
    return t;
}

static void area_tile(lv_obj_t *grid, int area, const lv_image_dsc_t *icon)
{
    lv_obj_t *t = tile_box(grid);
    lv_obj_set_clickable(t, true);
    ui_style_pressable(t, UI_C_LINE);
    ui_overflow(t, 16);
    lv_obj_add_event_cb(t, open_area, LV_EVENT_CLICKED, (void *)(intptr_t)area);
    lv_obj_t *ic = ui_icon(t, icon, TILE_ICON);
    lv_obj_align(ic, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_t *tx = ui_box(t);
    lv_obj_set_size(tx, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(tx, LV_FLEX_FLOW_COLUMN);
    lv_obj_align(tx, LV_ALIGN_LEFT_MID, TILE_TEXT_X, 0);
    lv_obj_set_clickable(tx, false);
    /* the name at 15 px everywhere ("Sprachnachrichten" the longest),
     * never shrunk per tile */
    ui_label(tx, UI_F_LABEL, UI_C_TEXT, 20, ui_vault_area_name(area));
    char cnt[64];
    ui_vault_count_in(area, 0, cnt, sizeof(cnt));
    ui_label(tx, UI_F_SMALL, UI_C_META, 17, cnt);
    even_height(tx);
}

/* the eighth place: a dashed circle and "Free slot", not tappable */
static void free_tile(lv_obj_t *grid)
{
    lv_obj_t *t = tile_box(grid);
    lv_obj_t *ic = lv_image_create(t);
    lv_image_set_src(ic, &ui_img_free_slot_40);
    lv_obj_align(ic, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_t *l = ui_label(t, UI_F_LABEL, 0x5C5C62, 20, ui_str(S_FREE_SLOT));
    lv_obj_align(l, LV_ALIGN_LEFT_MID, TILE_TEXT_X, 0);
    even_height(l);
}

#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
/* "vaultmeasure": every tile's place, the icon's distance from the tile's
 * outer left edge, the icon's and the text's centre against the tile's,
 * and whether a name fits (its text width against its room) */
void ui_vault_measure(void)
{
    if (!s_grid || !lv_obj_is_valid(s_grid)) {
        ESP_LOGI(TAG, "measure: no vault page");
        return;
    }
    lv_obj_update_layout(s_grid);
    lv_area_t g;
    lv_obj_get_coords(s_grid, &g);
    ESP_LOGI(TAG, "measure: grid at %ld..%ld (%ld px wide), %ld..%ld", (long)g.x1, (long)g.x2,
             (long)lv_area_get_width(&g), (long)g.y1, (long)g.y2);
    for (uint32_t i = 0; i < lv_obj_get_child_count(s_grid); i++) {
        lv_obj_t *t = lv_obj_get_child(s_grid, (int32_t)i);
        lv_area_t a, ia, xa;
        lv_obj_get_coords(t, &a);
        lv_obj_t *ic = lv_obj_get_child(t, 0), *tx = lv_obj_get_child(t, 1);
        lv_obj_get_coords(ic, &ia);
        lv_obj_get_coords(tx, &xa);
        int32_t tc2 = a.y1 + a.y2, ic2 = ia.y1 + ia.y2, xc2 = xa.y1 + xa.y2;
        /* the name: its full text width, and the room right of the icon */
        lv_obj_t *nm = lv_obj_check_type(tx, &lv_label_class) ? tx : lv_obj_get_child(tx, 0);
        lv_point_t sz = { 0 };
        if (nm)
            lv_text_get_size(&sz, lv_label_get_text(nm), lv_obj_get_style_text_font(nm, 0), 0, 0, LV_COORD_MAX,
                             LV_TEXT_FLAG_NONE);
        int32_t room = a.x2 - 2 - 12 - (ia.x1 + TILE_TEXT_X) + 1;
        ESP_LOGI(TAG, "measure: tile %lu at %ld,%ld %ldx%ld; icon at +%ld (%ldx%ld); centres: icon %+ld/2, text %+ld/2 "
                 "px; name %ld px of %ld", (unsigned long)i, (long)a.x1, (long)a.y1, (long)lv_area_get_width(&a),
                 (long)lv_area_get_height(&a), (long)(ia.x1 - a.x1), (long)lv_area_get_width(&ia),
                 (long)lv_area_get_height(&ia), (long)(ic2 - tc2), (long)(xc2 - tc2), (long)sz.x, (long)room);
    }
}
#endif

static void recent_rows(ui_vault_home_t *h, lv_obj_t *col)
{
    sg_files_node_t r[RECENT_N];
    int n = sg_files_recent(r, RECENT_N);
    if (n <= 0) return;
    if (n > RECENT_N) n = RECENT_N;
    ui_cap(col, ui_str(S_CAP_RECENT));
    lv_obj_t *card = ui_card(col);
    for (int i = 0; i < n; i++) {
        lv_obj_t *row;
        char sub[144], path[80] = "", when[40] = "", title[80], sz[24] = "";
        sg_files_folder_path(r[i].id, path, sizeof(path));
        ui_time_list(r[i].added, when, sizeof(when));
        /* a file shows its size (addendum 3); a note is none */
        if (r[i].area != SG_AREA_NOTES) {
            char s[16];
            ui_size_text(r[i].size, s, sizeof(s));
            snprintf(sz, sizeof(sz), "%s · ", s);
        }
        if (path[0]) snprintf(sub, sizeof(sub), "%s / %s · %s%s", ui_vault_area_name(r[i].area), path, sz, when);
        else snprintf(sub, sizeof(sub), "%s · %s%s", ui_vault_area_name(r[i].area), sz, when);
        if (r[i].area == SG_AREA_VOICE && r[i].duration >= 0)
            snprintf(title, sizeof(title), "%s, %ld:%02ld", ui_str(S_FILE_VOICE), (long)(r[i].duration / 60),
                     (long)(r[i].duration % 60));
        else snprintf(title, sizeof(title), "%s", r[i].name);
        lv_obj_t *sl = NULL;
        row = ui_card_row(card, NULL, title, sub, false, &sl);
        ui_meta(sl);
        /* the mark: the photo itself, or the kind's icon on a dark tile */
        lv_obj_t *m = ui_box(row);
        lv_obj_set_size(m, 44, 44);
        lv_obj_set_style_radius(m, 12, 0);
        lv_obj_set_style_clip_corner(m, true, 0);
        lv_obj_set_style_bg_color(m, UI_COL(0x1E1E21), 0);
        lv_obj_set_style_bg_opa(m, LV_OPA_COVER, 0);
        lv_obj_move_to_index(m, 0);
        lv_obj_t *im = lv_image_create(m);
        lv_obj_center(im);
        if (r[i].area == SG_AREA_PHOTOS || r[i].area == SG_AREA_VIDEOS) {
            h->pic[i] = p4_files_pic_item(r[i].id, P4_PIC_ROW);
            h->pic_img[i] = im;
        } else {
            lv_image_set_src(im, r[i].area == SG_AREA_VOICE ? &ui_img_mic_22
                                 : r[i].area == SG_AREA_NOTES ? &ui_img_lr_note_44 : &ui_img_doc_20);
        }
        ui_style_pressable(row, UI_C_LINE);
        lv_obj_add_event_cb(row, open_recent, LV_EVENT_CLICKED, (void *)(uintptr_t)r[i].id);
    }
}

ui_vault_home_t *ui_vault_home_build(lv_obj_t *col)
{
    ui_vault_home_t *v = lv_malloc_zeroed(sizeof(*v));
    if (!v) return NULL;
    v->gen = ui_vault_gen();
    v->fgen = p4_files_gen();
    bool avail = sg_vault_available() && sg_files_ready();
    bool calc = sg_profile_calc_enabled();

    (void)calc;
    if (!avail) {
        /* without the SD card */
        lv_obj_t *box = ui_box(col);
        lv_obj_set_size(box, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(box, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_row(box, 10, 0);
        lv_obj_set_style_pad_top(box, 40, 0);
        ui_icon(box, &ui_img_lr_storage_44, 44);
        ui_label_center(box, UI_F_TITLE, UI_C_TEXT, 28, UI_W - 48, ui_str(S_VAULT_SD_TITLE));
        ui_label_center(box, UI_F_BODY, UI_C_TEXT_SECONDARY, 23, UI_W - 48, ui_str(S_VAULT_SD_TEXT));
        return v;
    }

    /* the eight places, two by four (addendum 5, Vault8-B) */
    lv_obj_t *grid = ui_box(col);
    lv_obj_set_size(grid, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(grid, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_column(grid, TILE_GAP, 0);
    lv_obj_set_style_pad_row(grid, TILE_GAP, 0);
    ui_overflow(grid, 16);
    lv_obj_update_layout(col);
    area_tile(grid, SG_AREA_PHOTOS, &ui_img_lr_photo_40);
    area_tile(grid, SG_AREA_VIDEOS, &ui_img_lr_video_40);
    area_tile(grid, SG_AREA_AUDIO, &ui_img_lr_music_40);
    area_tile(grid, SG_AREA_VOICE, &ui_img_lr_mic_40);
    area_tile(grid, SG_AREA_DOCUMENTS, &ui_img_lr_docs_40);
    area_tile(grid, SG_AREA_FILES, &ui_img_lr_doc_40);
    area_tile(grid, SG_AREA_NOTES, &ui_img_lr_pencil_40);
    free_tile(grid);
    s_grid = grid;
    located_card(col);
    legend(col);
    recent_rows(v, col);
    v->t = lv_timer_create(recent_tick, 60, v);

    /* at the end, above the dock: Lock now (only with the calculator:
     * without it there is no lock) and New note, side by side */
    lv_obj_t *pr = ui_box(col);
    lv_obj_set_size(pr, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(pr, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(pr, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(pr, 12, 0);
    lv_obj_set_style_pad_top(pr, 8, 0);
    lv_obj_set_style_pad_bottom(pr, 24, 0);
    ui_overflow(pr, 32);
    int w = calc ? (UI_W - 48 - 12) / 2 : UI_W - 48;
    if (calc) {
        lv_obj_t *lk = ui_plate_outline(pr, ui_str(S_LOCK_NOW), lock_now, NULL);
        lv_obj_set_ignore_layout(lk, false);
        lv_obj_set_width(lk, w);
    }
    lv_obj_t *add = ui_plate(pr, ui_str(S_NEW_NOTE), new_note, NULL);
    lv_obj_set_ignore_layout(add, false);
    lv_obj_set_width(add, w);
    lv_obj_t *row = lv_obj_get_child(add, 0);
    lv_obj_t *plus = lv_image_create(row);
    lv_image_set_src(plus, &ui_img_plus_dark);
    lv_obj_move_to_index(plus, 0);
    lv_obj_set_style_pad_column(row, 8, 0);
    ESP_LOGI(TAG, "vault: %d photo(s), %d video(s), %d audio, %d voice message(s), %d document(s), %d file(s), %d note(s)",
             sg_files_count_area(SG_AREA_PHOTOS), sg_files_count_area(SG_AREA_VIDEOS),
             sg_files_count_area(SG_AREA_AUDIO), sg_files_count_area(SG_AREA_VOICE),
             sg_files_count_area(SG_AREA_DOCUMENTS), sg_files_count_area(SG_AREA_FILES),
             sg_files_count_area(SG_AREA_NOTES));
    return v;
}

void ui_vault_home_free(ui_vault_home_t *v)
{
    s_grid = NULL;
    if (!v) return;
    if (v->t) lv_timer_delete(v->t);
    for (int i = 0; i < RECENT_N; i++) {
        if (v->pic_img[i] && lv_obj_is_valid(v->pic_img[i])) lv_image_set_src(v->pic_img[i], NULL);
        if (v->pic[i]) p4_files_pic_release(v->pic[i]);
    }
    lv_free(v);
}

bool ui_vault_home_stale(const ui_vault_home_t *v)
{
    return !v || v->gen != ui_vault_gen() || v->fgen != p4_files_gen();
}

/* ======================================================================
 * Note
 * ====================================================================*/

typedef struct {
    uint32_t serial;
    lv_obj_t *bar_title, *edited, *text, *col;
    bool busy;
} note_ctx_t;

typedef struct {
    uint32_t serial, id;
    int rc;
    int64_t edited;
    char title[SG_NOTE_TITLE_MAX];
    char *text;                 /* SG_NOTE_TEXT_MAX, PSRAM */
} note_job_t;

static void note_job_free(note_job_t *j)
{
    if (j->text) {
        sodium_memzero(j->text, SG_NOTE_TEXT_MAX);
        heap_caps_free(j->text);
    }
    sodium_memzero(j, sizeof(*j));
    lv_free(j);
}

static void read_run(void *arg)
{
    note_job_t *j = arg;
    j->text = heap_caps_calloc(1, SG_NOTE_TEXT_MAX, MALLOC_CAP_SPIRAM);
    j->rc = j->text ? sg_vault_read(j->id, j->title, sizeof(j->title), j->text, SG_NOTE_TEXT_MAX, &j->edited) : -1;
}

static void read_done(void *arg)
{
    note_job_t *j = arg;
    ui_page_t *p = ui_nav_find(&ui_pg_note);
    if (page_alive(p, &ui_pg_note, j->serial)) {
        note_ctx_t *c = p->ctx;
        if (j->rc == 0) {
            lv_label_set_text(c->bar_title, j->title);
            lv_label_set_text(c->text, j->text);
            char day[40], clk[16], t[80];
            ui_time_day(j->edited, day, sizeof(day));
            ui_time_clock(j->edited, clk, sizeof(clk));
            /* "today", "yesterday" inside the sentence */
            int32_t d = ui_day_of((int64_t)time(NULL)) - ui_day_of(j->edited);
            if ((d == 0 || d == 1) && day[0] >= 'A' && day[0] <= 'Z') day[0] = (char)tolower((unsigned char)day[0]);
            snprintf(t, sizeof(t), ui_str(S_NOTE_EDITED), day, clk);
            lv_label_set_text(c->edited, t);
        } else {
            ESP_LOGE(TAG, "note not read");
        }
        ui_nav_ready(p);
    }
    note_job_free(j);
}

static void note_load(ui_page_t *p)
{
    note_job_t *j = lv_malloc_zeroed(sizeof(*j));
    if (!j) return;
    j->serial = ((serial_ctx_t *)p->ctx)->serial;
    j->id = (uint32_t)p->arg;
    if (!ui_work(read_run, read_done, j)) lv_free(j);
}

static void note_edit(lv_event_t *e)
{
    ui_page_t *p = lv_event_get_user_data(e);
    ui_nav_push(&ui_pg_note_edit, p->arg, UI_TR_PUSH);
}

static void delete_run(void *arg)
{
    note_job_t *j = arg;
    j->rc = sg_vault_delete(j->id);
}

static void delete_done(void *arg)
{
    note_job_t *j = arg;
    ui_page_t *p = ui_nav_find(&ui_pg_note);
    if (page_alive(p, &ui_pg_note, j->serial)) {
        ((note_ctx_t *)p->ctx)->busy = false;
        if (j->rc == 0) {
            ESP_LOGI(TAG, "note deleted");
            ui_nav_pop();
        } else {
            ui_toast(ui_str(S_NOTE_FAILED));
        }
    }
    note_job_free(j);
}

static void note_delete_yes(void *user)
{
    ui_page_t *p = user;
    note_ctx_t *c = p->ctx;
    if (c->busy) return;
    note_job_t *j = lv_malloc_zeroed(sizeof(*j));
    if (!j) return;
    j->serial = c->serial;
    j->id = (uint32_t)p->arg;
    if (!ui_work(delete_run, delete_done, j)) {
        lv_free(j);
        return;
    }
    c->busy = true;
}

static void note_delete(lv_event_t *e)
{
    ui_page_t *p = lv_event_get_user_data(e);
    ui_sheet(p->root, &ui_img_lr_trash_56, ui_str(S_DEL_NOTE_TITLE), ui_str(S_DEL_NOTE_TEXT), ui_str(S_DELETE), true,
             note_delete_yes, p);
}

static void note_build(ui_page_t *p)
{
    note_ctx_t *c = p->ctx;
    c->serial = ++s_serial;
    lv_obj_t *bar = ui_topbar(p->root, "", back, NULL);
    c->bar_title = lv_obj_get_child(bar, 1);
    lv_obj_t *ed = ui_box(bar);
    lv_obj_set_size(ed, 48, 48);
    lv_obj_align(ed, LV_ALIGN_RIGHT_MID, -UI_SPACE_4, 0);
    lv_obj_set_clickable(ed, true);
    lv_obj_t *ei = lv_image_create(ed);
    lv_image_set_src(ei, &ui_img_edit);
    lv_obj_center(ei);
    lv_obj_add_event_cb(ed, note_edit, LV_EVENT_CLICKED, p);

    lv_obj_t *col = ui_box(p->root);
    lv_obj_set_pos(col, 0, UI_TOPBAR_H);
    /* padding 24 28 32, gap 16; the plate below */
    lv_obj_set_size(col, UI_W, UI_H - UI_TOPBAR_H - 32 - 58 - 16);
    lv_obj_set_style_pad_top(col, 24, 0);
    lv_obj_set_style_pad_hor(col, 28, 0);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col, 16, 0);
    ui_scroll_ver(col);
    lv_obj_move_background(col);
    c->col = col;
    c->edited = ui_label(col, UI_F_SMALL, UI_C_TEXT_SECONDARY, 0, "");
    ui_meta(c->edited);          /* 14 px (addendum 3) */
    c->text = ui_label(col, UI_F_BODY, UI_C_TEXT, 26, "");
    lv_obj_set_width(c->text, lv_pct(100));
    lv_label_set_long_mode(c->text, LV_LABEL_LONG_MODE_WRAP);

    lv_obj_t *del = ui_plate_outline(p->root, ui_str(S_DELETE_NOTE), note_delete, p);
    lv_obj_set_style_text_color(del, UI_COL(UI_C_WARNING), 0);
    note_load(p);
}

static void note_shown(ui_page_t *p)
{
    note_load(p);           /* after an edit */
}

static void note_destroy(ui_page_t *p)
{
    note_ctx_t *c = p->ctx;
    /* the text leaves the label's buffer */
    if (c->text) lv_label_set_text(c->text, "");
}

const ui_page_def_t ui_pg_note = {
    .name = "note",
    .build = note_build,
    .destroy = note_destroy,
    .shown = note_shown,
    .ctx_size = sizeof(note_ctx_t),
    .wait_ready = true,
};

/* ======================================================================
 * Note edit
 * ====================================================================*/

typedef struct {
    uint32_t serial;
    lv_obj_t *title_f, *text_f, *title, *text, *kb;
    bool busy, loaded;
} edit_ctx_t;

static void field_focus(edit_ctx_t *c, bool text)
{
    lv_obj_set_style_border_color(c->title_f, UI_COL(text ? UI_C_ACC_BORDER : UI_C_ACC), 0);
    lv_obj_set_style_border_color(c->text_f, UI_COL(text ? UI_C_ACC : UI_C_ACC_BORDER), 0);
    if (text) {
        lv_obj_remove_state(c->title, LV_STATE_FOCUSED);
        lv_obj_add_state(c->text, LV_STATE_FOCUSED);
    } else {
        lv_obj_remove_state(c->text, LV_STATE_FOCUSED);
        lv_obj_add_state(c->title, LV_STATE_FOCUSED);
    }
    ui_kb_set_target(c->kb, text ? c->text : c->title);
}

static void tap_title(lv_event_t *e)
{
    ui_page_t *p = lv_event_get_user_data(e);
    field_focus(p->ctx, false);
}

static void tap_text(lv_event_t *e)
{
    ui_page_t *p = lv_event_get_user_data(e);
    field_focus(p->ctx, true);
}

static void kb_return(void *user)
{
    ui_page_t *p = user;
    edit_ctx_t *c = p->ctx;
    if (lv_obj_has_state(c->title, LV_STATE_FOCUSED)) field_focus(c, true);
    else lv_textarea_add_char(c->text, '\n');
}

static void edit_read_done(void *arg)
{
    note_job_t *j = arg;
    ui_page_t *p = ui_nav_find(&ui_pg_note_edit);
    if (page_alive(p, &ui_pg_note_edit, j->serial)) {
        edit_ctx_t *c = p->ctx;
        if (j->rc == 0) {
            lv_textarea_set_text(c->title, j->title);
            lv_textarea_set_text(c->text, j->text);
            c->loaded = true;
        }
        ui_nav_ready(p);
    }
    note_job_free(j);
}

static void write_run(void *arg)
{
    note_job_t *j = arg;
    j->rc = sg_vault_write(&j->id, j->title, j->text);
}

static void write_done(void *arg)
{
    note_job_t *j = arg;
    ui_page_t *p = ui_nav_find(&ui_pg_note_edit);
    if (page_alive(p, &ui_pg_note_edit, j->serial)) {
        ((edit_ctx_t *)p->ctx)->busy = false;
        if (j->rc != 0) {
            ui_toast(ui_str(S_NOTE_FAILED));
        } else if (p->arg) {
            ESP_LOGI(TAG, "note saved");
            ui_nav_pop();                               /* back to the note */
        } else {
            ESP_LOGI(TAG, "note created");
            ui_nav_replace(&ui_pg_note, (intptr_t)j->id, UI_TR_PUSH);
        }
    }
    note_job_free(j);
}

static void edit_save(lv_event_t *e)
{
    ui_page_t *p = lv_event_get_user_data(e);
    edit_ctx_t *c = p->ctx;
    if (c->busy) return;
    const char *title = lv_textarea_get_text(c->title);
    const char *text = lv_textarea_get_text(c->text);
    if (!title[0] && !text[0]) {
        ui_nav_pop();                                   /* nothing to keep */
        return;
    }
    note_job_t *j = lv_malloc_zeroed(sizeof(*j));
    if (!j) return;
    j->text = heap_caps_calloc(1, SG_NOTE_TEXT_MAX, MALLOC_CAP_SPIRAM);
    if (!j->text) {
        lv_free(j);
        return;
    }
    j->serial = c->serial;
    j->id = (uint32_t)p->arg;
    utf8_copy(j->text, SG_NOTE_TEXT_MAX, text);
    if (title[0]) {
        utf8_copy(j->title, sizeof(j->title), title);
    } else {
        /* no title: the first line of the text */
        char line[SG_NOTE_TITLE_MAX];
        utf8_copy(line, sizeof(line), text);
        line[strcspn(line, "\n")] = '\0';
        snprintf(j->title, sizeof(j->title), "%s", line);
        sodium_memzero(line, sizeof(line));
    }
    if (!ui_work(write_run, write_done, j)) {
        note_job_free(j);
        return;
    }
    c->busy = true;
}

static lv_obj_t *edit_field(lv_obj_t *parent, lv_obj_t **ta, const lv_font_t *font, int lh, bool one_line)
{
    lv_obj_t *f = ui_box(parent);
    lv_obj_set_width(f, lv_pct(100));
    lv_obj_set_style_radius(f, 14, 0);
    lv_obj_set_style_bg_color(f, UI_COL(UI_C_SURFACE), 0);
    lv_obj_set_style_bg_opa(f, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(f, 2, 0);
    lv_obj_set_style_border_color(f, UI_COL(UI_C_ACC_BORDER), 0);
    lv_obj_set_style_pad_hor(f, 18, 0);
    lv_obj_set_style_pad_ver(f, one_line ? 0 : 14, 0);
    lv_obj_set_clickable(f, true);
    lv_obj_t *t = lv_textarea_create(f);
    lv_obj_remove_style_all(t);
    lv_obj_set_width(t, lv_pct(100));
    lv_textarea_set_one_line(t, one_line);
    lv_obj_set_style_text_font(t, font, 0);
    lv_obj_set_style_text_color(t, UI_COL(UI_C_TEXT), 0);
    if (lh) lv_obj_set_style_text_line_space(t, lh - lv_font_get_line_height(font), 0);
    lv_obj_set_style_text_color(t, UI_COL(UI_C_TEXT_SECONDARY), LV_PART_TEXTAREA_PLACEHOLDER);
    lv_obj_set_style_border_side(t, LV_BORDER_SIDE_LEFT, LV_PART_CURSOR);
    lv_obj_set_style_border_width(t, 2, LV_PART_CURSOR);
    lv_obj_set_style_border_color(t, UI_COL(UI_C_ACC), LV_PART_CURSOR);
    lv_obj_set_style_anim_duration(t, 500, LV_PART_CURSOR);
    lv_obj_set_scroll_on_focus(t, false);
    if (one_line) {
        lv_obj_set_height(t, LV_SIZE_CONTENT);
        lv_obj_center(t);
    } else {
        lv_obj_set_height(t, lv_pct(100));
    }
    *ta = t;
    return f;
}

static void edit_build(ui_page_t *p)
{
    edit_ctx_t *c = p->ctx;
    c->serial = ++s_serial;
    lv_obj_t *bar = ui_topbar(p->root, ui_str(p->arg ? S_EDIT_NOTE : S_NEW_NOTE), back, NULL);
    lv_obj_t *sv = ui_box(bar);
    lv_obj_set_size(sv, LV_SIZE_CONTENT, 48);
    lv_obj_set_style_pad_hor(sv, 6, 0);
    lv_obj_align(sv, LV_ALIGN_RIGHT_MID, -UI_SPACE_4, 0);
    lv_obj_set_clickable(sv, true);
    lv_obj_t *sl = ui_label(sv, UI_F_HEAD, UI_C_ACC, 0, ui_str(S_SAVE));
    lv_obj_center(sl);
    lv_obj_add_event_cb(sv, edit_save, LV_EVENT_CLICKED, p);

    /* NoteEdit.dc.html: top 88, height 412, padding 20 24 0, gap 14 */
    lv_obj_t *col = ui_box(p->root);
    lv_obj_set_pos(col, 0, UI_TOPBAR_H);
    lv_obj_set_size(col, UI_W, UI_H - UI_TOPBAR_H - UI_KB_H);
    lv_obj_set_style_pad_top(col, 20, 0);
    lv_obj_set_style_pad_hor(col, 24, 0);
    lv_obj_set_style_pad_bottom(col, 12, 0);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col, 14, 0);
    lv_obj_move_background(col);
    c->title_f = edit_field(col, &c->title, &ui_font_sg_600_19, 0, true);
    lv_obj_set_height(c->title_f, 56);
    lv_textarea_set_placeholder_text(c->title, ui_str(S_NOTE_TITLE_HINT));
    lv_textarea_set_max_length(c->title, TITLE_CHARS);
    c->text_f = edit_field(col, &c->text, UI_F_BODY, 25, false);
    lv_obj_set_flex_grow(c->text_f, 1);
    lv_textarea_set_placeholder_text(c->text, ui_str(S_NOTE_TEXT_HINT));
    lv_textarea_set_max_length(c->text, TEXT_CHARS);
    lv_obj_add_event_cb(c->title_f, tap_title, LV_EVENT_CLICKED, p);
    lv_obj_add_event_cb(c->title, tap_title, LV_EVENT_CLICKED, p);
    lv_obj_add_event_cb(c->text_f, tap_text, LV_EVENT_CLICKED, p);
    lv_obj_add_event_cb(c->text, tap_text, LV_EVENT_CLICKED, p);

    c->kb = ui_kb_create(p->root, c->title, S_RETURN, true, kb_return, p);
    field_focus(c, p->arg != 0);

    if (p->arg) {
        note_job_t *j = lv_malloc_zeroed(sizeof(*j));
        if (!j) return;
        j->serial = c->serial;
        j->id = (uint32_t)p->arg;
        if (!ui_work(read_run, edit_read_done, j)) lv_free(j);
    } else {
        ui_nav_ready(p);
    }
}

static void edit_destroy(ui_page_t *p)
{
    edit_ctx_t *c = p->ctx;
    if (c->text) lv_textarea_set_text(c->text, "");
    if (c->title) lv_textarea_set_text(c->title, "");
}

const ui_page_def_t ui_pg_note_edit = {
    .name = "note_edit",
    .build = edit_build,
    .destroy = edit_destroy,
    .ctx_size = sizeof(edit_ctx_t),
    .wait_ready = true,
};
