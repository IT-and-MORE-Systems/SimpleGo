/**
 * SimpleGo - ui_dockbar.c
 * Phone 19: the Dock's side handles (P19-Dock-prototype.html, variant B).
 *
 * Left and right of GO a half pill sits flush to the screen edge; its icon
 * is the function it runs when tapped (ui_dock.h). Pulled towards the
 * centre, the Dock slides open on that side: everything follows one offset
 * (apply(), the prototype's apply()): the finger 1:1 with a rubber band
 * past the end, on release a spring (stiffness 260, damping ratio 0.86)
 * that takes the flick's speed; GO's layer moves with parallax 0.3 and
 * fades; the handle becomes the closing surface (full height, dark, a soft
 * red X) and four tiles come in one after the other. A tile only chooses
 * what the handle shows; held 2 s it opens the help (full screen, one page
 * per function, swiped).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_go.h"
#include "theme/ui_theme.h"
#include "ui_strings.h"
#include "ui_nav.h"
#include "ui_main.h"
#include "ui_dock.h"
#include "ui_apps.h"
#include "ui_spring.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "UI_DOCK";

#define W           430         /* how far the Dock travels */
#define H_W         68          /* the handle at rest: 68 x 44, 42 visible (template release 1) */
#define H_VIS       42
#define H_H         44
#define H_TOP       (UI_DOCK_CY - H_H / 2)  /* 24 */
#define H_R         22
#define C_W         64          /* the closing surface */
#define IC_REST     25.0f       /* the icon 25 px from the box's inner edge (template release 1) */
#define TILE        104
#define TILE_H      UI_DOCK_H   /* tiles 104 x 92 (template release 1) */
#define RING        50
#define ICON_BOX    40          /* the icon images: 24 + 2 x 8 for the glow */
#define TAP_SLOP    4
#define IN_MS       520         /* the handles slide in */
#define HOLD_HELP_MS 2000

#define C_TILE_TEXT     0xE8E2CC
#define C_FREE_TEXT     0x4A4A50
#define C_SEP           0x26262A
#define C_CLOSE_TOP     0x19191C
#define C_CLOSE_BOT     0x111113
#define C_CLOSE_LINE    0x2E2E33
#define C_PILL_BOT      0x14120C    /* gold's; the top is the accent's surface (gold #2A2416) */
#define C_AMBER         0xF2A23A

enum { L = 0, R = 1 };

typedef struct {
    lv_obj_t *grp;              /* the side's layer (moves) */
    lv_obj_t *h, *pill, *close, *ic, *x;
    lv_obj_t *panel;
    lv_obj_t *tile[4], *ring[4], *icon[4], *label[4];
    int fn[4];                  /* the function of each tile, -1 a free slot */
} side_t;

typedef struct {
    lv_obj_t *dock, *mid;
    side_t s[2];
    bool shown;                 /* the mode has handles */
    /* the slide: offset > 0 the left side open, < 0 the right */
    float off, vel, target;
    lv_timer_t *spring;
    bool springing;
    int64_t last_us;
    bool every;                 /* ui_nav_every_frame taken */
    /* the drag */
    int side;                   /* the handle held, -1 none */
    bool moved;
    float o0;
    int32_t x0, lx;
    int64_t lt;
    /* the measure of a slide */
    uint32_t f0;
    int64_t t0;
    /* a tile held */
    lv_timer_t *hold;
    lv_obj_t *held;
    bool helped;
    /* the help */
    lv_obj_t *help, *pages, *dots[3];
    int n_pages;
} bar_t;

static bar_t s_b;

static inline float clampf(float v, float a, float b)
{
    return v < a ? a : v > b ? b : v;
}

static float smooth(float a, float b, float v)
{
    float t = clampf((v - a) / (b - a), 0, 1);
    return t * t * (3 - 2 * t);
}

static lv_opa_t opa_of(float f)
{
    return (lv_opa_t)lroundf(clampf(f, 0, 1) * 255);
}

/* ======================================================================
 * what the handles and tiles show
 * ====================================================================*/

static const lv_image_dsc_t *right_icon(int f, bool dark)
{
    if (f == UI_DOCK_R_DEACTIVATED) return dark ? &ui_img_dk_power_dark : &ui_img_dk_power;
    return dark ? &ui_img_dk_moon_dark : &ui_img_dk_moon;
}

static const lv_image_dsc_t *left_icon(int f, bool dark, bool muted)
{
    switch (f) {
    case UI_DOCK_L_MEMORY: return dark ? &ui_img_dk_m_dark : &ui_img_dk_m;
    case UI_DOCK_L_COUNTHINT: return dark ? &ui_img_dk_count_dark : &ui_img_dk_count;
    default:
        if (dark) return &ui_img_dk_bellx_dark;
        return muted ? &ui_img_dk_bellx : &ui_img_dk_bell;
    }
}

/* the ring centred on its place in the tile (the images differ by glow) */
#define RING_CY     ((TILE_H - RING - 7 - 16) / 2 + RING / 2)

static void ring_set(lv_obj_t *ring, const lv_image_dsc_t *img)
{
    lv_image_set_src(ring, img);
    lv_obj_align(ring, LV_ALIGN_TOP_MID, 0, RING_CY - (int32_t)img->header.h / 2);
}

/* the dark fill's lower end: gold's approved colour, else the accent's
 * surface half way to black */
static lv_color_t pill_bottom(void)
{
    if (ui_accent() == UI_ACCENT_GOLD) return UI_COL(C_PILL_BOT);
    return lv_color_mix(UI_COL(UI_C_ACC_SURFACE), UI_COL(0x0A0A0B), 122);
}

void ui_go_handles_sync(void)
{
    bar_t *b = &s_b;
    if (!b->dock) return;
    bool muted = ui_dock_muted();
    lv_image_set_src(b->s[R].ic, right_icon(ui_dock_right(), false));
    int lf = ui_dock_left();
    lv_image_set_src(b->s[L].ic, left_icon(lf, false, muted));
    /* a hint that is switched off shows dimmed */
    lv_obj_set_style_image_opa(b->s[L].ic, lf != UI_DOCK_L_MUTE && !ui_dock_left_on() ? 97 : 255, 0);
    for (int sd = 0; sd < 2; sd++) {
        side_t *s = &b->s[sd];
        /* both handles follow the accent; a muted phone's left one is amber */
        lv_color_t edge = sd == L && muted ? UI_COL(C_AMBER) : UI_COL(UI_C_ACC);
        lv_obj_set_style_border_color(s->pill, edge, 0);
        lv_obj_set_style_shadow_color(s->pill, edge, 0);
        lv_obj_set_style_bg_color(s->pill, UI_COL(UI_C_ACC_SURFACE), 0);
        lv_obj_set_style_bg_grad_color(s->pill, pill_bottom(), 0);
        int chosen = sd == R ? (int)ui_dock_right() : lf;
        for (int i = 0; i < 4; i++) {
            if (s->fn[i] < 0) continue;
            /* Phone 37: the hints are the calculator's; without the App
             * Incognito their places are free */
            bool free = sd == L && s->fn[i] != UI_DOCK_L_MUTE && !ui_app_active(UI_APP_INCOGNITO);
            static const ui_str_t NAME_L[3] = { S_DK_MUTE, S_DK_MEMORY, S_DK_COUNT };
            if (sd == L) {
                lv_label_set_text(s->label[i], ui_str(free ? S_DK_FREE : NAME_L[s->fn[i]]));
                lv_obj_set_style_text_color(s->label[i], UI_COL(free ? C_FREE_TEXT : C_TILE_TEXT), 0);
                lv_obj_set_hidden(s->icon[i], free);
                lv_obj_set_clickable(s->tile[i], !free);
            }
            if (free) {
                ring_set(s->ring[i], &ui_img_dk_free_50);
                continue;
            }
            bool sel = s->fn[i] == chosen;
            ring_set(s->ring[i], sel ? &ui_img_dk_ring_sel : &ui_img_dk_ring);
            lv_image_set_src(s->icon[i], sd == R ? right_icon(s->fn[i], sel) : left_icon(s->fn[i], sel, true));
        }
    }
}

/* ======================================================================
 * one frame of the slide: everything follows from the offset
 * ====================================================================*/

static void handle_geo(side_t *s, float p, bool left)
{
    float m = smooth(0.55f, 1, p);              /* the pill becomes the closing surface */
    float w = H_W + (C_W - H_W) * m, top = H_TOP * (1 - m), ht = H_H + (UI_DOCK_H - H_H) * m, r = H_R * (1 - m);
    int32_t wi = (int32_t)lroundf(w);
    /* at rest H_VIS px show; open, the closing surface is at 430 (right)
     * or ends 50 px into the group (left), next to its tiles */
    float vis = H_VIS + (50 - H_VIS) * m;
    lv_obj_set_pos(s->h, left ? (int32_t)lroundf(vis) - wi : UI_W - (int32_t)lroundf(vis), (int32_t)lroundf(top));
    lv_obj_set_size(s->h, wi, (int32_t)lroundf(ht));
    lv_obj_set_style_radius(s->pill, (int32_t)lroundf(r), 0);
    lv_obj_set_style_opa(s->pill, opa_of(1 - m), 0);
    lv_obj_set_hidden(s->pill, m >= 0.999f);
    lv_obj_set_style_opa(s->close, opa_of(m), 0);
    lv_obj_set_hidden(s->close, m <= 0.001f);
    /* once the whole pill is in view its icon moves to the pill's middle */
    float c = smooth(0, 0.22f, p);
    float rest = left ? H_W - IC_REST : IC_REST;
    float icx = rest + (w / 2 - rest) * c;
    float xo = smooth(0.7f, 1, p);
    int32_t cy = (int32_t)lroundf(ht / 2) - ICON_BOX / 2;
    lv_obj_set_pos(s->ic, (int32_t)lroundf(icx) - ICON_BOX / 2, cy);
    lv_obj_set_style_opa(s->ic, opa_of(1 - xo), 0);
    lv_obj_set_pos(s->x, (int32_t)lroundf(w / 2) - ICON_BOX / 2, cy);
    lv_obj_set_style_opa(s->x, opa_of(xo), 0);
    lv_obj_set_hidden(s->x, xo <= 0.001f);
}

/* the tile next to the handle comes first */
static void tiles(side_t *s, float p, int dir)
{
    for (int k = 0; k < 4; k++) {
        int i = dir < 0 ? 3 - k : k;
        float t = clampf((p - 0.18f - k * 0.1f) / 0.42f, 0, 1), e = 1 - powf(1 - t, 3);
        lv_obj_t *o = s->tile[i];
        lv_obj_set_hidden(o, e <= 0.001f);
        lv_obj_set_style_opa(o, opa_of(e), 0);
        lv_obj_set_style_translate_x(o, (int32_t)lroundf((1 - e) * 28 * dir), 0);
        lv_obj_set_style_transform_scale(o, (int32_t)lroundf((0.9f + 0.1f * e) * 256), 0);
    }
}

static void apply(void)
{
    bar_t *b = &s_b;
    float off = b->off;
    float pR = clampf(-off / W, 0, 1.08f), pL = clampf(off / W, 0, 1.08f), p = fmaxf(pR, pL);
    float fade = 1 - smooth(0, 0.45f, p);
    lv_obj_set_style_translate_x(b->mid, (int32_t)lroundf(off * 0.3f), 0);
    lv_obj_set_style_opa(b->mid, opa_of(fade), 0);
    lv_obj_set_hidden(b->mid, fade < 0.01f);
    lv_obj_set_style_translate_x(b->s[R].grp, (int32_t)lroundf(off < 0 ? off : off * 0.3f), 0);
    lv_obj_set_style_opa(b->s[R].grp, off > 0 ? opa_of(fade) : LV_OPA_COVER, 0);
    lv_obj_set_style_translate_x(b->s[L].grp, (int32_t)lroundf(off > 0 ? off : off * 0.3f), 0);
    lv_obj_set_style_opa(b->s[L].grp, off < 0 ? opa_of(fade) : LV_OPA_COVER, 0);
    handle_geo(&b->s[R], fminf(pR, 1), false);
    handle_geo(&b->s[L], fminf(pL, 1), true);
    tiles(&b->s[R], pR, 1);
    tiles(&b->s[L], pL, -1);
}

static void every_frame(bool on)
{
    bar_t *b = &s_b;
    if (on == b->every) return;
    b->every = on;
    ui_nav_every_frame(on);
    if (on) {
        b->f0 = ui_fps_frames();
        b->t0 = esp_timer_get_time();
    } else {
        int64_t ms = (esp_timer_get_time() - b->t0) / 1000;
        uint32_t f = ui_fps_frames() - b->f0;
        ESP_LOGI(TAG, "dock slide: %lu frames in %lld ms (%lld fps)", (unsigned long)f, (long long)ms,
                 ms > 0 ? (long long)f * 1000 / ms : 0);
    }
}

/* the spring: stiffness 260, damping ratio 0.86 (the motion standard's
 * board spring, a little softer), four steps per frame */
static void spring_cb(lv_timer_t *t)
{
    bar_t *b = &s_b;
    int64_t now = esp_timer_get_time();
    float dt = fminf(0.032f, (now - b->last_us) / 1e6f);
    b->last_us = now;
    const float k = 260, c = 2 * 0.86f * sqrtf(260);
    for (int i = 0; i < 4; i++) {
        float h = dt / 4;
        b->vel += (-k * (b->off - b->target) - c * b->vel) * h;
        b->off += b->vel * h;
    }
    if (fabsf(b->off - b->target) < 0.3f && fabsf(b->vel) < 8) {
        b->off = b->target;
        b->vel = 0;
        lv_timer_pause(t);
        b->springing = false;
        apply();
        every_frame(false);
        return;
    }
    apply();
}

static void spring_to(float target)
{
    bar_t *b = &s_b;
    b->target = target;
    b->last_us = esp_timer_get_time();
    every_frame(true);
    b->springing = true;
    lv_timer_resume(b->spring);
}

static void spring_stop(void)
{
    lv_timer_pause(s_b.spring);
    s_b.springing = false;
}

bool ui_dockbar_open(void)
{
    return s_b.dock && (fabsf(s_b.off) > 1 || (s_b.side >= 0 && s_b.moved) || s_b.springing);
}

/* ======================================================================
 * the help: full screen, one page per function of the side, swiped
 * ====================================================================*/

typedef struct {
    int fn;
    ui_str_t title, text, how;
} help_t;

static const help_t HELP_R[2] = {
    { UI_DOCK_R_STANDBY, S_HELP_STANDBY_T, S_HELP_STANDBY, S_HELP_STANDBY_HOW },
    { UI_DOCK_R_DEACTIVATED, S_HELP_DEACT_T, S_HELP_DEACT, S_HELP_DEACT_HOW },
};
static const help_t HELP_L[3] = {
    { UI_DOCK_L_MUTE, S_HELP_MUTE_T, S_HELP_MUTE, S_HELP_MUTE_HOW },
    { UI_DOCK_L_MEMORY, S_HELP_MEM_T, S_HELP_MEM, S_HELP_MEM_HOW },
    { UI_DOCK_L_COUNTHINT, S_HELP_COUNT_T, S_HELP_COUNT, S_HELP_COUNT_HOW },
};

static void dots_paint(void)
{
    bar_t *b = &s_b;
    if (!b->help) return;
    int i = (lv_obj_get_scroll_x(b->pages) + UI_W / 2) / UI_W;
    for (int k = 0; k < b->n_pages; k++) {
        bool on = k == i;
        lv_obj_set_width(b->dots[k], on ? 24 : 8);
        lv_obj_set_style_bg_color(b->dots[k], UI_COL(on ? UI_C_ACC : 0x3A3A40), 0);
    }
}

static void pages_scrolled(lv_event_t *e)
{
    (void)e;
    dots_paint();
}

static void help_y(void *var, int32_t v)
{
    lv_obj_set_style_translate_y(var, v, 0);
}

/* cubic-bezier(.32,.72,0,1) */
static int32_t path_ios(const lv_anim_t *a)
{
    int32_t t = a->duration ? (int32_t)((int64_t)a->act_time * 1024 / a->duration) : 1024;
    t = LV_CLAMP(0, t, 1024);
    int32_t e = ui_bezier(t, 0.32f, 0.72f, 0.0f, 1.0f);
    return a->start_value + (int32_t)((int64_t)(a->end_value - a->start_value) * e / 1024);
}

static void help_gone(lv_anim_t *a)
{
    lv_obj_t *h = a->var;
    if (s_b.help == h) s_b.help = NULL;
    lv_obj_delete(h);
}

static void help_close(void)
{
    bar_t *b = &s_b;
    if (!b->help) return;
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, b->help);
    lv_anim_set_exec_cb(&a, help_y);
    lv_anim_set_values(&a, 0, UI_H);
    lv_anim_set_duration(&a, ui_ms(450));
    lv_anim_set_path_cb(&a, path_ios);
    lv_anim_set_completed_cb(&a, help_gone);
    lv_obj_set_clickable(b->help, false);
    b->help = NULL;
    lv_anim_start(&a);
}

static void help_close_tapped(lv_event_t *e)
{
    (void)e;
    help_close();
}

static void help_open(int side, int fn)
{
    bar_t *b = &s_b;
    if (b->help) return;
    const help_t *pages = side == R ? HELP_R : HELP_L;
    int n = side == R ? 2 : 3, idx = 0;
    for (int i = 0; i < n; i++) {
        if (pages[i].fn == fn) idx = i;
    }
    ESP_LOGI(TAG, "help: %s side, page %d", side == R ? "right" : "left", idx);  // log-ok: fixed text
    lv_obj_t *h = ui_box(lv_screen_active());
    lv_obj_set_size(h, UI_W, UI_H);
    lv_obj_set_style_bg_color(h, UI_COL(UI_C_BACKGROUND), 0);
    lv_obj_set_style_bg_opa(h, LV_OPA_COVER, 0);
    lv_obj_set_clickable(h, true);
    lv_obj_set_style_translate_y(h, UI_H, 0);
    b->help = h;
    b->n_pages = n;
    /* the head: 76 px, the title centred, the close button 60 x 60 */
    lv_obj_t *t = ui_label(h, &ui_font_sg_600_20, UI_C_TEXT, 24, ui_str(side == R ? S_HELP_RIGHT : S_HELP_LEFT));
    lv_obj_set_width(t, UI_W);
    lv_obj_set_style_text_align(t, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(t, 0, (76 - 24) / 2);        /* centred in the head, on the close button's line */
    lv_obj_t *cl = ui_box(h);
    lv_obj_set_size(cl, 60, 60);
    lv_obj_set_pos(cl, UI_W - 12 - 60, 8);
    lv_obj_set_clickable(cl, true);
    lv_obj_add_event_cb(cl, help_close_tapped, LV_EVENT_CLICKED, NULL);
    lv_obj_t *ci = lv_image_create(cl);
    lv_image_set_src(ci, &ui_img_dk_close);
    lv_obj_center(ci);
    /* the pages */
    lv_obj_t *pg = ui_box(h);
    b->pages = pg;
    lv_obj_set_pos(pg, 0, 76);
    lv_obj_set_size(pg, UI_W, UI_H - 76 - 64);
    lv_obj_set_flex_flow(pg, LV_FLEX_FLOW_ROW);
    lv_obj_set_scrollable(pg, true);
    lv_obj_set_clickable(pg, true);
    lv_obj_set_scroll_dir(pg, LV_DIR_HOR);
    lv_obj_set_scroll_snap_x(pg, LV_SCROLL_SNAP_CENTER);
    lv_obj_set_scrollbar_mode(pg, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_scroll_one(pg, true);
    lv_obj_add_event_cb(pg, pages_scrolled, LV_EVENT_SCROLL, NULL);
    for (int i = 0; i < n; i++) {
        lv_obj_t *p = ui_box(pg);
        lv_obj_set_size(p, UI_W, lv_pct(100));
        lv_obj_set_flex_flow(p, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(p, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_top(p, 30, 0);
        lv_obj_set_style_pad_hor(p, 44, 0);
        lv_obj_set_style_pad_row(p, 0, 0);
        ui_overflow(p, 30);
        /* the ring: 96 px, 2 px gold, glow 0 0 22px .35, the icon at 1.7 */
        lv_obj_t *ring = ui_box(p);
        lv_obj_set_size(ring, 96, 96);
        lv_obj_set_style_radius(ring, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_border_width(ring, 2, 0);
        lv_obj_set_style_border_color(ring, UI_COL(UI_C_ACC), 0);
        lv_obj_set_style_bg_color(ring, pill_bottom(), 0);
        lv_obj_set_style_bg_opa(ring, LV_OPA_COVER, 0);
        lv_obj_set_style_shadow_width(ring, 22, 0);
        lv_obj_set_style_shadow_color(ring, UI_COL(UI_C_ACC), 0);
        lv_obj_set_style_shadow_opa(ring, 89, 0);
        lv_obj_t *ic = lv_image_create(ring);
        lv_image_set_src(ic, side == R ? right_icon(pages[i].fn, false) : left_icon(pages[i].fn, false, true));
        lv_image_set_scale(ic, 435);
        lv_obj_center(ic);
        lv_obj_t *gap = ui_box(p);
        lv_obj_set_size(gap, 1, 26);
        lv_obj_t *ti = ui_label(p, &ui_font_sg_600_26, UI_C_TEXT, 32, ui_str(pages[i].title));
        lv_obj_set_style_text_align(ti, LV_TEXT_ALIGN_CENTER, 0);
        gap = ui_box(p);
        lv_obj_set_size(gap, 1, 12);
        lv_obj_t *tx = ui_label(p, &ui_font_inter_400_16, 0xC9C9CE, 24, ui_str(pages[i].text));
        lv_obj_set_width(tx, lv_pct(100));
        lv_label_set_long_mode(tx, LV_LABEL_LONG_MODE_WRAP);
        lv_obj_set_style_text_align(tx, LV_TEXT_ALIGN_CENTER, 0);
        gap = ui_box(p);
        lv_obj_set_size(gap, 1, 24);
        lv_obj_t *how = ui_box(p);
        lv_obj_set_size(how, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_style_border_width(how, 2, 0);
        lv_obj_set_style_border_color(how, UI_COL(0x232327), 0);
        lv_obj_set_style_radius(how, 18, 0);
        lv_obj_set_style_bg_color(how, UI_COL(0x161618), 0);
        lv_obj_set_style_bg_opa(how, LV_OPA_COVER, 0);
        lv_obj_set_style_pad_ver(how, 14, 0);
        lv_obj_set_style_pad_hor(how, 18, 0);
        lv_obj_set_flex_flow(how, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_row(how, 6, 0);
        lv_obj_t *hl = ui_label(how, &ui_font_inter_600_12, UI_C_ACC, 16, ui_str(S_HELP_HOW));
        lv_obj_set_style_text_letter_space(hl, 2, 0);
        /* "or double tap GO" only on the page of the kind GO's double tap runs */
        ui_str_t hs = pages[i].how;
        if (side == R) {
            bool dt_here = (pages[i].fn == UI_DOCK_R_STANDBY) == (ui_dock_lock_kind() == UI_LOCK_STANDBY);
            if (!dt_here) hs = pages[i].fn == UI_DOCK_R_STANDBY ? S_HELP_STANDBY_HOW_BTN : S_HELP_DEACT_HOW_BTN;
        }
        lv_obj_t *ht = ui_label(how, &ui_font_inter_400_15, UI_C_TEXT, 22, ui_str(hs));
        lv_obj_set_width(ht, lv_pct(100));
        lv_label_set_long_mode(ht, LV_LABEL_LONG_MODE_WRAP);
    }
    /* the dots: 8 px, the page shown 24 px wide in gold */
    lv_obj_t *dr = ui_box(h);
    lv_obj_set_size(dr, UI_W, 64);
    lv_obj_set_pos(dr, 0, UI_H - 64);
    lv_obj_set_flex_flow(dr, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(dr, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(dr, 10, 0);
    for (int i = 0; i < n; i++) {
        lv_obj_t *d = ui_box(dr);
        lv_obj_set_size(d, 8, 8);
        lv_obj_set_style_radius(d, 4, 0);
        lv_obj_set_style_bg_opa(d, LV_OPA_COVER, 0);
        b->dots[i] = d;
    }
    lv_obj_update_layout(h);
    lv_obj_scroll_to_x(pg, idx * UI_W, LV_ANIM_OFF);
    dots_paint();
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, h);
    lv_anim_set_exec_cb(&a, help_y);
    lv_anim_set_values(&a, UI_H, 0);
    lv_anim_set_duration(&a, ui_ms(450));
    lv_anim_set_path_cb(&a, path_ios);
    lv_anim_start(&a);
}

/* ======================================================================
 * input
 * ====================================================================*/

static void tile_hold_cb(lv_timer_t *t)
{
    bar_t *b = &s_b;
    lv_timer_pause(t);
    if (!b->held) return;
    b->helped = true;
    int side = (int)(intptr_t)lv_obj_get_user_data(lv_obj_get_parent(b->held));
    int fn = (int)(intptr_t)lv_obj_get_user_data(b->held);
    help_open(side, fn);
}

static void tile_event(lv_event_t *e)
{
    bar_t *b = &s_b;
    lv_obj_t *o = lv_event_get_current_target(e);
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_PRESSED) {
        b->held = o;
        b->helped = false;
        lv_timer_set_period(b->hold, HOLD_HELP_MS);
        lv_timer_reset(b->hold);
        lv_timer_resume(b->hold);
        return;
    }
    if (code == LV_EVENT_PRESS_LOST) {
        lv_timer_pause(b->hold);
        b->held = NULL;
        return;
    }
    if (code != LV_EVENT_CLICKED) return;
    lv_timer_pause(b->hold);
    b->held = NULL;
    if (b->helped) {
        b->helped = false;
        return;
    }
    int side = (int)(intptr_t)lv_obj_get_user_data(lv_obj_get_parent(o));
    int fn = (int)(intptr_t)lv_obj_get_user_data(o);
    /* a tile only chooses what the handle shows */
    if (side == R) ui_dock_right_set((ui_dock_right_t)fn);
    else ui_dock_left_set((ui_dock_left_t)fn);
    spring_to(0);
}

/* the drag: the finger 1:1, soft resistance past the end, the flick's
 * speed on release */
static float band(int side, float v)
{
    float lo = side == R ? -W : 0, hi = side == R ? 0 : W;
    if (v < lo) return lo - powf(lo - v, 0.7f);
    if (v > hi) return hi + powf(v - hi, 0.7f);
    return v;
}

static void handle_event(lv_event_t *e)
{
    bar_t *b = &s_b;
    lv_obj_t *h = lv_event_get_current_target(e);
    int side = h == b->s[R].h ? R : L;
    lv_event_code_t code = lv_event_get_code(e);
    lv_indev_t *indev = lv_indev_active();
    lv_point_t pt = { 0 };
    if (indev) lv_indev_get_point(indev, &pt);
    int64_t now = esp_timer_get_time();

    if (code == LV_EVENT_PRESSED) {
        /* the other side open: this handle is faded and does nothing */
        if ((side == R && b->off > 1) || (side == L && b->off < -1)) return;
        spring_stop();
        b->side = side;
        b->moved = false;
        b->o0 = b->off;
        b->x0 = b->lx = pt.x;
        b->lt = now;
        b->vel = 0;
        return;
    }
    if (b->side != side) return;
    if (code == LV_EVENT_PRESSING) {
        int32_t dx = pt.x - b->x0;
        if (abs(dx) > TAP_SLOP && !b->moved) {
            b->moved = true;
            every_frame(true);
        }
        if (!b->moved) return;
        float dt = fmaxf(1, (now - b->lt) / 1000.0f);
        b->vel = 0.8f * b->vel + 0.2f * ((pt.x - b->lx) / (dt / 1000.0f));
        b->lx = pt.x;
        b->lt = now;
        b->off = band(side, b->o0 + dx);
        apply();
        return;
    }
    if (code != LV_EVENT_RELEASED && code != LV_EVENT_PRESS_LOST) return;
    b->side = -1;
    if (!b->moved) {
        if (code == LV_EVENT_PRESS_LOST) return;
        /* open: the closing surface closes it; closed: the function runs */
        if (fabsf(b->o0) > 1) {
            spring_to(0);
        } else if (side == R) {
            ui_dock_tap_right();
        } else {
            ui_dock_tap_left();
        }
        return;
    }
    if ((now - b->lt) / 1000 > 90) b->vel = 0;
    float proj = fabsf(b->off + b->vel * 0.16f);
    bool open = proj > W * 0.5f;
    spring_to(open ? (side == R ? -W : W) : 0);
}

/* ======================================================================
 * building
 * ====================================================================*/

static void side_build(bar_t *b, int sd)
{
    side_t *s = &b->s[sd];
    /* the group holds the panel too: LVGL draws and hits nothing outside a
     * moved parent's area (the tiles were not drawn). The left one starts
     * 430 px left of the screen, its content at the screen's 0 */
    lv_obj_t *grp = ui_box(b->dock);
    lv_obj_set_size(grp, UI_W + 430, UI_DOCK_H);
    if (sd == L) {
        lv_obj_set_x(grp, -430);
        lv_obj_set_style_pad_left(grp, 430, 0);
    }
    ui_overflow(grp, 24);
    s->grp = grp;

    /* the tiles: 104 x 92, a 1 px line between them; the right panel
     * starts at 494, the left one at -430 */
    lv_obj_t *panel = ui_box(grp);
    lv_obj_set_size(panel, 4 * TILE, TILE_H);
    lv_obj_set_pos(panel, sd == R ? 494 : -430, 0);
    lv_obj_set_user_data(panel, (void *)(intptr_t)sd);
    ui_overflow(panel, 24);
    s->panel = panel;
    static const int FN_R[4] = { UI_DOCK_R_STANDBY, UI_DOCK_R_DEACTIVATED, -1, -1 };
    static const int FN_L[4] = { UI_DOCK_L_MUTE, UI_DOCK_L_MEMORY, UI_DOCK_L_COUNTHINT, -1 };
    static const ui_str_t NAME_R[2] = { S_DK_STANDBY, S_DK_DEACT };
    static const ui_str_t NAME_L[3] = { S_DK_MUTE, S_DK_MEMORY, S_DK_COUNT };
    for (int i = 0; i < 4; i++) {
        int fn = sd == R ? FN_R[i] : FN_L[i];
        s->fn[i] = fn;
        lv_obj_t *t = ui_box(panel);
        lv_obj_set_size(t, TILE, TILE_H);
        lv_obj_set_pos(t, i * TILE, 0);
        lv_obj_set_user_data(t, (void *)(intptr_t)fn);
        lv_obj_set_style_transform_pivot_x(t, TILE / 2, 0);
        lv_obj_set_style_transform_pivot_y(t, TILE_H / 2, 0);
        ui_overflow(t, 22);
        s->tile[i] = t;
        if (i > 0) {
            lv_obj_t *sep = ui_box(t);
            lv_obj_set_size(sep, 1, TILE_H - 28);      /* 14 short of top and bottom */
            lv_obj_set_pos(sep, 0, 14);
            lv_obj_set_style_bg_color(sep, UI_COL(C_SEP), 0);
            lv_obj_set_style_bg_opa(sep, LV_OPA_COVER, 0);
        }
        /* the ring (50 px) and the label 7 px below it, centred as one */
        int ring_y = (TILE_H - RING - 7 - 16) / 2;
        lv_obj_t *ring = lv_image_create(t);
        ring_set(ring, fn < 0 ? &ui_img_dk_free_50 : &ui_img_dk_ring);
        s->ring[i] = ring;
        if (fn >= 0) {
            lv_obj_t *ic = lv_image_create(t);
            lv_obj_set_align(ic, LV_ALIGN_TOP_MID);
            lv_obj_set_pos(ic, 0, ring_y + RING / 2 - ICON_BOX / 2);
            s->icon[i] = ic;
            lv_obj_set_clickable(t, true);
            lv_obj_add_event_cb(t, tile_event, LV_EVENT_PRESSED, NULL);
            lv_obj_add_event_cb(t, tile_event, LV_EVENT_PRESS_LOST, NULL);
            lv_obj_add_event_cb(t, tile_event, LV_EVENT_CLICKED, NULL);
        }
        ui_str_t nm = fn < 0 ? S_DK_FREE : sd == R ? NAME_R[fn] : NAME_L[fn];
        lv_obj_t *l = ui_label(t, &ui_font_inter_600_13, fn < 0 ? C_FREE_TEXT : C_TILE_TEXT, 16, ui_str(nm));
        lv_obj_set_width(l, TILE);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_pos(l, 0, ring_y + RING + 7);
        s->label[i] = l;
    }

    /* the handle: the half pill (2 px gold, #2A2416 to #14120C, glow 0 0
     * 14px gold .28), which becomes the closing surface */
    lv_obj_t *h = ui_box(grp);
    lv_obj_set_clickable(h, true);
    lv_obj_set_press_lock(h, true);
    lv_obj_set_gesture_bubble(h, false);
    lv_obj_set_ext_click_area(h, 8);
    ui_overflow(h, 20);
    s->h = h;
    lv_obj_t *pill = ui_box(h);
    lv_obj_set_size(pill, lv_pct(100), lv_pct(100));
    lv_obj_set_style_border_width(pill, 2, 0);
    lv_obj_set_style_border_color(pill, UI_COL(UI_C_ACC), 0);
    lv_obj_set_style_bg_color(pill, UI_COL(UI_C_ACC_SURFACE), 0);
    lv_obj_set_style_bg_grad_color(pill, pill_bottom(), 0);
    lv_obj_set_style_bg_grad_dir(pill, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(pill, LV_OPA_COVER, 0);
    lv_obj_set_style_shadow_width(pill, 14, 0);
    lv_obj_set_style_shadow_color(pill, UI_COL(UI_C_ACC), 0);
    lv_obj_set_style_shadow_opa(pill, 71, 0);
    s->pill = pill;
    lv_obj_t *cl = ui_box(h);
    lv_obj_set_size(cl, lv_pct(100), lv_pct(100));
    lv_obj_set_style_bg_color(cl, UI_COL(C_CLOSE_TOP), 0);
    lv_obj_set_style_bg_grad_color(cl, UI_COL(C_CLOSE_BOT), 0);
    lv_obj_set_style_bg_grad_dir(cl, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(cl, LV_OPA_COVER, 0);
    lv_obj_set_style_border_side(cl, sd == L ? LV_BORDER_SIDE_LEFT : LV_BORDER_SIDE_RIGHT, 0);
    lv_obj_set_style_border_width(cl, 1, 0);
    lv_obj_set_style_border_color(cl, UI_COL(C_CLOSE_LINE), 0);
    s->close = cl;
    s->ic = lv_image_create(h);
    s->x = lv_image_create(h);
    lv_image_set_src(s->x, &ui_img_dk_x);
    lv_obj_add_event_cb(h, handle_event, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(h, handle_event, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(h, handle_event, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(h, handle_event, LV_EVENT_PRESS_LOST, NULL);
}

void ui_dockbar_init(lv_obj_t *dock, lv_obj_t *mid)
{
    bar_t *b = &s_b;
    if (b->dock) return;
    b->dock = dock;
    b->mid = mid;
    b->side = -1;
    side_build(b, L);
    side_build(b, R);
    b->spring = lv_timer_create(spring_cb, 1, NULL);
    lv_timer_pause(b->spring);
    b->hold = lv_timer_create(tile_hold_cb, HOLD_HELP_MS, NULL);
    lv_timer_pause(b->hold);
    ui_go_handles_sync();
    apply();
}

/* ---- the handles come in from the screen's edges ---- */

/* how far out each handle is, t ms into the slide: from H_W (wholly out,
 * the glow too) to 0, cubic-bezier(.32,.72,0,1) */
int32_t ui_dockbar_in_off(int32_t t)
{
    int32_t d = (int32_t)ui_ms(IN_MS);
    if (t <= 0) return H_W;
    if (t >= d) return 0;
    return H_W - H_W * ui_bezier((int32_t)((int64_t)t * 1024 / d), 0.32f, 0.72f, 0.0f, 1.0f) / 1024;
}

lv_obj_t *ui_dockbar_handle(int side)
{
    return s_b.dock ? s_b.s[side].h : NULL;
}

/* the handles' offsets: sliding in, and pushed out while GO opens into
 * their side (template release 1, addendum 1) */
static int32_t s_in_off, s_push[2];

static void handles_tx(bar_t *b)
{
    lv_obj_set_style_translate_x(b->s[L].h, -s_in_off - s_push[L], 0);
    lv_obj_set_style_translate_x(b->s[R].h, s_in_off + s_push[R], 0);
}

static void in_exec(void *var, int32_t t)
{
    bar_t *b = var;
    s_in_off = ui_dockbar_in_off(t);
    handles_tx(b);
}

void ui_dockbar_go_push(int dir, int32_t px)
{
    bar_t *b = &s_b;
    if (!b->dock) return;
    int32_t l = dir < 0 ? px : 0, r = dir > 0 ? px : 0;
    /* Phone 22a: only the handle that moves is drawn again */
    if (l != s_push[L]) {
        s_push[L] = l;
        lv_obj_set_style_translate_x(b->s[L].h, -s_in_off - s_push[L], 0);
    }
    if (r != s_push[R]) {
        s_push[R] = r;
        lv_obj_set_style_translate_x(b->s[R].h, s_in_off + s_push[R], 0);
    }
}

void ui_dockbar_slide_in(int32_t t)
{
    bar_t *b = &s_b;
    if (!b->dock || !b->shown) return;
    int32_t d = (int32_t)ui_ms(IN_MS);
    t = LV_CLAMP(0, t, d);
    in_exec(b, t);
    if (t == d) return;
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, b);
    lv_anim_set_exec_cb(&a, in_exec);
    lv_anim_set_values(&a, t, d);           /* the value is the time into the slide */
    lv_anim_set_duration(&a, (uint32_t)(d - t));
    lv_anim_set_path_cb(&a, lv_anim_path_linear);
    lv_anim_start(&a);
}

void ui_dockbar_settle(void)
{
    if (s_b.dock && lv_anim_delete(&s_b, in_exec)) in_exec(&s_b, INT32_MAX);    /* at rest */
}

void ui_dockbar_shut(void)
{
    bar_t *b = &s_b;
    if (!b->dock) return;
    ui_dockbar_settle();
    spring_stop();
    every_frame(false);
    lv_timer_pause(b->hold);
    b->held = NULL;
    b->side = -1;
    b->off = b->vel = b->target = 0;
    apply();
    if (b->help) {
        lv_anim_delete(b->help, help_y);
        lv_obj_delete(b->help);
        b->help = NULL;
    }
}

void ui_dockbar_mode(ui_go_mode_t m)
{
    bar_t *b = &s_b;
    if (!b->dock) return;
    bool show = m == UI_GO_HOME || m == UI_GO_CHAT;
    if (!show || show != b->shown) ui_dockbar_shut();
    b->shown = show;
    lv_obj_set_hidden(b->s[L].grp, !show);
    lv_obj_set_hidden(b->s[R].grp, !show);
}

/* ---- test builds: the Dock's state for the console ---- */
int ui_dockbar_test_off(void)
{
    return (int)lroundf(s_b.off);
}
