/**
 * SimpleGo - ui_safe.c
 * The entropy safe state (sg_entropy.h): the start-up test of the random
 * number source failed twice in a row. The core did not start; this
 * screen is all the device shows until power is removed. No artboard draws
 * it: it is built from the tokens (background, warning, text, secondary
 * text, the type scale) and a Leuchtring icon in the warning tone.
 *
 * Nothing here touches the network, the SD card or the core; the language
 * is read from NVS, English if that fails.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_screens.h"
#include "p4_board.h"

#include "esp_log.h"
#include "esp_lvgl_port.h"

static const char *TAG = "UI_SAFE";

void ui_safe_state_show(void)
{
    lvgl_port_lock(0);
    ui_lang_load();
    ui_brightness_set(80, false);

    lv_obj_t *scr = lv_screen_active();
    lv_obj_clean(scr);                          /* the boot screen */
    lv_obj_set_style_bg_color(scr, UI_COL(UI_C_BACKGROUND), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(scr, false);

    lv_obj_t *col = ui_box(scr);
    lv_obj_set_size(col, UI_W, UI_H);
    lv_obj_set_pos(col, 0, 0);
    lv_obj_set_style_pad_hor(col, 32, 0);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(col, 20, 0);
    ui_overflow(col, 32);

    ui_icon(col, &ui_img_lr_warning_72, 100);
    lv_obj_t *title = ui_label_center(col, UI_F_SCREEN, UI_C_TEXT, 30, UI_W - 64, ui_str(S_SAFE_TITLE));
    lv_obj_set_style_margin_top(title, 4, 0);
    ui_label_center(col, UI_F_BODY, UI_C_TEXT_SECONDARY, 23, UI_W - 64, ui_str(S_SAFE_TEXT1));
    ui_label_center(col, UI_F_BODY, UI_C_WARNING, 23, UI_W - 64, ui_str(S_SAFE_TEXT2));
    p4_board_reveal();

    lvgl_port_unlock();
    ESP_LOGW(TAG, "safe state screen shown");
}
