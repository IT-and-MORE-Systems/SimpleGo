/**
 * SimpleGo - ui_vault.c
 * The vault: notes that stay on this device (sg_vault.h), sealed under
 * the open profile's keys on the SD card.
 *
 *  Vault       Vault.dc.html: the header card, the notes, Lock now (with
 *              the calculator on) and New note; without the SD card the
 *              page says the vault needs it (built from the tokens)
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
 * Vault
 * ====================================================================*/

typedef struct {
    uint32_t serial;
    lv_obj_t *col, *cap, *card, *empty;
    bool listing;
} vault_ctx_t;

typedef struct {
    uint32_t serial;
    int n;
    sg_note_info_t *notes;
} list_job_t;

static void open_note(lv_event_t *e)
{
    uint32_t id = (uint32_t)(uintptr_t)lv_event_get_user_data(e);
    ui_nav_push(&ui_pg_note, (intptr_t)id, UI_TR_PUSH);
}

static void new_note(lv_event_t *e)
{
    (void)e;
    ui_nav_push(&ui_pg_note_edit, 0, UI_TR_PUSH);
}

static void list_run(void *arg)
{
    list_job_t *j = arg;
    j->notes = heap_caps_calloc(SG_VAULT_MAX_NOTES, sizeof(sg_note_info_t), MALLOC_CAP_SPIRAM);
    j->n = j->notes ? sg_vault_list(j->notes, SG_VAULT_MAX_NOTES) : -1;
}

static void vault_fill(ui_page_t *p, const sg_note_info_t *notes, int n)
{
    vault_ctx_t *c = p->ctx;
    lv_obj_clean(c->card);
    char t[64];
    if (n == 1) snprintf(t, sizeof(t), "%s", ui_str(S_NOTES_1));
    else snprintf(t, sizeof(t), ui_str(S_NOTES_N), n < 0 ? 0 : n);
    lv_label_set_text(c->cap, t);
    lv_obj_set_hidden(c->card, n <= 0);
    lv_obj_set_hidden(c->empty, n > 0);
    for (int i = 0; i < n; i++) {
        lv_obj_t *r = ui_card_row(c->card, &ui_img_lr_note_44, notes[i].title, notes[i].preview, false, NULL);
        ui_time_list(notes[i].edited, t, sizeof(t));
        ui_label(r, UI_F_SMALL, UI_C_TEXT_SECONDARY, 0, t);
        ui_style_pressable(r, UI_C_LINE);
        lv_obj_add_event_cb(r, open_note, LV_EVENT_CLICKED, (void *)(uintptr_t)notes[i].id);
    }
}

static void list_done(void *arg)
{
    list_job_t *j = arg;
    ui_page_t *p = ui_nav_find(&ui_pg_vault);
    if (page_alive(p, &ui_pg_vault, j->serial)) {
        vault_ctx_t *c = p->ctx;
        c->listing = false;
        vault_fill(p, j->notes, j->n);
        ESP_LOGI(TAG, "%d note(s)", j->n);
        ui_nav_ready(p);
    }
    if (j->notes) {
        sodium_memzero(j->notes, SG_VAULT_MAX_NOTES * sizeof(sg_note_info_t));
        heap_caps_free(j->notes);
    }
    lv_free(j);
}

static void vault_list(ui_page_t *p)
{
    vault_ctx_t *c = p->ctx;
    if (c->listing || !c->card) return;
    list_job_t *j = lv_malloc_zeroed(sizeof(*j));
    if (!j) return;
    j->serial = c->serial;
    if (!ui_work(list_run, list_done, j)) {
        lv_free(j);
        return;
    }
    c->listing = true;
}

static void vault_build(ui_page_t *p)
{
    vault_ctx_t *c = p->ctx;
    c->serial = ++s_serial;
    bool avail = sg_vault_available();
    bool calc = sg_profile_calc_enabled();
    ui_topbar(p->root, ui_str(S_VAULT));
    lv_obj_t *col = ui_box(p->root);
    lv_obj_set_pos(col, 0, UI_TOPBAR_H);
    /* padding 24 24 32, gap 18; the plates below, above the dock */
    lv_obj_set_size(col, UI_W, UI_H - UI_TOPBAR_H - UI_DOCK_H - (avail ? 16 + 58 + 18 : 0));
    lv_obj_set_style_pad_top(col, 24, 0);
    lv_obj_set_style_pad_hor(col, 24, 0);
    lv_obj_set_style_pad_bottom(col, avail ? 0 : 32, 0);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col, 18, 0);
    ui_scroll_ver(col);
    lv_obj_move_background(col);
    c->col = col;

    /* the header card: 2 px #2A2416 border, a dark gold gradient */
    lv_obj_t *h = ui_box(col);
    lv_obj_set_size(h, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_style_pad_all(h, 18, 0);
    lv_obj_set_style_radius(h, UI_RADIUS_CARD, 0);
    lv_obj_set_style_border_width(h, 2, 0);
    lv_obj_set_style_border_color(h, UI_COL(UI_C_ACC_SURFACE), 0);
    lv_obj_set_style_bg_opa(h, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(h, UI_COL(0x1D190E), 0);
    lv_obj_set_style_bg_grad_color(h, UI_COL(0x111113), 0);
    lv_obj_set_style_bg_grad_dir(h, LV_GRAD_DIR_VER, 0);
    lv_obj_set_flex_flow(h, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(h, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(h, 16, 0);
    ui_overflow(h, 16);
    ui_icon(h, &ui_img_lr_vault_56, 56);
    lv_obj_t *hc = ui_box(h);
    lv_obj_set_flex_grow(hc, 1);
    lv_obj_set_height(hc, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(hc, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(hc, 3, 0);
    ui_label(hc, UI_F_HEAD, UI_C_TEXT, 22, ui_str(S_VAULT_HEAD));
    ui_label(hc, UI_F_SUB, UI_C_TEXT_SECONDARY, 19, ui_str(calc ? S_VAULT_HEAD_SUB : S_VAULT_HEAD_SUB_OFF));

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
        ui_nav_ready(p);
        return;
    }

    c->cap = ui_cap(col, "");
    lv_obj_set_style_pad_hor(c->cap, 4, 0);
    c->card = ui_card(col);
    ui_nav_rows(p, c->card);       /* the notes come in one by one */
    lv_obj_set_hidden(c->card, true);
    c->empty = ui_label_center(col, UI_F_BODY, UI_C_TEXT_SECONDARY, 23, UI_W - 48, ui_str(S_NO_NOTES));
    lv_obj_set_hidden(c->empty, true);

    /* Lock now (only with the calculator: without it there is no lock)
     * and New note, side by side */
    lv_obj_t *add = ui_plate(p->root, ui_str(S_NEW_NOTE), new_note, NULL);
    lv_obj_t *row = lv_obj_get_child(add, 0);
    lv_obj_t *plus = lv_image_create(row);
    lv_image_set_src(plus, &ui_img_plus_dark);
    lv_obj_move_to_index(plus, 0);
    lv_obj_set_style_pad_column(row, 8, 0);
    ui_above_dock(add, LV_ALIGN_BOTTOM_MID, 0);
    if (calc) {
        int w = (UI_W - 48 - 12) / 2;
        lv_obj_set_width(add, w);
        ui_above_dock(add, LV_ALIGN_BOTTOM_RIGHT, -24);
        lv_obj_t *lk = ui_plate_outline(p->root, ui_str(S_LOCK_NOW), lock_now, NULL);
        lv_obj_set_width(lk, w);
        ui_above_dock(lk, LV_ALIGN_BOTTOM_LEFT, 24);
    }
    vault_list(p);
}

static void vault_shown(ui_page_t *p)
{
    vault_list(p);
}

const ui_page_def_t ui_pg_vault = {
    .name = "vault",
    .go = UI_GO_HOME,
    .build = vault_build,
    .shown = vault_shown,
    .ctx_size = sizeof(vault_ctx_t),
    .wait_ready = true,
};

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
            ui_nav_pop_to(&ui_pg_vault);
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
    lv_obj_t *bar = ui_topbar(p->root, "");
    c->bar_title = lv_obj_get_child(bar, 0);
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
    lv_obj_set_size(col, UI_W, UI_H - UI_TOPBAR_H - UI_DOCK_H - UI_PLATE_BAND);
    lv_obj_set_style_pad_top(col, 24, 0);
    lv_obj_set_style_pad_hor(col, 28, 0);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col, 16, 0);
    ui_scroll_ver(col);
    lv_obj_move_background(col);
    c->col = col;
    c->edited = ui_label(col, UI_F_SMALL, UI_C_TEXT_SECONDARY, 0, "");
    c->text = ui_label(col, UI_F_BODY, UI_C_TEXT, 26, "");
    lv_obj_set_width(c->text, lv_pct(100));
    lv_label_set_long_mode(c->text, LV_LABEL_LONG_MODE_WRAP);

    lv_obj_t *del = ui_plate_outline(p->root, ui_str(S_DELETE_NOTE), note_delete, p);
    lv_obj_set_style_text_color(del, UI_COL(UI_C_WARNING), 0);
    ui_above_dock(del, LV_ALIGN_BOTTOM_MID, 0);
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
    .go = UI_GO_HOME,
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
    lv_obj_t *bar = ui_topbar(p->root, ui_str(p->arg ? S_EDIT_NOTE : S_NEW_NOTE));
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
    lv_obj_set_size(col, UI_W, UI_H - UI_TOPBAR_H - UI_KB_H - UI_DOCK_H);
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
    lv_obj_align(c->kb, LV_ALIGN_BOTTOM_MID, 0, -UI_DOCK_H);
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
    .go = UI_GO_HOME,
    .build = edit_build,
    .destroy = edit_destroy,
    .ctx_size = sizeof(edit_ctx_t),
    .wait_ready = true,
};
