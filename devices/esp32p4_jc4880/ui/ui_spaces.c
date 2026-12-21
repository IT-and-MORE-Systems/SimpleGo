/**
 * SimpleGo - ui_spaces.c
 * Template release 1: Spaces (ui_spaces.h), their page (section 7) and
 * the Space editor.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_spaces.h"
#include "ui_main.h"
#include "ui_strings.h"
#include "screens/ui_screens.h"
#include "screens/ui_menu.h"
#include "screens/ui_home.h"
#include "screens/ui_level2.h"
#include "widgets/ui_keyboard.h"
#include "theme/ui_theme.h"
#include "simplego_core.h"
#include "sg_files.h"

#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "sodium.h"

static const char *TAG = "UI_SPACES";

#define SPACES_KEY      "ui_spaces"
#define SPACES_VERSION  1
#define CHAT_WORDS      ((SG_MAX_CONTACTS + 31) / 32)

typedef struct {
    uint8_t used, accent, icon, n_files;
    char name[UI_SPACE_NAME_MAX];
    uint32_t chats[CHAT_WORDS];             /* a bit per contact slot */
    uint32_t files[UI_SPACE_FILES_MAX];     /* linked Vault items */
} space_t;

typedef struct {
    uint8_t version;
    uint8_t n;                              /* order[0 .. n) */
    uint8_t order[UI_SPACES_MAX];
    uint8_t pad[2];
    space_t sp[UI_SPACES_MAX];
} spaces_t;

static spaces_t s_sp;
static int s_current = -1;                  /* the main view (an order index), -1 Everything */

static const lv_image_dsc_t *const ICON[UI_SPACE_ICONS][2] = {
    { &ui_img_c18_spaces, &ui_img_c18_spaces_dark }, { &ui_img_c18_star, &ui_img_c18_star_dark },
    { &ui_img_c18_people, &ui_img_c18_people_dark }, { &ui_img_c18_folder, &ui_img_c18_folder_dark },
    { &ui_img_c18_heart, &ui_img_c18_heart_dark },   { &ui_img_c18_briefcase, &ui_img_c18_briefcase_dark },
    { &ui_img_c18_home, &ui_img_c18_home_dark },     { &ui_img_c18_chats, &ui_img_c18_chats_dark },
};

static void save(void)
{
    if (smp_storage_save_blob(SPACES_KEY, &s_sp, sizeof(s_sp)) != ESP_OK) ESP_LOGW(TAG, "Spaces not stored");
}

static space_t *at(int i)
{
    return i >= 0 && i < s_sp.n ? &s_sp.sp[s_sp.order[i]] : NULL;
}

void ui_spaces_load(void)
{
    size_t n = 0;
    sodium_memzero(&s_sp, sizeof(s_sp));
    s_current = -1;
    spaces_t *t = heap_caps_malloc(sizeof(*t), MALLOC_CAP_SPIRAM);
    if (t && smp_storage_load_blob(SPACES_KEY, t, sizeof(*t), &n) == ESP_OK && n == sizeof(*t) &&
        t->version == SPACES_VERSION && t->n <= UI_SPACES_MAX) {
        memcpy(&s_sp, t, sizeof(s_sp));
    }
    if (t) {
        sodium_memzero(t, sizeof(*t));
        heap_caps_free(t);
    }
    s_sp.version = SPACES_VERSION;
    ESP_LOGI(TAG, "Spaces: %u", s_sp.n);  // log-ok: a count
}

int ui_spaces_count(void)
{
    return s_sp.n;
}

const char *ui_space_name(int i)
{
    space_t *s = at(i);
    return s ? s->name : "";
}

int ui_space_accent(int i)
{
    space_t *s = at(i);
    return s ? s->accent : 0;
}

const lv_image_dsc_t *ui_space_icon(int i, bool dark)
{
    space_t *s = at(i);
    return ICON[s && s->icon < UI_SPACE_ICONS ? s->icon : 0][dark];
}

bool ui_space_has_chat(int i, int slot)
{
    space_t *s = at(i);
    return s && slot >= 0 && slot < SG_MAX_CONTACTS && (s->chats[slot / 32] & (1u << (slot % 32)));
}

int ui_space_chats(int i)
{
    int n = 0;
    for (int k = 0; k < SG_MAX_CONTACTS; k++) n += ui_space_has_chat(i, k) && sg_contact_is_active(k);
    return n;
}

int ui_space_unread(int i)
{
    int n = 0;
    for (int k = 0; k < SG_MAX_CONTACTS; k++) {
        sg_chat_summary_t cs;
        if (ui_space_has_chat(i, k) && sg_contact_is_active(k) && sg_chat_summary(k, &cs)) n += cs.unread;
    }
    return n;
}

/* the files of a Space: the items in its chats' contact folders (at the
 * top of each area), then the linked ones, each once */
int ui_space_files(int i, uint32_t *ids, int cap)
{
    space_t *s = at(i);
    if (!s || !sg_files_ready()) return 0;
    int n = 0;
    enum { CAP = 128 };
    sg_files_node_t *nodes = heap_caps_malloc(sizeof(sg_files_node_t) * CAP, MALLOC_CAP_SPIRAM);
    sg_files_node_t *inner = heap_caps_malloc(sizeof(sg_files_node_t) * CAP, MALLOC_CAP_SPIRAM);
    if (nodes && inner) {
        for (int a = 0; a < SG_AREA_COUNT; a++) {
            int m = sg_files_list((sg_area_t)a, 0, nodes, CAP);
            for (int k = 0; k < LV_MIN(m, CAP); k++) {
                const sg_files_node_t *f = &nodes[k];
                if (!f->folder || !(f->flags & SG_FILES_FOLDER_CONTACT) || f->contact < 0 ||
                    !ui_space_has_chat(i, f->contact))
                    continue;
                int q = sg_files_list((sg_area_t)a, f->id, inner, CAP);
                for (int j = 0; j < LV_MIN(q, CAP); j++) {
                    if (inner[j].folder) continue;
                    if (ids && n < cap) ids[n] = inner[j].id;
                    n++;
                }
            }
        }
    }
    heap_caps_free(nodes);
    heap_caps_free(inner);
    for (int k = 0; k < s->n_files; k++) {
        bool dup = false;
        for (int j = 0; ids && j < LV_MIN(n, cap); j++) dup = dup || ids[j] == s->files[k];
        if (dup) continue;
        if (ids && n < cap) ids[n] = s->files[k];
        n++;
    }
    return n;
}

int ui_spaces_current(void)
{
    return s_current < s_sp.n ? s_current : -1;
}

void ui_spaces_set_current(int i)
{
    s_current = i >= 0 && i < s_sp.n ? i : -1;
}

void ui_space_add_chat(int i, int slot)
{
    space_t *s = at(i);
    if (!s || slot < 0 || slot >= SG_MAX_CONTACTS) return;
    s->chats[slot / 32] |= 1u << (slot % 32);
    save();
    ESP_LOGI(TAG, "a chat into Space %d", i);  // log-ok: an index
}

void ui_space_add_file(int i, uint32_t item)
{
    space_t *s = at(i);
    if (!s || !item) return;
    for (int k = 0; k < s->n_files; k++) {
        if (s->files[k] == item) return;
    }
    if (s->n_files >= UI_SPACE_FILES_MAX) {
        ui_toast(ui_str(S_SP_FULL));
        return;
    }
    s->files[s->n_files++] = item;
    save();
    ESP_LOGI(TAG, "a file into Space %d", i);  // log-ok: an index
}

static bool has_file(const space_t *s, uint32_t item)
{
    for (int k = 0; k < s->n_files; k++) {
        if (s->files[k] == item) return true;
    }
    return false;
}

bool ui_spaces_file_linked(uint32_t item)
{
    for (int i = 0; i < s_sp.n; i++) {
        if (has_file(at(i), item)) return true;
    }
    return false;
}

int ui_spaces_file_names(uint32_t item, char *out, size_t cap)
{
    int n = 0;
    size_t len = 0;
    if (cap) out[0] = '\0';
    for (int i = 0; i < s_sp.n; i++) {
        if (!has_file(at(i), item)) continue;
        int w = snprintf(out + len, cap > len ? cap - len : 0, "%s%s", n ? ", " : "", at(i)->name);
        if (w > 0) len = LV_MIN(cap ? cap - 1 : 0, len + (size_t)w);
        n++;
    }
    return n;
}

void ui_spaces_drop_file(uint32_t item)
{
    bool changed = false;
    for (int i = 0; i < UI_SPACES_MAX; i++) {
        space_t *s = &s_sp.sp[i];
        for (int k = 0; k < s->n_files;) {
            if (s->files[k] == item) {
                s->files[k] = s->files[--s->n_files];
                changed = true;
            } else {
                k++;
            }
        }
    }
    if (changed) save();
}

void ui_spaces_drop_file_links(void)
{
    for (int i = 0; i < UI_SPACES_MAX; i++) {
        memset(s_sp.sp[i].files, 0, sizeof(s_sp.sp[i].files));
        s_sp.sp[i].n_files = 0;
    }
    save();
}

void ui_spaces_validate(void)
{
    bool changed = false;
    for (int i = 0; i < s_sp.n; i++) {
        space_t *s = at(i);
        for (int k = 0; k < SG_MAX_CONTACTS; k++) {
            if ((s->chats[k / 32] & (1u << (k % 32))) && !sg_contact_is_active(k)) {
                s->chats[k / 32] &= ~(1u << (k % 32));
                changed = true;
            }
        }
        for (int k = 0; sg_files_ready() && k < s->n_files;) {
            sg_files_node_t node;
            if (sg_files_get(s->files[k], &node) != SG_FILES_OK) {
                s->files[k] = s->files[--s->n_files];
                changed = true;
            } else {
                k++;
            }
        }
    }
    if (changed) {
        save();
        ESP_LOGI(TAG, "links to deleted chats or files dropped");
    }
}

/* ======================================================================
 * the editor: name, one of the nine accents, an icon
 * ====================================================================*/

typedef struct {
    lv_obj_t *ta, *kb, *sw[UI_ACCENT_COUNT], *ic[UI_SPACE_ICONS];
    int accent, icon;
} edit_ctx_t;

static struct {
    int index;                  /* the Space edited (order index), -1 a new one */
    int add_slot;               /* a new Space: the chat that goes in, -1 */
    uint32_t add_item;          /* or the file, 0 */
} s_edit;

static void edit_paint(edit_ctx_t *c)
{
    for (int i = 0; i < UI_ACCENT_COUNT; i++) {
        lv_obj_set_style_border_width(c->sw[i], i == c->accent ? 3 : 0, 0);
    }
    for (int i = 0; i < UI_SPACE_ICONS; i++) {
        lv_obj_set_style_bg_opa(c->ic[i], i == c->icon ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    }
}

static void edit_swatch(lv_event_t *e)
{
    ui_page_t *p = ui_nav_top();
    if (!p || p->def != &ui_pg_space_edit) return;
    edit_ctx_t *c = p->ctx;
    c->accent = (int)(intptr_t)lv_event_get_user_data(e);
    edit_paint(c);
}

static void edit_icon(lv_event_t *e)
{
    ui_page_t *p = ui_nav_top();
    if (!p || p->def != &ui_pg_space_edit) return;
    edit_ctx_t *c = p->ctx;
    c->icon = (int)(intptr_t)lv_event_get_user_data(e);
    edit_paint(c);
}

static void edit_save(void *user)
{
    ui_page_t *p = user;
    edit_ctx_t *c = p->ctx;
    const char *t = lv_textarea_get_text(c->ta);
    while (*t == ' ') t++;
    if (!*t) {
        ui_toast(ui_str(S_SP_NAME_EMPTY));
        return;
    }
    space_t *s = at(s_edit.index);
    if (!s) {
        if (s_sp.n >= UI_SPACES_MAX) {
            ui_toast(ui_str(S_SP_FULL));
            return;
        }
        int k = 0;
        while (k < UI_SPACES_MAX && s_sp.sp[k].used) k++;
        if (k >= UI_SPACES_MAX) return;
        s = &s_sp.sp[k];
        memset(s, 0, sizeof(*s));
        s->used = 1;
        s_sp.order[s_sp.n++] = (uint8_t)k;
        s_edit.index = s_sp.n - 1;
        ESP_LOGI(TAG, "a new Space (%u now)", s_sp.n);  // log-ok: a count
    }
    snprintf(s->name, sizeof(s->name), "%s", t);
    s->accent = (uint8_t)c->accent;
    s->icon = (uint8_t)c->icon;
    if (s_edit.add_slot >= 0) s->chats[s_edit.add_slot / 32] |= 1u << (s_edit.add_slot % 32);
    if (s_edit.add_item && s->n_files < UI_SPACE_FILES_MAX && !has_file(s, s_edit.add_item))
        s->files[s->n_files++] = s_edit.add_item;
    save();
    lv_textarea_set_text(c->ta, "");
    ui_nav_pop();
    ui_home_apps_changed();     /* an open Spaces page follows */
}

static void edit_save_ev(lv_event_t *e)
{
    edit_save(lv_event_get_user_data(e));
}

static void edit_back(lv_event_t *e)
{
    (void)e;
    ui_nav_pop();
}

static void edit_build(ui_page_t *p)
{
    edit_ctx_t *c = p->ctx;
    space_t *s = at(s_edit.index);
    c->accent = s ? s->accent : (s_sp.n % UI_ACCENT_COUNT);
    c->icon = s ? s->icon : 0;
    lv_obj_t *bar = ui_topbar(p->root, ui_str(s ? S_SP_EDIT_T : S_SP_NEW), edit_back, NULL);
    lv_obj_t *sv = ui_box(bar);
    lv_obj_set_size(sv, LV_SIZE_CONTENT, 48);
    lv_obj_set_style_pad_hor(sv, 6, 0);
    lv_obj_align(sv, LV_ALIGN_RIGHT_MID, -UI_SPACE_4, 0);
    lv_obj_set_clickable(sv, true);
    lv_obj_center(ui_label(sv, UI_F_HEAD, UI_C_ACC, 0, ui_str(S_SAVE)));
    lv_obj_add_event_cb(sv, edit_save_ev, LV_EVENT_CLICKED, p);
    lv_obj_t *col = ui_box(p->root);
    lv_obj_set_pos(col, 0, UI_TOPBAR_H);
    lv_obj_set_size(col, UI_W, UI_H - UI_TOPBAR_H - UI_KB_H);
    lv_obj_set_style_pad_top(col, 8, 0);
    lv_obj_set_style_pad_hor(col, 24, 0);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col, 8, 0);
    lv_obj_move_background(col);
    ui_cap(col, ui_str(S_SP_NAME));
    lv_obj_t *f = ui_box(col);
    lv_obj_set_size(f, lv_pct(100), 52);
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
    lv_obj_set_height(c->ta, LV_SIZE_CONTENT);
    lv_obj_center(c->ta);
    lv_textarea_set_max_length(c->ta, UI_SPACE_NAME_MAX - 1);
    lv_textarea_set_text(c->ta, s ? s->name : "");
    lv_obj_add_state(c->ta, LV_STATE_FOCUSED);
    /* the nine accents */
    ui_cap(col, ui_str(S_SP_COLOUR));
    lv_obj_t *row = ui_box(col);
    lv_obj_set_size(row, lv_pct(100), 36);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    for (int i = 0; i < UI_ACCENT_COUNT; i++) {
        ui_accent_t a;
        ui_accent_colours(i, &a);
        lv_obj_t *d = ui_box(row);
        c->sw[i] = d;
        lv_obj_set_size(d, 30, 30);
        lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(d, UI_COL(a.base), 0);
        lv_obj_set_style_bg_opa(d, LV_OPA_COVER, 0);
        lv_obj_set_style_border_color(d, UI_COL(UI_C_TEXT), 0);
        lv_obj_set_clickable(d, true);
        lv_obj_set_ext_click_area(d, 4);
        lv_obj_add_event_cb(d, edit_swatch, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        ui_a11y_name(d, ui_accent_name(i));
    }
    /* the icons */
    ui_cap(col, ui_str(S_SP_ICON));
    lv_obj_t *irow = ui_box(col);
    lv_obj_set_size(irow, lv_pct(100), 40);
    lv_obj_set_flex_flow(irow, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(irow, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    for (int i = 0; i < UI_SPACE_ICONS; i++) {
        lv_obj_t *b = ui_box(irow);
        c->ic[i] = b;
        lv_obj_set_size(b, 40, 40);
        lv_obj_set_style_radius(b, 20, 0);
        lv_obj_set_style_bg_color(b, UI_COL(UI_C_ACC_SURFACE), 0);
        lv_obj_set_clickable(b, true);
        lv_obj_add_event_cb(b, edit_icon, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        lv_obj_t *im = lv_image_create(b);
        lv_image_set_src(im, ICON[i][0]);
        lv_obj_center(im);
    }
    edit_paint(c);
    c->kb = ui_kb_create(p->root, c->ta, S_SAVE, true, edit_save, p);
}

static void edit_destroy(ui_page_t *p)
{
    edit_ctx_t *c = p->ctx;
    if (c->ta) lv_textarea_set_text(c->ta, "");
}

const ui_page_def_t ui_pg_space_edit = {
    .name = "space edit",
    .build = edit_build,
    .destroy = edit_destroy,
    .ctx_size = sizeof(edit_ctx_t),
};

static void edit_open(int index, int add_slot, uint32_t add_item)
{
    if (ui_nav_busy()) return;
    s_edit.index = index;
    s_edit.add_slot = add_slot;
    s_edit.add_item = add_item;
    ui_nav_push(&ui_pg_space_edit, 0, UI_TR_PUSH);
}

/* ======================================================================
 * the sheets: a chat or a file into a Space
 * ====================================================================*/

static int s_add_slot = -1;
static uint32_t s_add_item;

static void add_into(void *user)
{
    int i = (int)(intptr_t)user;
    if (s_add_item) ui_space_add_file(i, s_add_item);
    else ui_space_add_chat(i, s_add_slot);
    char t[80];
    snprintf(t, sizeof(t), ui_str(S_SP_ADDED), ui_space_name(i));
    ui_toast(t);
    ui_home_apps_changed();
}

static void add_new(void *user)
{
    (void)user;
    edit_open(-1, s_add_item ? -1 : s_add_slot, s_add_item);
}

static void add_sheet(void);

/* from another sheet's choice: that sheet still goes down, this one waits */
static void add_retry(lv_timer_t *t)
{
    static int tries;
    if (ui_nav_busy() && ++tries < 20) return;
    tries = 0;
    lv_timer_delete(t);
    if (!ui_nav_busy()) add_sheet();
}

static void add_sheet(void)
{
    ui_page_t *top = ui_nav_top();
    if (!top) return;
    if (ui_nav_busy()) {
        lv_timer_create(add_retry, 80, NULL);
        return;
    }
    /* Phone 24b: the menu component (screens/ui_menu.c) */
    lv_obj_t *s = ui_menu(top->root, ui_str(S_SP_ADD_T), ui_str(s_sp.n ? S_SP_ADD : S_SP_ADD_NONE));
    for (int i = 0; i < s_sp.n; i++) {
        bool in = s_add_item ? has_file(at(i), s_add_item) : ui_space_has_chat(i, s_add_slot);
        if (in) continue;
        ui_menu_item(s, &ui_img_lr_space_44, ui_space_name(i), NULL, 0, add_into, (void *)(intptr_t)i);
    }
    ui_menu_group(s);
    ui_menu_item(s, &ui_img_lr_plus_44, ui_str(S_SP_NEW), NULL, UI_MENU_CHEVRON, add_new, NULL);
}

void ui_spaces_add_chat_sheet(int slot)
{
    s_add_slot = slot;
    s_add_item = 0;
    ESP_LOGI(TAG, "a chat's long press: Add to Space");
    add_sheet();
}

void ui_spaces_add_file_sheet(uint32_t item)
{
    s_add_slot = -1;
    s_add_item = item;
    ESP_LOGI(TAG, "a file: Copy to Space");
    add_sheet();
}

/* ======================================================================
 * the Spaces page (section 7)
 * ====================================================================*/

#define C_CURRENT   0xFFF3C4

static void cell_open(lv_event_t *e)
{
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    if (ui_nav_busy()) return;
    ui_home_show_space(i);
}

static void unread_badge(lv_obj_t *parent, int n)
{
    if (n <= 0 || !parent) return;
    lv_obj_t *b = ui_box(parent);
    lv_obj_set_size(b, LV_SIZE_CONTENT, 22);
    lv_obj_set_style_min_width(b, 22, 0);
    lv_obj_set_style_pad_hor(b, 6, 0);
    lv_obj_set_style_radius(b, 11, 0);
    lv_obj_set_style_bg_color(b, UI_COL(UI_C_ACC), 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    char t[8];
    snprintf(t, sizeof(t), "%d", n > 999 ? 999 : n);
    lv_obj_center(ui_label(b, UI_F_CAP, UI_C_ON_GOLD, 0, t));
}

static void edit_pick(void *user)
{
    edit_open((int)(intptr_t)user, -1, 0);
}

static void delete_yes(void *user)
{
    int i = (int)(intptr_t)user;
    if (i < 0 || i >= s_sp.n) return;
    space_t *s = at(i);
    sodium_memzero(s, sizeof(*s));
    for (int k = i; k < s_sp.n - 1; k++) s_sp.order[k] = s_sp.order[k + 1];
    s_sp.n--;
    if (s_current == i) s_current = -1;
    else if (s_current > i) s_current--;
    save();
    ESP_LOGI(TAG, "a Space deleted (%u left)", s_sp.n);  // log-ok: a count
    ui_home_apps_changed();
}

static int s_del;

static void delete_ask(void *user)
{
    (void)user;
    ui_page_t *top = ui_nav_top();
    if (!top) return;
    char t[64];
    snprintf(t, sizeof(t), ui_str(S_SP_DELETE_T), ui_space_name(s_del));
    ui_sheet(top->root, &ui_img_lr_trash_56, t, ui_str(S_SP_DELETE), ui_str(S_DELETE), true, delete_yes,
             (void *)(intptr_t)s_del);
}

static void edit_choose(void *user)
{
    int i = (int)(intptr_t)user;
    ui_page_t *top = ui_nav_top();
    if (!top) return;
    s_del = i;
    lv_obj_t *s = ui_menu(top->root, ui_space_name(i), NULL);
    ui_menu_item(s, &ui_img_lr_pencil_44, ui_str(S_SP_EDIT_T), NULL, UI_MENU_CHEVRON, edit_pick, (void *)(intptr_t)i);
    ui_menu_group(s);
    ui_menu_item(s, &ui_img_lr_trash_danger_44, ui_str(S_DELETE), NULL, UI_MENU_DANGER_ROW, delete_ask, NULL);
}

static void act_edit(lv_event_t *e)
{
    (void)e;
    ui_page_t *top = ui_nav_top();
    if (!top || ui_nav_busy()) return;
    if (!s_sp.n) {
        ui_toast(ui_str(S_SP_ADD_NONE));
        return;
    }
    lv_obj_t *s = ui_menu(top->root, ui_str(S_SP_EDIT_T), ui_str(S_SP_PICK));
    for (int i = 0; i < s_sp.n; i++)
        ui_menu_item(s, &ui_img_lr_space_44, ui_space_name(i), NULL, UI_MENU_CHEVRON, edit_choose, (void *)(intptr_t)i);
}

static void act_new(lv_event_t *e)
{
    (void)e;
    edit_open(-1, -1, 0);
}

static void order_top(void *user)
{
    int i = (int)(intptr_t)user;
    if (i <= 0 || i >= s_sp.n) return;
    uint8_t k = s_sp.order[i];
    int cur = s_current;
    for (int j = i; j > 0; j--) s_sp.order[j] = s_sp.order[j - 1];
    s_sp.order[0] = k;
    if (cur == i) s_current = 0;
    else if (cur >= 0 && cur < i) s_current = cur + 1;
    save();
    ui_home_apps_changed();
}

static void act_order(lv_event_t *e)
{
    (void)e;
    ui_page_t *top = ui_nav_top();
    if (!top || ui_nav_busy() || s_sp.n < 2) return;
    lv_obj_t *s = ui_menu(top->root, ui_str(S_APPS_ORDER_T), ui_str(S_SP_ORDER));
    for (int i = 0; i < s_sp.n; i++)
        ui_menu_item(s, &ui_img_lr_order_44, ui_space_name(i), NULL, 0, order_top, (void *)(intptr_t)i);
}

static void spaces_build(ui_l2_t *l)
{
    ui_spaces_validate();
    int unread = 0, files = 0;
    /* the chats of every Space once */
    for (int k = 0; k < SG_MAX_CONTACTS; k++) {
        bool in = false;
        for (int i = 0; i < s_sp.n && !in; i++) in = ui_space_has_chat(i, k);
        sg_chat_summary_t cs;
        if (in && sg_contact_is_active(k) && sg_chat_summary(k, &cs)) unread += cs.unread;
    }
    int nf[UI_SPACES_MAX] = { 0 };
    for (int i = 0; i < s_sp.n; i++) {
        nf[i] = ui_space_files(i, NULL, 0);
        files += nf[i];
    }
    ui_l2_summary(l, 0, s_sp.n, NULL, ui_str_n(S_SP_SPACES_1, S_SP_SPACES, s_sp.n));
    ui_l2_summary(l, 1, unread, NULL, ui_str(S_SP_UNREAD));
    ui_l2_summary(l, 2, files, NULL, ui_str_n(S_SP_FILES_1, S_SP_FILES, files));
    int cur = ui_spaces_current();
    /* Everything first: the normal state, it shows everything */
    {
        ui_l2_cell_t c = {
            .ring = cur < 0 ? &ui_img_ring40_gold : &ui_img_ring40_on,
            .icon = cur < 0 ? &ui_img_c18_spaces_dark : &ui_img_c18_spaces,
            .name = ui_str(S_SP_EVERYTHING),
            .tech = ui_str(S_SP_EVERYTHING_LINE),
            .status = cur < 0 ? ui_str(S_SP_CURRENT) : NULL,
            .status_color = C_CURRENT,
            .active = cur < 0,
            .clicked = cell_open,
            .user = (void *)(intptr_t)-1,
        };
        ui_l2_cell(l, &c);
    }
    for (int i = 0; i < s_sp.n; i++) {
        char tech[48], ct[20], ft[20];
        int nc = ui_space_chats(i);
        snprintf(ct, sizeof(ct), ui_str(nc == 1 ? S_SP_CHAT1 : S_SP_CHATN), nc);
        snprintf(ft, sizeof(ft), ui_str(nf[i] == 1 ? S_SP_FILE1 : S_SP_FILEN), nf[i]);
        snprintf(tech, sizeof(tech), "%s · %s", ct, ft);
        ui_accent_t a;
        ui_accent_colours(ui_space_accent(i), &a);
        ui_l2_cell_t c = {
            .ring = cur == i ? &ui_img_ring40_gold : &ui_img_ring40_on,
            .icon = ui_space_icon(i, cur == i),
            .name = ui_space_name(i),
            .dot = true,
            .dot_color = a.base,
            .tech = tech,
            .status = cur == i ? ui_str(S_SP_CURRENT) : NULL,
            .status_color = C_CURRENT,
            .active = cur == i,
            .clicked = cell_open,
            .user = (void *)(intptr_t)i,
        };
        lv_obj_t *cell = ui_l2_cell(l, &c);
        unread_badge(ui_l2_cell_right(cell), ui_space_unread(i));
    }
    ui_l2_action(l, 0, &ui_img_a18_edit, ui_str(S_SP_EDIT), act_edit, NULL);
    ui_l2_action(l, 1, &ui_img_a18_plus, ui_str(S_SP_NEW), act_new, NULL);
    ui_l2_action(l, 2, &ui_img_a18_order, ui_str(S_APPS_ORDER_T), act_order, NULL);
}

void ui_spaces_init(void)
{
    ui_l2_register(UI_SEC_SPACES, spaces_build);
}
