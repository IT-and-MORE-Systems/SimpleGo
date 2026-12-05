/**
 * SimpleGo - ui_go.c
 * The GO dock and its gestures (see ui_go.h).
 *
 * The button follows the finger a little along the push direction (at
 * most 24 px) and springs back with an ease-out when released (design
 * rule: no bounce). A push counts when it went 36 px in one direction;
 * a tap is a press that moved less than 14 px.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_go.h"
#include "theme/ui_theme.h"

#include <stdlib.h>
#include "esp_log.h"

static const char *TAG = "UI_GO";

#define GO_D        72
#define GO_BOTTOM   18
#define PUSH_MIN    36
#define TAP_MAX     14
#define FOLLOW_MAX  24

typedef struct {
    ui_go_cb_t cb;
    void *user;
    lv_obj_t *btn;
    lv_obj_t *sheen;
    lv_point_t start;
    int32_t home_x, home_y;
    bool moved;
} go_t;

static void move_back_exec(void *var, int32_t v)
{
    lv_obj_t *btn = var;
    go_t *g = lv_obj_get_user_data(btn);
    int32_t dx = lv_obj_get_x(btn) - g->home_x;
    int32_t dy = lv_obj_get_y(btn) - g->home_y;
    (void)dx;
    (void)dy;
    /* v runs from 1024 to 0: scale the offset at the start */
    lv_obj_set_pos(btn, g->home_x + (int32_t)((int64_t)g->start.x * v / 1024),
                   g->home_y + (int32_t)((int64_t)g->start.y * v / 1024));
}

static void spring_back(go_t *g, int32_t ox, int32_t oy)
{
    lv_anim_delete(g->btn, move_back_exec);
    if (!ox && !oy) return;
    /* the offset to undo is kept in start while the animation runs */
    g->start.x = ox;
    g->start.y = oy;
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, g->btn);
    lv_anim_set_values(&a, 1024, 0);
    lv_anim_set_duration(&a, 220);
    lv_anim_set_exec_cb(&a, move_back_exec);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_start(&a);
}

static void btn_event(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    lv_obj_t *btn = lv_event_get_current_target(e);
    go_t *g = lv_obj_get_user_data(btn);
    lv_indev_t *indev = lv_indev_active();
    lv_point_t p = {0};
    if (indev) lv_indev_get_point(indev, &p);

    if (code == LV_EVENT_PRESSED) {
        lv_anim_delete(btn, move_back_exec);
        lv_obj_set_pos(btn, g->home_x, g->home_y);
        g->start = p;
        g->moved = false;
    } else if (code == LV_EVENT_PRESSING) {
        int32_t dx = p.x - g->start.x, dy = p.y - g->start.y;
        if (abs(dx) > TAP_MAX || abs(dy) > TAP_MAX) g->moved = true;
        int32_t ox = 0, oy = 0;
        if (abs(dx) > abs(dy)) ox = LV_CLAMP(-FOLLOW_MAX, dx, 0);
        else oy = LV_CLAMP(0, dy, FOLLOW_MAX);
        lv_obj_set_pos(btn, g->home_x + ox, g->home_y + oy);
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        int32_t dx = p.x - g->start.x, dy = p.y - g->start.y;
        int32_t ox = lv_obj_get_x(btn) - g->home_x, oy = lv_obj_get_y(btn) - g->home_y;
        spring_back(g, ox, oy);
        if (code == LV_EVENT_PRESS_LOST) return;
        int gesture = -1;
        if (dy >= PUSH_MIN && dy > abs(dx)) gesture = UI_GO_DOWN;
        else if (dx <= -PUSH_MIN && -dx > abs(dy)) gesture = UI_GO_LEFT;
        else if (!g->moved) gesture = UI_GO_TAP;
        if (gesture >= 0) {
            ESP_LOGI(TAG, "GO %s", gesture == UI_GO_TAP ? "tap" : gesture == UI_GO_DOWN ? "down" : "left");
            if (g->cb) g->cb((ui_go_gesture_t)gesture, g->user);
        }
    }
}

static void dock_deleted(lv_event_t *e)
{
    go_t *g = lv_event_get_user_data(e);
    lv_anim_delete(g->btn, move_back_exec);
    if (g->sheen) lv_anim_delete(g->sheen, NULL);
    lv_free(g);
}

lv_obj_t *ui_go_dock(lv_obj_t *parent, bool open, ui_go_cb_t cb, void *user)
{
    go_t *g = lv_malloc_zeroed(sizeof(*g));
    g->cb = cb;
    g->user = user;

    lv_obj_t *dock = ui_box(parent);
    lv_obj_set_ignore_layout(dock, true);
    ui_overflow(dock, 64);           /* the GO glow, also while dragged */
    lv_obj_set_size(dock, UI_W, UI_DOCK_H);
    lv_obj_set_pos(dock, 0, UI_H - UI_DOCK_H);
    lv_obj_set_style_bg_color(dock, UI_COL(UI_C_BACKGROUND), 0);
    lv_obj_set_style_bg_opa(dock, LV_OPA_COVER, 0);
    lv_obj_set_style_border_side(dock, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_border_width(dock, 1, 0);
    lv_obj_set_style_border_color(dock, UI_COL(UI_C_LINE), 0);
    lv_obj_set_user_data(dock, g);
    lv_obj_add_event_cb(dock, dock_deleted, LV_EVENT_DELETE, g);

    if (!open) {
        /* left: 150 px, bottom: 41 px; 10 x 18 each, 2 px apart; .2 .45 .8 */
        static const lv_opa_t opa[3] = { 51, 115, 204 };
        for (int i = 0; i < 3; i++) {
            lv_obj_t *c = lv_image_create(dock);
            lv_image_set_src(c, &ui_img_chevron_go);
            lv_obj_set_pos(c, 150 + i * 12, UI_DOCK_H - 41 - 18);
            lv_obj_set_style_image_opa(c, opa[i], 0);
        }
    }

    /* the button: the 72 px hit area, the pre-rendered GO with its glow */
    lv_obj_t *btn = ui_box(dock);
    lv_obj_set_clickable(btn, true);
    ui_overflow(btn, (ui_img_go_open.header.w - GO_D) / 2 + 12);
    lv_obj_set_press_lock(btn, true);
    lv_obj_set_gesture_bubble(btn, false);
    lv_obj_set_scroll_chain(btn, false);
    lv_obj_set_size(btn, GO_D, GO_D);
    g->home_x = (UI_W - GO_D) / 2;
    g->home_y = UI_DOCK_H - GO_BOTTOM - GO_D;
    lv_obj_set_pos(btn, g->home_x, g->home_y);
    lv_obj_set_ext_click_area(btn, 10);
    lv_obj_set_user_data(btn, g);
    lv_obj_t *img = lv_image_create(btn);
    lv_image_set_src(img, open ? &ui_img_go_open : &ui_img_go);
    lv_obj_center(img);
    lv_obj_set_clickable(img, false);
    g->btn = btn;
    lv_obj_add_event_cb(btn, btn_event, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(btn, btn_event, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(btn, btn_event, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(btn, btn_event, LV_EVENT_PRESS_LOST, NULL);
    return dock;
}

/* ---- the sheen ---- */

/* keyframes: opacity 0 -> 1 in the first 12 %, 1 until 85 %, then 0 */
static void sheen_exec(void *var, int32_t v)
{
    lv_obj_t *s = var;
    lv_image_set_rotation(s, (int32_t)(3600 * v / 1024));
    lv_opa_t o;
    if (v < 123) o = (lv_opa_t)(255 * v / 123);
    else if (v < 870) o = 255;
    else o = (lv_opa_t)(255 * (1024 - v) / 154);
    lv_obj_set_style_image_opa(s, o, 0);
}

static void sheen_done(lv_anim_t *a)
{
    lv_obj_t *s = a->var;
    lv_obj_set_hidden(s, true);
}

void ui_go_sheen(lv_obj_t *dock)
{
    go_t *g = lv_obj_get_user_data(dock);
    if (!g || g->sheen) return;
    lv_obj_t *s = lv_image_create(g->btn);
    lv_image_set_src(s, &ui_img_sheen);
    lv_obj_center(s);
    lv_image_set_pivot(s, ui_img_sheen.header.w / 2, ui_img_sheen.header.h / 2);
    lv_obj_set_style_image_opa(s, LV_OPA_TRANSP, 0);
    lv_obj_set_clickable(s, false);
    g->sheen = s;
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, s);
    lv_anim_set_values(&a, 0, 1024);
    lv_anim_set_delay(&a, 900);
    lv_anim_set_duration(&a, 2400);
    lv_anim_set_exec_cb(&a, sheen_exec);
    /* cubic-bezier(.65,0,.35,1) */
    lv_anim_set_path_cb(&a, lv_anim_path_custom_bezier3);
    lv_anim_set_bezier3_param(&a, LV_BEZIER_VAL_FLOAT(0.65), LV_BEZIER_VAL_FLOAT(0),
                              LV_BEZIER_VAL_FLOAT(0.35), LV_BEZIER_VAL_FLOAT(1));
    lv_anim_set_completed_cb(&a, sheen_done);
    lv_anim_start(&a);
}
