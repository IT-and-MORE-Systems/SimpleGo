/**
 * SimpleGo - ui_vault_page.c
 * Template release 1, section 10: the Vault App's level-2 page (built as
 * the preview has it; Sascha reviews it on the device).
 *
 *  - summary: Items, Storage, With location (in #F2645A)
 *  - 2 x 4 areas: Photos | Videos, Audio | Voice messages, Documents |
 *    Files, Notes | a free slot (dashed); each with its count and size,
 *    and on the right its marks: location in red (#F2645A on 14 %),
 *    metadata in amber (#F2A23A on 14 %)
 *  - actions: Select | New folder | Clean
 * A tap on an area opens it (VaultArea). Every received file is in the
 * Vault already, in its contact's folder (sg_files.h, Settings > Storage:
 * copy attachments to the vault); a deactivated Vault App keeps storing.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_screens.h"
#include "ui_level2.h"
#include "ui_home.h"
#include "ui_apps.h"
#include "sg_files.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "esp_heap_caps.h"

static const char *TAG = "UI_VAULTP";

#define C_LOCATION      0xF2645A
#define C_META          0xF2A23A
#define MARKS_MAX       512

/* the areas in the page's order and their icons */
static const struct {
    sg_area_t area;
    const lv_image_dsc_t *icon;
} AREAS[7] = {
    { SG_AREA_PHOTOS, &ui_img_c18_photo },   { SG_AREA_VIDEOS, &ui_img_c18_video },
    { SG_AREA_AUDIO, &ui_img_c18_music },    { SG_AREA_VOICE, &ui_img_c18_mic },
    { SG_AREA_DOCUMENTS, &ui_img_c18_document }, { SG_AREA_FILES, &ui_img_c18_file },
    { SG_AREA_NOTES, &ui_img_c18_note },
};

/* per area: items with a location, with metadata (the index is in RAM) */
static void marks(int loc[SG_AREA_COUNT], int meta[SG_AREA_COUNT])
{
    memset(loc, 0, sizeof(int) * SG_AREA_COUNT);
    memset(meta, 0, sizeof(int) * SG_AREA_COUNT);
    uint32_t *ids = heap_caps_malloc(sizeof(uint32_t) * MARKS_MAX, MALLOC_CAP_SPIRAM);
    if (!ids) return;
    for (int k = 0; k < 2; k++) {
        int n = sg_files_marked(k == 0 ? SG_MARK_LOCATION : SG_MARK_META, ids, MARKS_MAX);
        for (int i = 0; i < LV_MIN(n, MARKS_MAX); i++) {
            sg_files_node_t node;
            if (sg_files_get(ids[i], &node) != SG_FILES_OK || node.area >= SG_AREA_COUNT) continue;
            if (k == 0) loc[node.area]++;
            else meta[node.area]++;
        }
    }
    heap_caps_free(ids);
}

/* a mark on the right: its count in the colour on 14 % of it */
static void mark_pill(lv_obj_t *parent, int n, uint32_t color)
{
    if (n <= 0) return;
    lv_obj_t *p = ui_box(parent);
    lv_obj_set_size(p, LV_SIZE_CONTENT, 20);
    lv_obj_set_style_min_width(p, 20, 0);
    lv_obj_set_style_pad_hor(p, 6, 0);
    lv_obj_set_style_radius(p, 10, 0);
    lv_obj_set_style_bg_color(p, UI_COL(color), 0);
    lv_obj_set_style_bg_opa(p, 36, 0);
    char t[8];
    snprintf(t, sizeof(t), "%d", n > 99 ? 99 : n);
    lv_obj_t *l = ui_label(p, UI_F_CAPTION, color, 16, t);
    lv_obj_center(l);
}

static void open_area(lv_event_t *e)
{
    if (!ui_nav_busy()) ui_nav_push(&ui_pg_vault_area, (intptr_t)lv_event_get_user_data(e), UI_TR_PUSH);
}

/* Select and New folder: which area first */
static int s_pick_for;      /* 0 select (open the area), 1 new folder */

static void area_picked(void *user)
{
    int area = (int)(intptr_t)user;
    if (s_pick_for == 1) ui_vault_new_folder(area);
    else ui_nav_push(&ui_pg_vault_area, area, UI_TR_PUSH);
}

static void pick_area(int what)
{
    ui_page_t *top = ui_nav_top();
    if (!top || ui_nav_busy()) return;
    s_pick_for = what;
    lv_obj_t *s = ui_sheet(top->root, NULL, ui_str(what ? S_VP_NEW_FOLDER : S_VP_SELECT), ui_str(S_VP_PICK_AREA),
                           NULL, false, NULL, NULL);
    for (int i = 0; i < 7; i++) {
        if (what == 1 && AREAS[i].area == SG_AREA_NOTES) continue;     /* notes have no folders of their own */
        ui_sheet_option(s, ui_vault_area_name(AREAS[i].area), UI_SHEET_OUTLINE, area_picked,
                        (void *)(intptr_t)AREAS[i].area);
    }
    ui_sheet_dim_closes(s);
}

static void act_select(lv_event_t *e)
{
    (void)e;
    pick_area(0);
}

static void act_new_folder(lv_event_t *e)
{
    (void)e;
    pick_area(1);
}

static void act_clean(lv_event_t *e)
{
    (void)e;
    if (!ui_nav_busy()) ui_vault_located_open();
}

static void vault_build(ui_l2_t *l)
{
    int loc[SG_AREA_COUNT], meta[SG_AREA_COUNT];
    marks(loc, meta);
    int items = 0, located = 0;
    uint64_t bytes = ui_apps_vault_bytes();
    for (int i = 0; i < SG_AREA_COUNT; i++) {
        items += LV_MAX(0, sg_files_count_area((sg_area_t)i));
        located += loc[i];
    }
    char sz[24];
    ui_size_text(bytes, sz, sizeof(sz));
    /* the storage as number and unit ("196 MB") */
    char *sp = strchr(sz, ' ');
    int32_t num = (int32_t)strtol(sz, NULL, 10);
    ui_l2_summary(l, 0, items, NULL, ui_str(S_VP_ITEMS));
    ui_l2_summary(l, 1, num, sp ? sp + 1 : NULL, ui_str(S_APPS_STORAGE));
    ui_l2_summary(l, 2, located, NULL, ui_str(S_VP_LOCATED));
    ui_l2_summary_color(l, 2, C_LOCATION);
    for (int i = 0; i < 7; i++) {
        sg_area_t a = AREAS[i].area;
        int n = LV_MAX(0, sg_files_count_area(a));
        char tech[40];
        ui_vault_count(a, n, tech, sizeof(tech));
        ui_l2_cell_t c = {
            .ring = &ui_img_ring40_on,
            .icon = AREAS[i].icon,
            .name = ui_vault_area_name(a),
            .tech = tech,
            .active = n > 0,
            .clicked = open_area,
            .user = (void *)(intptr_t)a,
        };
        lv_obj_t *cell = ui_l2_cell(l, &c);
        lv_obj_t *r = ui_l2_cell_right(cell);
        if (!r) continue;
        lv_obj_set_flex_flow(r, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_row(r, 4, 0);
        mark_pill(r, loc[a], C_LOCATION);
        mark_pill(r, meta[a], C_META);
    }
    ui_l2_free_slot(l, ui_str(S_VP_FREE));
    ui_l2_action(l, 0, &ui_img_a18_check, ui_str(S_VP_SELECT), act_select, NULL);
    ui_l2_action(l, 1, &ui_img_a18_folder, ui_str(S_VP_NEW_FOLDER), act_new_folder, NULL);
    ui_l2_action(l, 2, &ui_img_a18_sparkle, ui_str(S_VP_CLEAN), act_clean, NULL);
    ESP_LOGI(TAG, "Vault page: %d item(s), %d with a location", items, located);  // log-ok: counts
}

void ui_vault_page_init(void)
{
    ui_l2_register(UI_SEC_VAULT, vault_build);
}
