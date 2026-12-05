/**
 * SimpleGo - ui_nav.c
 * The page stack and its snapshot transitions (see ui_nav.h).
 *
 * Every transition is one animation over its whole length; its callback
 * computes each moving part from the elapsed time, as the prototypes'
 * CSS does: springs from ui_spring, the CSS curves with ui_bezier.
 *
 * The circle of UI_TR_REVEAL is composed by hand into a screen-sized
 * RGB565 buffer: per row, the chord of the circle comes from the new page
 * and the rest from the page below (memcpy of three spans, the two edge
 * pixels mixed by coverage); the rising elements and the wave are mixed
 * in on top. Only rows whose chord, elements or wave changed are
 * composed again. LVGL then shows the buffer as one image (a PPA copy).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_nav.h"
#include "ui_main.h"
#include "ui_spring.h"
#include "theme/ui_theme.h"
#include "misc/cache/instance/lv_image_cache.h"    /* lv_image_cache_drop */
#include "core/lv_obj_draw_private.h"           /* lv_obj_get_ext_draw_size */

#include <string.h>
#include <math.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_cache.h"
#include "esp_heap_caps.h"
#include "driver/ppa.h"

static const char *TAG = "UI_NAV";

#define STACK_MAX       10
#define VEIL_MAX        235     /* .92 */
#define PREV_X          144     /* the old page moves to -30 % */
#define SHADOW_W        96      /* -24px 0 48px: the shadow reaches 24 + 72 px left */
#define SHADOW_OPA      117     /* .55 at the edge of the box, .46 at the page's edge */
#define REVEAL_R        960
#define WAVE_R          22      /* the 44 px ring */
#define WAVE_GLOW_MAX   36      /* outer glow sigma cap (CSS: 9 px per scale step) */
#define WAVE_INSET_MAX  24      /* inner glow sigma cap (CSS: 6 px per scale step) */

static lv_obj_t *s_screen;
static lv_obj_t *s_pages;               /* parent of every page root */
static ui_page_t *s_stack[STACK_MAX];  /* heap pages: callbacks keep their pointer */
static int s_depth;
static int16_t s_ox = UI_GO_CX, s_oy = UI_GO_CY;

typedef struct {
    lv_draw_buf_t *buf;
    int32_t sx, sy;             /* the drawn part of buf (transparent edges cut) */
    int32_t x, y, w, h;         /* on the screen, at rest */
    uint16_t delay;
    uint8_t kind;
    bool done;                  /* REVEAL: baked into the page (in) or gone (out) */
} el_t;

/* the running transition */
static struct {
    bool on;
    ui_tr_t tr;
    bool reverse;               /* closing */
    bool dock_live;             /* the GO dock stays above the moving pages */
    lv_draw_buf_t *buf_under, *buf_over;
    lv_obj_t *layer;
    el_t el[UI_RISE_MAX];
    int n_el;
    /* PUSH between two pages with a continue plate */
    lv_draw_buf_t *buf_plate, *buf_plabel;
    int32_t plate_x, plate_y, plabel_x, plabel_y;
    /* REVEAL */
    int32_t cx, cy;
    bool wave;
    ui_page_t *show;
    uint32_t total;             /* ms, slow motion included */
    int64_t t0;
    uint32_t frames0;
    /* cost per frame: the transition's own work, LVGL's drawing */
    int32_t v;                  /* where it is: ms since the start */
    int64_t exec_us, draw_us, draw_t0, wait_us, flush_t0, comp_us;
    uint32_t exec_n, draw_n, exec_max, draw_max, comp_n, comp_max;
    int64_t pre_us, sync_us, post_us, comp_end;
    bool composed;              /* this frame's composition is done */
    uint32_t frames_out;        /* REVEAL: frames drawn from the canvas */
} s_tr;

static uint32_t s_last_frames, s_last_ms;
static lv_draw_buf_t *s_canvas;        /* REVEAL: kept once made */

/* REVEAL keeps one canvas from frame to frame and redraws per row only
 * what changed. Per row (in PSRAM, made once): the chord drawn last (1/16
 * px, x0 < 0: none), whether it must be drawn whole, where the wave and
 * the elements were drawn, and what changed (see reveal_out). */
typedef struct {
    int16_t lo[2], hi[2];
} chg_t;
typedef struct {
    int16_t x0, x1;
    uint8_t dyn;
    int16_t wv_lo[2], wv_hi[2];
    int16_t el_lo, el_hi;
    chg_t pend, prev;
} rv_row_t;
static rv_row_t *s_rv;

/* ---- pages ---- */

static void page_build(ui_page_t *p)
{
    if (p->ctx && p->def->ctx_size) memset(p->ctx, 0, p->def->ctx_size);
    p->n_rise = 0;
    p->plate = NULL;
    p->def->build(p);
    p->dirty = false;
}

static void page_clean(ui_page_t *p)
{
    if (p->def->destroy) p->def->destroy(p);
    lv_obj_clean(p->root);
}

static ui_page_t *page_new(const ui_page_def_t *def, intptr_t arg, ui_tr_t tr)
{
    if (s_depth >= STACK_MAX) {
        ESP_LOGE(TAG, "page stack full");
        return NULL;
    }
    ui_page_t *p = lv_malloc_zeroed(sizeof(*p));
    if (!p) return NULL;
    s_stack[s_depth++] = p;
    p->def = def;
    p->arg = arg;
    p->came_by = tr;
    p->ox = s_ox;
    p->oy = s_oy;
    s_ox = UI_GO_CX;
    s_oy = UI_GO_CY;
    if (def->ctx_size) p->ctx = lv_malloc_zeroed(def->ctx_size);
    p->root = ui_box(s_pages);
    lv_obj_set_size(p->root, UI_W, UI_H);
    lv_obj_set_style_bg_color(p->root, UI_COL(UI_C_BACKGROUND), 0);
    lv_obj_set_style_bg_opa(p->root, LV_OPA_COVER, 0);
    lv_obj_set_hidden(p->root, true);
    page_build(p);
    ESP_LOGI(TAG, "open %s (depth %d)", def->name, s_depth);  // log-ok: fixed page name, no user data
    return p;
}

static void page_free(ui_page_t *p)
{
    if (p->def->destroy) p->def->destroy(p);
    lv_obj_delete(p->root);
    if (p->ctx) lv_free(p->ctx);
    lv_free(p);
}

ui_page_t *ui_nav_top(void)
{
    return s_depth ? s_stack[s_depth - 1] : NULL;
}

ui_page_t *ui_nav_find(const ui_page_def_t *def)
{
    for (int i = s_depth - 1; i >= 0; i--) {
        if (s_stack[i]->def == def) return s_stack[i];
    }
    return NULL;
}

bool ui_nav_busy(void)
{
    return s_tr.on;
}

void ui_nav_origin(int x, int y)
{
    s_ox = (int16_t)x;
    s_oy = (int16_t)y;
}

static void rise_ext(lv_event_t *e)
{
    /* the snapshot of a rising element takes its glow too */
    lv_event_set_ext_draw_size(e, 32);
}

void ui_nav_rise(ui_page_t *p, lv_obj_t *obj, uint16_t delay, ui_rise_kind_t kind)
{
    if (!p || !obj || p->n_rise >= UI_RISE_MAX) return;
    p->rise[p->n_rise++] = (ui_rise_t){ obj, delay, (uint8_t)kind };
    lv_obj_add_event_cb(obj, rise_ext, LV_EVENT_REFR_EXT_DRAW_SIZE, NULL);
    lv_obj_refresh_ext_draw_size(obj);
}

void ui_nav_rise_clear(ui_page_t *p)
{
    if (!p) return;
    for (int i = 0; i < p->n_rise; i++) {
        if (p->rise[i].obj) lv_obj_remove_event_cb(p->rise[i].obj, rise_ext);
    }
    p->n_rise = 0;
}

void ui_nav_plate(ui_page_t *p, lv_obj_t *plate)
{
    if (p) p->plate = plate;
}

/* ---- frame rate, render mode ---- */

static void frame_cb(lv_event_t *e)
{
    (void)e;
    ui_fps_frame();
}

/* how long LVGL draws a frame while a transition runs */
static void render_cb(lv_event_t *e)
{
    if (!s_tr.on) return;
    int64_t now = esp_timer_get_time();
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_RENDER_START) {
        s_tr.draw_t0 = now;
        s_tr.composed = false;
        s_tr.flush_t0 = 0;
    } else if (code == LV_EVENT_FLUSH_START) {
        if (s_tr.draw_t0 && !s_tr.flush_t0) {
            s_tr.flush_t0 = now;
            if (s_tr.comp_end) s_tr.post_us += now - s_tr.comp_end;
            s_tr.comp_end = 0;
        }
    } else if (s_tr.draw_t0) {
        /* the flush waits for the panel to take the frame (vsync) */
        if (s_tr.flush_t0) s_tr.wait_us += now - s_tr.flush_t0;
        uint32_t us = (uint32_t)(now - s_tr.draw_t0);
        s_tr.draw_us += us;
        s_tr.draw_n++;
        if (us > s_tr.draw_max) s_tr.draw_max = us;
        s_tr.draw_t0 = 0;
    }
}

/* While a transition runs every frame changes as a whole: LVGL draws the
 * full frame and the port swaps the buffers, instead of drawing it and
 * then copying the changed areas into the other buffer (direct mode). */
static void render_full(bool on)
{
    lv_display_t *d = lv_display_get_default();
    lv_display_set_render_mode(d, on ? LV_DISPLAY_RENDER_MODE_FULL : LV_DISPLAY_RENDER_MODE_DIRECT);
    /* the transition's canvas covers the screen: its ground would be a
     * full-screen fill per frame for nothing */
    lv_obj_set_style_bg_opa(s_screen, on ? LV_OPA_TRANSP : LV_OPA_COVER, 0);
    /* without a screen ground LVGL draws the display's bottom layer, white
     * and opaque on an RGB565 display, for every tile of the frame: the
     * lower tile's fill came after the frame was composed and showed white
     * on the panel (a snapshot draws the screen again and missed it) */
    lv_obj_set_style_bg_opa(lv_display_get_layer_bottom(d), on ? LV_OPA_TRANSP : LV_OPA_COVER, 0);
    /* back in direct mode the other buffer is a frame behind: the first
     * frame is drawn whole, so both buffers agree again */
    lv_obj_invalidate(s_screen);
}

/* ---- helpers ---- */

/* 0..1024: how far v is through [delay, delay + dur] (design ms) */
static int32_t prog(int32_t v, int32_t delay, int32_t dur)
{
    int32_t d0 = (int32_t)ui_ms((uint32_t)delay), dd = (int32_t)ui_ms((uint32_t)dur);
    if (v <= d0) return 0;
    if (v >= d0 + dd) return 1024;
    return (int32_t)((int64_t)(v - d0) * 1024 / dd);
}

#define EASE(t)     ui_bezier((t), 0.25f, 0.1f, 0.25f, 1.0f)       /* CSS ease */
#define PUSH_E(t)   ui_bezier((t), 0.32f, 0.72f, 0.0f, 1.0f)
#define VEIL_E(t)   ui_bezier((t), 0.2f, 0.8f, 0.2f, 1.0f)

static void cache_out(lv_draw_buf_t *b, int32_t y0, int32_t y1)
{
    /* the PPA reads the buffer from PSRAM: write the CPU's lines back */
    if (!b || y1 < y0) return;
    uint8_t *p = b->data + (size_t)y0 * b->header.stride;
    size_t n = (size_t)(y1 - y0 + 1) * b->header.stride;
    esp_cache_msync(p, n, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
}

static void drop_buf(lv_draw_buf_t **b)
{
    if (*b) {
        lv_image_cache_drop(*b);
        lv_draw_buf_destroy(*b);
        *b = NULL;
    }
}

static bool has_dock(ui_page_t *p)
{
    return p && p->def->go != UI_GO_OFF;
}

/* A page as an RGB565 image. with_dock: the GO dock (at rest) drawn on
 * it; bare: its rising elements left out; no_plate: its plate left out
 * (drawn on its own). The rising elements are made transparent, not
 * hidden, so the rest of a flex layout stays where it is. */
static lv_draw_buf_t *snap(ui_page_t *p, bool with_dock, bool bare, bool no_plate)
{
    lv_obj_t *dock = ui_go_dock();
    bool dock_hidden = dock && lv_obj_is_hidden(dock);
    if (with_dock && dock) {
        ui_go_pose(p->def->go);
        lv_obj_set_parent(dock, p->root);
        lv_obj_set_hidden(dock, false);
    }
    if (bare) {
        for (int i = 0; i < p->n_rise; i++) lv_obj_set_style_opa(p->rise[i].obj, LV_OPA_TRANSP, 0);
    }
    bool plate_hidden = no_plate && p->plate && !lv_obj_is_hidden(p->plate);
    if (plate_hidden) lv_obj_set_hidden(p->plate, true);
    lv_obj_set_hidden(p->root, false);
    lv_obj_update_layout(p->root);
    lv_draw_buf_t *b = lv_snapshot_take(p->root, LV_COLOR_FORMAT_RGB565);
    lv_obj_set_hidden(p->root, true);
    if (bare) {
        for (int i = 0; i < p->n_rise; i++) lv_obj_remove_local_style_prop(p->rise[i].obj, LV_STYLE_OPA, 0);
    }
    if (plate_hidden) lv_obj_set_hidden(p->plate, false);
    if (with_dock && dock) {
        lv_obj_set_parent(dock, s_screen);
        lv_obj_set_hidden(dock, dock_hidden);
    }
    if (b) cache_out(b, 0, b->header.h - 1);
    return b;
}

/* An element of a shown page as an ARGB8888 image at its screen place */
static bool snap_el(lv_obj_t *obj, el_t *el)
{
    lv_draw_buf_t *b = lv_snapshot_take(obj, LV_COLOR_FORMAT_ARGB8888);
    if (!b) return false;
    lv_area_t a;
    lv_obj_get_coords(obj, &a);
    int32_t ext = lv_obj_get_ext_draw_size(obj);
    el->buf = b;
    /* only the part with pixels: the 32 px margin is mostly clear */
    int32_t x0 = b->header.w, x1 = -1, y0 = b->header.h, y1 = -1;
    for (int32_t y = 0; y < (int32_t)b->header.h; y++) {
        const uint8_t *row = b->data + (size_t)y * b->header.stride;
        for (int32_t x = 0; x < (int32_t)b->header.w; x++) {
            if (row[x * 4 + 3] < 2) continue;
            if (x < x0) x0 = x;
            if (x > x1) x1 = x;
            if (y < y0) y0 = y;
            y1 = y;
        }
    }
    if (x1 < 0) x0 = y0 = x1 = y1 = 0;
    el->sx = x0;
    el->sy = y0;
    el->x = a.x1 - ext + x0;
    el->y = a.y1 - ext + y0;
    el->w = x1 - x0 + 1;
    el->h = y1 - y0 + 1;
    cache_out(b, 0, b->header.h - 1);
    return true;
}

/* the rising elements of page p, snapped while p is laid out */
static void snap_elements(ui_page_t *p)
{
    s_tr.n_el = 0;
    if (!p) return;
    lv_obj_set_hidden(p->root, false);
    lv_obj_update_layout(p->root);
    for (int i = 0; i < p->n_rise; i++) {
        el_t *el = &s_tr.el[s_tr.n_el];
        memset(el, 0, sizeof(*el));
        if (lv_obj_is_hidden(p->rise[i].obj)) continue;
        if (!snap_el(p->rise[i].obj, el)) continue;
        el->delay = p->rise[i].delay;
        el->kind = p->rise[i].kind;
        s_tr.n_el++;
    }
    lv_obj_set_hidden(p->root, true);
}

/* element state at v: y offset and opacity (0..1024) */
static void el_state(const el_t *el, int32_t v, bool reverse, int32_t *dy, int32_t *opa)
{
    if (!reverse) {
        if (el->kind == UI_RISE_HINT) {
            *dy = 0;
            *opa = EASE(prog(v, 300, 300));
        } else if (el->kind == UI_RISE_MSG) {
            int32_t r = ui_spring_at(UI_SPRING_MSG, v - (int32_t)ui_ms(el->delay));
            *dy = 28 * (1024 - r) / 1024;
            *opa = EASE(prog(v, el->delay, 200));
        } else if (el->kind == UI_RISE_FADE) {
            *dy = 0;
            *opa = EASE(prog(v, el->delay, 200));
        } else {
            int32_t r = ui_spring_at(UI_SPRING_ITEM, v - (int32_t)ui_ms(el->delay));
            *dy = 16 * (1024 - r) / 1024;
            *opa = EASE(prog(v, el->delay, 240));
        }
    } else {
        if (el->kind == UI_RISE_HINT) {
            *dy = 0;
            *opa = 1024 - EASE(prog(v, 0, 120));
        } else {
            int32_t q = EASE(prog(v, 0, 140));
            *dy = 16 * q / 1024;
            *opa = 1024 - q;
        }
    }
}

/* ======================================================================
 * The canvas: every transition composes its frame into one full-screen
 * RGB565 image, LVGL then only blits that (the PPA) and draws the dock.
 * PUSH and STAGE compose with the PPA: a page with its veil is one blend
 * (the page under a fixed colour of fixed alpha), an element one blend
 * with its opacity. LVGL's own PPA unit takes opaque images only, so the
 * veils and fades would otherwise be drawn by the CPU.
 * ====================================================================*/

static ppa_client_handle_t s_ppa_blend, s_ppa_srm;
static uint8_t *s_shadow_a8;            /* SHADOW_W x UI_H, alpha 0 -> 255 */

static bool ppa_ready(void)
{
    if (s_ppa_blend) return true;
    ppa_client_config_t c = { .oper_type = PPA_OPERATION_BLEND, .max_pending_trans_num = 1 };
    if (ppa_register_client(&c, &s_ppa_blend) != ESP_OK) return false;
    c.oper_type = PPA_OPERATION_SRM;
    if (ppa_register_client(&c, &s_ppa_srm) != ESP_OK) return false;
    /* -24px 0 48px: a linear ramp across the 96 px left of the page */
    size_t n = (size_t)SHADOW_W * UI_H;
    s_shadow_a8 = heap_caps_aligned_alloc(128, (n + 127) & ~(size_t)127, MALLOC_CAP_SPIRAM);
    if (!s_shadow_a8) return false;
    for (int32_t x = 0; x < SHADOW_W; x++) s_shadow_a8[x] = (uint8_t)((x * 255 + SHADOW_W / 2) / (SHADOW_W - 1));
    for (int32_t y = 1; y < UI_H; y++) memcpy(s_shadow_a8 + (size_t)y * SHADOW_W, s_shadow_a8, SHADOW_W);
    esp_cache_msync(s_shadow_a8, (n + 127) & ~(size_t)127, ESP_CACHE_MSYNC_FLAG_DIR_C2M);
    return true;
}

/* where the PPA composes: LVGL's frame buffer while it draws the
 * transition's layer (or a screenshot's buffer), RGB565, its (0, 0) at
 * the screen's (ox, oy) */
static struct {
    uint8_t *buf;
    uint32_t size, stride, w, h;
    int32_t ox, oy;
} s_dst;

static ppa_out_pic_blk_config_t ppa_out(int32_t x, int32_t y)
{
    return (ppa_out_pic_blk_config_t){
        .buffer = s_dst.buf,
        .buffer_size = s_dst.size,
        .pic_w = s_dst.stride / 2,
        .pic_h = s_dst.h,
        .block_offset_x = (uint32_t)(x - s_dst.ox),
        .block_offset_y = (uint32_t)(y - s_dst.oy),
        .blend_cm = PPA_BLEND_COLOR_MODE_RGB565,
    };
}

/* the target's pixels as the A8 "picture" of a fixed-colour foreground
 * (only read, the alpha is fixed) */
static ppa_in_pic_blk_config_t ppa_dummy_a8(int32_t x, int32_t y, int32_t w, int32_t h)
{
    return (ppa_in_pic_blk_config_t){
        .buffer = s_dst.buf,
        .pic_w = s_dst.stride,
        .pic_h = s_dst.h,
        .block_w = (uint32_t)w,
        .block_h = (uint32_t)h,
        .block_offset_x = (uint32_t)(x - s_dst.ox),
        .block_offset_y = (uint32_t)(y - s_dst.oy),
        .blend_cm = PPA_BLEND_COLOR_MODE_A8,
    };
}

/* the target's own block, as a blend background */
static ppa_in_pic_blk_config_t ppa_dst_in(int32_t x, int32_t y, int32_t w, int32_t h)
{
    return (ppa_in_pic_blk_config_t){
        .buffer = s_dst.buf,
        .pic_w = s_dst.stride / 2,
        .pic_h = s_dst.h,
        .block_w = (uint32_t)w,
        .block_h = (uint32_t)h,
        .block_offset_x = (uint32_t)(x - s_dst.ox),
        .block_offset_y = (uint32_t)(y - s_dst.oy),
        .blend_cm = PPA_BLEND_COLOR_MODE_RGB565,
    };
}

/* clip a block at screen (x, y) to the target; sx, sy move with it */
static bool ppa_clip(int32_t *x, int32_t *y, int32_t *sx, int32_t *sy, int32_t *w, int32_t *h)
{
    int32_t x0 = s_dst.ox, y0 = s_dst.oy, x1 = s_dst.ox + (int32_t)s_dst.w, y1 = s_dst.oy + (int32_t)s_dst.h;
    if (*x < x0) { *sx += x0 - *x; *w -= x0 - *x; *x = x0; }
    if (*y < y0) { *sy += y0 - *y; *h -= y0 - *y; *y = y0; }
    *w = LV_MIN(*w, x1 - *x);
    *h = LV_MIN(*h, y1 - *y);
    return *w > 0 && *h > 0;
}

/* a block of the page image src (an RGB565 screen-sized snapshot) at
 * (x, y) on the screen: its columns [sx, sx + w) and rows [sy, sy + h),
 * darkened towards the background by veil (0..255) */
static void ppa_page(const lv_draw_buf_t *src, int32_t x, int32_t y, int32_t sx, int32_t sy, int32_t w,
                     int32_t h, uint32_t veil)
{
    w = LV_MIN(w, (int32_t)src->header.w - sx);
    h = LV_MIN(h, (int32_t)src->header.h - sy);
    if (!ppa_clip(&x, &y, &sx, &sy, &w, &h)) return;
    ppa_in_pic_blk_config_t in = {
        .buffer = src->data,
        .pic_w = src->header.stride / 2,
        .pic_h = src->header.h,
        .block_w = (uint32_t)w,
        .block_h = (uint32_t)h,
        .block_offset_x = (uint32_t)sx,
        .block_offset_y = (uint32_t)sy,
    };
    if (veil == 0) {
        in.srm_cm = PPA_SRM_COLOR_MODE_RGB565;
        ppa_srm_oper_config_t c = {
            .in = in,
            .out = ppa_out(x, y),
            .rotation_angle = PPA_SRM_ROTATION_ANGLE_0,
            .scale_x = 1.0f,
            .scale_y = 1.0f,
            .mode = PPA_TRANS_MODE_BLOCKING,
        };
        c.out.srm_cm = PPA_SRM_COLOR_MODE_RGB565;
        ppa_do_scale_rotate_mirror(s_ppa_srm, &c);
        return;
    }
    in.blend_cm = PPA_BLEND_COLOR_MODE_RGB565;
    lv_color_t bg = UI_COL(UI_C_BACKGROUND);
    /* the foreground: a fixed colour; its A8 "buffer" is only read, the
     * alpha is fixed (LVGL's PPA image draw does the same) */
    ppa_blend_oper_config_t c = {
        .in_bg = in,
        .bg_alpha_update_mode = PPA_ALPHA_FIX_VALUE,
        .bg_alpha_fix_val = 255,
        .in_fg = ppa_dummy_a8(x, y, w, h),
        .fg_fix_rgb_val = { .r = bg.red, .g = bg.green, .b = bg.blue },
        .fg_alpha_update_mode = PPA_ALPHA_FIX_VALUE,
        .fg_alpha_fix_val = LV_MIN(veil, 255u),
        .out = ppa_out(x, y),
        .mode = PPA_TRANS_MODE_BLOCKING,
    };
    ppa_do_blend(s_ppa_blend, &c);
}

/* the block (sx, sy, w, h) of an ARGB8888 image at (x, y), opacity opa
 * (0..255) */
static void ppa_argb_blk(const lv_draw_buf_t *el, int32_t sx, int32_t sy, int32_t w, int32_t h, int32_t x,
                         int32_t y, uint32_t opa)
{
    if (!el || opa == 0) return;
    if (!ppa_clip(&x, &y, &sx, &sy, &w, &h)) return;
    ppa_blend_oper_config_t c = {
        .in_bg = ppa_dst_in(x, y, w, h),
        .bg_alpha_update_mode = PPA_ALPHA_FIX_VALUE,
        .bg_alpha_fix_val = 255,
        .in_fg = {
            .buffer = el->data,
            .pic_w = el->header.stride / 4,
            .pic_h = el->header.h,
            .block_w = (uint32_t)w,
            .block_h = (uint32_t)h,
            .block_offset_x = (uint32_t)sx,
            .block_offset_y = (uint32_t)sy,
            .blend_cm = PPA_BLEND_COLOR_MODE_ARGB8888,
        },
        .fg_alpha_update_mode = opa >= 255 ? PPA_ALPHA_NO_CHANGE : PPA_ALPHA_SCALE,
        .fg_alpha_scale_ratio = (float)opa / 256.0f,
        .out = ppa_out(x, y),
        .mode = PPA_TRANS_MODE_BLOCKING,
    };
    ppa_do_blend(s_ppa_blend, &c);
}

static void ppa_argb(const lv_draw_buf_t *b, int32_t x, int32_t y, uint32_t opa)
{
    if (b) ppa_argb_blk(b, 0, 0, b->header.w, b->header.h, x, y, opa);
}

/* the push shadow left of x: black, alpha ramp scaled by opa (0..255) */
static void ppa_shadow(int32_t x, uint32_t opa)
{
    int32_t x0 = x - SHADOW_W, y0 = 0, sx = 0, sy = 0, w = SHADOW_W, h = UI_H;
    if (opa == 0 || !ppa_clip(&x0, &y0, &sx, &sy, &w, &h)) return;
    ppa_blend_oper_config_t c = {
        .in_bg = ppa_dst_in(x0, y0, w, h),
        .bg_alpha_update_mode = PPA_ALPHA_FIX_VALUE,
        .bg_alpha_fix_val = 255,
        .in_fg = {
            .buffer = s_shadow_a8,
            .pic_w = SHADOW_W,
            .pic_h = UI_H,
            .block_w = (uint32_t)w,
            .block_h = (uint32_t)h,
            .block_offset_x = (uint32_t)sx,
            .block_offset_y = (uint32_t)sy,
            .blend_cm = PPA_BLEND_COLOR_MODE_A8,
        },
        .fg_fix_rgb_val = { .r = 0, .g = 0, .b = 0 },
        .fg_alpha_update_mode = PPA_ALPHA_SCALE,
        .fg_alpha_scale_ratio = (float)LV_MIN(opa, 255u) / 256.0f,
        .out = ppa_out(x0, y0),
        .mode = PPA_TRANS_MODE_BLOCKING,
    };
    ppa_do_blend(s_ppa_blend, &c);
}

static void tr_compose(int32_t v);

/* The layer's drawing: the frame composed straight into the buffer LVGL
 * draws (in full render mode the frame buffer itself), before anything
 * above it (the dock) is drawn. Nothing below it draws: the pages are
 * hidden and the screen's ground is off while a transition runs. */
static void layer_draw(lv_event_t *e)
{
    lv_layer_t *l = lv_event_get_layer(e);
    if (!l || !l->draw_buf || l->draw_buf->header.cf != LV_COLOR_FORMAT_RGB565) return;
    /* LVGL draws the frame in tiles (one per draw unit), each tile calls
     * this; their layers share the whole buffer: composed on the first */
    bool frame = l->draw_buf == lv_display_get_buf_active(lv_display_get_default());
    if (frame && s_tr.composed) return;
    s_tr.composed = frame;
    static bool warned;
    if (l->draw_task_head && !warned) {
        warned = true;
        ESP_LOGW(TAG, "transition layer: draw tasks before it");
    }
    lv_draw_buf_t *b = l->draw_buf;
    s_dst.buf = b->data;
    s_dst.size = b->data_size;
    s_dst.stride = b->header.stride;
    s_dst.w = b->header.w;
    s_dst.h = b->header.h;
    s_dst.ox = l->buf_area.x1;
    s_dst.oy = l->buf_area.y1;
    /* the CPU's lines of the buffer out of the way: written back before
     * the PPA writes it, dropped so the CPU reads what the PPA wrote */
    int64_t t_in = esp_timer_get_time();
    if (s_tr.draw_t0) s_tr.pre_us += t_in - s_tr.draw_t0;
    esp_cache_msync(b->data, b->data_size, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE);
    int64_t t = esp_timer_get_time();
    s_tr.sync_us += t - t_in;
    tr_compose(s_tr.v);
    s_tr.comp_end = esp_timer_get_time();
    uint32_t us = (uint32_t)(s_tr.comp_end - t);
    s_tr.comp_us += us;
    s_tr.comp_n++;
    if (us > s_tr.comp_max) s_tr.comp_max = us;
}

static bool canvas_setup(void)
{
    lv_obj_add_event_cb(s_tr.layer, layer_draw, LV_EVENT_DRAW_MAIN, NULL);
    return true;
}

static void canvas_shown(void)
{
    lv_obj_invalidate(s_tr.layer);
}

/* ======================================================================
 * PUSH
 * ====================================================================*/

static void push_apply(int32_t v)
{
    int32_t e = PUSH_E(prog(v, 0, 560));
    int32_t q = VEIL_E(prog(v, 0, 380));
    int32_t x_over, x_under, veil_o, veil_u, sh;
    if (!s_tr.reverse) {
        x_over = UI_W - UI_W * e / 1024;
        x_under = -PREV_X * e / 1024;
        veil_o = VEIL_MAX * (1024 - e) / 1024;
        veil_u = VEIL_MAX * q / 1024;
        sh = e;
    } else {
        x_over = UI_W * e / 1024;
        x_under = -PREV_X * (1024 - e) / 1024;
        veil_o = VEIL_MAX * q / 1024;
        veil_u = VEIL_MAX * (1024 - e) / 1024;
        sh = 1024 - e;
    }
    /* the old page shows only left of the new one */
    ppa_page(s_tr.buf_under, 0, 0, -x_under, 0, x_over, UI_H, (uint32_t)veil_u);
    if (x_over > 0 && x_over < UI_W && sh > 0) ppa_shadow(x_over, (uint32_t)(SHADOW_OPA * sh / 1024));
    ppa_page(s_tr.buf_over, x_over, 0, 0, 0, UI_W - x_over, UI_H, (uint32_t)veil_o);
    /* the messages fly in while the page comes (under its veil) */
    for (int i = 0; i < s_tr.n_el; i++) {
        el_t *el = &s_tr.el[i];
        int32_t dy, opa;
        el_state(el, v, false, &dy, &opa);
        opa = LV_CLAMP(0, opa, 1024) * (255 - veil_o) / 255;
        ppa_argb_blk(el->buf, el->sx, el->sy, el->w, el->h, x_over + el->x, el->y + dy,
                     (uint32_t)(255 * opa / 1024));
    }
    if (s_tr.buf_plate) {
        ppa_argb(s_tr.buf_plate, s_tr.plate_x, s_tr.plate_y, 255);
        /* the new label: translateX(18px) -> 0, opacity 0 -> 1, 460 ms,
         * the push curve, 120 ms delay */
        int32_t p = PUSH_E(prog(v, 120, 460));
        ppa_argb(s_tr.buf_plabel, s_tr.plabel_x + 18 * (1024 - p) / 1024, s_tr.plabel_y,
                 (uint32_t)(255 * p / 1024));
    }
}

static void push_plate(ui_page_t *dest, ui_page_t *other)
{
    /* both pages have a plate: it stays, only its label changes */
    if (!dest || !other || !dest->plate || !other->plate) return;
    lv_obj_t *label = lv_obj_get_child(dest->plate, 0);
    if (!label) return;
    lv_obj_set_hidden(dest->root, false);
    lv_obj_update_layout(dest->root);
    lv_obj_set_hidden(label, true);
    s_tr.buf_plate = lv_snapshot_take(dest->plate, LV_COLOR_FORMAT_ARGB8888);
    lv_obj_set_hidden(label, false);
    s_tr.buf_plabel = lv_snapshot_take(label, LV_COLOR_FORMAT_ARGB8888);
    lv_area_t pa, la;
    lv_obj_get_coords(dest->plate, &pa);
    lv_obj_get_coords(label, &la);
    int32_t pext = lv_obj_get_ext_draw_size(dest->plate), lext = lv_obj_get_ext_draw_size(label);
    lv_obj_set_hidden(dest->root, true);
    if (!s_tr.buf_plate || !s_tr.buf_plabel) {
        drop_buf(&s_tr.buf_plate);
        drop_buf(&s_tr.buf_plabel);
        return;
    }
    cache_out(s_tr.buf_plate, 0, s_tr.buf_plate->header.h - 1);
    cache_out(s_tr.buf_plabel, 0, s_tr.buf_plabel->header.h - 1);
    s_tr.plate_x = pa.x1 - pext;
    s_tr.plate_y = pa.y1 - pext;
    s_tr.plabel_x = la.x1 - lext;
    s_tr.plabel_y = la.y1 - lext;
}

static bool push_setup(ui_page_t *under, ui_page_t *over)
{
    if (!canvas_setup()) return false;
    push_plate(s_tr.reverse ? under : over, s_tr.reverse ? over : under);
    uint32_t total = ui_ms(s_tr.buf_plabel ? 580 : 560);
    for (int i = 0; i < s_tr.n_el; i++) {
        uint32_t end = ui_ms(s_tr.el[i].delay) + LV_MAX(ui_spring_ms(UI_SPRING_MSG), ui_ms(200));
        if (end > total) total = end;
    }
    s_tr.total = total;
    return true;
}

/* ======================================================================
 * STAGE (the GO menu)
 * ====================================================================*/

static void stage_apply(int32_t v)
{
    int32_t s = ui_spring_at(UI_SPRING_STAGE, v);
    int32_t y_under = !s_tr.reverse ? -UI_H * s / 1024 : -UI_H * (1024 - s) / 1024;
    int32_t y_box = !s_tr.reverse ? UI_H - UI_H * s / 1024 : UI_H * s / 1024;
    /* the spring overshoots: the two pages may part, the gap is ground */
    int32_t gap0 = y_under + UI_H, gap1 = y_box;
    ppa_page(s_tr.buf_under, 0, y_under, 0, 0, UI_W, UI_H, 0);
    if (gap1 > gap0) ppa_page(s_tr.buf_over, 0, gap0, 0, 0, UI_W, gap1 - gap0, 255);
    ppa_page(s_tr.buf_over, 0, y_box, 0, 0, UI_W, UI_H, 0);
    for (int i = 0; i < s_tr.n_el; i++) {
        el_t *el = &s_tr.el[i];
        int32_t dy, opa;
        el_state(el, v, s_tr.reverse, &dy, &opa);
        ppa_argb_blk(el->buf, el->sx, el->sy, el->w, el->h, el->x, y_box + el->y + dy,
                     (uint32_t)(255 * LV_CLAMP(0, opa, 1024) / 1024));
    }
}

static bool stage_setup(void)
{
    if (!canvas_setup()) return false;
    uint32_t total = ui_spring_ms(UI_SPRING_STAGE);
    for (int i = 0; i < s_tr.n_el; i++) {
        el_t *el = &s_tr.el[i];
        uint32_t end = el->kind == UI_RISE_HINT ? ui_ms(600) : ui_ms(el->delay) + ui_spring_ms(UI_SPRING_ITEM);
        if (!s_tr.reverse && end > total) total = end;
    }
    s_tr.total = total;
    return true;
}

/* ======================================================================
 * REVEAL: the circle, composed by hand
 * ====================================================================*/

static inline uint16_t mix565(uint16_t fg, uint16_t bg, uint32_t a)
{
    /* a: 0..255 */
    a = (a + 4) >> 3;
    uint32_t b = bg, f = fg;
    b = (b | (b << 16)) & 0x07E0F81Fu;
    f = (f | (f << 16)) & 0x07E0F81Fu;
    b += ((f - b) * a) >> 5;
    b &= 0x07E0F81Fu;
    return (uint16_t)(b | (b >> 16));
}

static inline uint16_t *row_of(lv_draw_buf_t *b, int32_t y)
{
    return (uint16_t *)(b->data + (size_t)y * b->header.stride);
}

/* pixels [a, b) of row y from the two pages: the new page inside the
 * chord [x0, x1] (1/16 px; x0 < 0: none), its two edge pixels by coverage */
static void compose_span(int32_t y, int32_t x0, int32_t x1, int32_t a, int32_t b)
{
    a = LV_MAX(a, 0);
    b = LV_MIN(b, UI_W);
    if (a >= b) return;
    uint16_t *dst = row_of(s_canvas, y);
    const uint16_t *u = row_of(s_tr.buf_under, y);
    const uint16_t *o = row_of(s_tr.buf_over, y);
    if (x0 < 0) {
        memcpy(dst + a, u + a, (size_t)(b - a) * 2);
        return;
    }
    int32_t xa = x0 >> 4, xb = LV_MIN(x1 >> 4, UI_W);
    /* under left of xa, over in (xa, xb), under right of xb */
    int32_t e = LV_MIN(b, xa);
    if (e > a) memcpy(dst + a, u + a, (size_t)(e - a) * 2);
    if (xa == xb) {
        if (xa >= a && xa < b) dst[xa] = mix565(o[xa], u[xa], (uint32_t)((x1 - x0) * 255 / 16));
    } else {
        if (xa >= a && xa < b) dst[xa] = mix565(o[xa], u[xa], (uint32_t)((((xa + 1) << 4) - x0) * 255 / 16));
        int32_t m0 = LV_MAX(a, xa + 1), m1 = LV_MIN(b, xb);
        if (m1 > m0) memcpy(dst + m0, o + m0, (size_t)(m1 - m0) * 2);
        if (xb >= a && xb < b) dst[xb] = mix565(o[xb], u[xb], (uint32_t)((x1 - (xb << 4)) * 255 / 16));
    }
    int32_t s0 = LV_MAX(a, xb + 1);
    if (b > s0) memcpy(dst + s0, u + s0, (size_t)(b - s0) * 2);
}

/* the chord of the circle on row y, 1/16 px (none: -1, -1) */
static void chord(int32_t y, float r, int32_t *x0, int32_t *x1)
{
    float dy = (float)y + 0.5f - (float)s_tr.cy;
    float h2 = r * r - dy * dy;
    if (h2 <= 0.0f) {
        *x0 = *x1 = -1;
        return;
    }
    float h = sqrtf(h2);
    float a = ((float)s_tr.cx - h) * 16.0f, b = ((float)s_tr.cx + h) * 16.0f;
    if (b <= 0.0f || a >= UI_W * 16.0f) {
        *x0 = *x1 = -1;
        return;
    }
    *x0 = a < 0.0f ? 0 : (int32_t)a;
    *x1 = b > UI_W * 16.0f ? UI_W * 16 : (int32_t)b;
}

/* an element mixed into row y, only inside the chord; returns the
 * columns it may have touched ([*lo, *hi), empty if none) */
static void el_row(const el_t *el, int32_t y, int32_t ey, uint32_t opa, int32_t x0, int32_t x1,
                   uint16_t *dst, int32_t *lo_out, int32_t *hi_out)
{
    *lo_out = *hi_out = 0;
    int32_t sy = y - ey;
    if (sy < 0 || sy >= el->h || x0 < 0) return;
    int32_t lo = LV_MAX(el->x, (x0 + 15) >> 4), hi = LV_MIN(el->x + el->w, (x1 >> 4) + 1);
    lo = LV_MAX(lo, 0);
    hi = LV_MIN(hi, UI_W);
    if (lo >= hi) return;
    *lo_out = lo;
    *hi_out = hi;
    const uint8_t *s = el->buf->data + (size_t)(el->sy + sy) * el->buf->header.stride +
                       (size_t)(el->sx + lo - el->x) * 4;
    for (int32_t x = lo; x < hi; x++, s += 4) {
        uint32_t a = s[3];
        if (!a) continue;
        a = a * opa >> 10;
        uint16_t f = (uint16_t)(((s[2] & 0xF8) << 8) | ((s[1] & 0xFC) << 3) | (s[0] >> 3));
        dst[x] = a >= 255 ? f : mix565(f, dst[x], a);
    }
}

/* the element for good into the new page (it has come to rest) */
static void el_bake(const el_t *el)
{
    for (int32_t sy = 0; sy < el->h; sy++) {
        int32_t y = el->y + sy;
        if (y < 0 || y >= UI_H) continue;
        uint16_t *dst = row_of(s_tr.buf_over, y);
        const uint8_t *s = el->buf->data + (size_t)(el->sy + sy) * el->buf->header.stride + (size_t)el->sx * 4;
        for (int32_t i = 0; i < el->w; i++, s += 4) {
            int32_t x = el->x + i;
            if (x < 0 || x >= UI_W || !s[3]) continue;
            uint16_t f = (uint16_t)(((s[2] & 0xF8) << 8) | ((s[1] & 0xFC) << 3) | (s[0] >> 3));
            dst[x] = s[3] == 255 ? f : mix565(f, dst[x], s[3]);
        }
    }
}

/* ---- the wave: a 44 px ring, 2 px #F7E7A6 border, box-shadow 0 0 18px
 * gold .9 and inset 0 0 12px gold .6, scaled .3 -> 26 while its opacity
 * goes 1 -> 0, 760 ms, cubic-bezier(.2,.7,.3,1) ---- */

#define WAVE_LUT    1200
static struct {
    bool on;
    float r_in, r_out;          /* the band drawn */
    uint16_t col[WAVE_LUT];
    uint8_t a[WAVE_LUT];
    float thr[WAVE_LUT + 1];    /* (r_in + i)^2: where band i starts */
    int n;
} s_wave;

static void wave_prepare(int32_t v)
{
    s_wave.on = false;
    if (!s_tr.wave) return;
    int32_t e = ui_bezier(prog(v, 0, 760), 0.2f, 0.7f, 0.3f, 1.0f);
    if (prog(v, 0, 760) >= 1024) return;
    float k = e / 1024.0f;
    float s = 0.3f + 25.7f * k;
    float opa = 1.0f - k;
    if (opa * 255.0f < 3.0f) return;
    float R = WAVE_R * s, bw = 2.0f * s;
    float so = LV_MIN(9.0f * s, (float)WAVE_GLOW_MAX), si = LV_MIN(6.0f * s, (float)WAVE_INSET_MAX);
    float r_out = R + 2.0f * so, r_in = R - bw - 2.0f * si;
    if (r_in < 0.0f) r_in = 0.0f;
    int n = (int)(r_out - r_in) + 2;
    if (n > WAVE_LUT) n = WAVE_LUT;
    uint16_t gold = lv_color_to_u16(UI_COL(UI_C_GOLD));
    uint16_t ring = lv_color_to_u16(lv_color_hex(0xF7E7A6));
    for (int i = 0; i < n; i++) {
        float d = r_in + (float)i + 0.5f;
        float a;
        uint16_t c = gold;
        if (d > R + 0.5f) {
            a = 0.9f * 0.5f * erfcf((d - R) / (so * 1.41421356f));
        } else if (d >= R - bw - 0.5f) {
            /* the border, its two edges by coverage */
            a = LV_MIN(1.0f, LV_MIN(R + 0.5f - d, d - (R - bw - 0.5f)));
            c = ring;
            if (a < 1.0f) {
                /* the edge pixel also carries the neighbouring glow */
                float g = d > R - bw * 0.5f ? 0.45f : 0.3f;
                c = lv_color_to_u16(lv_color_mix(lv_color_hex(0xF7E7A6), UI_COL(UI_C_GOLD), (lv_opa_t)(255 * a)));
                a = a + (1.0f - a) * g;
            }
        } else {
            a = 0.6f * 0.5f * erfcf(((R - bw) - d) / (si * 1.41421356f));
        }
        s_wave.col[i] = c;
        s_wave.a[i] = (uint8_t)LV_MIN(255.0f, a * opa * 255.0f + 0.5f);
    }
    /* the faint ends of the glow change nothing on the panel: cut */
    int i0 = 0, i1 = n;
    while (i0 < i1 && s_wave.a[i0] < 5) i0++;
    while (i1 > i0 && s_wave.a[i1 - 1] < 5) i1--;
    if (i1 <= i0) return;
    if (i0) {
        memmove(s_wave.col, s_wave.col + i0, (size_t)(i1 - i0) * sizeof(s_wave.col[0]));
        memmove(s_wave.a, s_wave.a + i0, (size_t)(i1 - i0));
    }
    n = i1 - i0;
    r_in += (float)i0;
    for (int i = 0; i <= n; i++) s_wave.thr[i] = (r_in + (float)i) * (r_in + (float)i);
    s_wave.r_in = r_in;
    s_wave.r_out = r_in + (float)n;
    s_wave.n = n;
    s_wave.on = true;
}

/* the band index at squared distance d2 (no square root per pixel: the
 * index moves step by step along a span) */
static inline int wave_step(int i, float d2)
{
    while (i > 0 && d2 < s_wave.thr[i]) i--;
    while (i < s_wave.n && d2 >= s_wave.thr[i + 1]) i++;
    return i;
}

/* the wave on row y; its spans out (up to 2, empty: lo == hi) */
static void wave_row(int32_t y, uint16_t *dst, int16_t lo[2], int16_t hi[2])
{
    lo[0] = hi[0] = lo[1] = hi[1] = 0;
    if (!s_wave.on) return;
    float dy = (float)y + 0.5f - (float)s_tr.cy;
    float dy2 = dy * dy;
    float ro2 = s_wave.r_out * s_wave.r_out;
    if (dy2 >= ro2) return;
    float ho = sqrtf(ro2 - dy2);
    float ri2 = s_wave.r_in * s_wave.r_in;
    float hi_in = dy2 < ri2 ? sqrtf(ri2 - dy2) : -1.0f;
    float cx = (float)s_tr.cx;
    int32_t sp[2][2];
    int ns = 0;
    if (hi_in < 0.0f) {
        sp[ns][0] = (int32_t)(cx - ho);
        sp[ns++][1] = (int32_t)(cx + ho) + 1;
    } else {
        sp[ns][0] = (int32_t)(cx - ho);
        sp[ns++][1] = (int32_t)(cx - hi_in) + 1;
        sp[ns][0] = (int32_t)(cx + hi_in);
        sp[ns++][1] = (int32_t)(cx + ho) + 1;
    }
    for (int k = 0; k < ns; k++) {
        int32_t a = LV_MAX(0, sp[k][0]), b = LV_MIN(UI_W, sp[k][1]);
        if (a >= b) continue;
        lo[k] = (int16_t)a;
        hi[k] = (int16_t)b;
        float dx = (float)a + 0.5f - cx;
        float d2 = dx * dx + dy2;
        int i = (int)(sqrtf(d2) - s_wave.r_in);
        i = LV_CLAMP(0, i, s_wave.n - 1);
        for (int32_t x = a; x < b; x++) {
            /* d2 of the next pixel: (dx + 1)^2 = dx^2 + 2 dx + 1 */
            i = wave_step(i, d2);
            if (i < s_wave.n && d2 >= s_wave.thr[0]) {
                uint8_t al = s_wave.a[i];
                if (al) dst[x] = mix565(s_wave.col[i], dst[x], al);
            }
            d2 += 2.0f * dx + 1.0f;
            dx += 1.0f;
        }
    }
}

/* What changed in the canvas, per row and side of the centre: since the
 * last frame drawn (pend) and in that frame (prev). LVGL draws into two
 * frame buffers in turn, each a frame behind the other: a buffer gets
 * the changes of both. */

static void chg_add(chg_t *c, int32_t a, int32_t b)
{
    a = LV_MAX(a, 0);
    b = LV_MIN(b, UI_W);
    if (a >= b) return;
    int k = (a + b) / 2 < s_tr.cx ? 0 : 1;
    if (c->hi[k] <= c->lo[k]) {
        c->lo[k] = (int16_t)a;
        c->hi[k] = (int16_t)b;
    } else {
        c->lo[k] = (int16_t)LV_MIN(c->lo[k], a);
        c->hi[k] = (int16_t)LV_MAX(c->hi[k], b);
    }
}

static void reveal_compose(int32_t v)
{
    float r;
    if (!s_tr.reverse) r = REVEAL_R * ui_bezier(prog(v, 0, 620), 0.65f, 0.0f, 0.15f, 1.0f) / 1024.0f;
    else r = REVEAL_R * (1024 - ui_bezier(prog(v, 0, 420), 0.4f, 0.0f, 0.6f, 1.0f)) / 1024.0f;
    wave_prepare(v);

    /* elements: their place and opacity now; bake the ones at rest */
    int32_t ey[UI_RISE_MAX], eo[UI_RISE_MAX];
    for (int i = 0; i < s_tr.n_el; i++) {
        el_t *el = &s_tr.el[i];
        ey[i] = INT32_MIN;
        if (el->done) continue;
        int32_t dy, opa;
        el_state(el, v, s_tr.reverse, &dy, &opa);
        bool rest_in = !s_tr.reverse && dy == 0 && opa >= 1024 &&
                       v >= (int32_t)(ui_ms(el->delay) + ui_spring_ms(UI_SPRING_ITEM));
        bool gone = s_tr.reverse && opa <= 0;
        if (rest_in || gone) {
            /* at rest it is drawn as it will stay: into the page */
            if (rest_in) el_bake(el);
            el->done = true;
            continue;
        }
        ey[i] = el->y + dy;
        eo[i] = opa;
    }

    int32_t y_lo = UI_H, y_hi = -1;
    for (int32_t y = 0; y < UI_H; y++) {
        int32_t x0, x1;
        chord(y, r, &x0, &x1);
        int32_t ox0 = s_rv[y].x0, ox1 = s_rv[y].x1;
        bool full = s_rv[y].dyn || (ox0 < 0) != (x0 < 0);
        /* the spans to redraw from the pages */
        int32_t sp[8][2];
        int n = 0;
        if (!full && x0 >= 0 && (x0 != ox0 || x1 != ox1)) {
            sp[n][0] = (LV_MIN(x0, ox0) >> 4) - 1;
            sp[n++][1] = (LV_MAX(x0, ox0) >> 4) + 2;
            sp[n][0] = (LV_MIN(x1, ox1) >> 4) - 1;
            sp[n++][1] = (LV_MAX(x1, ox1) >> 4) + 2;
        }
        for (int k = 0; k < 2; k++) {
            if (s_rv[y].wv_hi[k] > s_rv[y].wv_lo[k]) {
                sp[n][0] = s_rv[y].wv_lo[k];
                sp[n++][1] = s_rv[y].wv_hi[k];
            }
        }
        if (s_rv[y].el_hi > s_rv[y].el_lo) {
            sp[n][0] = s_rv[y].el_lo;
            sp[n++][1] = s_rv[y].el_hi;
        }
        /* elements on this row now: their columns fresh from the pages */
        bool el_here = false;
        for (int i = 0; i < s_tr.n_el; i++) {
            if (ey[i] == INT32_MIN || eo[i] <= 0) continue;
            if (y < ey[i] || y >= ey[i] + s_tr.el[i].h) continue;
            el_here = true;
            sp[n][0] = s_tr.el[i].x;
            sp[n++][1] = s_tr.el[i].x + s_tr.el[i].w;
            if (n >= 7) break;
        }
        bool wave_near = false;
        if (s_wave.on) {
            float dy = (float)y + 0.5f - (float)s_tr.cy;
            wave_near = dy * dy < s_wave.r_out * s_wave.r_out;
        }
        if (!full && n == 0 && !wave_near) continue;
        chg_t *chg = &s_rv[y].pend;
        if (full) {
            compose_span(y, x0, x1, 0, UI_W);
            chg->lo[0] = 0;
            chg->hi[0] = UI_W / 2;
            chg->lo[1] = UI_W / 2;
            chg->hi[1] = UI_W;
        } else {
            for (int k = 0; k < n; k++) {
                compose_span(y, x0, x1, sp[k][0], sp[k][1]);
                chg_add(chg, sp[k][0], sp[k][1]);
            }
        }
        uint16_t *dst = row_of(s_canvas, y);
        int32_t el_lo = UI_W, el_hi = 0;
        if (el_here) {
            for (int i = 0; i < s_tr.n_el; i++) {
                if (ey[i] == INT32_MIN || eo[i] <= 0) continue;
                int32_t lo, hi;
                el_row(&s_tr.el[i], y, ey[i], (uint32_t)LV_MIN(1024, eo[i]), x0, x1, dst, &lo, &hi);
                if (hi > lo) {
                    el_lo = LV_MIN(el_lo, lo);
                    el_hi = LV_MAX(el_hi, hi);
                }
            }
        }
        s_rv[y].el_lo = (int16_t)(el_hi > el_lo ? el_lo : 0);
        s_rv[y].el_hi = (int16_t)(el_hi > el_lo ? el_hi : 0);
        wave_row(y, dst, s_rv[y].wv_lo, s_rv[y].wv_hi);
        for (int k = 0; k < 2; k++) chg_add(chg, s_rv[y].wv_lo[k], s_rv[y].wv_hi[k]);
        s_rv[y].x0 = (int16_t)x0;
        s_rv[y].x1 = (int16_t)x1;
        s_rv[y].dyn = 0;
        if (y < y_lo) y_lo = y;
        y_hi = y;
    }
    if (y_hi >= y_lo) cache_out(s_canvas, y_lo, y_hi);
}

static bool reveal_setup(void)
{
    if (!s_canvas) s_canvas = lv_draw_buf_create(UI_W, UI_H, LV_COLOR_FORMAT_RGB565, LV_STRIDE_AUTO);
    if (!s_rv) s_rv = heap_caps_calloc(UI_H, sizeof(rv_row_t), MALLOC_CAP_SPIRAM);
    if (!s_canvas || !s_rv || !canvas_setup()) return false;
    /* the CPU composes the circle into the canvas, the PPA copies it */
    esp_cache_msync(s_canvas->data, s_canvas->data_size,
                    ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE);
    /* the first frame: every row from scratch */
    for (int32_t y = 0; y < UI_H; y++) {
        s_rv[y].x0 = s_rv[y].x1 = -2;
        s_rv[y].dyn = 1;
        s_rv[y].wv_lo[0] = s_rv[y].wv_hi[0] = s_rv[y].wv_lo[1] = s_rv[y].wv_hi[1] = 0;
        s_rv[y].el_lo = s_rv[y].el_hi = 0;
        memset(&s_rv[y].pend, 0, sizeof(chg_t));
        memset(&s_rv[y].prev, 0, sizeof(chg_t));
    }
    uint32_t total = ui_ms(s_tr.reverse ? 420 : 620);
    if (s_tr.wave && ui_ms(760) > total) total = ui_ms(760);
    for (int i = 0; i < s_tr.n_el; i++) {
        uint32_t end = s_tr.reverse ? ui_ms(140)
                                    : ui_ms(s_tr.el[i].delay) + ui_spring_ms(UI_SPRING_ITEM);
        if (end > total) total = end;
    }
    s_tr.total = total;
    return true;
}

/* ======================================================================
 * running a transition
 * ====================================================================*/

static void tr_exec(lv_anim_t *a, int32_t v)
{
    (void)a;
    int64_t t = esp_timer_get_time();
    s_tr.v = v;
    if (s_tr.tr == UI_TR_REVEAL) reveal_compose(v);
    canvas_shown();
    uint32_t us = (uint32_t)(esp_timer_get_time() - t);
    s_tr.exec_us += us;
    s_tr.exec_n++;
    if (us > s_tr.exec_max) s_tr.exec_max = us;
}

/* the canvas into the target: whole (PPA) the first two frames and for
 * a screenshot, then only what changed since that buffer's last frame */
#define DOCK_GLOW_Y (UI_H - 104 - 24)   /* the dock's glow reaches up to here */

static void chg_next(void)
{
    for (int32_t y = 0; y < UI_H; y++) {
        s_rv[y].prev = s_rv[y].pend;
        memset(&s_rv[y].pend, 0, sizeof(chg_t));
    }
}

static void reveal_out(void)
{
    bool frame = s_dst.buf == lv_display_get_buf_active(lv_display_get_default())->data;
    if (!frame || s_tr.frames_out < 2) {
        ppa_page(s_canvas, 0, 0, 0, 0, UI_W, UI_H, 0);
        if (frame) {
            s_tr.frames_out++;
            chg_next();
        }
        return;
    }
    /* the CPU copies; the panel driver writes the cache back on the swap */
    for (int32_t y = 0; y < UI_H; y++) {
        uint16_t *dst = (uint16_t *)(s_dst.buf + (size_t)(y - s_dst.oy) * s_dst.stride) - s_dst.ox;
        const uint16_t *src = row_of(s_canvas, y);
        if (y >= DOCK_GLOW_Y) {
            /* LVGL blends the dock's glow over these rows every frame */
            memcpy(dst, src, UI_W * 2);
            continue;
        }
        const chg_t *a = &s_rv[y].pend, *b = &s_rv[y].prev;
        for (int k = 0; k < 2; k++) {
            int32_t lo = UI_W, hi = 0;
            if (a->hi[k] > a->lo[k]) { lo = a->lo[k]; hi = a->hi[k]; }
            if (b->hi[k] > b->lo[k]) { lo = LV_MIN(lo, b->lo[k]); hi = LV_MAX(hi, b->hi[k]); }
            if (hi > lo) memcpy(dst + lo, src + lo, (size_t)(hi - lo) * 2);
        }
    }
    s_tr.frames_out++;
    chg_next();
}

/* the frame at s_tr.v, into the target (layer_draw) */
static void tr_compose(int32_t v)
{
    switch (s_tr.tr) {
    case UI_TR_PUSH:
        push_apply(v);
        break;
    case UI_TR_STAGE:
        stage_apply(v);
        break;
    case UI_TR_REVEAL:
        reveal_out();
        break;
    default:
        break;
    }
}

static void tr_free(void)
{
    if (s_tr.layer) lv_obj_delete(s_tr.layer);
    s_tr.layer = NULL;
    drop_buf(&s_tr.buf_under);
    drop_buf(&s_tr.buf_over);
    drop_buf(&s_tr.buf_plate);
    drop_buf(&s_tr.buf_plabel);
    for (int i = 0; i < s_tr.n_el; i++) drop_buf(&s_tr.el[i].buf);
    s_tr.n_el = 0;

}

static void show_page(ui_page_t *show)
{
    for (int i = 0; i < s_depth; i++) lv_obj_set_hidden(s_stack[i]->root, true);
    ui_page_t *top = ui_nav_top();
    ui_go_set_mode(top ? top->def->go : UI_GO_OFF);
    ui_go_front();
    if (show) {
        lv_obj_set_hidden(show->root, false);
        if (show->def->shown) show->def->shown(show);
    }
}

static void tr_done(lv_anim_t *a)
{
    (void)a;
    uint32_t ms = (uint32_t)((esp_timer_get_time() - s_tr.t0) / 1000);
    s_last_frames = ui_fps_frames() - s_tr.frames0;
    s_last_ms = ms;
    static const char *const name[] = { "none", "push", "stage", "reveal" };
    ESP_LOGI(TAG, "transition %s%s: %lu frames in %lu ms (%lu fps)", name[s_tr.tr], s_tr.reverse ? " back" : "",  // log-ok: fixed transition name, no user data
             (unsigned long)s_last_frames, (unsigned long)ms,
             (unsigned long)(ms ? s_last_frames * 1000 / ms : 0));
    ESP_LOGI(TAG, "  per frame: own work %lu us (max %lu), composing %lu us (max %lu), drawing %lu us "
             "(max %lu) of which %lu us waiting for the panel",
             (unsigned long)(s_tr.exec_n ? s_tr.exec_us / s_tr.exec_n : 0), (unsigned long)s_tr.exec_max,
             (unsigned long)(s_tr.comp_n ? s_tr.comp_us / s_tr.comp_n : 0), (unsigned long)s_tr.comp_max,
             (unsigned long)(s_tr.draw_n ? s_tr.draw_us / s_tr.draw_n : 0), (unsigned long)s_tr.draw_max,
             (unsigned long)(s_tr.draw_n ? s_tr.wait_us / s_tr.draw_n : 0));
    if (s_tr.comp_n) {
        ESP_LOGI(TAG, "  before composing %lu us, cache sync %lu us, after composing until the flush %lu us",
                 (unsigned long)(s_tr.pre_us / s_tr.comp_n), (unsigned long)(s_tr.sync_us / s_tr.comp_n),
                 (unsigned long)(s_tr.post_us / s_tr.comp_n));
    }
    tr_free();
    s_tr.on = false;
    render_full(false);
    show_page(s_tr.show);
}

/* under: the page that stays below; over: the page that moves or opens
 * (the new page when opening, the leaving page when closing). */
static bool tr_start(ui_tr_t tr, bool reverse, ui_page_t *under, ui_page_t *over, ui_page_t *show,
                     int32_t ox, int32_t oy)
{
    for (int i = 0; i < s_depth; i++) lv_obj_set_hidden(s_stack[i]->root, true);
    if (tr == UI_TR_NONE || !under || !over) return false;
    int64_t t_snap = esp_timer_get_time();
    memset(&s_tr, 0, sizeof(s_tr));
    s_tr.tr = tr;
    s_tr.reverse = reverse;
    s_tr.show = show;
    s_tr.dock_live = has_dock(under) && has_dock(over);
    /* a push opens bare only to a page whose messages fly in */
    bool bare = tr != UI_TR_PUSH || (!reverse && over->n_rise > 0);
    /* the page whose elements rise in (opening) or sink (closing) */
    snap_elements(bare ? over : NULL);
    /* PUSH between two pages with a plate: the plate stays (push_plate) */
    bool plates = tr == UI_TR_PUSH && under->plate && over->plate;
    s_tr.buf_under = snap(under, has_dock(under) && !s_tr.dock_live, false, plates);
    s_tr.buf_over = snap(over, has_dock(over) && !s_tr.dock_live, bare, plates);
    if (!s_tr.buf_under || !s_tr.buf_over) {
        ESP_LOGW(TAG, "snapshot failed: no transition");
        tr_free();
        return false;
    }
    int snap_ms = (int)((esp_timer_get_time() - t_snap) / 1000);

    /* the layer takes every touch while it runs; the canvas covers the
     * screen, so neither the layer nor the screen draws a ground */
    s_tr.layer = ui_box(s_screen);
    lv_obj_set_size(s_tr.layer, UI_W, UI_H);
    lv_obj_set_clickable(s_tr.layer, true);
    bool ok = ppa_ready();
    if (!ok) {
        ESP_LOGW(TAG, "no PPA: no transition");
    } else if (tr == UI_TR_PUSH) {
        ok = push_setup(under, over);
    } else if (tr == UI_TR_STAGE) {
        ok = stage_setup();
    } else {
        s_tr.cx = ox;
        s_tr.cy = oy;
        s_tr.wave = !reverse;
        ok = reveal_setup();
    }
    if (!ok) {
        tr_free();
        return false;
    }
    s_tr.on = true;
    if (s_tr.dock_live) {
        /* the dock stays: it takes the new page's kind now (the chevrons
         * fade while the pages move) */
        ui_go_set_mode(show->def->go);
        ui_go_front();
    } else {
        ui_go_set_mode(UI_GO_OFF);
    }
    render_full(true);
    tr_exec(NULL, 0);

    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, &s_tr);
    lv_anim_set_values(&a, 0, (int32_t)s_tr.total);
    lv_anim_set_duration(&a, s_tr.total);
    lv_anim_set_custom_exec_cb(&a, tr_exec);
    lv_anim_set_path_cb(&a, lv_anim_path_linear);
    lv_anim_set_completed_cb(&a, tr_done);
    s_tr.frames0 = ui_fps_frames();
    s_tr.t0 = esp_timer_get_time();
    lv_anim_start(&a);
    ESP_LOGI(TAG, "transition %d%s: snapshots %d ms, %d element(s)", tr, reverse ? " back" : "", snap_ms,
             s_tr.n_el);
    return true;
}

/* ---- stack operations ---- */

/* a push that waits for its page's content (wait_ready) */
static struct {
    ui_page_t *page, *old;
    ui_tr_t tr;
    lv_timer_t *timer;
    int64_t t0;
} s_wait;

static void wait_go(bool ready)
{
    ui_page_t *p = s_wait.page, *old = s_wait.old;
    ui_tr_t tr = s_wait.tr;
    if (s_wait.timer) lv_timer_delete(s_wait.timer);
    memset(&s_wait, 0, sizeof(s_wait));
    if (!p || ui_nav_top() != p) return;
    if (!ready) ESP_LOGW(TAG, "%s: content not in after %d ms, opening without it", p->def->name, UI_NAV_WAIT_MS);  // log-ok: fixed page name, no user data
    if (!tr_start(old ? tr : UI_TR_NONE, false, old, p, p, p->ox, p->oy)) show_page(p);
}

static void wait_timeout(lv_timer_t *t)
{
    (void)t;
    wait_go(false);
}

void ui_nav_ready(ui_page_t *p)
{
    if (!p || s_wait.page != p) return;
    ESP_LOGI(TAG, "%s: content in after %d ms", p->def->name, (int)((esp_timer_get_time() - s_wait.t0) / 1000));  // log-ok: fixed page name, no user data
    wait_go(true);
}

ui_page_t *ui_nav_push(const ui_page_def_t *def, intptr_t arg, ui_tr_t tr)
{
    if (s_tr.on || s_wait.page) return NULL;
    ui_page_t *old = ui_nav_top();
    ui_page_t *p = page_new(def, arg, tr);
    if (!p) return NULL;
    if (def->wait_ready && old && tr != UI_TR_NONE) {
        /* the old page stays until the content is in (or the time is up) */
        s_wait.page = p;
        s_wait.old = old;
        s_wait.tr = tr;
        s_wait.t0 = esp_timer_get_time();
        s_wait.timer = lv_timer_create(wait_timeout, UI_NAV_WAIT_MS, NULL);
        lv_timer_set_repeat_count(s_wait.timer, 1);
        lv_timer_set_auto_delete(s_wait.timer, false);
        return p;
    }
    if (!tr_start(old ? tr : UI_TR_NONE, false, old, p, p, p->ox, p->oy)) show_page(p);
    return p;
}

static void show_dirty(ui_page_t *p)
{
    if (p && p->dirty) {
        page_clean(p);
        page_build(p);
    }
}

static void wait_cancel(void)
{
    if (s_wait.timer) lv_timer_delete(s_wait.timer);
    memset(&s_wait, 0, sizeof(s_wait));
}

void ui_nav_pop(void)
{
    if (s_tr.on || s_wait.page || s_depth < 2) return;
    ui_page_t *top = s_stack[s_depth - 1];
    ui_page_t *below = s_stack[s_depth - 2];
    show_dirty(below);
    ESP_LOGI(TAG, "close %s", top->def->name);  // log-ok: fixed page name, no user data
    /* snapshots first, then the page goes */
    bool started = tr_start(top->came_by, true, below, top, below, top->ox, top->oy);
    page_free(top);
    s_stack[--s_depth] = NULL;
    if (!started) show_page(below);
}

void ui_nav_pop_to(const ui_page_def_t *def)
{
    if (s_tr.on || s_wait.page) return;
    int target = -1;
    for (int i = s_depth - 1; i >= 0; i--) {
        if (s_stack[i]->def == def) {
            target = i;
            break;
        }
    }
    if (target < 0) {
        ui_nav_reset(def, 0, UI_TR_NONE);
        return;
    }
    if (target == s_depth - 1) return;
    /* drop the pages between without a transition */
    while (s_depth - 2 > target) {
        page_free(s_stack[s_depth - 2]);
        s_stack[s_depth - 2] = s_stack[s_depth - 1];
        s_stack[--s_depth] = NULL;
    }
    ui_nav_pop();
}

void ui_nav_reset(const ui_page_def_t *def, intptr_t arg, ui_tr_t tr)
{
    if (s_tr.on) return;
    wait_cancel();
    ui_page_t *old = ui_nav_top();
    ui_page_t *p = page_new(def, arg, UI_TR_NONE);
    if (!p) {
        /* stack full: free it and try again */
        while (s_depth > 0) {
            page_free(s_stack[--s_depth]);
            s_stack[s_depth] = NULL;
        }
        p = page_new(def, arg, UI_TR_NONE);
        if (p) show_page(p);
        return;
    }
    bool started = tr_start(old ? tr : UI_TR_NONE, false, old, p, p, p->ox, p->oy);
    /* the old pages are in the snapshot: free them */
    int n = s_depth - 1;
    for (int i = 0; i < n; i++) {
        page_free(s_stack[i]);
        s_stack[i] = NULL;
    }
    s_stack[0] = p;
    if (n) s_stack[n] = NULL;
    s_depth = 1;
    if (!started) show_page(p);
}

void ui_nav_replace(const ui_page_def_t *def, intptr_t arg, ui_tr_t tr)
{
    if (s_tr.on) return;
    wait_cancel();
    ui_page_t *old = ui_nav_top();
    ui_page_t *p = page_new(def, arg, tr);
    if (!p) return;
    bool started = tr_start(old ? tr : UI_TR_NONE, false, old, p, p, p->ox, p->oy);
    if (old) {
        page_free(old);
        s_stack[s_depth - 2] = p;
        s_stack[--s_depth] = NULL;
    }
    if (!started) show_page(p);
}

void ui_nav_rebuild(ui_page_t *p)
{
    if (!p) return;
    page_clean(p);
    page_build(p);
}

void ui_nav_rebuild_all(void)
{
    for (int i = 0; i < s_depth; i++) s_stack[i]->dirty = true;
    ui_page_t *top = ui_nav_top();
    if (top) show_dirty(top);
    /* the dock's labels follow the language */
    if (top) ui_go_set_mode(top->def->go);
}

void ui_nav_event(const sg_event_t *e)
{
    for (int i = s_depth - 1; i >= 0; i--) {
        ui_page_t *p = s_stack[i];
        if (p->def->event) p->def->event(p, e);
    }
}

void ui_nav_back(void)
{
    ui_page_t *top = ui_nav_top();
    if (!top || s_tr.on || s_wait.page) return;
    if (top->def->back && top->def->back(top)) return;
    ui_nav_pop();
}

void ui_nav_last_fps(uint32_t *frames, uint32_t *ms)
{
    *frames = s_last_frames;
    *ms = s_last_ms;
}

static void tick_cb(lv_timer_t *t)
{
    (void)t;
    ui_page_t *top = ui_nav_top();
    if (top && !s_tr.on && top->def->tick) top->def->tick(top);
}

void ui_nav_init(lv_obj_t *screen)
{
    s_screen = screen;
    s_pages = ui_box(screen);
    lv_obj_set_size(s_pages, UI_W, UI_H);
    ui_spring_init();
    lv_timer_create(tick_cb, 1000, NULL);
    lv_display_add_event_cb(lv_display_get_default(), frame_cb, LV_EVENT_REFR_READY, NULL);
    lv_display_add_event_cb(lv_display_get_default(), render_cb, LV_EVENT_RENDER_START, NULL);
    lv_display_add_event_cb(lv_display_get_default(), render_cb, LV_EVENT_RENDER_READY, NULL);
    lv_display_add_event_cb(lv_display_get_default(), render_cb, LV_EVENT_FLUSH_START, NULL);
}
