/**
 * SimpleGo - ui_nav.c
 * The page stack and its snapshot transitions (see ui_nav.h).
 *
 * Every transition is one animation over its whole length; its callback
 * computes each moving part from the elapsed time, as the prototypes'
 * CSS does: springs from ui_spring, the CSS curves with ui_bezier.
 *
 * Every transition composes its frames straight into the frame buffer
 * with the P4's PPA (see "The canvas" below); the circle of UI_TR_REVEAL
 * leaves only the band along its edge and the wave's ring to the CPU
 * (see "REVEAL").
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_nav.h"
#include "ui_opening.h"
#include "ui_main.h"
#include "ui_spring.h"
#include "ui_big.h"
#include "theme/ui_theme.h"
#include "widgets/ui_bg.h"
#include "screens/ui_screens.h"   /* ui_torstart_locked */
#include "p4_board.h"
#include "p4_broker.h"                     /* Phone 19w: released holders back before a page shows */
#include "misc/cache/instance/lv_image_cache.h"    /* lv_image_cache_drop */
#include "core/lv_obj_draw_private.h"           /* lv_obj_get_ext_draw_size */

#include <string.h>
#include <math.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_cache.h"
#include "esp_heap_caps.h"
#include "esp_lvgl_port.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "driver/ppa.h"

static const char *TAG = "UI_NAV";

#define STACK_MAX       10
#define VEIL_MAX        235     /* .92 */
#define PREV_X          144     /* the old page moves to -30 % */
#define SHADOW_W        96      /* -24px 0 48px: the shadow reaches 24 + 72 px left */
#define SHADOW_OPA      117     /* .55 at the edge of the box, .46 at the page's edge */
#define REVEAL_R        960
/* the display's pixels: RGB888, in memory blue, green, red */
#define FB_CF           LV_COLOR_FORMAT_RGB888
#define FB_PX           3
#define FB_PPA          PPA_BLEND_COLOR_MODE_RGB888
#define WAVE_R          22      /* the 44 px ring */

static lv_obj_t *s_screen;
static lv_obj_t *s_pages;               /* parent of every page root */
static ui_page_t *s_stack[STACK_MAX];  /* heap pages: callbacks keep their pointer */
static int s_depth;
/* Phone 19: standby. The calculator is above the open profile: the pages
 * take their events but stay hidden, nothing moves and nothing is drawn
 * over the calculator (a transition's wave, a row's piece on the top
 * layer) */
static bool s_hold;
static int16_t s_ox = UI_GO_CX, s_oy = UI_GO_CY;

typedef struct {
    lv_draw_buf_t *buf;
    int32_t sx, sy;             /* the drawn part of buf (transparent edges cut) */
    int32_t x, y, w, h;         /* on the screen, at rest */
    uint16_t delay;
    uint8_t kind;
    uint16_t tmul;              /* Phone 24a: a message's spring runs this fast (1/1024; 0: as it is) */
    /* PUSH: a message's scale pivot (its row's bottom corner) on the
     * screen; its scaled copy (sbuf) at (qx, qy) of qw x qh at scale qs */
    int32_t px, py;
    lv_draw_buf_t *sbuf;
    int32_t qx, qy, qw, qh;
    float qs;
    /* Phone 24b: a sheet's panel below its rounded top is opaque: that part as the
     * framebuffer's own format (a cheaper blend than the ARGB picture's) */
    bool ring;                  /* Phone 24b: a hollow outline (a live lift's rim): only its edges are blended */
    lv_draw_buf_t *body;
    int32_t body_dy;            /* its first row below the panel's top (el->y) */
    /* REVEAL: where it is drawn in s_canvas (l) and where it goes now (n) */
    int32_t ly, ny;
    uint8_t lopa, nopa;
    bool drawn, changed;
} el_t;

/* REVEAL: the wave at one time */
typedef struct {
    float s, opa, R, bw, so, si;
} wave_t;

/* the running transition */
static struct {
    bool on;
    ui_tr_t tr;
    bool reverse;               /* closing */
    bool mirror;                /* PUSH from the left (UI_TR_PUSH_LEFT) */
    bool dock_live;             /* the GO dock stays above the moving pages */
    bool dock_still;            /* Phone 22a: a slide redraws only the rows above the dock */
    lv_draw_buf_t *buf_under, *buf_over;
    bool wipe;                  /* the lock and unlock: buffers zeroed when freed */
    void (*done)(void);         /* the unlock push: after the end */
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
    lv_area_t hole;             /* Phone 24b: a sheet's page rows shown undimmed (a live lift) */
    bool has_hole;
    int32_t hole_band;          /* Phone 24b: the hole moves with this band (-1: it stays) */
    int32_t sheet_floor;        /* Phone 24b: the row the panel rests above (the dock's top, else UI_H) */
    int32_t sheet_y;            /* Phone 24b: a sheet's panel is opaque from this row (at rest) down: the page under it is not drawn */
    uint32_t total;             /* ms, slow motion included */
    int64_t t0;
    uint32_t frames0;
    int64_t trig;               /* the trigger (the call that started it) */
    uint32_t first_us;          /* from it to the first composed frame on the panel */
    /* cost per frame: the transition's own work, LVGL's drawing */
    int32_t v;                  /* where it is: ms since the start */
    int64_t exec_us, draw_us, draw_t0, wait_us, flush_t0, comp_us;
    uint32_t exec_n, draw_n, exec_max, draw_max, comp_n, comp_max;
    int64_t frame_last;         /* the last frame handed to the panel (us) */
    uint32_t gap_max, late;     /* the longest time between two frames; frames later than 20 ms */
    int64_t pre_us, sync_us, post_us, comp_end, flush_q_us;
    bool composed;              /* this frame's composition is done */
    bool flushed;               /* this frame's wave is drawn */
    /* REVEAL: the wave this frame (ring, glow), the glow's scale-up running,
     * the first row a live dock covers (the wave there comes at the flush) */
    bool ring_on, glow_on, srm_on;
    /* a live dock: rows from dock_y lie under its opaque ground (not
     * composed); spill (x0, y0, x1, y1, ends excluded) is what it draws
     * above that; the wave there and from dock_y down comes at the flush,
     * from row wave_y1 */
    int32_t dock_y, wave_y1;
    int32_t travel;             /* STAGE: the screen; BOARD: what is above the dock */
    int32_t spill[4];
    /* STAGE: blends still queued when LVGL has drawn the dock: the flush
     * waits for them */
    bool q_flush;
    wave_t wv;                  /* this frame's wave (ring and glow s_glow[gi]) */
    int gi;
    wave_t nx_wv;               /* the next frame's, made ahead */
    bool nx_valid, nx_ring, nx_glow;
    int32_t v_last, v_frame;
    /* the frames that took longest to compose, with their parts (us) */
    struct {
        int32_t v;
        uint32_t us, el, cpu, srm, q;
    } slow[4], part;
    /* REVEAL: cost of its parts */
    uint32_t ppa_n, rv_n, rv_px, wave_n;
    /* PUSH: the messages' scaling (CPU) */
    bool push_q;
    uint32_t msg_n, msg_px;
    int64_t msg_us, msg_wait_us;
    int64_t rv_el_us, rv_cpu_us, rv_q_us, wave_us, wave_map_us, wave_srm_us, wave_ring_us;
} s_tr;

static uint32_t s_last_frames, s_last_ms;

/* ---- pages ---- */

static void page_build(ui_page_t *p)
{
    if (p->ctx && p->def->ctx_size) memset(p->ctx, 0, p->def->ctx_size);
    p->n_rise = 0;
    p->plate = NULL;
    p->go = p->def->go;
    p->go_look = UI_GO_LOOK_REST;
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

static void rows_page_gone(ui_page_t *p);

static void page_free(ui_page_t *p)
{
    rows_page_gone(p);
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

int ui_nav_tr_now(void)
{
    return s_tr.on ? (int)s_tr.tr : -1;
}

bool ui_nav_busy(void)
{
    /* the rows' composition never holds anything up */
    return s_tr.on && s_tr.tr != UI_TR_ROWS;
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

void ui_nav_rise_forget(ui_page_t *p, lv_obj_t *obj)
{
    if (!p || !obj) return;
    for (int i = 0; i < p->n_rise;) {
        if (p->rise[i].obj == obj) {
            lv_obj_remove_event_cb(obj, rise_ext);
            p->n_rise--;
            memmove(&p->rise[i], &p->rise[i + 1], (size_t)(p->n_rise - i) * sizeof(p->rise[0]));
        } else {
            i++;
        }
    }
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

static int s_every_frame;   /* ui_nav_every_frame() users */
static bool s_still_off;    /* test: a slide draws the dock live (as before Phone 22a) */

/* ---- test builds: the still dock against the frame before the slide and
 * the dock drawn live after it (Phone 22a): its rows are kept when the
 * slide starts, compared in every frame handed to the panel and once more
 * after the slide, when LVGL has drawn the dock again. Counts only. ---- */
static struct {
    bool on;
    uint8_t *kept;              /* rows dock_y .. UI_H - 1 of the shown frame */
    int32_t y0;
    uint32_t frames, bad_frames, bad_px;
    lv_timer_t *after;
} s_still;

static uint32_t still_cmp(const uint8_t *fb)
{
    if (!s_still.kept || !fb) return 0;
    uint32_t bad = 0;
    const size_t row = (size_t)UI_W * FB_PX;
    for (int32_t y = s_still.y0; y < UI_H; y++) {
        const uint8_t *a = fb + (size_t)y * row, *b = s_still.kept + (size_t)(y - s_still.y0) * row;
        if (memcmp(a, b, row) == 0) continue;
        for (size_t i = 0; i < row; i += FB_PX) bad += a[i] != b[i] || a[i + 1] != b[i + 1] || a[i + 2] != b[i + 2];
    }
    return bad;
}

static void still_after(lv_timer_t *t)
{
    lv_timer_delete(t);
    s_still.after = NULL;
    uint32_t bad = still_cmp(p4_board_fb_shown());
    ESP_LOGI(TAG, "still dock: after the slide, drawn live: %lu pixels differ from the frame before",
             (unsigned long)bad);  // log-ok: counts only
    heap_caps_free(s_still.kept);
    s_still.kept = NULL;
}

void ui_nav_still_check(bool on)
{
    s_still.on = on;
    ESP_LOGI(TAG, "still dock check: %s", on ? "on" : "off");
}

void ui_nav_still_use(bool on)
{
    s_still_off = !on;
    ESP_LOGI(TAG, "slides: the dock %s", on ? "still (only the rows above it drawn)" : "drawn live (test)");
}

static void still_start(void)
{
    if (!s_still.on || !s_tr.dock_still || s_still.after) return;
    size_t n = (size_t)UI_W * FB_PX * (size_t)(UI_H - s_tr.dock_y);
    if (!s_still.kept) s_still.kept = heap_caps_malloc(n, MALLOC_CAP_SPIRAM);
    if (!s_still.kept) return;
    s_still.y0 = s_tr.dock_y;
    memcpy(s_still.kept, p4_board_fb_shown() + (size_t)s_still.y0 * UI_W * FB_PX, n);
    s_still.frames = s_still.bad_frames = s_still.bad_px = 0;
}

static void still_frame(void)
{
    if (!s_still.kept || s_still.after || !s_tr.dock_still) return;
    uint32_t bad = still_cmp(lv_display_get_buf_active(lv_display_get_default())->data);
    s_still.frames++;
    if (bad) s_still.bad_frames++;
    s_still.bad_px += bad;
}

static void still_end(void)
{
    if (!s_still.kept || s_still.after || !s_tr.dock_still) return;
    ESP_LOGI(TAG, "still dock: %lu frames, %lu with the dock's rows changed (%lu pixels)",
             (unsigned long)s_still.frames, (unsigned long)s_still.bad_frames,
             (unsigned long)s_still.bad_px);  // log-ok: counts only
    s_still.after = lv_timer_create(still_after, 200, NULL);
}

static bool every_frame(void)
{
    return s_tr.on || s_every_frame > 0;
}

/* While a transition or an effect runs, each frame starts as soon as the
 * last one is handed to the panel (the flush waits for the vsync), not on
 * LVGL's 15 ms refresh timer: that timer and the 16.7 ms vsync drift
 * apart, and every few frames a vsync passed without a new frame */
static void refr_period(void)
{
    lv_timer_t *rt = lv_display_get_refr_timer(lv_display_get_default());
    if (rt) lv_timer_set_period(rt, every_frame() ? 1 : LV_DEF_REFR_PERIOD);
}

bool ui_nav_calm(void)
{
    return !every_frame();
}

void ui_nav_every_frame(bool on)
{
    s_every_frame += on ? 1 : -1;
    if (s_every_frame < 0) s_every_frame = 0;
    refr_period();
}

/* ---- scrolling at the refresh rate ----
 * While a list scrolls, frames follow each other at the vsync, as in a
 * transition, instead of on LVGL's 15 ms refresh timer, which drifted
 * against the panel's 16.5 ms refresh. The touch is also read right after
 * each frame, so the throw moves the list one step per frame instead of
 * twice in one frame and not at all in the next. Its own 15 ms timer goes
 * on: a read after a frame may find the finger where it was. */
static lv_indev_t *s_scroll_indev;
static lv_obj_t *s_scroll_obj;
static int s_scroll_depth;

static void scroll_pace_off(void)
{
    s_scroll_indev = NULL;
    s_scroll_obj = NULL;
    s_scroll_depth = 0;
    ui_nav_every_frame(false);
}

/* A flick sends BEGIN and END twice, nested (the drag, then the throw) */
static void scroll_pace_ev(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    lv_obj_t *o = lv_event_get_current_target(e);
    if (code == LV_EVENT_SCROLL_BEGIN) {
        if (s_scroll_depth > 0 && o != s_scroll_obj) return;   /* one at a time */
        if (s_scroll_depth++ > 0) return;
        s_scroll_obj = o;
        s_scroll_indev = lv_indev_active();     /* NULL for an animated scroll */
        ui_nav_every_frame(true);
    } else if (o == s_scroll_obj && s_scroll_depth > 0) {
        /* SCROLL_END, or the object deleted while it scrolls */
        if (code == LV_EVENT_DELETE || --s_scroll_depth == 0) scroll_pace_off();
    }
}

void ui_nav_pace_scroll(lv_obj_t *o)
{
    lv_obj_add_event_cb(o, scroll_pace_ev, LV_EVENT_SCROLL_BEGIN, NULL);
    lv_obj_add_event_cb(o, scroll_pace_ev, LV_EVENT_SCROLL_END, NULL);
    lv_obj_add_event_cb(o, scroll_pace_ev, LV_EVENT_DELETE, NULL);
}

/* the piece (Phone 17c, see PIECE below): its frames are counted */
static void piece_frame(void);

static void frame_cb(lv_event_t *e)
{
    (void)e;
    ui_fps_frame();
    if (s_tr.on && s_tr.trig && !s_tr.first_us && s_tr.comp_n)
        s_tr.first_us = (uint32_t)(esp_timer_get_time() - s_tr.trig);
    if (s_tr.on) {
        int64_t now = esp_timer_get_time();
        if (s_tr.frame_last) {
            uint32_t gap = (uint32_t)(now - s_tr.frame_last);
            if (gap > s_tr.gap_max) s_tr.gap_max = gap;
            if (gap > 20000) s_tr.late++;
        }
        s_tr.frame_last = now;
    }
    piece_frame();
    /* the touch read (and the throw's next step) before the next frame */
    if (s_scroll_indev) lv_timer_ready(lv_indev_get_read_timer(s_scroll_indev));
    /* the next frame starts at once: the port's task would sleep until
     * its next tick (up to 1 ms) on top of its fixed 1 tick delay */
    if (every_frame()) lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
}

static void wave_draw(lv_draw_buf_t *fb);
static void slide_els_take(int32_t v);
static void q_wait(void);
static void chk_report(void);
static void rows_draw(int32_t px, int32_t py, uint32_t page_opa);

/* how long LVGL draws a frame while a transition runs */
static void render_cb(lv_event_t *e)
{
    if (!s_tr.on) return;
    int64_t now = esp_timer_get_time();
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_RENDER_START) {
        s_tr.draw_t0 = now;
        s_tr.composed = false;
        s_tr.flushed = false;
        s_tr.flush_t0 = 0;
    } else if (code == LV_EVENT_FLUSH_START) {
        if (s_tr.draw_t0 && !s_tr.flush_t0) {
            /* Phone 22a: an element's picture while the PPA still composes
             * this frame (the CPU would only wait for it) */
            if (s_tr.tr == UI_TR_SLIDE) {
                slide_els_take(s_tr.v);
                now = esp_timer_get_time();
            }
            /* the frame is drawn, the dock included: the wave above it */
            if (s_tr.q_flush) {
                s_tr.q_flush = false;
                int64_t t = esp_timer_get_time();
                q_wait();
                now = esp_timer_get_time();
                s_tr.flush_q_us += now - t;
            }
            if (s_tr.tr == UI_TR_REVEAL && !s_tr.flushed) {
                s_tr.flushed = true;
                wave_draw(lv_display_get_buf_active(lv_display_get_default()));
                now = esp_timer_get_time();
            }
            if (s_still.on) {
                still_frame();
                now = esp_timer_get_time();
            }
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
 * then copying the changed areas into the other buffer (direct mode).
 *
 * Phone 22a: a slide with the dock still (s_tr.dock_still) stays in
 * direct mode. Its layer covers only the rows above the dock's opaque
 * ground, and only they are drawn again each frame: the dock's rows keep
 * what the three frame buffers hold (LVGL copies an area drawn in one
 * frame and not in the next into the other buffers), so the dock is a
 * still picture that costs nothing. Whatever on the dock changes during
 * the slide (GO's pulse, a press) invalidates its own area, and LVGL
 * draws that area live as always; what the dock draws above its top (the
 * GO glow) is in the layer's rows and is drawn live every frame, as
 * before. The setup's own changes (the layer, the page's opacity, the
 * dock to the front, the grounds) invalidate nothing: the first frame
 * draws only the layer. */
static void render_full(bool on)
{
    /* a whole frame of the composer: a piece over the old screen ends */
    if (on) ui_nav_piece_stop(NULL);
    lv_display_t *d = lv_display_get_default();
    bool still = on && s_tr.dock_still;
    lv_display_set_render_mode(d, on && !still ? LV_DISPLAY_RENDER_MODE_FULL : LV_DISPLAY_RENDER_MODE_DIRECT);
    refr_period();
    if (still) {
        /* the grounds off without a redraw of the whole screen */
        lv_display_enable_invalidation(d, false);
        lv_obj_set_style_bg_opa(s_screen, LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_opa(lv_display_get_layer_bottom(d), LV_OPA_TRANSP, 0);
        lv_display_enable_invalidation(d, true);
        lv_obj_invalidate(s_tr.layer);
        return;
    }
    /* the transition's canvas covers the screen: its ground would be a
     * full-screen fill per frame for nothing */
    lv_obj_set_style_bg_opa(s_screen, on ? LV_OPA_TRANSP : LV_OPA_COVER, 0);
    /* without a screen ground LVGL draws the display's bottom layer, white
     * and opaque on an RGB888 display, for every tile of the frame: the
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

static inline int32_t ifloor(float x)
{
    int32_t i = (int32_t)x;
    return i - (x < (float)i);
}

static inline int32_t iceil(float x)
{
    int32_t i = (int32_t)x;
    return i + (x > (float)i);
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

/* zeroed in PSRAM, not only in the cache (one in the shared block is
 * zeroed when it is freed) */
static void wipe_buf(lv_draw_buf_t *b)
{
    if (!b || !b->data || ui_big_owns(b->data)) return;
    memset(b->data, 0, b->data_size);
    esp_cache_msync(b->data, b->data_size, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
}

static void drop_buf(lv_draw_buf_t **b)
{
    if (*b) {
        lv_image_cache_drop(*b);
        lv_draw_buf_destroy(*b);
        *b = NULL;
    }
}

/* the plate's bottom (Phone 17b: above the dock on a page with one) */
static int32_t plate_y(ui_page_t *p)
{
    lv_obj_update_layout(p->plate);
    return lv_obj_get_y2(p->plate);
}

static bool has_dock(ui_page_t *p)
{
    return p && p->go != UI_GO_OFF;
}

/* the dock's mode for p (Phone 17b addendum: Back is at the top again,
 * the dock has none) */
static ui_go_mode_t go_of(const ui_page_t *p)
{
    return p ? p->go : UI_GO_OFF;
}

/* A page as an RGB888 image. with_dock: the GO dock (at rest) drawn on
 * it; bare: its rising elements left out; no_plate: its plate left out
 * (drawn on its own). The rising elements are made transparent, not
 * hidden, so the rest of a flex layout stays where it is. */
static lv_draw_buf_t *snap(ui_page_t *p, bool with_dock, bool bare, bool no_plate)
{
    lv_obj_t *dock = ui_go_dock();
    bool dock_hidden = dock && lv_obj_is_hidden(dock);
    if (with_dock && dock) {
        ui_go_pose(go_of(p), p->go_look);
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
    p4_broker_before_show(p->root);     /* Phone 19w: what a need released is there again */
    lv_draw_buf_t *b = ui_big_snap(p->root, FB_CF);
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
    lv_draw_buf_t *b = ui_big_snap(obj, LV_COLOR_FORMAT_ARGB8888);
    if (!b) return false;
    lv_area_t a;
    lv_obj_get_coords(obj, &a);
    int32_t ext = lv_obj_get_ext_draw_size(obj);
    el->buf = b;
    /* only the part with pixels: the 32 px margin is mostly clear. Phone 24a:
     * found from the four edges inward (the margin's rows and columns, then
     * the first row or column with a pixel), not over every pixel of the
     * picture */
    int32_t W = (int32_t)b->header.w, H = (int32_t)b->header.h;
    size_t st = b->header.stride;
#define PX_A(x, y) (b->data[(size_t)(y) * st + (size_t)(x) * 4 + 3] >= 2)
    int32_t x0 = W, x1 = -1, y0 = H, y1 = -1;
    for (int32_t y = 0; y < H && y0 == H; y++) {
        for (int32_t x = 0; x < W; x++) {
            if (PX_A(x, y)) {
                y0 = y;
                break;
            }
        }
    }
    if (y0 < H) {
        for (int32_t y = H - 1; y >= y0 && y1 < 0; y--) {
            for (int32_t x = 0; x < W; x++) {
                if (PX_A(x, y)) {
                    y1 = y;
                    break;
                }
            }
        }
        for (int32_t x = 0; x < W && x1 < 0; x++) {
            if (x0 == W) {
                for (int32_t y = y0; y <= y1; y++) {
                    if (PX_A(x, y)) {
                        x0 = x;
                        break;
                    }
                }
            }
        }
        for (int32_t x = W - 1; x >= x0 && x1 < 0; x--) {
            for (int32_t y = y0; y <= y1; y++) {
                if (PX_A(x, y)) {
                    x1 = x;
                    break;
                }
            }
        }
    }
#undef PX_A
    if (x1 < 0) x0 = y0 = x1 = y1 = 0;
    el->sx = x0;
    el->sy = y0;
    el->x = a.x1 - ext + x0;
    el->y = a.y1 - ext + y0;
    el->w = x1 - x0 + 1;
    el->h = y1 - y0 + 1;
    el->px = a.x1;
    el->py = a.y2 + 1;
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
        /* transform-origin: 100% 100% for an own message, 0% 100% else */
        if (el->kind == UI_RISE_MSG_OUT) {
            lv_area_t a;
            lv_obj_get_coords(p->rise[i].obj, &a);
            el->px = a.x2 + 1;
        }
        s_tr.n_el++;
    }
    lv_obj_set_hidden(p->root, true);
}

/* a message's spring time at v (a push that has to end sooner than the
 * spring settles runs it faster, see push_setup) */
static inline int32_t el_msg_t(const el_t *el, int32_t v)
{
    int32_t t = v - (int32_t)ui_ms(el->delay);
    return el->tmul ? (int32_t)((int64_t)t * el->tmul >> 10) : t;
}

/* element state at v: y offset and opacity (0..1024) */
static void el_state(const el_t *el, int32_t v, bool reverse, int32_t *dy, int32_t *opa)
{
    if (!reverse) {
        if (el->kind == UI_RISE_HINT) {
            *dy = 0;
            *opa = EASE(prog(v, 300, 300));
        } else if (el->kind == UI_RISE_MSG || el->kind == UI_RISE_MSG_OUT) {
            int32_t r = ui_spring_at(UI_SPRING_MSG, el_msg_t(el, v));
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
 * The canvas: every transition composes its frame with the PPA straight
 * into the buffer LVGL draws (layer_draw), LVGL then draws only the dock.
 * A page with its veil is one blend
 * (the page under a fixed colour of fixed alpha), an element one blend
 * with its opacity. LVGL's own PPA unit takes opaque images only, so the
 * veils and fades would otherwise be drawn by the CPU.
 * ====================================================================*/

static ppa_client_handle_t s_ppa_blend, s_ppa_srm;
/* 2 x SHADOW_W x UI_H, alpha 0 -> 255 and its mirror image. Phone 19u:
 * only while a push runs, with its page images (the shared block, else
 * the heap): 150 KB no longer held from the first push on. */
static uint8_t *s_shadow_a8;

static bool ppa_ready(void)
{
    if (s_ppa_blend) return true;
    ppa_client_config_t c = { .oper_type = PPA_OPERATION_BLEND, .max_pending_trans_num = 1 };
    if (ppa_register_client(&c, &s_ppa_blend) != ESP_OK) return false;
    c.oper_type = PPA_OPERATION_SRM;
    if (ppa_register_client(&c, &s_ppa_srm) != ESP_OK) return false;
    return true;
}

/* the push shadow's ramp for this push */
static bool shadow_take(void)
{
    if (s_shadow_a8) return true;
    /* -24px 0 48px: a linear ramp across the 96 px left of the page */
    size_t n = (size_t)2 * SHADOW_W * UI_H;         /* the ramp and its mirror image */
    s_shadow_a8 = ui_big_raw(n);
    if (!s_shadow_a8) return false;
    for (int32_t x = 0; x < SHADOW_W; x++) {
        s_shadow_a8[x] = (uint8_t)((x * 255 + SHADOW_W / 2) / (SHADOW_W - 1));
        s_shadow_a8[2 * SHADOW_W - 1 - x] = s_shadow_a8[x];
    }
    for (int32_t y = 1; y < UI_H; y++) memcpy(s_shadow_a8 + (size_t)y * 2 * SHADOW_W, s_shadow_a8, 2 * SHADOW_W);
    esp_cache_msync(s_shadow_a8, (n + 127) & ~(size_t)127, ESP_CACHE_MSYNC_FLAG_DIR_C2M);
    return true;
}

static void shadow_drop(void)
{
    ui_big_raw_free(s_shadow_a8);
    s_shadow_a8 = NULL;
}

/* While s_q_on, blends go to a queue (non-blocking) and run back to back,
 * the CPU free meanwhile; q_wait() waits for them. REVEAL registers the
 * queue's client for the transition only: its slots live in internal RAM. */
#define Q_SLOTS     16
static ppa_client_handle_t s_ppa_q;
static SemaphoreHandle_t s_q_slots;
static bool s_q_on;
/* the rows above this are composed: a blend that ends a run of rows
 * carries the run's end as its user_data (the queue runs in order) */
static volatile int32_t s_q_row;

static bool q_done_cb(ppa_client_handle_t c, ppa_event_data_t *e, void *u)
{
    (void)c;
    (void)e;
    if (u) s_q_row = (int32_t)(intptr_t)u;
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(s_q_slots, &woken);
    return woken == pdTRUE;
}

static bool q_ready(void)
{
    if (!s_q_slots) s_q_slots = xSemaphoreCreateCounting(Q_SLOTS, Q_SLOTS);
    if (!s_q_slots) return false;
    if (s_ppa_q) return true;
    ppa_client_config_t c = { .oper_type = PPA_OPERATION_BLEND, .max_pending_trans_num = Q_SLOTS };
    if (ppa_register_client(&c, &s_ppa_q) != ESP_OK) return false;
    ppa_event_callbacks_t cbs = { .on_trans_done = q_done_cb };
    if (ppa_client_register_event_callbacks(s_ppa_q, &cbs) != ESP_OK) {
        ppa_unregister_client(s_ppa_q);
        s_ppa_q = NULL;
        return false;
    }
    return true;
}

static void q_free(void)
{
    s_q_on = false;
    if (s_ppa_q && ppa_unregister_client(s_ppa_q) == ESP_OK) s_ppa_q = NULL;
}

static bool q_idle(void)
{
    return uxSemaphoreGetCount(s_q_slots) == Q_SLOTS;
}

/* until every queued blend is done */
static void q_wait(void)
{
    if (!s_q_slots) return;
    for (int i = 0; i < Q_SLOTS; i++) xSemaphoreTake(s_q_slots, portMAX_DELAY);
    for (int i = 0; i < Q_SLOTS; i++) xSemaphoreGive(s_q_slots);
}

static void blend_go(ppa_blend_oper_config_t *c)
{
    if (s_q_on && s_ppa_q) {
        c->mode = PPA_TRANS_MODE_NON_BLOCKING;
        xSemaphoreTake(s_q_slots, portMAX_DELAY);
        if (ppa_do_blend(s_ppa_q, c) != ESP_OK) xSemaphoreGive(s_q_slots);
    } else {
        c->mode = PPA_TRANS_MODE_BLOCKING;
        ppa_do_blend(s_ppa_blend, c);
    }
    s_tr.ppa_n++;
}

/* where the PPA composes: LVGL's frame buffer while it draws the
 * transition's layer (or a screenshot's buffer), RGB888, its (0, 0) at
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
        .pic_w = s_dst.stride / FB_PX,
        .pic_h = s_dst.h,
        .block_offset_x = (uint32_t)(x - s_dst.ox),
        .block_offset_y = (uint32_t)(y - s_dst.oy),
        .blend_cm = FB_PPA,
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
        .pic_w = s_dst.stride / FB_PX,
        .pic_h = s_dst.h,
        .block_w = (uint32_t)w,
        .block_h = (uint32_t)h,
        .block_offset_x = (uint32_t)(x - s_dst.ox),
        .block_offset_y = (uint32_t)(y - s_dst.oy),
        .blend_cm = FB_PPA,
    };
}

/* the screen rows [s_row0, s_row1) the blends are held to (STAGE composes
 * the rows a live dock draws over first) */
static int32_t s_row0, s_row1 = INT32_MAX;

/* clip a block at screen (x, y) to the target; sx, sy move with it */
static bool ppa_clip(int32_t *x, int32_t *y, int32_t *sx, int32_t *sy, int32_t *w, int32_t *h)
{
    int32_t x0 = s_dst.ox, y0 = LV_MAX(s_dst.oy, s_row0), x1 = s_dst.ox + (int32_t)s_dst.w;
    int32_t y1 = LV_MIN(s_dst.oy + (int32_t)s_dst.h, s_row1);
    if (*x < x0) { *sx += x0 - *x; *w -= x0 - *x; *x = x0; }
    if (*y < y0) { *sy += y0 - *y; *h -= y0 - *y; *y = y0; }
    *w = LV_MIN(*w, x1 - *x);
    *h = LV_MIN(*h, y1 - *y);
    return *w > 0 && *h > 0;
}

/* a block of the page image src (an RGB888 screen-sized snapshot) at
 * (x, y) on the screen: its columns [sx, sx + w) and rows [sy, sy + h),
 * darkened towards the background by veil (0..255). A plain copy (veil 0)
 * goes through the blend engine too, its foreground at alpha 0: the SRM
 * engine copies about three times slower. */
static void ppa_page_c(const lv_draw_buf_t *src, int32_t x, int32_t y, int32_t sx, int32_t sy, int32_t w,
                       int32_t h, uint32_t veil, uint32_t veil_rgb);

static void ppa_page(const lv_draw_buf_t *src, int32_t x, int32_t y, int32_t sx, int32_t sy, int32_t w,
                     int32_t h, uint32_t veil)
{
    ppa_page_c(src, x, y, sx, sy, w, h, veil, UI_C_BACKGROUND);
}

/* the same, darkened towards veil_rgb */
static void ppa_page_c(const lv_draw_buf_t *src, int32_t x, int32_t y, int32_t sx, int32_t sy, int32_t w,
                       int32_t h, uint32_t veil, uint32_t veil_rgb)
{
    w = LV_MIN(w, (int32_t)src->header.w - sx);
    h = LV_MIN(h, (int32_t)src->header.h - sy);
    if (!ppa_clip(&x, &y, &sx, &sy, &w, &h)) return;
    ppa_in_pic_blk_config_t in = {
        .buffer = src->data,
        .pic_w = src->header.stride / FB_PX,
        .pic_h = src->header.h,
        .block_w = (uint32_t)w,
        .block_h = (uint32_t)h,
        .block_offset_x = (uint32_t)sx,
        .block_offset_y = (uint32_t)sy,
    };
    in.blend_cm = FB_PPA;
    lv_color_t bg = UI_COL(veil_rgb);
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
    };
    blend_go(&c);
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
    };
    blend_go(&c);
}

/* the block (sx, sy, w, h) of an ARGB8888 image at (x, y) over the same
 * screen block of the page image under (a screen-sized RGB888 snapshot):
 * one pass for both (addendum 3: the rows over the background) */
static void ppa_argb_over(const lv_draw_buf_t *el, int32_t sx, int32_t sy, int32_t w, int32_t h, int32_t x,
                          int32_t y, const lv_draw_buf_t *under)
{
    if (!el || !under) return;
    if (!ppa_clip(&x, &y, &sx, &sy, &w, &h)) return;
    w = LV_MIN(w, (int32_t)under->header.w - x);
    h = LV_MIN(h, (int32_t)under->header.h - y);
    if (w <= 0 || h <= 0) return;
    ppa_blend_oper_config_t c = {
        .in_bg = {
            .buffer = under->data,
            .pic_w = under->header.stride / FB_PX,
            .pic_h = under->header.h,
            .block_w = (uint32_t)w,
            .block_h = (uint32_t)h,
            .block_offset_x = (uint32_t)x,
            .block_offset_y = (uint32_t)y,
            .blend_cm = FB_PPA,
        },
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
        .fg_alpha_update_mode = PPA_ALPHA_NO_CHANGE,
        .out = ppa_out(x, y),
    };
    blend_go(&c);
}

static void ppa_argb(const lv_draw_buf_t *b, int32_t x, int32_t y, uint32_t opa)
{
    if (b) ppa_argb_blk(b, 0, 0, b->header.w, b->header.h, x, y, opa);
}

/* the push shadow left of x (mirrored: right of it): black, alpha ramp
 * scaled by opa (0..255) */
static void ppa_shadow(int32_t x, uint32_t opa, bool mirror)
{
    int32_t x0 = mirror ? x : x - SHADOW_W, y0 = 0, sx = 0, sy = 0, w = SHADOW_W, h = UI_H;
    if (opa == 0 || !s_shadow_a8 || !ppa_clip(&x0, &y0, &sx, &sy, &w, &h)) return;
    ppa_blend_oper_config_t c = {
        .in_bg = ppa_dst_in(x0, y0, w, h),
        .bg_alpha_update_mode = PPA_ALPHA_FIX_VALUE,
        .bg_alpha_fix_val = 255,
        .in_fg = {
            .buffer = s_shadow_a8,
            .pic_w = 2 * SHADOW_W,
            .pic_h = UI_H,
            .block_w = (uint32_t)w,
            .block_h = (uint32_t)h,
            .block_offset_x = (uint32_t)(mirror ? SHADOW_W + sx : sx),
            .block_offset_y = (uint32_t)sy,
            .blend_cm = PPA_BLEND_COLOR_MODE_A8,
        },
        .fg_fix_rgb_val = { .r = 0, .g = 0, .b = 0 },
        .fg_alpha_update_mode = PPA_ALPHA_SCALE,
        .fg_alpha_scale_ratio = (float)LV_MIN(opa, 255u) / 256.0f,
        .out = ppa_out(x0, y0),
    };
    blend_go(&c);
}

static void tr_compose(int32_t v);
static void slide_live_draw(lv_layer_t *l);
static void fade_apply(int32_t v);
static void slide_apply(int32_t v);
static void slide_release(void);
static void slide_els_report(void);

/* The layer's drawing: the frame composed straight into the buffer LVGL
 * draws (in full render mode the frame buffer itself), before anything
 * above it (the dock) is drawn. Nothing below it draws: the pages are
 * hidden and the screen's ground is off while a transition runs. */
static void layer_draw(lv_event_t *e)
{
    lv_layer_t *l = lv_event_get_layer(e);
    if (!l || !l->draw_buf || l->draw_buf->header.cf != FB_CF) return;
    /* LVGL draws the frame in tiles (one per draw unit), each tile calls
     * this; their layers share the whole buffer: composed on the first */
    bool frame = l->draw_buf == lv_display_get_buf_active(lv_display_get_default());
    if (frame && s_tr.composed) {
        slide_live_draw(l);
        return;
    }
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
    /* among the slowest four? */
    int k = 0;
    for (int i = 1; i < 4; i++) {
        if (s_tr.slow[i].us < s_tr.slow[k].us) k = i;
    }
    if (us > s_tr.slow[k].us) {
        s_tr.slow[k] = s_tr.part;
        s_tr.slow[k].v = s_tr.v;
        s_tr.slow[k].us = us;
    }
    memset(&s_tr.part, 0, sizeof(s_tr.part));
    slide_live_draw(l);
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

/* A message flies in scaled from .94 to 1 (with the msg spring) about its
 * row's bottom corner. The PPA scales in steps of 1/16 only (a visible
 * jump), so the CPU scales the message, bilinear, into its sbuf while the
 * PPA composes the pages (queued blends); the PPA then blends the copy. */
#define MSG_S0      0.94f
#define SCALE_PX_MAX    (60 * 1000)
#define MSG_MIN_RUN 300         /* a message runs its spring at least this long before the push ends */

static float el_scale(const el_t *el, int32_t v)
{
    if (el->kind != UI_RISE_MSG && el->kind != UI_RISE_MSG_OUT) return 1.0f;
    int32_t r = ui_spring_at(UI_SPRING_MSG, el_msg_t(el, v));
    return MSG_S0 + (1.0f - MSG_S0) * (float)r / 1024.0f;
}

/* the scaling's column table and two rows scaled across (PSRAM) */
static uint16_t *s_sc_x, *s_sc_f;
static uint32_t *s_sc_row[2];
#define SC_W        (UI_W + 64)

static bool scale_ready(void)
{
    if (s_sc_x) return true;
    uint8_t *m = heap_caps_malloc(SC_W * (2 + 2 + 8), MALLOC_CAP_SPIRAM);
    if (!m) return false;
    s_sc_row[0] = (uint32_t *)m;
    s_sc_row[1] = s_sc_row[0] + SC_W;
    s_sc_x = (uint16_t *)(s_sc_row[1] + SC_W);
    s_sc_f = s_sc_x + SC_W;
    return true;
}

/* a + (b - a) * f / 256 per channel (ARGB8888, f 0..256) */
static inline uint32_t lerp4(uint32_t a, uint32_t b, uint32_t f)
{
    if (a == b) return a;
    uint32_t g = 256 - f;
    uint32_t rb = (((a & 0xFF00FFu) * g + (b & 0xFF00FFu) * f) >> 8) & 0xFF00FFu;
    uint32_t ag = (((a >> 8) & 0xFF00FFu) * g + ((b >> 8) & 0xFF00FFu) * f) & 0xFF00FF00u;
    return rb | ag;
}

/* A clear pixel next to a drawn one takes that one's colour (its alpha
 * stays 0): the bilinear mix of an edge then keeps the edge's colour
 * instead of mixing in the clear pixels' black. */
static void el_bleed(el_t *el)
{
    lv_draw_buf_t *b = el->buf;
    int32_t W = b->header.w, H = b->header.h, st = b->header.stride / 4;
    uint32_t *p = (uint32_t *)b->data;
    int32_t x0 = LV_MAX(el->sx - 1, 0), x1 = LV_MIN(el->sx + el->w + 1, W);
    int32_t y0 = LV_MAX(el->sy - 1, 0), y1 = LV_MIN(el->sy + el->h + 1, H);
    for (int32_t y = y0; y < y1; y++) {
        uint32_t *r = p + (size_t)y * st;
        for (int32_t x = x0; x < x1; x++) {
            if (r[x] >> 24) continue;
            uint32_t best = 0;
            const uint32_t n[4] = { x > 0 ? r[x - 1] : 0, x + 1 < W ? r[x + 1] : 0, y > 0 ? r[x - st] : 0,
                                    y + 1 < H ? r[x + st] : 0 };
            for (int k = 0; k < 4; k++) {
                if ((n[k] >> 24) > (best >> 24)) best = n[k];
            }
            if (best) r[x] = best & 0xFFFFFFu;
        }
    }
    cache_out(b, y0, y1 - 1);
}

/* Phone 24a: the rows Ya..Yb-1 of the scaled copy: two source rows scaled
 * across at a time (each once), then mixed down the column. The column
 * table (s_sc_x, s_sc_f) is shared and read only. */
typedef struct {
    const el_t *el;
    float sc;
    int32_t X0, Y0, n, Ya, Yb;
    uint32_t *row[2];
} sc_job_t;

static void scale_rows(const sc_job_t *j)
{
    const el_t *el = j->el;
    const lv_draw_buf_t *b = el->buf;
    lv_draw_buf_t *o = el->sbuf;
    int32_t bh = b->header.h, st = b->header.stride / 4, ost = o->header.stride / 4;
    float Q = (float)el->py, inv = 1.0f / j->sc;
    float oy = (float)(el->y - el->sy);
    int32_t n = j->n, tag[2] = { -1, -1 };
    const uint32_t *src = (const uint32_t *)b->data;
    for (int32_t Y = j->Ya; Y < j->Yb; Y++) {
        float v = Q + ((float)Y + 0.5f - Q) * inv - 0.5f - oy;
        int32_t y0 = ifloor(v);
        uint32_t fy = (uint32_t)((v - (float)y0) * 256.0f + 0.5f);
        if (y0 < 0) {
            y0 = 0;
            fy = 0;
        } else if (y0 > bh - 2) {
            y0 = bh - 2;
            fy = 256;
        }
        /* rows y0 and y0 + 1 scaled across, each once */
        const uint32_t *h[2];
        for (int k = 0; k < 2; k++) {
            /* rows y0 and y0 + 1 differ in parity: a slot each */
            int32_t r = y0 + k;
            int slot = r & 1;
            if (tag[slot] != r) {
                const uint32_t *sr = src + (size_t)r * st;
                uint32_t *d = j->row[slot];
                for (int32_t i = 0; i < n; i++) {
                    int32_t x = s_sc_x[i];
                    d[i] = lerp4(sr[x], sr[x + 1], s_sc_f[i]);
                }
                tag[slot] = r;
            }
            h[k] = j->row[slot];
        }
        uint32_t *d = (uint32_t *)o->data + (size_t)(Y - j->Y0) * ost;
        if (fy == 0) {
            memcpy(d, h[0], (size_t)n * 4);
        } else {
            for (int32_t i = 0; i < n; i++) d[i] = lerp4(h[0][i], h[1][i], fy);
        }
    }
}

/* the message el at scale sc into its sbuf (the place at rest) */
static void el_scale_draw(el_t *el, float sc)
{
    const lv_draw_buf_t *b = el->buf;
    lv_draw_buf_t *o = el->sbuf;
    int32_t bw = b->header.w;
    float P = (float)el->px, Q = (float)el->py;
    /* the scaled block, a pixel around it for the mix's spread */
    int32_t X0 = ifloor(P + ((float)el->x - P) * sc) - 1;
    int32_t X1 = iceil(P + ((float)(el->x + el->w) - P) * sc) + 1;
    int32_t Y0 = ifloor(Q + ((float)el->y - Q) * sc) - 1;
    int32_t Y1 = iceil(Q + ((float)(el->y + el->h) - Q) * sc) + 1;
    X1 = LV_MIN(X1, X0 + (int32_t)o->header.w);
    Y1 = LV_MIN(Y1, Y0 + (int32_t)o->header.h);
    int32_t n = X1 - X0;
    if (n > SC_W) n = SC_W;
    /* the snapshot's (0, 0) on the screen */
    float ox = (float)(el->x - el->sx);
    float inv = 1.0f / sc;
    for (int32_t i = 0; i < n; i++) {
        float u = P + ((float)(X0 + i) + 0.5f - P) * inv - 0.5f - ox;
        int32_t x0 = ifloor(u);
        int32_t f = (int32_t)((u - (float)x0) * 256.0f + 0.5f);
        if (x0 < 0) {
            x0 = 0;
            f = 0;
        } else if (x0 > bw - 2) {
            x0 = bw - 2;
            f = 256;
        }
        s_sc_x[i] = (uint16_t)x0;
        s_sc_f[i] = (uint16_t)f;
    }
    sc_job_t all = { el, sc, X0, Y0, n, Y0, Y1, { s_sc_row[0], s_sc_row[1] } };
    scale_rows(&all);
    el->qx = X0;
    el->qy = Y0;
    el->qw = n;
    el->qh = Y1 - Y0;
    el->qs = sc;
    s_tr.msg_n++;
    s_tr.msg_px += (uint32_t)(n * (Y1 - Y0));
}

/* The dock's handles on a push back from a page without a dock: they were
 * not on the screen, so they slide in from its edges while the page still
 * settles, drawn over the two pictures; LVGL takes them over where they are
 * when the push ends */
#define HANDLES_AT_MS   220     /* into the push */

static struct {
    bool on;
    lv_draw_buf_t *b[2];        /* left, right (ARGB8888), at rest at x, y */
    int32_t x[2], y[2];
} s_hd;

static void handles_free(void)
{
    drop_buf(&s_hd.b[0]);
    drop_buf(&s_hd.b[1]);
    s_hd.on = false;
}

static void handles_snap(void)
{
    for (int i = 0; i < 2; i++) {
        lv_obj_t *h = ui_dockbar_handle(i);
        if (!h) return;
        s_hd.b[i] = ui_big_snap(h, LV_COLOR_FORMAT_ARGB8888);
        if (!s_hd.b[i]) {
            handles_free();         /* they come when the push is over */
            return;
        }
        cache_out(s_hd.b[i], 0, s_hd.b[i]->header.h - 1);
        lv_area_t a;
        lv_obj_get_coords(h, &a);
        int32_t ext = lv_obj_get_ext_draw_size(h);
        s_hd.x[i] = a.x1 - ext;
        s_hd.y[i] = a.y1 - ext;
    }
    s_hd.on = true;
}

/* at v ms of the push */
static void handles_draw(int32_t v)
{
    int32_t t = v - (int32_t)ui_ms(HANDLES_AT_MS);
    if (!s_hd.on || t < 0) return;
    int32_t off = ui_dockbar_in_off(t);
    ppa_argb(s_hd.b[0], s_hd.x[0] - off, s_hd.y[0], 255);
    ppa_argb(s_hd.b[1], s_hd.x[1] + off, s_hd.y[1], 255);
}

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
    s_q_on = s_tr.push_q;
    /* where the two pages stand; mirrored, the new one is on the left and
     * the old one moves right */
    bool m = s_tr.mirror;
    int32_t px_over = m ? -x_over : x_over, px_under = m ? -x_under : x_under;
    int32_t seen = m ? UI_W - x_over : 0;   /* the old page shows only beside the new one */
    ppa_page(s_tr.buf_under, seen, 0, seen - px_under, 0, x_over, UI_H, (uint32_t)veil_u);
    if (s_tr.reverse) rows_draw(px_under, 0, (uint32_t)(255 - veil_u));
    if (x_over > 0 && x_over < UI_W && sh > 0) {
        ppa_shadow(m ? UI_W - x_over : x_over, (uint32_t)(SHADOW_OPA * sh / 1024), m);
    }
    ppa_page(s_tr.buf_over, m ? 0 : x_over, 0, m ? x_over : 0, 0, UI_W - x_over, UI_H, (uint32_t)veil_o);
    /* the messages fly in while the page comes (under its veil); the CPU
     * scales them meanwhile */
    int64_t t = esp_timer_get_time();
    int32_t dy[UI_RISE_MAX], opa[UI_RISE_MAX];
    bool scaled[UI_RISE_MAX];
    for (int i = 0; i < s_tr.n_el; i++) {
        el_t *el = &s_tr.el[i];
        el_state(el, v, false, &dy[i], &opa[i]);
        opa[i] = LV_CLAMP(0, opa[i], 1024) * (255 - veil_o) / 255;
        scaled[i] = false;
        if (!el->sbuf || opa[i] <= 0) continue;
        float sc = el_scale(el, v);
        /* within a quarter pixel of its size: as it is */
        float span = (float)LV_MAX(el->w, el->h);
        if (fabsf(sc - 1.0f) * span < 0.25f) continue;
        scaled[i] = true;
        /* Phone 24a: the copy is made again when the scale moved 0.6 px of its
         * size (not 0.1): the spring's late frames change by far less */
        if (fabsf(sc - el->qs) * span < 0.6f) continue;
        el_scale_draw(el, sc);
    }
    s_tr.msg_us += esp_timer_get_time() - t;
    for (int i = 0; i < s_tr.n_el; i++) {
        el_t *el = &s_tr.el[i];
        uint32_t o = (uint32_t)(255 * opa[i] / 1024);
        if (scaled[i]) {
            ppa_argb_blk(el->sbuf, 0, 0, el->qw, el->qh, px_over + el->qx, el->qy + dy[i], o);
        } else {
            ppa_argb_blk(el->buf, el->sx, el->sy, el->w, el->h, px_over + el->x, el->y + dy[i], o);
        }
    }
    if (s_tr.buf_plate) {
        ppa_argb(s_tr.buf_plate, s_tr.plate_x, s_tr.plate_y, 255);
        /* the new label: translateX(18px) -> 0, opacity 0 -> 1, 460 ms,
         * the push curve, 120 ms delay */
        int32_t p = PUSH_E(prog(v, 120, 460));
        ppa_argb(s_tr.buf_plabel, s_tr.plabel_x + (m ? -18 : 18) * (1024 - p) / 1024, s_tr.plabel_y,
                 (uint32_t)(255 * p / 1024));
    }
    if (!s_tr.reverse) rows_draw(px_over, 0, (uint32_t)(255 - veil_o));
    handles_draw(v);
    t = esp_timer_get_time();
    q_wait();
    s_tr.msg_wait_us += esp_timer_get_time() - t;
    s_q_on = false;
}

/* COVER (Phone 18 addendum): the page comes up from the bottom over the
 * old one; the old one dims to 55 % (a #0A0A0B veil at .45) and moves
 * back, up by COVER_BACK; the new page's rows rise in on it. Reverse: it
 * slides down again. */
#define COVER_BACK      24
#define COVER_DIM       115

static void cover_apply(int32_t v)
{
    int32_t e = PUSH_E(prog(v, 0, 560));
    int32_t k = s_tr.reverse ? 1024 - e : e;           /* 1024: the cover in place */
    int32_t y_over = UI_H - UI_H * k / 1024;
    int32_t back = COVER_BACK * k / 1024;
    int32_t veil_u = COVER_DIM * k / 1024;
    s_q_on = s_tr.push_q;
    /* the old page above the cover's edge, moved up by back */
    int32_t h_under = LV_MIN(y_over, UI_H - back);
    if (h_under > 0) ppa_page(s_tr.buf_under, 0, 0, 0, back, UI_W, h_under, (uint32_t)veil_u);
    if (y_over < UI_H) ppa_page(s_tr.buf_over, 0, y_over, 0, 0, UI_W, UI_H - y_over, 0);
    for (int i = 0; i < s_tr.n_el; i++) {
        el_t *el = &s_tr.el[i];
        int32_t dy, opa;
        el_state(el, v, false, &dy, &opa);
        opa = LV_CLAMP(0, opa, 1024);
        if (opa <= 0) continue;
        ppa_argb_blk(el->buf, el->sx, el->sy, el->w, el->h, el->x, y_over + el->y + dy, (uint32_t)(255 * opa / 1024));
    }
    q_wait();
    s_q_on = false;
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
    s_tr.buf_plate = ui_big_snap(dest->plate, LV_COLOR_FORMAT_ARGB8888);
    lv_obj_set_hidden(label, false);
    s_tr.buf_plabel = ui_big_snap(label, LV_COLOR_FORMAT_ARGB8888);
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
    if (s_tr.tr == UI_TR_PUSH && !shadow_take()) return false;
    push_plate(s_tr.reverse ? under : over, s_tr.reverse ? over : under);
    /* queued blends, so the CPU scales the messages while they run */
    s_tr.push_q = q_ready();
    bool sc = s_tr.push_q && scale_ready();
    uint32_t px_sum = 0;
    for (int i = 0; sc && i < s_tr.n_el; i++) {
        el_t *el = &s_tr.el[i];
        if (el->kind != UI_RISE_MSG && el->kind != UI_RISE_MSG_OUT) continue;
        /* Phone 24a: the CPU scales this many pixels in a frame at most (the
         * newest messages first, as they come in); the next ones fly in with
         * their rise and fade only. Each scaled frame costs about 13 ms of
         * CPU per 100 000 px, which is what held the push at 42 fps. */
        px_sum += (uint32_t)(el->w * el->h);
        if (px_sum > SCALE_PX_MAX) continue;
        /* a little larger: the spring overshoots */
        el->sbuf = ui_big_buf((uint32_t)el->w + 6, (uint32_t)el->h + 6, LV_COLOR_FORMAT_ARGB8888);
        if (!el->sbuf) continue;
        el->qs = 0.0f;
        el_bleed(el);
    }
    uint32_t total = ui_ms(s_tr.buf_plabel ? 580 : 560);
    /* Phone 24a: the push is as long as the page's slide. The messages come
     * in from the first at 120 ms, 40 ms apart, each with the msg spring;
     * what would end later starts no later than MSG_MIN_RUN before the end
     * and runs its spring faster, so the last 1-2 px of its settling (under
     * a pixel at the end) are all that is cut */
    for (int i = 0; i < s_tr.n_el; i++) {
        el_t *el = &s_tr.el[i];
        if (el->kind != UI_RISE_MSG && el->kind != UI_RISE_MSG_OUT) continue;
        uint32_t nom = s_tr.buf_plabel ? 580 : 560;
        if (el->delay + MSG_MIN_RUN > nom) el->delay = (uint16_t)(nom - MSG_MIN_RUN);
        uint32_t room = total - ui_ms(el->delay), sp = ui_spring_ms(UI_SPRING_MSG);
        if (sp > room && room) el->tmul = (uint16_t)LV_MIN(65535u, (sp * 1024u + room - 1) / room);
    }
    for (int i = 0; i < s_tr.n_el; i++) {
        bool item = s_tr.el[i].kind == UI_RISE_ITEM;
        uint32_t end = ui_ms(s_tr.el[i].delay) +
                       LV_MAX(ui_spring_ms(item ? UI_SPRING_ITEM : UI_SPRING_MSG), ui_ms(item ? 240 : 200));
        if (s_tr.el[i].tmul) end = total;       /* its spring was made to fit */
        if (end > total) total = end;
    }
    s_tr.total = total;
    return true;
}

/* A live dock (s_tr.dock_live): dock_y, the first row under its opaque
 * ground (UI_H if none), and spill, what its parts draw above that (x0,
 * y0, x1, y1, ends excluded; all 0 if nothing) */
static void dock_rows(void)
{
    s_tr.dock_y = s_tr.wave_y1 = UI_H;
    int32_t *sp = s_tr.spill;
    sp[0] = sp[1] = sp[2] = sp[3] = 0;
    lv_obj_t *dock = ui_go_dock();
    if (s_tr.dock_live && dock) {
        lv_area_t a;
        lv_obj_get_coords(dock, &a);
        if (lv_obj_get_style_bg_opa(dock, LV_PART_MAIN) >= LV_OPA_COVER) {
            s_tr.dock_y = LV_CLAMP(0, a.y1, UI_H);
            /* what its parts draw above its top */
            sp[0] = sp[1] = INT32_MAX;
            sp[2] = sp[3] = INT32_MIN;
            for (uint32_t i = 0; i < lv_obj_get_child_count(dock); i++) {
                lv_obj_t *ch = lv_obj_get_child(dock, (int32_t)i);
                if (lv_obj_is_hidden(ch)) continue;
                lv_area_t c;
                lv_obj_get_coords(ch, &c);
                int32_t ext = lv_obj_get_ext_draw_size(ch);
                if (c.y1 - ext >= s_tr.dock_y) continue;
                sp[0] = LV_MIN(sp[0], c.x1 - ext);
                sp[1] = LV_MIN(sp[1], c.y1 - ext);
                sp[2] = LV_MAX(sp[2], c.x2 + ext + 1);
                sp[3] = s_tr.dock_y;
            }
            if (sp[0] >= sp[2]) sp[0] = sp[1] = sp[2] = sp[3] = 0;
        } else {
            /* not opaque: all of it is spill, from its glow's top */
            sp[0] = 0;
            sp[1] = LV_CLAMP(0, a.y1 - lv_obj_get_ext_draw_size(dock), UI_H);
            sp[2] = UI_W;
            sp[3] = UI_H;
        }
        sp[0] = LV_CLAMP(0, sp[0], UI_W);
        sp[2] = LV_CLAMP(sp[0], sp[2], UI_W);
        sp[1] = LV_CLAMP(0, sp[1], UI_H);
        sp[3] = LV_CLAMP(sp[1], sp[3], UI_H);
    }
}

/* ======================================================================
 * STAGE (the GO menu)
 * ====================================================================*/

static void stage_layers(int32_t v)
{
    int32_t s = ui_spring_at(UI_SPRING_STAGE, v);
    int32_t h = s_tr.travel;
    int32_t y_under = !s_tr.reverse ? -h * s / 1024 : -h * (1024 - s) / 1024;
    int32_t y_box = !s_tr.reverse ? h - h * s / 1024 : h * s / 1024;
    /* the spring overshoots: the two pages may part, the gap is ground */
    int32_t gap0 = y_under + UI_H, gap1 = y_box;
    ppa_page(s_tr.buf_under, 0, y_under, 0, 0, UI_W, UI_H, 0);
    /* closing: the rows of the page under come in as it comes back */
    if (s_tr.reverse) rows_draw(0, y_under, 255);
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

/* With a live dock LVGL draws the dock (CPU, about 3.5 ms) after the
 * frame is composed. The rows it draws over are composed first; the PPA
 * composes the rows above them (queued) while the CPU draws the dock, and
 * the flush waits for them (render_cb). The rows under the dock's opaque
 * ground are not composed. The split row is a multiple of 4 (a row is
 * 1440 bytes): no cache line holds rows of both parts. */
static void stage_apply(int32_t v)
{
    if (!s_tr.dock_live || s_tr.dock_y >= UI_H || !s_ppa_q) {
        stage_layers(v);
        return;
    }
    int32_t top = s_tr.spill[1] < s_tr.spill[3] ? s_tr.spill[1] : s_tr.dock_y;
    top &= ~3;
    s_q_on = true;
    s_row0 = top;
    s_row1 = s_tr.dock_y;
    stage_layers(v);
    q_wait();
    s_row0 = 0;
    s_row1 = top;
    stage_layers(v);
    s_row1 = INT32_MAX;
    s_q_on = false;
    s_tr.q_flush = true;
}

static bool stage_setup(void)
{
    if (!canvas_setup()) return false;
    dock_rows();
    if (s_tr.dock_live && s_tr.dock_y < UI_H && !q_ready()) return false;
    s_tr.travel = s_tr.tr == UI_TR_BOARD && s_tr.dock_live ? s_tr.dock_y : UI_H;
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
 * REVEAL: the circle of the opening page, the wave over everything
 *
 * Each frame is composed straight into the frame buffer by a short queue
 * of PPA blends, one to three per run of rows, that run back to back:
 *  - s_canvas holds the opening (closing) page with its rising elements as
 *    they are now: the bare page, and per frame each element that moved,
 *    on the bare page under it (one blend), plus the strip it left; an
 *    element outside the circle's reach waits until the circle comes;
 *  - s_work is the page below, with the band along the circle's edge
 *    written in by the CPU: each pixel there by its coverage of the circle
 *    (the edge is round to the pixel); what the band wrote before and now
 *    lies outside the circle goes back to the page below;
 *  - the rows go in runs: a run's rows share the part every one of them
 *    has inside the circle (from s_canvas), left and right of it the rows
 *    come from s_work, the CPU's band at most RV_T px wide per side; rows
 *    the circle misses or only touches go whole from s_work. A run's
 *    blends are queued as soon as its band is written;
 *  - the wave (GoReference .go-wave): its gold glow at full size, an A8
 *    map the CPU computes at a quarter of the resolution and the PPA's SRM
 *    engine scales up, is the foreground of the same blends, so it costs
 *    no pass of its own; the map of the next frame is made while this
 *    frame's blends run. The light ring is drawn by the CPU, row by row as
 *    soon as the blends have composed them;
 *  - a live dock (it stays during the transition): the rows under its
 *    opaque ground are not composed; the wave over it and over what it
 *    draws above its top (the GO glow) comes after LVGL has drawn it
 *    (FLUSH_START), as in the reference, where the wave lies above the
 *    dock and GO.
 * ====================================================================*/

#define RV_T        48          /* CPU columns at most per side and row of a run */

/* s_canvas, s_work and the full-size glow maps are made for each reveal
 * and go with it (ui_big: in the shared block) */
static lv_draw_buf_t *s_canvas;        /* the page in the circle */
static lv_draw_buf_t *s_work;          /* the page below with the circle's edge band */
/* the wave's glow: A8 full size, two (one is read by this frame's blends
 * while the next frame's is made), and A8 at 1/WAVE_F */
static uint8_t *s_glow[2], *s_glow_lo;
static uint32_t s_glow_lo_size;
/* the part of each s_glow that may not be 0, in map pixels (x1 <= x0: none) */
static int32_t s_gbox[2][4];
static SemaphoreHandle_t s_srm_done;
static int32_t s_rw0, s_rw1;            /* the rows of s_work the band wrote */

/* per row: the pixels the circle may touch [oa, ob), the pixels wholly in
 * it [ia, ib); [l0, l1): where s_work may differ from the page below */
typedef struct {
    int16_t oa, ob, ia, ib;
    int16_t l0, l1;
} rv_row_t;

typedef struct {
    int16_t y0, y1, i0, i1;     /* i0 >= i1: the whole width from s_work */
} rv_run_t;

static rv_row_t *s_rows;
static rv_run_t *s_runs;

/* pixel d: fg over bg at a (0..255), each channel */
static inline void px_mix(uint8_t *d, const uint8_t *fg, const uint8_t *bg, uint32_t a)
{
    a += a >> 7;                /* 0..256 */
    uint32_t g = 256 - a;
    d[0] = (uint8_t)((fg[0] * a + bg[0] * g + 128) >> 8);
    d[1] = (uint8_t)((fg[1] * a + bg[1] * g + 128) >> 8);
    d[2] = (uint8_t)((fg[2] * a + bg[2] * g + 128) >> 8);
}

static inline void px_set(uint8_t *d, const uint8_t *s)
{
    d[0] = s[0];
    d[1] = s[1];
    d[2] = s[2];
}

static inline uint8_t *row_of(lv_draw_buf_t *b, int32_t y)
{
    return b->data + (size_t)y * b->header.stride;
}

static inline float fsqrt(float x)
{
    float r;
    __asm__("fsqrt.s %0, %1" : "=f"(r) : "f"(x));
    return r;
}


/* the target as the PPA's output: a whole RGB888 buffer */
static void dst_buf(lv_draw_buf_t *b)
{
    s_dst.buf = b->data;
    s_dst.size = b->data_size;
    s_dst.stride = b->header.stride;
    s_dst.w = b->header.w;
    s_dst.h = b->header.h;
    s_dst.ox = 0;
    s_dst.oy = 0;
}

static bool srm_done_cb(ppa_client_handle_t c, ppa_event_data_t *e, void *u)
{
    (void)c;
    (void)e;
    (void)u;
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(s_srm_done, &woken);
    return woken == pdTRUE;
}

/* the block (x, y, w, h) of the screen-sized RGB888 image src at the same
 * place on the screen, queued; glow: this frame's wave glow over it */
static void q_op(const lv_draw_buf_t *src, int32_t x, int32_t y, int32_t w, int32_t h, bool glow, int32_t row_end)
{
    int32_t sx = x, sy = y;
    if (!ppa_clip(&x, &y, &sx, &sy, &w, &h)) return;
    ppa_blend_oper_config_t c = {
        .in_bg = {
            .buffer = src->data,
            .pic_w = src->header.stride / FB_PX,
            .pic_h = src->header.h,
            .block_w = (uint32_t)w,
            .block_h = (uint32_t)h,
            .block_offset_x = (uint32_t)sx,
            .block_offset_y = (uint32_t)sy,
            .blend_cm = FB_PPA,
        },
        .bg_alpha_update_mode = PPA_ALPHA_FIX_VALUE,
        .bg_alpha_fix_val = 255,
        .out = ppa_out(x, y),
        .user_data = (void *)(intptr_t)row_end,
    };
    if (glow) {
        c.in_fg = (ppa_in_pic_blk_config_t){
            .buffer = s_glow[s_tr.gi],
            .pic_w = UI_W,
            .pic_h = UI_H,
            .block_w = (uint32_t)w,
            .block_h = (uint32_t)h,
            .block_offset_x = (uint32_t)sx,
            .block_offset_y = (uint32_t)sy,
            .blend_cm = PPA_BLEND_COLOR_MODE_A8,
        };
        c.fg_fix_rgb_val = (color_pixel_rgb888_data_t){
            .r = (UI_C_ACC >> 16) & 0xFF, .g = (UI_C_ACC >> 8) & 0xFF, .b = UI_C_ACC & 0xFF };
        c.fg_alpha_update_mode = PPA_ALPHA_NO_CHANGE;
    } else {
        c.in_fg = ppa_dummy_a8(x, y, w, h);
        c.fg_alpha_update_mode = PPA_ALPHA_FIX_VALUE;
        c.fg_alpha_fix_val = 0;
    }
    blend_go(&c);
}

/* q_op for a run in the rows of the dock's spill: the glow left and right
 * of it now, over it at the flush; row_end goes with the last part */
static void q_op_spill(const lv_draw_buf_t *src, int32_t x, int32_t y, int32_t w, int32_t h, bool glow,
                       int32_t row_end)
{
    const int32_t *sp = s_tr.spill;
    if (!glow || y < sp[1] || y >= sp[3] || sp[0] >= sp[2]) {
        q_op(src, x, y, w, h, glow, row_end);
        return;
    }
    int32_t x1 = x + w;
    int32_t a = LV_MIN(x1, sp[0]), b0 = LV_MAX(x, sp[0]), b1 = LV_MIN(x1, sp[2]), c = LV_MAX(x, sp[2]);
    bool has_b = b0 < b1, has_c = c < x1;
    if (x < a) q_op(src, x, y, a - x, h, true, has_b || has_c ? 0 : row_end);
    if (has_b) q_op(src, b0, y, b1 - b0, h, false, has_c ? 0 : row_end);
    if (has_c) q_op(src, c, y, x1 - c, h, true, row_end);
}

/* is any of the rows [y0, y1) and columns [x0, x1) within reach of the
 * circle of radius r? */
static bool in_circle(int32_t x0, int32_t y0, int32_t x1, int32_t y1, float r)
{
    float cx = (float)s_tr.cx, cy = (float)s_tr.cy;
    float dx = cx < x0 ? x0 - cx : cx > x1 ? cx - x1 : 0.0f;
    float dy = cy < y0 ? y0 - cy : cy > y1 ? cy - y1 : 0.0f;
    float rr = r + 2.0f;
    return dx * dx + dy * dy < rr * rr;
}

/* ---- the rising elements in s_canvas ---- */

/* element el at its new place and opacity, on the bare page (one blend:
 * the page is the background, not what s_canvas holds there) */
static void el_on_page(const el_t *el)
{
    int32_t x = el->x, y = el->ny, sx = el->sx, sy = el->sy, w = el->w, h = el->h;
    if (!ppa_clip(&x, &y, &sx, &sy, &w, &h)) return;
    const lv_draw_buf_t *pg = s_tr.buf_over;
    ppa_blend_oper_config_t c = {
        .in_bg = {
            .buffer = pg->data,
            .pic_w = pg->header.stride / FB_PX,
            .pic_h = pg->header.h,
            .block_w = (uint32_t)w,
            .block_h = (uint32_t)h,
            .block_offset_x = (uint32_t)x,
            .block_offset_y = (uint32_t)y,
            .blend_cm = FB_PPA,
        },
        .bg_alpha_update_mode = PPA_ALPHA_FIX_VALUE,
        .bg_alpha_fix_val = 255,
        .in_fg = {
            .buffer = el->buf->data,
            .pic_w = el->buf->header.stride / 4,
            .pic_h = el->buf->header.h,
            .block_w = (uint32_t)w,
            .block_h = (uint32_t)h,
            .block_offset_x = (uint32_t)sx,
            .block_offset_y = (uint32_t)sy,
            .blend_cm = PPA_BLEND_COLOR_MODE_ARGB8888,
        },
        .fg_alpha_update_mode = el->nopa >= 255 ? PPA_ALPHA_NO_CHANGE : PPA_ALPHA_SCALE,
        .fg_alpha_scale_ratio = (float)el->nopa / 256.0f,
        .out = ppa_out(x, y),
    };
    blend_go(&c);
}

/* the rows an element covers now and where it was drawn */
static void el_span(const el_t *el, int32_t *y0, int32_t *y1)
{
    *y0 = el->drawn ? LV_MIN(el->ly, el->ny) : el->ny;
    *y1 = (el->drawn ? LV_MAX(el->ly, el->ny) : el->ny) + el->h;
}

static void rv_elements(int32_t v, float r)
{
    typeof(s_dst) keep = s_dst;
    dst_buf(s_canvas);
    lv_area_t back[UI_RISE_MAX];
    int nb = 0;
    bool any = false;
    int32_t y0 = UI_H, y1 = 0;          /* the rows that change */
    s_q_on = true;
    for (int i = 0; i < s_tr.n_el; i++) {
        el_t *el = &s_tr.el[i];
        int32_t dy, opa;
        el_state(el, v, s_tr.reverse, &dy, &opa);
        el->ny = el->y + dy;
        el->nopa = (uint8_t)(255 * LV_CLAMP(0, opa, 1024) / 1024);
        el->changed = !el->drawn || el->ny != el->ly || el->nopa != el->lopa;
        any |= el->changed;
    }
    /* apart (no element reaches into another's old or new place): each
     * changed one is one blend on the bare page, and the strip it left */
    bool apart = true;
    for (int i = 0; apart && i < s_tr.n_el; i++) {
        int32_t a0, a1;
        el_span(&s_tr.el[i], &a0, &a1);
        for (int k = i + 1; apart && k < s_tr.n_el; k++) {
            const el_t *p = &s_tr.el[i], *q = &s_tr.el[k];
            int32_t b0, b1;
            el_span(q, &b0, &b1);
            apart = !(p->x < q->x + q->w && q->x < p->x + p->w && a0 < b1 && b0 < a1);
        }
    }
    for (int i = 0; apart && i < s_tr.n_el; i++) {
        el_t *el = &s_tr.el[i];
        if (!el->changed) continue;
        /* outside the circle nothing of it shows: drawn when it does */
        int32_t s0, s1;
        el_span(el, &s0, &s1);
        if (!in_circle(el->x, s0, el->x + el->w, s1, r)) continue;
        if (el->nopa) el_on_page(el);
        else ppa_page(s_tr.buf_over, el->x, el->ny, el->x, el->ny, el->w, el->h, 0);
        if (el->drawn && el->lopa && el->ly != el->ny) {
            int32_t a = el->ny > el->ly ? el->ly : LV_MAX(el->ny + el->h, el->ly);
            int32_t b = el->ny > el->ly ? LV_MIN(el->ly + el->h, el->ny) : el->ly + el->h;
            ppa_page(s_tr.buf_over, el->x, a, el->x, a, el->w, b - a, 0);
        }
        int32_t a0, a1;
        el_span(el, &a0, &a1);
        y0 = LV_MIN(y0, a0);
        y1 = LV_MAX(y1, a1);
        el->ly = el->ny;
        el->lopa = el->nopa;
        el->drawn = true;
    }
    for (int i = 0; !apart && i < s_tr.n_el; i++) {
        el_t *el = &s_tr.el[i];
        if (!el->changed) continue;
        if (el->drawn && el->lopa) {
            /* the page as it is under the element's last place */
            back[nb] = (lv_area_t){ el->x, el->ly, el->x + el->w - 1, el->ly + el->h - 1 };
            ppa_page(s_tr.buf_over, el->x, el->ly, el->x, el->ly, el->w, el->h, 0);
            y0 = LV_MIN(y0, el->ly);
            y1 = LV_MAX(y1, el->ly + el->h);
            nb++;
        }
    }
    if (any && !apart) {
        for (int i = 0; i < s_tr.n_el; i++) {
            el_t *el = &s_tr.el[i];
            bool redo = el->changed;
            lv_area_t a = { el->x, el->ny, el->x + el->w - 1, el->ny + el->h - 1 };
            for (int k = 0; !redo && k < nb; k++) {
                redo = a.x1 <= back[k].x2 && back[k].x1 <= a.x2 && a.y1 <= back[k].y2 && back[k].y1 <= a.y2;
            }
            if (redo) {
                ppa_argb_blk(el->buf, el->sx, el->sy, el->w, el->h, el->x, el->ny, el->nopa);
                y0 = LV_MIN(y0, el->ny);
                y1 = LV_MAX(y1, el->ny + el->h);
            }
            el->ly = el->ny;
            el->lopa = el->nopa;
            el->drawn = true;
        }
    }
    q_wait();
    s_q_on = false;
    y0 = LV_MAX(y0, 0);
    y1 = LV_MIN(y1, UI_H);
    if (y0 < y1) {
        /* the CPU reads the edge band from it next: the changed rows'
         * cache lines are dropped (the CPU never writes s_canvas) */
        uintptr_t p0 = (uintptr_t)(s_canvas->data + (size_t)y0 * s_canvas->header.stride) & ~(uintptr_t)127;
        uintptr_t p1 = ((uintptr_t)(s_canvas->data + (size_t)y1 * s_canvas->header.stride) + 127) & ~(uintptr_t)127;
        esp_cache_msync((void *)p0, p1 - p0, ESP_CACHE_MSYNC_FLAG_DIR_M2C);
    }
    s_dst = keep;
}

/* ---- the circle ---- */

/* the half chord of a circle of radius r on a row dy from its centre
 * (at the row's centre), < 0: none */
static inline float half_chord(float r, float dy)
{
    float h2 = r * r - dy * dy;
    return r > 0.0f && h2 > 0.0f ? fsqrt(h2) : -1.0f;
}

static inline void seg_copy(uint8_t *d, const uint8_t *s, int32_t x0, int32_t x1, int32_t a, int32_t b)
{
    x0 = LV_MAX(x0, a);
    x1 = LV_MIN(x1, b);
    if (x0 < x1) memcpy(d + x0 * FB_PX, s + x0 * FB_PX, (size_t)(x1 - x0) * FB_PX);
}

/* the edge's pixels [x0, x1) (within [a, b)): each by its coverage of the
 * circle, 0.5 - (d - r); a small circle takes the square root, a larger
 * one (d^2 - r^2) / 2r, exact within the pixel the edge runs through */
static void seg_edge(uint8_t *d, const uint8_t *u, const uint8_t *n, int32_t x0, int32_t x1, int32_t a,
                     int32_t b, float dy2, float r)
{
    x0 = LV_MAX(x0, a);
    x1 = LV_MIN(x1, b);
    float cx = (float)s_tr.cx, r2 = r * r, inv = 0.5f / r;
    bool exact = r < 24.0f;
    for (int32_t x = x0; x < x1; x++) {
        float dx = (float)x + 0.5f - cx;
        float d2 = dx * dx + dy2;
        float c = exact ? 0.5f - (fsqrt(d2) - r) : 0.5f - (d2 - r2) * inv;
        int32_t i = x * FB_PX;
        if (c <= 0.0f) px_set(d + i, u + i);
        else if (c >= 1.0f) px_set(d + i, n + i);
        else px_mix(d + i, n + i, u + i, (uint32_t)(c * 255.0f + 0.5f));
    }
}

/* row y of s_work, pixels [a, b): as the circle of radius r makes them */
static void rv_zone(int32_t y, int32_t a, int32_t b, float r)
{
    a = LV_MAX(a, 0);
    b = LV_MIN(b, UI_W);
    if (a >= b) return;
    uint8_t *w = row_of(s_work, y);
    const uint8_t *u = row_of(s_tr.buf_under, y), *n = row_of(s_canvas, y);
    float cx = (float)s_tr.cx, dy = (float)y + 0.5f - (float)s_tr.cy;
    float ho = half_chord(r + 0.5f, dy), hi = half_chord(r - 0.5f, dy);
    s_tr.rv_px += (uint32_t)(b - a);
    if (ho < 0.0f) {
        seg_copy(w, u, a, b, a, b);
        return;
    }
    /* [o0, o1) may be covered, [i0, i1) is wholly */
    int32_t o0 = ifloor(cx - ho - 0.5f) + 1, o1 = iceil(cx + ho - 0.5f);
    int32_t i0 = o1, i1 = o1;
    if (hi >= 0.0f) {
        i0 = LV_CLAMP(o0, iceil(cx - hi - 0.5f), o1);
        i1 = LV_CLAMP(i0, ifloor(cx + hi - 0.5f) + 1, o1);
    }
    seg_copy(w, u, a, o0, a, b);
    seg_edge(w, u, n, o0, i0, a, b, dy * dy, r);
    seg_copy(w, n, i0, i1, a, b);
    seg_edge(w, u, n, i1, o1, a, b, dy * dy, r);
    seg_copy(w, u, o1, b, a, b);
}

/* the rows' spans for a circle of radius r */
static void rv_rows(float r)
{
    float cx = (float)s_tr.cx, cy = (float)s_tr.cy;
    int32_t ya = LV_MAX(0, ifloor(cy - r - 2.0f)), yb = LV_MIN(UI_H, iceil(cy + r + 2.0f));
    for (int32_t y = 0; y < UI_H; y++) {
        rv_row_t *row = &s_rows[y];
        row->oa = row->ob = row->ia = row->ib = 0;
        if (y < ya || y >= yb) continue;
        float dy = (float)y + 0.5f - cy;
        float ho = half_chord(r + 1.0f, dy);
        if (ho < 0.0f) continue;
        int32_t oa = LV_MAX(0, ifloor(cx - ho - 0.5f)), ob = LV_MIN(UI_W, iceil(cx + ho - 0.5f) + 1);
        if (oa >= ob) continue;
        int32_t ia = oa, ib = oa;
        float hi = half_chord(r - 1.0f, dy);
        if (hi >= 0.0f) {
            ia = LV_CLAMP(oa, iceil(cx - hi - 0.5f), ob);
            ib = LV_CLAMP(ia, ifloor(cx + hi - 0.5f) + 1, ob);
        }
        row->oa = (int16_t)oa;
        row->ob = (int16_t)ob;
        row->ia = (int16_t)ia;
        row->ib = (int16_t)ib;
    }
}

static inline void hull_add(rv_row_t *row, int32_t y, int32_t a, int32_t b)
{
    if (a >= b) return;
    if (row->l0 >= row->l1) {
        row->l0 = (int16_t)a;
        row->l1 = (int16_t)b;
    } else {
        row->l0 = (int16_t)LV_MIN(row->l0, a);
        row->l1 = (int16_t)LV_MAX(row->l1, b);
    }
    s_rw0 = LV_MIN(s_rw0, y);
    s_rw1 = LV_MAX(s_rw1, y + 1);
}

/* a run's blends, queued: the rows from s_work and s_canvas */
static void rv_emit(const rv_run_t *ru)
{
    int32_t y0 = ru->y0, y1 = ru->y1, h = y1 - y0;
    bool glow = s_tr.glow_on;
    if (ru->i0 >= ru->i1) {
        q_op_spill(s_work, 0, y0, UI_W, h, glow, y1);
        return;
    }
    if (ru->i0 > 0) q_op_spill(s_work, 0, y0, ru->i0, h, glow, 0);
    q_op_spill(s_canvas, ru->i0, y0, ru->i1 - ru->i0, h, glow, ru->i1 < UI_W ? 0 : y1);
    if (ru->i1 < UI_W) q_op_spill(s_work, ru->i1, y0, UI_W - ru->i1, h, glow, y1);
}

/* the runs of rows [0, yend), and the band of each row into s_work; a run
 * does not cross rows b0 and b1. Each run's blends are queued as soon as
 * its band is written, so the PPA composes while the CPU writes the next
 * (the driver writes the band out of the cache before a blend reads it).
 * Returns the number of runs. */
static int rv_runs(float r, int32_t b0, int32_t b1, int32_t yend)
{
    /* s_work is read outside each row's [oa, ob) and in the band, which is
     * written again: what differs from the page below outside [oa, ob)
     * goes back to it (nothing while the circle grows) */
    int32_t rw0 = s_rw0, rw1 = s_rw1;
    s_rw0 = UI_H;
    s_rw1 = 0;
    for (int32_t y = rw0; y < rw1; y++) {
        rv_row_t *row = &s_rows[y];
        if (row->l0 >= row->l1) continue;
        int32_t oa = row->oa, ob = row->ob;
        if (oa >= ob) oa = ob = 0;
        uint8_t *w = row_of(s_work, y);
        const uint8_t *u = row_of(s_tr.buf_under, y);
        seg_copy(w, u, row->l0, LV_MIN(row->l1, oa), 0, UI_W);
        seg_copy(w, u, LV_MAX(row->l0, ob), row->l1, 0, UI_W);
        int32_t l0 = LV_MAX(row->l0, oa), l1 = LV_MIN(row->l1, ob);
        row->l0 = row->l1 = 0;
        hull_add(row, y, l0, l1);
    }
    int n = 0;
    int32_t y = 0;
    while (y < yend) {
        rv_run_t *ru = &s_runs[n++];
        ru->y0 = (int16_t)y;
        rv_row_t *row = &s_rows[y];
        if (row->ia >= row->ib) {
            /* rows the circle misses or only touches: whole from s_work */
            do {
                row = &s_rows[y];
                if (row->oa < row->ob) {
                    rv_zone(y, row->oa, row->ob, r);
                    hull_add(row, y, row->oa, row->ob);
                }
                y++;
            } while (y < yend && y != b0 && y != b1 && s_rows[y].ia >= s_rows[y].ib);
            ru->i0 = ru->i1 = 0;
        } else {
            int32_t L = row->oa, R = row->ob, I0 = row->ia, I1 = row->ib;
            int32_t y0 = y++;
            while (y < yend && y != b0 && y != b1 && s_rows[y].ia < s_rows[y].ib) {
                rv_row_t *nx = &s_rows[y];
                int32_t i0 = LV_MAX(I0, nx->ia), i1 = LV_MIN(I1, nx->ib);
                int32_t l = LV_MIN(L, nx->oa), rr = LV_MAX(R, nx->ob);
                if (i0 >= i1 || i0 - l > RV_T || rr - i1 > RV_T) break;
                I0 = i0;
                I1 = i1;
                L = l;
                R = rr;
                y++;
            }
            for (int32_t k = y0; k < y; k++) {
                rv_row_t *rw = &s_rows[k];
                if (rw->oa < I0) {
                    rv_zone(k, rw->oa, I0, r);
                    hull_add(rw, k, rw->oa, I0);
                }
                if (I1 < rw->ob) {
                    rv_zone(k, I1, rw->ob, r);
                    hull_add(rw, k, I1, rw->ob);
                }
            }
            ru->i0 = (int16_t)I0;
            ru->i1 = (int16_t)I1;
        }
        ru->y1 = (int16_t)y;
        rv_emit(ru);
    }
    return n;
}

/* ---- the wave: a 44 px ring, 2 px #F7E7A6 border, box-shadow 0 0 18px
 * gold .9 and inset 0 0 12px gold .6, all scaled .3 -> 26 while its
 * opacity goes 1 -> 0, 760 ms, cubic-bezier(.2,.7,.3,1).
 * Its glow map for a frame is made while the frame before is blended, for
 * the time that frame will show (the last frame's step ahead); the ring
 * is drawn for the same time, so glow and ring always agree. ---- */

#define WAVE_F      4           /* the glow map at a quarter of the resolution */
#define WAVE_LUT    2048

static uint8_t s_lut[WAVE_LUT];         /* glow alpha per distance (px) from the centre */

/* the wave at v; false: nothing of it would change a pixel */
static bool wave_at(int32_t v, wave_t *w)
{
    int32_t p = prog(v, 0, 760);
    if (!s_tr.wave || p >= 1024) return false;
    float k = ui_bezier(p, 0.2f, 0.7f, 0.3f, 1.0f) / 1024.0f;
    w->s = 0.3f + 25.7f * k;
    w->opa = 1.0f - k;
    w->R = WAVE_R * w->s;
    w->bw = 2.0f * w->s;
    w->so = 9.0f * w->s;
    w->si = 6.0f * w->s;
    return w->opa * 255.0f >= 1.0f;
}

/* the glow alpha at distance d from the wave's centre (0..1, opacity
 * included); the ring's own band is left out (the ring is drawn on top) */
static float wave_glow(const wave_t *w, float d)
{
    float a;
    if (d >= w->R) a = 0.9f * 0.5f * erfcf((d - w->R) / (w->so * 1.41421356f));
    else if (d <= w->R - w->bw) a = 0.6f * 0.5f * erfcf(((w->R - w->bw) - d) / (w->si * 1.41421356f));
    else a = 0.0f;
    return a * w->opa;
}

/* the glow map of wave w into s_glow[gi]: A8 at 1/WAVE_F by the CPU,
 * scaled up by the PPA's SRM engine, started here and waited for before
 * the blends that read it (srm_wait). False: no glow. */
static bool wave_map(const wave_t *w, int gi)
{
    int64_t t0 = esp_timer_get_time();
    float cx = (float)s_tr.cx, cy = (float)s_tr.cy;
    /* where the outer glow falls below half a step of alpha */
    float reach = w->R;
    while (reach < w->R + 6.0f * w->so && wave_glow(w, reach) * 255.0f >= 0.5f) reach += 4.0f;
    float peak = LV_MAX(wave_glow(w, w->R + 0.01f), wave_glow(w, w->R - w->bw - 0.01f));
    if (peak * 255.0f < 0.5f) return false;
    const int32_t lw = UI_W / WAVE_F, lh = UI_H / WAVE_F;
    /* the area it reaches, in whole map pixels; with the area of the
     * buffer's last map, so that what lies outside it now is 0 again */
    int32_t *box = s_gbox[gi];
    int32_t x0 = LV_CLAMP(0, ifloor((cx - reach) / WAVE_F), lw);
    int32_t x1 = LV_CLAMP(x0, iceil((cx + reach) / WAVE_F), lw);
    int32_t y0 = LV_CLAMP(0, ifloor((cy - reach) / WAVE_F), lh);
    int32_t y1 = LV_CLAMP(y0, iceil((cy + reach) / WAVE_F), lh);
    if (x1 <= x0 || y1 <= y0) return false;
    int32_t ux0 = x0, uy0 = y0, ux1 = x1, uy1 = y1;
    if (box[0] < box[2] && box[1] < box[3]) {
        ux0 = LV_MIN(ux0, box[0]);
        uy0 = LV_MIN(uy0, box[1]);
        ux1 = LV_MAX(ux1, box[2]);
        uy1 = LV_MAX(uy1, box[3]);
    }
    /* the profile per whole pixel of distance */
    int32_t n = LV_MIN(WAVE_LUT, (int32_t)reach + 2);
    for (int32_t i = 0; i < n; i++) {
        float a = wave_glow(w, (float)i + 0.5f) * 255.0f + 0.5f;
        s_lut[i] = (uint8_t)LV_MIN(255.0f, a);
    }
    /* the map: pixel X of it covers full pixels [X * F, X * F + F) */
    float dx2[UI_W / WAVE_F];
    for (int32_t X = ux0; X < ux1; X++) {
        float dx = (float)(X * WAVE_F) + WAVE_F * 0.5f - cx;
        dx2[X] = dx * dx;
    }
    float lim = (float)n;
    for (int32_t Y = uy0; Y < uy1; Y++) {
        uint8_t *row = s_glow_lo + (size_t)Y * lw;
        float dy = (float)(Y * WAVE_F) + WAVE_F * 0.5f - cy;
        float dy2 = dy * dy;
        for (int32_t X = ux0; X < ux1; X++) {
            float d = fsqrt(dx2[X] + dy2);
            row[X] = d < lim ? s_lut[(int32_t)d] : 0;
        }
    }
    box[0] = x0;
    box[1] = y0;
    box[2] = x1;
    box[3] = y1;
    s_tr.wave_map_us += esp_timer_get_time() - t0;
    /* scaled up into the full-size map (the driver writes the CPU's map
     * out of the cache first) */
    ppa_srm_oper_config_t sc = {
        .in = {
            .buffer = s_glow_lo,
            .pic_w = (uint32_t)lw,
            .pic_h = (uint32_t)lh,
            .block_w = (uint32_t)(ux1 - ux0),
            .block_h = (uint32_t)(uy1 - uy0),
            .block_offset_x = (uint32_t)ux0,
            .block_offset_y = (uint32_t)uy0,
            .srm_cm = PPA_SRM_COLOR_MODE_GRAY8,
        },
        .out = {
            .buffer = s_glow[gi],
            .buffer_size = ((size_t)UI_W * UI_H + 127) & ~(size_t)127,
            .pic_w = UI_W,
            .pic_h = UI_H,
            .block_offset_x = (uint32_t)(ux0 * WAVE_F),
            .block_offset_y = (uint32_t)(uy0 * WAVE_F),
            .srm_cm = PPA_SRM_COLOR_MODE_GRAY8,
        },
        .rotation_angle = PPA_SRM_ROTATION_ANGLE_0,
        .scale_x = (float)WAVE_F,
        .scale_y = (float)WAVE_F,
        .mode = PPA_TRANS_MODE_NON_BLOCKING,
    };
    xSemaphoreTake(s_srm_done, 0);
    if (ppa_do_scale_rotate_mirror(s_ppa_srm, &sc) != ESP_OK) {
        /* the map may be half old now: all of it is the area to redo */
        box[0] = box[1] = 0;
        box[2] = lw;
        box[3] = lh;
        return false;
    }
    s_tr.srm_on = true;
    return true;
}

static void srm_wait(void)
{
    if (!s_tr.srm_on) return;
    int64_t t = esp_timer_get_time();
    xSemaphoreTake(s_srm_done, portMAX_DELAY);
    s_tr.srm_on = false;
    s_tr.wave_srm_us += esp_timer_get_time() - t;
}

/* the ring of wave w: the band [R - bw, R], each pixel by its coverage,
 * #F7E7A6 at the wave's opacity, rows [ya, yb) of the target (CPU) */
static void wave_ring_draw(const wave_t *w, int32_t ya, int32_t yb)
{
    float R = w->R, Ri = w->R - w->bw;
    uint32_t opa = (uint32_t)(w->opa * 255.0f + 0.5f);
    if (!opa) return;
    int64_t t = esp_timer_get_time();
    float cx = (float)s_tr.cx, cy = (float)s_tr.cy;
    static const uint8_t ring[3] = { 0xA6, 0xE7, 0xF7 };       /* #F7E7A6 */
    int32_t xa = s_dst.ox, xb = s_dst.ox + (int32_t)s_dst.w;
    int32_t y0 = LV_MAX(LV_MAX(ya, s_dst.oy), ifloor(cy - R - 1.0f));
    int32_t y1 = LV_MIN(LV_MIN(yb, s_dst.oy + (int32_t)s_dst.h), iceil(cy + R + 1.0f));
    for (int32_t y = y0; y < y1; y++) {
        float dy = (float)y + 0.5f - cy;
        float dy2 = dy * dy;
        float ho_o = half_chord(R + 0.5f, dy);
        if (ho_o < 0.0f) continue;
        float ho_i = half_chord(R - 0.5f, dy), hi_o = half_chord(Ri + 0.5f, dy), hi_i = half_chord(Ri - 0.5f, dy);
        /* [xs, xe) may be covered; [hl, hr) is not (inside the ring);
         * [fl, fr) without [gl, gr) is wholly */
        int32_t xs = ifloor(cx - ho_o - 0.5f) + 1, xe = iceil(cx + ho_o - 0.5f);
        int32_t hl = 0, hr = 0, fl = 0, fr = 0, gl = 0, gr = 0;
        if (hi_i >= 0.0f) {
            hl = iceil(cx - hi_i - 0.5f);
            hr = ifloor(cx + hi_i - 0.5f) + 1;
        }
        if (ho_i >= 0.0f) {
            fl = iceil(cx - ho_i - 0.5f);
            fr = ifloor(cx + ho_i - 0.5f) + 1;
        }
        if (hi_o >= 0.0f) {
            gl = ifloor(cx - hi_o - 0.5f) + 1;
            gr = iceil(cx + hi_o - 0.5f);
        }
        uint8_t *d = s_dst.buf + (size_t)(y - s_dst.oy) * s_dst.stride - (size_t)s_dst.ox * FB_PX;
        int32_t x = LV_MAX(xs, xa), x_end = LV_MIN(xe, xb);
        while (x < x_end) {
            if (x >= hl && x < hr) {
                x = hr;
                continue;
            }
            if (x >= fl && x < fr && (x < gl || x >= gr)) {
                /* a run of whole pixels */
                int32_t e = LV_MIN(x < gl ? LV_MIN(gl, fr) : fr, x_end);
                for (; x < e; x++) px_mix(d + x * FB_PX, ring, d + x * FB_PX, opa);
                continue;
            }
            float dx = (float)x + 0.5f - cx;
            float dd = fsqrt(dx * dx + dy2);
            float c = LV_MIN(0.5f - (dd - R), 0.5f + (dd - Ri));
            c = LV_MIN(c, 1.0f);
            if (c > 0.0f) {
                uint32_t al = (uint32_t)(c * (float)opa + 0.5f);
                if (al) px_mix(d + x * FB_PX, ring, d + x * FB_PX, al);
            }
            x++;
        }
    }
    s_tr.wave_ring_us += esp_timer_get_time() - t;
}

/* the target's rows [y0, y1): the CPU's lines written out and dropped
 * (the line straddling into the next row included), so that it reads
 * what the PPA wrote */
static void rows_sync(int32_t y0, int32_t y1)
{
    uintptr_t b = (uintptr_t)s_dst.buf, e = b + s_dst.size;
    uintptr_t p0 = (b + (size_t)(y0 - s_dst.oy) * s_dst.stride) & ~(uintptr_t)127;
    uintptr_t p1 = (b + (size_t)(y1 - s_dst.oy) * s_dst.stride + s_dst.stride + 127) & ~(uintptr_t)127;
    p0 = LV_MAX(p0, b & ~(uintptr_t)127);
    p1 = LV_MIN(p1, (e + 127) & ~(uintptr_t)127);
    if (p1 > p0) esp_cache_msync((void *)p0, p1 - p0, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE);
}

/* the ring of wave w on rows [ya, yb) while the queued blends still run:
 * each part of it as soon as the blends have composed its rows and the
 * row below (a cache line of the last row may reach into the next) */
static void ring_pipe(const wave_t *w, int32_t ya, int32_t yb)
{
    float cy = (float)s_tr.cy;
    ya = LV_MAX(ya, ifloor(cy - w->R - 1.0f));
    yb = LV_MIN(yb, iceil(cy + w->R + 1.0f));
    int32_t y = ya;
    while (y < yb) {
        int32_t done;
        while ((done = s_q_row) <= y + 1 && !q_idle()) {
        }
        if (q_idle()) done = INT32_MAX;
        int32_t p = done == INT32_MAX ? yb : LV_MIN(done - 1, yb);
        rows_sync(y, p);
        wave_ring_draw(w, y, p);
        y = p;
    }
}

/* the wave on the finished frame, below the dock's top (render_cb,
 * FLUSH_START): only while a live dock lies above the pages */
static void wave_draw(lv_draw_buf_t *fb)
{
    if (!s_tr.on || s_tr.tr != UI_TR_REVEAL || !fb || !s_tr.ring_on || s_tr.wave_y1 >= UI_H) return;
    int64_t t = esp_timer_get_time();
    dst_buf(fb);
    /* LVGL's CPU drawing (the dock) out to the frame before the PPA reads
     * it; the CPU then reads what the PPA wrote */
    esp_cache_msync(fb->data, fb->data_size, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE);
    int32_t y = s_tr.wave_y1;
    s_q_row = y;
    s_q_on = true;
    /* the glow over the spill, then over the dock's rows in three parts;
     * the ring follows them */
    const int32_t *sp = s_tr.spill;
    int32_t dy0 = s_tr.dock_y;
    for (int32_t k = 0; s_tr.glow_on && k < 4; k++) {
        int32_t xa = 0, xb = UI_W, ya, yb;
        if (k == 0) {
            xa = sp[0];
            xb = sp[2];
            ya = sp[1];
            yb = sp[3];
        } else {
            ya = dy0 + (UI_H - dy0) * (k - 1) / 3;
            yb = dy0 + (UI_H - dy0) * k / 3;
        }
        int32_t h = yb - ya, w = xb - xa;
        if (h <= 0 || w <= 0) continue;
        ppa_blend_oper_config_t c = {
            .in_bg = ppa_dst_in(xa, ya, w, h),
            .bg_alpha_update_mode = PPA_ALPHA_FIX_VALUE,
            .bg_alpha_fix_val = 255,
            .in_fg = {
                .buffer = s_glow[s_tr.gi],
                .pic_w = UI_W,
                .pic_h = UI_H,
                .block_w = (uint32_t)w,
                .block_h = (uint32_t)h,
                .block_offset_x = (uint32_t)xa,
                .block_offset_y = (uint32_t)ya,
                .blend_cm = PPA_BLEND_COLOR_MODE_A8,
            },
            .fg_fix_rgb_val = { .r = (UI_C_ACC >> 16) & 0xFF, .g = (UI_C_ACC >> 8) & 0xFF, .b = UI_C_ACC & 0xFF },
            .fg_alpha_update_mode = PPA_ALPHA_NO_CHANGE,
            .out = ppa_out(xa, ya),
            .user_data = (void *)(intptr_t)yb,
        };
        blend_go(&c);
    }
    ring_pipe(&s_tr.wv, y, UI_H);
    q_wait();
    s_q_on = false;
    s_tr.wave_us += esp_timer_get_time() - t;
    s_tr.wave_n++;
}

/* the wave of this frame (made the frame before, or now for the first),
 * into s_tr.wv / ring_on / glow_on / gi */
static void wave_take(int32_t v)
{
    if (!s_tr.nx_valid) {
        s_tr.nx_ring = wave_at(v, &s_tr.nx_wv);
        s_tr.nx_glow = s_tr.nx_ring && wave_map(&s_tr.nx_wv, s_tr.gi ^ 1);
    }
    s_tr.wv = s_tr.nx_wv;
    s_tr.ring_on = s_tr.nx_ring;
    s_tr.glow_on = s_tr.nx_glow;
    s_tr.gi ^= 1;
    s_tr.nx_valid = false;
}

/* the next frame's wave, while this frame's blends run: at v plus the
 * step from the frame before */
static void wave_ahead(int32_t v)
{
    int32_t step = s_tr.v_last >= 0 && v > s_tr.v_last ? v - s_tr.v_last : (int32_t)ui_ms(16);
    s_tr.v_last = v;
    s_tr.nx_ring = wave_at(v + LV_MIN(step, 100), &s_tr.nx_wv);
    s_tr.nx_glow = s_tr.nx_ring && wave_map(&s_tr.nx_wv, s_tr.gi ^ 1);
    s_tr.nx_valid = true;
}

/* the frame at v, into the target (layer_draw) */
static void reveal_frame(int32_t v)
{
    float r;
    if (!s_tr.reverse) r = REVEAL_R * ui_bezier(prog(v, 0, 620), 0.65f, 0.0f, 0.15f, 1.0f) / 1024.0f;
    else r = REVEAL_R * (1024 - ui_bezier(prog(v, 0, 420), 0.4f, 0.0f, 0.6f, 1.0f)) / 1024.0f;
    /* the same v again (a screenshot draws the frame once more): its wave
     * stays */
    bool again = s_tr.rv_n && v == s_tr.v_frame;
    s_tr.v_frame = v;
    if (s_tr.wave && !again) wave_take(v);
    int64_t t = esp_timer_get_time();
    rv_elements(v, r);
    int64_t t1 = esp_timer_get_time();
    s_tr.rv_el_us += t1 - t;
    s_tr.part.el = (uint32_t)(t1 - t);
    srm_wait();
    int64_t t2 = esp_timer_get_time();
    s_tr.part.srm = (uint32_t)(t2 - t1);
    s_q_row = 0;
    s_q_on = true;
    rv_rows(r);
    rv_runs(r, s_tr.spill[1], s_tr.spill[3], s_tr.dock_y);
    int64_t t3 = esp_timer_get_time();
    s_tr.rv_cpu_us += t3 - t2;
    s_tr.part.cpu = (uint32_t)(t3 - t2);
    /* meanwhile: the SRM engine makes the next frame's glow, the CPU draws
     * the ring behind the blends */
    if (s_tr.wave && !again) wave_ahead(v);
    if (s_tr.ring_on) ring_pipe(&s_tr.wv, 0, s_tr.wave_y1);
    q_wait();
    s_q_on = false;
    s_tr.rv_q_us += esp_timer_get_time() - t2;
    s_tr.part.q = (uint32_t)(esp_timer_get_time() - t2);
    s_tr.rv_n++;
}

static bool reveal_setup(void)
{
    if (!s_canvas) s_canvas = ui_big_buf(UI_W, UI_H, FB_CF);
    if (!s_work) s_work = ui_big_buf(UI_W, UI_H, FB_CF);
    size_t glow_size = ((size_t)UI_W * UI_H + 127) & ~(size_t)127;
    for (int i = 0; i < 2; i++) {
        if (!s_glow[i]) {
            /* zero, so nothing of it may be other than 0 */
            s_glow[i] = ui_big_raw(glow_size);
            memset(s_gbox[i], 0, sizeof(s_gbox[i]));
        }
    }
    s_glow_lo_size = (((size_t)UI_W / WAVE_F) * (UI_H / WAVE_F) + 127) & ~(size_t)127;
    if (!s_glow_lo) s_glow_lo = heap_caps_aligned_calloc(128, 1, s_glow_lo_size, MALLOC_CAP_SPIRAM);
    if (!s_rows) s_rows = heap_caps_calloc(UI_H, sizeof(rv_row_t), MALLOC_CAP_SPIRAM);
    if (!s_runs) s_runs = heap_caps_calloc(UI_H, sizeof(rv_run_t), MALLOC_CAP_SPIRAM);
    if (!s_srm_done) s_srm_done = xSemaphoreCreateBinary();
    if (!s_canvas || !s_work || !s_glow[0] || !s_glow[1] || !s_glow_lo || !s_rows || !s_runs || !s_srm_done) {
        return false;
    }
    if (!q_ready()) return false;
    static bool srm_cb;
    if (!srm_cb) {
        ppa_event_callbacks_t cbs = { .on_trans_done = srm_done_cb };
        srm_cb = ppa_client_register_event_callbacks(s_ppa_srm, &cbs) == ESP_OK;
        if (!srm_cb) return false;
    }
    if (!canvas_setup()) return false;
    /* the bare page in s_canvas (the elements go on it frame by frame),
     * the page below in s_work */
    typeof(s_dst) keep = s_dst;
    dst_buf(s_canvas);
    ppa_page(s_tr.buf_over, 0, 0, 0, 0, UI_W, UI_H, 0);
    dst_buf(s_work);
    ppa_page(s_tr.buf_under, 0, 0, 0, 0, UI_W, UI_H, 0);
    s_dst = keep;
    esp_cache_msync(s_canvas->data, s_canvas->data_size, ESP_CACHE_MSYNC_FLAG_DIR_M2C);
    esp_cache_msync(s_work->data, s_work->data_size, ESP_CACHE_MSYNC_FLAG_DIR_M2C);
    for (int32_t y = 0; y < UI_H; y++) s_rows[y].l0 = s_rows[y].l1 = 0;
    s_rw0 = s_rw1 = 0;
    s_tr.v_last = -1;
    /* a live dock: under its opaque ground nothing is composed; the wave
     * above it and its spill comes at the flush */
    dock_rows();
    if (s_tr.wave) s_tr.wave_y1 = s_tr.spill[1] < s_tr.spill[3] ? s_tr.spill[1] : s_tr.dock_y;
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

/* the queued client goes with the transition (its queue lives in
 * internal RAM); a scale-up still running is waited for */
static void reveal_free(void)
{
    srm_wait();
    q_free();
    drop_buf(&s_canvas);
    drop_buf(&s_work);
    for (int i = 0; i < 2; i++) {
        ui_big_raw_free(s_glow[i]);
        s_glow[i] = NULL;
    }
}

/* ======================================================================
 * running a transition
 * ====================================================================*/

/* ======================================================================
 * ROWS (Phone 15b): the rows of a list come in. Each row in view is an
 * ARGB image; the page is composed without them (its image with the rows
 * transparent), the rows above it. Within a PUSH push_apply draws them
 * on the page that comes; after any transition (or by ui_nav_rows_play)
 * a composition of its own (UI_TR_ROWS) goes on with them. Then the page
 * is not hidden but transparent: LVGL does not draw it, a touch reaches
 * it (the layer takes none), and the press ends the rows.
 * ====================================================================*/

#define ROWS_MAX        12
#define ROW_DX          60      /* px they come from, right and left */
#define ROW_STAGGER     40
#define ROW_FADE        200
#define ROW_WAY         400     /* no row longer on its way (60 px: < 1 px left) */
#define ROW_IN_PUSH     200     /* in a push or the menu's close they start this far in */

static struct {
    bool on;
    ui_page_t *page;
    el_t el[ROWS_MAX];
    lv_obj_t *obj[ROWS_MAX];
    int n;
    int64_t t0;                 /* the first row's start (us) */
    bool hooked;                /* the press hook on the input devices */
    lv_draw_buf_t *bare;        /* the page without its rows and dock, when the
                                 * transition's image of it has the dock */
    int32_t cx0, cx1;           /* the rows stay within this (a card's width) */
    uint32_t snap_us;           /* taking their images */
} s_lr;

static void rows_free(void)
{
    for (int i = 0; i < s_lr.n; i++) drop_buf(&s_lr.el[i].buf);
    drop_buf(&s_lr.bare);
    s_lr.n = 0;
    s_lr.on = false;
    s_lr.page = NULL;
}

/* the rows of box in view as images, cut to the view; they stay
 * transparent until rows_unbare, so a snapshot of the page is bare */
static void rows_snap(ui_page_t *p, lv_obj_t *box)
{
    rows_free();
    if (!p || !box) return;
    int64_t t_in = esp_timer_get_time();
    bool hidden = lv_obj_is_hidden(p->root);
    lv_obj_set_hidden(p->root, false);
    lv_obj_update_layout(p->root);
    lv_area_t v;
    lv_obj_get_coords(box, &v);
    /* rows of a card stay in it; others may cross the page's margin */
    bool card = lv_obj_get_style_bg_opa(box, LV_PART_MAIN) > LV_OPA_TRANSP;
    s_lr.cx0 = card ? LV_MAX(v.x1, 0) : 0;
    s_lr.cx1 = card ? LV_MIN(v.x2 + 1, UI_W) : UI_W;
    v.y1 = LV_MAX(v.y1, 0);
    v.y2 = LV_MIN(v.y2, UI_H - 1);
    uint32_t n = lv_obj_get_child_count(box);
    for (uint32_t i = 0; i < n && s_lr.n < ROWS_MAX; i++) {
        lv_obj_t *c = lv_obj_get_child(box, (int32_t)i);
        if (lv_obj_is_hidden(c)) continue;
        lv_area_t a;
        lv_obj_get_coords(c, &a);
        if (a.y2 < v.y1 || a.y1 > v.y2) continue;
        el_t *el = &s_lr.el[s_lr.n];
        memset(el, 0, sizeof(*el));
        if (!snap_el(c, el)) continue;
        if (el->y < v.y1) {
            int32_t d = v.y1 - el->y;
            el->sy += d;
            el->y += d;
            el->h -= d;
        }
        if (el->y + el->h > v.y2 + 1) el->h = v.y2 + 1 - el->y;
        if (el->h <= 0) {
            drop_buf(&el->buf);
            continue;
        }
        el->delay = (uint16_t)(s_lr.n * ROW_STAGGER);
        el->kind = (uint8_t)(s_lr.n & 1);         /* 0 from the right, 1 from the left */
        s_lr.obj[s_lr.n++] = c;
    }
    for (int i = 0; i < s_lr.n; i++) lv_obj_set_style_opa(s_lr.obj[i], LV_OPA_TRANSP, 0);
    lv_obj_set_hidden(p->root, hidden);
    s_lr.page = p;
    s_lr.on = s_lr.n > 0;
    s_lr.snap_us = (uint32_t)(esp_timer_get_time() - t_in);
}

static void rows_unbare(void)
{
    for (int i = 0; i < s_lr.n; i++) lv_obj_remove_local_style_prop(s_lr.obj[i], LV_STYLE_OPA, 0);
}

static lv_draw_buf_t *snap(ui_page_t *p, bool with_dock, bool bare, bool no_plate);

/* Before rows_unbare, when the transition draws p with the dock on it:
 * the live dock is above the rows' own composition, so that one takes an
 * image of p without it (not the dock's glow twice) */
static void rows_bare_snap(ui_page_t *p, bool dock_in_image)
{
    if (s_lr.on && s_lr.page == p && dock_in_image) s_lr.bare = snap(p, false, false, false);
}

static int64_t rows_end_us(void)
{
    return s_lr.t0 + (int64_t)ui_ms((uint32_t)((s_lr.n - 1) * ROW_STAGGER + ROW_WAY)) * 1000;
}

/* the rows on their page at (px, py), the page at opacity page_opa
 * (0..255); a row does not leave its page's width (its card's) */
static void rows_draw(int32_t px, int32_t py, uint32_t page_opa)
{
    if (!s_lr.on || !page_opa) return;
    int32_t t = (int32_t)((esp_timer_get_time() - s_lr.t0) / 1000);
    for (int i = 0; i < s_lr.n; i++) {
        el_t *el = &s_lr.el[i];
        int32_t tt = t - (int32_t)ui_ms(el->delay);
        if (tt <= 0) continue;
        int32_t r = tt >= (int32_t)ui_ms(ROW_WAY) ? 1024 : ui_spring_at(UI_SPRING_ITEM, tt);
        int32_t dx = (el->kind ? -ROW_DX : ROW_DX) * (1024 - r) / 1024;
        uint32_t a = (uint32_t)(255 * EASE(prog(t, el->delay, ROW_FADE)) / 1024) * page_opa / 255;
        int32_t x = px + el->x + dx, sx = el->sx, w = el->w;
        int32_t x0 = px + s_lr.cx0, x1 = px + s_lr.cx1;
        if (x < x0) {
            sx += x0 - x;
            w -= x0 - x;
            x = x0;
        }
        if (x + w > x1) w = x1 - x;
        if (a && w > 0) ppa_argb_blk(el->buf, sx, el->sy, w, el->h, x, py + el->y, a);
    }
}

static void rows_stop(void);
static void tr_free(void);

/* at once, not later: what the press does (a new list, rows_play) comes
 * after it */
static void rows_press(lv_event_t *e)
{
    (void)e;
    rows_stop();
}

static void rows_hook(bool on)
{
    if (on == s_lr.hooked) return;
    s_lr.hooked = on;
    for (lv_indev_t *i = lv_indev_get_next(NULL); i; i = lv_indev_get_next(i)) {
        if (on) lv_indev_add_event_cb(i, rows_press, LV_EVENT_PRESSED, NULL);
        else lv_indev_remove_event_cb_with_user_data(i, rows_press, NULL);
    }
}

static void rows_stop(void)
{
    if (s_tr.on && s_tr.tr == UI_TR_ROWS) {
        lv_anim_delete(&s_tr, NULL);
        tr_free();
        s_tr.on = false;
        render_full(false);
    }
    if (s_lr.page) {
        lv_obj_remove_local_style_prop(s_lr.page->root, LV_STYLE_OPA, 0);
        lv_obj_invalidate(s_lr.page->root);
    }
    rows_hook(false);
    rows_free();
}

/* a page is freed: its rows go with it */
static void rows_page_gone(ui_page_t *p)
{
    if (s_lr.page == p) rows_stop();
}

static void tr_exec(lv_anim_t *a, int32_t v);

static void rows_done(lv_anim_t *a)
{
    (void)a;
    uint32_t ms = (uint32_t)((esp_timer_get_time() - s_tr.t0) / 1000);
    s_last_frames = ui_fps_frames() - s_tr.frames0;
    s_last_ms = ms;
    ESP_LOGI(TAG, "rows: %d in (images %lu us), %lu frames in %lu ms (%lu fps), composing %lu us per frame (max %lu), "
             "longest gap between frames %lu us, %lu later than 20 ms",
             s_lr.n, (unsigned long)s_lr.snap_us,
             (unsigned long)s_last_frames, (unsigned long)ms, (unsigned long)(ms ? s_last_frames * 1000 / ms : 0),
             (unsigned long)(s_tr.comp_n ? s_tr.comp_us / s_tr.comp_n : 0), (unsigned long)s_tr.comp_max,
             (unsigned long)s_tr.gap_max, (unsigned long)s_tr.late);
    rows_stop();
}

/* the rows' own composition, over bare (taken), the page shown */
static void rows_go(lv_draw_buf_t *bare)
{
    ui_page_t *p = s_lr.page;
    int64_t now = esp_timer_get_time();
    int64_t end = rows_end_us();
    if (!bare || !p || !s_lr.on || end <= now || !ppa_ready()) {
        drop_buf(&bare);
        rows_free();
        return;
    }
    memset(&s_tr, 0, sizeof(s_tr));
    s_tr.tr = UI_TR_ROWS;
    s_tr.show = p;
    s_tr.buf_under = bare;
    s_tr.layer = ui_box(s_screen);
    lv_obj_set_size(s_tr.layer, UI_W, UI_H);
    lv_obj_set_clickable(s_tr.layer, false);
    canvas_setup();
    lv_obj_set_style_opa(p->root, LV_OPA_TRANSP, 0);
    ui_go_front();
    s_tr.on = true;
    render_full(true);
    rows_hook(true);
    s_tr.total = (uint32_t)((end - now) / 1000);
    tr_exec(NULL, 0);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, &s_tr);
    lv_anim_set_values(&a, 0, (int32_t)s_tr.total);
    lv_anim_set_duration(&a, s_tr.total);
    lv_anim_set_custom_exec_cb(&a, tr_exec);
    lv_anim_set_path_cb(&a, lv_anim_path_linear);
    lv_anim_set_completed_cb(&a, rows_done);
    s_tr.frames0 = ui_fps_frames();
    s_tr.t0 = now;
    lv_anim_start(&a);
}

static void rows_frame(void)
{
    ppa_page(s_tr.buf_under, 0, 0, 0, 0, UI_W, UI_H, 0);
    rows_draw(0, 0, 255);
}

bool ui_nav_rows_running(const ui_page_t *p)
{
    return p && s_lr.on && s_lr.page == p;
}

void ui_nav_rows(ui_page_t *p, lv_obj_t *box)
{
    if (p) p->rows_box = box;
}

static void tr_exec(lv_anim_t *a, int32_t v)
{
    (void)a;
    int64_t t = esp_timer_get_time();
    s_tr.v = v;
    canvas_shown();
    uint32_t us = (uint32_t)(esp_timer_get_time() - t);
    s_tr.exec_us += us;
    s_tr.exec_n++;
    if (us > s_tr.exec_max) s_tr.exec_max = us;
}

/* the frame at s_tr.v, into the target (layer_draw) */
static void tr_compose(int32_t v)
{
    switch (s_tr.tr) {
    case UI_TR_PUSH:
        push_apply(v);
        break;
    case UI_TR_STAGE:
    case UI_TR_BOARD:
        stage_apply(v);
        break;
    case UI_TR_REVEAL:
        reveal_frame(v);
        break;
    case UI_TR_ROWS:
        rows_frame();
        break;
    case UI_TR_FADE:
        fade_apply(v);
        break;
    case UI_TR_SLIDE:
        slide_apply(v);
        break;
    case UI_TR_COVER:
        cover_apply(v);
        break;
    case UI_TR_OPEN:
        /* only the screen itself, not a screenshot's part of it */
        if (s_dst.w == UI_W && s_dst.h == UI_H) {
            /* its own time: the tests' slow motion stretches the transition */
            ui_opening_frame(s_dst.buf, s_dst.stride, (int32_t)((int64_t)v * ui_opening_ms() / LV_MAX(s_tr.total, 1u)));
        }
        break;
    default:
        break;
    }
}

static void open_release(void);

static void tr_free(void)
{
    if (s_tr.tr == UI_TR_SLIDE) slide_release();
    if (s_tr.tr == UI_TR_OPEN) open_release();
    if (s_tr.layer) lv_obj_delete(s_tr.layer);
    s_tr.layer = NULL;
    if (s_tr.wipe) {
        wipe_buf(s_tr.buf_under);
        wipe_buf(s_tr.buf_over);
    }
    drop_buf(&s_tr.buf_under);
    drop_buf(&s_tr.buf_over);
    drop_buf(&s_tr.buf_plate);
    handles_free();
    drop_buf(&s_tr.buf_plabel);
    for (int i = 0; i < s_tr.n_el; i++) {
        drop_buf(&s_tr.el[i].buf);
        drop_buf(&s_tr.el[i].sbuf);
        drop_buf(&s_tr.el[i].body);
    }
    s_tr.n_el = 0;
    reveal_free();
    shadow_drop();
}

static void show_page(ui_page_t *show)
{
    for (int i = 0; i < s_depth; i++) lv_obj_set_hidden(s_stack[i]->root, true);
    if (s_hold) {
        ui_go_set_mode(UI_GO_OFF);
        return;
    }
    ui_page_t *top = ui_nav_top();
    ui_go_set_mode(go_of(top));
    ui_go_set_open(top && top->def->go_open);
    ui_go_set_look(top ? top->go_look : UI_GO_LOOK_REST);
    ui_go_front();
    if (show) {
        lv_obj_set_hidden(show->root, false);
        p4_broker_before_show(NULL);        /* Phone 19w: what shows now (the page, the dock), before LVGL draws it */
        if (show->def->shown) show->def->shown(show);
    }
}

static void tr_done(lv_anim_t *a)
{
    (void)a;
    uint32_t ms = (uint32_t)((esp_timer_get_time() - s_tr.t0) / 1000);
    s_last_frames = ui_fps_frames() - s_tr.frames0;
    s_last_ms = ms;
    static const char *const name[] = { "none", "push", "stage", "reveal", "rows", "fade", "slide", "cover", "board", "open" };
    ESP_LOGI(TAG, "transition %s%s: %lu frames in %lu ms (%lu fps)", name[s_tr.tr], s_tr.reverse ? " back" : "",  // log-ok: fixed transition name, no user data
             (unsigned long)s_last_frames, (unsigned long)ms,
             (unsigned long)(ms ? s_last_frames * 1000 / ms : 0));
    ESP_LOGI(TAG, "  per frame: own work %lu us (max %lu), composing %lu us (max %lu), drawing %lu us "
             "(max %lu) of which %lu us waiting for the panel",
             (unsigned long)(s_tr.exec_n ? s_tr.exec_us / s_tr.exec_n : 0), (unsigned long)s_tr.exec_max,
             (unsigned long)(s_tr.comp_n ? s_tr.comp_us / s_tr.comp_n : 0), (unsigned long)s_tr.comp_max,
             (unsigned long)(s_tr.draw_n ? s_tr.draw_us / s_tr.draw_n : 0), (unsigned long)s_tr.draw_max,
             (unsigned long)(s_tr.draw_n ? s_tr.wait_us / s_tr.draw_n : 0));
    ESP_LOGI(TAG, "  first frame on the panel %lu us after the trigger, longest gap between frames %lu us, "
             "%lu later than 20 ms", (unsigned long)s_tr.first_us, (unsigned long)s_tr.gap_max, (unsigned long)s_tr.late);
    if (s_tr.comp_n) {
        ESP_LOGI(TAG, "  before composing %lu us, cache sync %lu us, after composing until the flush %lu us "
                 "(of which %lu us waiting for the PPA), %lu PPA operations",
                 (unsigned long)(s_tr.pre_us / s_tr.comp_n), (unsigned long)(s_tr.sync_us / s_tr.comp_n),
                 (unsigned long)(s_tr.post_us / s_tr.comp_n), (unsigned long)(s_tr.flush_q_us / s_tr.comp_n),
                 (unsigned long)(s_tr.ppa_n / s_tr.comp_n));
    }
    if (s_tr.rv_n) {
        ESP_LOGI(TAG, "  circle: elements %lu us, edge band %lu us (%lu px), band and blends %lu us",
                 (unsigned long)(s_tr.rv_el_us / s_tr.rv_n), (unsigned long)(s_tr.rv_cpu_us / s_tr.rv_n),
                 (unsigned long)(s_tr.rv_px / s_tr.rv_n), (unsigned long)(s_tr.rv_q_us / s_tr.rv_n));
        ESP_LOGI(TAG, "  wave: glow map %lu us, waiting for its scale-up %lu us, ring %lu us, at the flush %lu us "
                 "(%lu frames)",
                 (unsigned long)(s_tr.wave_map_us / s_tr.rv_n), (unsigned long)(s_tr.wave_srm_us / s_tr.rv_n),
                 (unsigned long)(s_tr.wave_ring_us / s_tr.rv_n),
                 (unsigned long)(s_tr.wave_n ? s_tr.wave_us / s_tr.wave_n : 0), (unsigned long)s_tr.wave_n);
    }
    if (s_tr.msg_n || s_tr.tr == UI_TR_PUSH) {
        ESP_LOGI(TAG, "  messages: %lu scaled (%lu px each), scaling %lu us per frame, waiting for the PPA %lu us",
                 (unsigned long)s_tr.msg_n, (unsigned long)(s_tr.msg_n ? s_tr.msg_px / s_tr.msg_n : 0),
                 (unsigned long)(s_tr.comp_n ? s_tr.msg_us / s_tr.comp_n : 0),
                 (unsigned long)(s_tr.comp_n ? s_tr.msg_wait_us / s_tr.comp_n : 0));
    }
    for (int i = 0; i < 4; i++) {
        if (!s_tr.slow[i].us) continue;
        ESP_LOGI(TAG, "  slow frame at %ld ms: %lu us (elements %lu, band %lu, waiting for the glow %lu, band and blends %lu)",
                 (long)s_tr.slow[i].v, (unsigned long)s_tr.slow[i].us, (unsigned long)s_tr.slow[i].el,
                 (unsigned long)s_tr.slow[i].cpu, (unsigned long)s_tr.slow[i].srm, (unsigned long)s_tr.slow[i].q);
    }
    if (s_tr.tr == UI_TR_SLIDE) chk_report();
    if (s_tr.tr == UI_TR_SLIDE) slide_els_report();
    still_end();
    void (*done)(void) = s_tr.done;
    /* rows still to come: the shown page's image (without them) goes on */
    lv_draw_buf_t *bare = NULL;
    if (s_lr.on && s_lr.page == s_tr.show) {
        lv_draw_buf_t **b = s_lr.bare ? &s_lr.bare : s_tr.reverse ? &s_tr.buf_under : &s_tr.buf_over;
        bare = *b;
        *b = NULL;
    }
    ui_page_t *show = s_tr.show;
    /* back from a page without a dock: the dock's handles slide in, from
     * where the push had them (or from the start) */
    bool handles = s_tr.reverse && !s_tr.dock_live && has_dock(show);
    int32_t handles_t = s_hd.on ? (int32_t)ms - (int32_t)ui_ms(HANDLES_AT_MS) : 0;
    tr_free();
    s_tr.on = false;
    render_full(false);
    show_page(show);
    if (bare) rows_go(bare);
    else rows_free();
    if (handles) ui_dockbar_slide_in(handles_t);    /* the dock is above the rows */
    if (done) done();
}

static bool tr_go(ui_page_t *under, ui_page_t *over, ui_page_t *show, int32_t ox, int32_t oy, int snap_ms);
static int s_dbg_el, s_dbg_un, s_dbg_ov;        /* Phone 24a: where the snapshots' time goes (ms) */

/* under: the page that stays below; over: the page that moves or opens
 * (the new page when opening, the leaving page when closing). */
static bool tr_start(ui_tr_t tr, bool reverse, ui_page_t *under, ui_page_t *over, ui_page_t *show,
                     int32_t ox, int32_t oy)
{
    for (int i = 0; i < s_depth; i++) lv_obj_set_hidden(s_stack[i]->root, true);
    if (s_hold || tr == UI_TR_NONE || !under || !over) return false;
    int64_t t_snap = esp_timer_get_time();
    bool mirror = tr == UI_TR_PUSH_LEFT;
    if (mirror) tr = UI_TR_PUSH;
    ui_dockbar_settle();                /* the handles at rest in the pictures */
    memset(&s_tr, 0, sizeof(s_tr));
    s_tr.trig = t_snap;
    s_tr.tr = tr;
    s_tr.mirror = mirror;
    s_tr.reverse = reverse;
    s_tr.show = show;
    s_tr.dock_live = has_dock(under) && has_dock(over);
    /* a push or cover opens bare only to a page whose elements come in */
    bool bare = (tr != UI_TR_PUSH && tr != UI_TR_COVER) || (!reverse && over->n_rise > 0);
    /* the page whose elements rise in (opening) or sink (closing) */
    snap_elements(bare ? over : NULL);
    int64_t t_el = esp_timer_get_time();
    /* PUSH between two pages with a plate: the plate stays (push_plate) */
    bool plates = tr == UI_TR_PUSH && under->plate && over->plate && plate_y(under) == plate_y(over);
    /* the list of the page shown comes in row by row: its image without them */
    if (show && show->rows_box) rows_snap(show, show->rows_box);
    s_tr.buf_under = snap(under, has_dock(under) && !s_tr.dock_live, false, plates);
    int64_t t_un = esp_timer_get_time();
    s_tr.buf_over = snap(over, has_dock(over) && !s_tr.dock_live, bare, plates);
    int64_t t_ov = esp_timer_get_time();
    s_dbg_el = (int)((t_el - t_snap) / 1000);
    s_dbg_un = (int)((t_un - t_el) / 1000);
    s_dbg_ov = (int)((t_ov - t_un) / 1000);
    rows_bare_snap(show, has_dock(show) && !s_tr.dock_live);
    rows_unbare();
    if (tr == UI_TR_PUSH && reverse && !s_tr.dock_live &&
        (go_of(show) == UI_GO_HOME || go_of(show) == UI_GO_CHAT)) {
        handles_snap();
    }
    if (!s_tr.buf_under || !s_tr.buf_over) {
        ESP_LOGW(TAG, "snapshot failed: no transition");
        tr_free();
        return false;
    }
    int snap_ms = (int)((esp_timer_get_time() - t_snap) / 1000);
    return tr_go(under, over, show, ox, oy, snap_ms);
}

/* ======================================================================
 * FADE (Phone 17): the accent colour changes. buf_under is the screen in
 * the new colours, buf_over the old one, which fades out above it.
 * ====================================================================*/

#define FADE_MS     400

/* the new picture with the old one over it at opacity opa, in one blend
 * (both RGB888 screen images; the old one at a fixed alpha) */
static void fade_blend(const lv_draw_buf_t *now, const lv_draw_buf_t *old, uint32_t opa)
{
    int32_t x = 0, y = 0, sx = 0, sy = 0, w = UI_W, h = UI_H;
    if (!ppa_clip(&x, &y, &sx, &sy, &w, &h)) return;
    ppa_blend_oper_config_t c = {
        .in_bg = {
            .buffer = now->data,
            .pic_w = now->header.stride / FB_PX,
            .pic_h = now->header.h,
            .block_w = (uint32_t)w,
            .block_h = (uint32_t)h,
            .block_offset_x = (uint32_t)sx,
            .block_offset_y = (uint32_t)sy,
            .blend_cm = FB_PPA,
        },
        .bg_alpha_update_mode = PPA_ALPHA_FIX_VALUE,
        .bg_alpha_fix_val = 255,
        .in_fg = {
            .buffer = old->data,
            .pic_w = old->header.stride / FB_PX,
            .pic_h = old->header.h,
            .block_w = (uint32_t)w,
            .block_h = (uint32_t)h,
            .block_offset_x = (uint32_t)sx,
            .block_offset_y = (uint32_t)sy,
            .blend_cm = FB_PPA,
        },
        .fg_alpha_update_mode = PPA_ALPHA_FIX_VALUE,
        .fg_alpha_fix_val = LV_MIN(opa, 255u),
        .out = ppa_out(x, y),
    };
    blend_go(&c);
}

static void fade_apply(int32_t v)
{
    int32_t k = EASE(prog(v, 0, FADE_MS));
    uint32_t opa = (uint32_t)LV_CLAMP(0, 255 - (k * 255 + 512) / 1024, 255);
    if (opa) fade_blend(s_tr.buf_under, s_tr.buf_over, opa);
    else ppa_page(s_tr.buf_under, 0, 0, 0, 0, UI_W, UI_H, 0);
}

static void fade_end(void *u)
{
    (void)u;
    if (s_tr.on && s_tr.tr == UI_TR_FADE) tr_done(NULL);
}

static void fade_press(lv_event_t *e)
{
    (void)e;
    /* a press ends the fade at once (tr_done deletes the layer that has
     * the press: after this event) */
    if (s_tr.on && s_tr.tr == UI_TR_FADE && lv_anim_delete(&s_tr, NULL)) lv_async_call(fade_end, NULL);
}

static bool fade_setup(void)
{
    s_tr.total = ui_ms(FADE_MS);
    lv_obj_add_event_cb(s_tr.layer, fade_press, LV_EVENT_PRESSED, NULL);
    return canvas_setup();
}

/* ======================================================================
 * OPEN (Phone 37): the grand opening of the calculator (ui_opening.h).
 * The page is live under it, transparent: a press ends it at once and
 * reaches what it hit.
 * ====================================================================*/

static const ui_open_part_t *s_open_parts;      /* ui_nav_unlock_open */
static int s_open_n;
static bool s_open_hooked, s_open_clickable;

/* at once, not later: what the press does comes after it */
static void open_press(lv_event_t *e)
{
    (void)e;
    if (!s_tr.on || s_tr.tr != UI_TR_OPEN) return;
    lv_anim_delete(&s_tr, NULL);
    tr_done(NULL);
}

static void open_hook(bool on)
{
    if (on == s_open_hooked) return;
    s_open_hooked = on;
    for (lv_indev_t *i = lv_indev_get_next(NULL); i; i = lv_indev_get_next(i)) {
        if (on) lv_indev_add_event_cb(i, open_press, LV_EVENT_PRESSED, NULL);
        else lv_indev_remove_event_cb_with_user_data(i, open_press, NULL);
    }
}

static void open_release(void)
{
    open_hook(false);
    ui_opening_end();
    if (s_tr.show) {
        lv_obj_remove_local_style_prop(s_tr.show->root, LV_STYLE_OPA, 0);
        lv_obj_set_clickable(s_tr.show->root, s_open_clickable);
    }
}

static bool open_setup(void)
{
    if (!s_open_parts || !ui_opening_begin(s_tr.buf_under, s_tr.buf_over, s_open_parts, s_open_n)) return false;
    s_tr.total = ui_ms(ui_opening_ms());
    lv_obj_set_clickable(s_tr.layer, false);
    lv_obj_set_style_opa(s_tr.show->root, LV_OPA_TRANSP, 0);
    lv_obj_set_hidden(s_tr.show->root, false);
    /* a press beside everything counts too */
    s_open_clickable = lv_obj_is_clickable(s_tr.show->root);
    lv_obj_set_clickable(s_tr.show->root, true);
    open_hook(true);
    return canvas_setup();
}

/* ======================================================================
 * SLIDE (Phone 17): bands of a page's two pictures move, its new
 * elements rise in. The page itself is live under the composition, laid
 * out in its new state and transparent (as under the rows): a press ends
 * the slide at once and reaches what it hit.
 * ====================================================================*/

#define SLIDE_E(t)  ui_bezier((t), 0.22f, 0.72f, 0.25f, 1.0f)
#define SHEET_E(t)  ui_bezier((t), 0.0f, 0.0f, 0.58f, 1.0f)        /* ease-out */
#define TILE_DY     9
#define TILE_MS     400
/* a sheet's elements (ui_nav_sheet) */
#define EL_SHEET_IN     100     /* the panel rises from below the screen */
#define EL_SHEET_OUT    101     /* it goes down */
#define EL_SHEET_ROW    102     /* a part from the right (delay: its stagger) */
#define EL_SHEET_ROW_L  103     /* from the left */
#define EL_SHEET_FADE_IN  104   /* Phone 24b: a layer that stays where it is and fades in with the dim */
#define EL_SHEET_FADE_OUT 105   /* and out */

static struct {
    ui_band_t band[UI_BAND_MAX];
    int n;
    uint32_t ms;
    ui_page_t *page;
    bool hooked;
    bool q;                     /* queued blends: the CPU scales messages meanwhile */
    bool dock_back;             /* a sheet went: the page's dock shows when it ends */
    lv_draw_buf_t *lay;         /* the layer as it was (ARGB), at (lay_x, lay_y) */
    int32_t lay_x, lay_y;
    uint32_t t_old, t_change, t_new, t_els;     /* us to the first frame, by step */
    /* Phone 22a: elements whose pictures are taken while the slide runs
     * (by s_tr.el index), how many, how many only when due, the frame of
     * the last one taken */
    lv_obj_t *wait[UI_RISE_MAX];
    int n_wait, n_late, n_later;
    uint32_t take_frame;
    /* Phone 22a: what LVGL draws live over each frame (ui_nav_slide_live)
     * and the progress of the .fade band it goes with */
    ui_slide_live_cb_t live;
    int32_t live_k;
} s_sl;

static ui_slide_live_cb_t s_live_next;     /* ui_nav_slide_live */

void ui_nav_slide_live(ui_slide_live_cb_t cb)
{
    s_live_next = cb;
}

/* the frame is composed (the PPA done with it): the live part over it */
static void slide_live_draw(lv_layer_t *l)
{
    if (s_tr.tr == UI_TR_SLIDE && s_sl.live) s_sl.live(l, s_sl.live_k);
}

/* rows [sy, sy + h) of the new picture over the same rows of the old one at
 * opa, into the frame at y (one blend) */
static void ppa_cross(int32_t y, int32_t sy, int32_t sny, int32_t h, uint32_t opa)
{
    int32_t x = 0, sx = 0, w = UI_W;
    h = LV_MIN(h, (int32_t)s_tr.buf_under->header.h - sy);
    h = LV_MIN(h, (int32_t)s_tr.buf_over->header.h - sny);
    int32_t sy0 = sy;
    if (!ppa_clip(&x, &y, &sx, &sy, &w, &h)) return;
    sny += sy - sy0;                    /* the rows the clip cut off the top */
    if (sny < 0) return;
    const lv_draw_buf_t *o = s_tr.buf_under, *n = s_tr.buf_over;
    ppa_blend_oper_config_t c = {
        .in_bg = {
            .buffer = o->data,
            .pic_w = o->header.stride / FB_PX,
            .pic_h = o->header.h,
            .block_w = (uint32_t)w,
            .block_h = (uint32_t)h,
            .block_offset_x = (uint32_t)sx,
            .block_offset_y = (uint32_t)sy,
            .blend_cm = FB_PPA,
        },
        .bg_alpha_update_mode = PPA_ALPHA_FIX_VALUE,
        .bg_alpha_fix_val = 255,
        .in_fg = {
            .buffer = n->data,
            .pic_w = n->header.stride / FB_PX,
            .pic_h = n->header.h,
            .block_w = (uint32_t)w,
            .block_h = (uint32_t)h,
            .block_offset_x = (uint32_t)sx,
            .block_offset_y = (uint32_t)sny,
            .blend_cm = FB_PPA,
        },
        .fg_alpha_update_mode = PPA_ALPHA_FIX_VALUE,
        .fg_alpha_fix_val = LV_MIN(opa, 255u),
        .out = ppa_out(x, y),
    };
    blend_go(&c);
}

/* Phone 22a: an element rising from EL_LATER_MS on into the slide is not
 * needed for its first frames: its picture is taken in one of them, when
 * LVGL has drawn the frame and the PPA still composes it (FLUSH_START), one
 * every second frame, the one needed soonest first, at once when it is due
 * within two frames; so the first frame comes that much sooner */
#define EL_LATER_MS 100

static void wait_gone(lv_event_t *e)
{
    lv_obj_t **slot = lv_event_get_user_data(e);
    if (*slot) {
        *slot = NULL;
        s_sl.n_wait--;
    }
}

static bool snap_el(lv_obj_t *obj, el_t *el);

static void slide_els_take(int32_t v)
{
    if (s_tr.tr != UI_TR_SLIDE || s_sl.n_wait <= 0 || !s_sl.page) return;
    uint32_t f = ui_fps_frames();
    for (int i = 0; i < s_tr.n_el && s_sl.n_wait > 0; i++) {
        lv_obj_t *o = s_sl.wait[i];
        if (!o) continue;
        el_t *el = &s_tr.el[i];
        bool due = v + 34 >= (int32_t)ui_ms(el->delay);
        if (!due && f < s_sl.take_frame + 2) return;
        /* the page shows for the picture only (nothing is drawn meanwhile) */
        lv_display_t *d = lv_display_get_default();
        lv_display_enable_invalidation(d, false);
        lv_obj_remove_local_style_prop(s_sl.page->root, LV_STYLE_OPA, 0);
        if (!snap_el(o, el)) el->buf = NULL;
        lv_obj_set_style_opa(s_sl.page->root, LV_OPA_TRANSP, 0);
        lv_display_enable_invalidation(d, true);
        lv_obj_remove_event_cb_with_user_data(o, wait_gone, &s_sl.wait[i]);
        s_sl.wait[i] = NULL;
        s_sl.n_wait--;
        s_sl.n_later++;
        s_sl.take_frame = f;
        if (due) s_sl.n_late++;
        else return;
    }
}

static void slide_els_report(void)
{
    if (s_sl.n_later)
        ESP_LOGI(TAG, "  elements taken while it ran: %d (%d only when due)", s_sl.n_later, s_sl.n_late);  // log-ok: counts
}

/* the slide ends: elements still waiting are forgotten */
static void slide_els_forget(void)
{
    for (int i = 0; i < UI_RISE_MAX; i++) {
        if (s_sl.wait[i]) lv_obj_remove_event_cb_with_user_data(s_sl.wait[i], wait_gone, &s_sl.wait[i]);
        s_sl.wait[i] = NULL;
    }
    s_sl.n_wait = 0;
    s_sl.n_later = s_sl.n_late = 0;
}

static lv_obj_t *s_lay_next;    /* ui_nav_slide_layer */
static bool s_lay_off;          /* test: the layer's bands copy the old picture */

void ui_nav_slide_layer(lv_obj_t *obj)
{
    s_lay_next = obj;
}

void ui_nav_layer_use(bool on)
{
    s_lay_off = !on;
    ESP_LOGI(TAG, "slide layer: %s", on ? "the rows over the background" : "off, the old picture moves (test)");
}

/* ---- test builds: each frame of a slide with a layer against the picture
 * before it (addendum 3: the background must not move) ---- */
static struct {
    bool on, active;
    lv_area_t el[UI_SLIDE_EL_MAX];      /* the elements' paths */
    int n_el;
    uint32_t frames, bad_frames, bad_max, checked_min, checked_max;
    uint64_t bad_sum;
    int32_t after_bad;                  /* the page as it is after (-1: not compared) */
    lv_area_t bad_box;                  /* where differing pixels were (the last compare) */
    uint32_t after_checked;
} s_chk;

void ui_nav_check_frames(bool on)
{
    s_chk.on = on;
    ESP_LOGI(TAG, "frame check: %s", on ? "on" : "off");
}

/* the layer bands' offsets at v (Phone 18s: several, each its own) */
#define CHK_BANDS UI_BAND_MAX
typedef struct {
    int n;
    int32_t clip0, clip1;
    int32_t y0[CHK_BANDS], y1[CHK_BANDS], dy[CHK_BANDS];
} chk_bands_t;

/* pixels outside the rows and the elements that differ from the picture
 * before (s_tr.buf_under); the frame fb (stride, its (0, 0) at the
 * screen's (ox, oy)): a pixel is a row's where the layer had one (where
 * it was) or where a layer band's rows are now (its dy) */
static uint32_t chk_compare(const uint8_t *fb, uint32_t stride, uint32_t fh, int32_t ox, int32_t oy,
                            const chk_bands_t *cb, uint32_t *checked)
{
    const lv_draw_buf_t *ref = s_tr.buf_under, *lay = s_sl.lay;
    uint32_t bad = 0, n = 0;
    int32_t lw = (int32_t)lay->header.w, lh = (int32_t)lay->header.h;
    for (int32_t y = cb->clip0; y < cb->clip1; y++) {
        if (y < oy || y >= oy + (int32_t)fh) continue;
        const uint8_t *r = ref->data + (size_t)y * ref->header.stride;
        const uint8_t *f = fb + (size_t)(y - oy) * stride;
        int32_t ya = y - s_sl.lay_y;
        const uint8_t *la = ya >= 0 && ya < lh ? lay->data + (size_t)ya * lay->header.stride : NULL;
        const uint8_t *lb[CHK_BANDS];
        for (int i = 0; i < cb->n; i++) {
            int32_t src = y - cb->dy[i];
            int32_t yb = src - s_sl.lay_y;
            lb[i] = src >= cb->y0[i] && src < cb->y1[i] && yb >= 0 && yb < lh ? lay->data + (size_t)yb * lay->header.stride
                                                                             : NULL;
        }
        for (int32_t x = 0; x < UI_W; x++) {
            int32_t lx = x - s_sl.lay_x;
            bool in = lx >= 0 && lx < lw;
            if (in && la && la[lx * 4 + 3]) continue;      /* a row where it was */
            bool now = false;
            for (int i = 0; in && i < cb->n && !now; i++) now = lb[i] && lb[i][lx * 4 + 3];
            if (now) continue;                              /* where it is now */
            bool el = false;
            for (int i = 0; i < s_chk.n_el && !el; i++) {
                const lv_area_t *a = &s_chk.el[i];
                el = x >= a->x1 && x <= a->x2 && y >= a->y1 && y <= a->y2;
            }
            if (el) continue;
            n++;
            const uint8_t *fp = f + (x - ox) * FB_PX, *rp = r + x * FB_PX;
            if (fp[0] != rp[0] || fp[1] != rp[1] || fp[2] != rp[2]) {
                if (!bad) s_chk.bad_box = (lv_area_t){ x, y, x, y };
                s_chk.bad_box.x1 = LV_MIN(s_chk.bad_box.x1, x);
                s_chk.bad_box.x2 = LV_MAX(s_chk.bad_box.x2, x);
                s_chk.bad_box.y2 = y;
                bad++;
            }
        }
    }
    *checked = n;
    return bad;
}

/* a band's progress at v ms (1024 = there) */
static int32_t band_k(const ui_band_t *b, int32_t v)
{
    switch (b->curve) {
    case UI_BAND_MSG: return ui_spring_at(UI_SPRING_MSG, v);
    case UI_BAND_OUT: return SHEET_E(prog(v, 0, (int32_t)s_sl.ms));
    case UI_BAND_ITEM: return ui_spring_at(UI_SPRING_ITEM, v);
    case UI_BAND_STAGE: return ui_spring_at(UI_SPRING_STAGE, v);
    case UI_BAND_PAGE: return ui_bezier(prog(v, 0, (int32_t)s_sl.ms), 0.32f, 0.72f, 0.0f, 1.0f);
    default: return SLIDE_E(prog(v, 0, (int32_t)s_sl.ms));
    }
}

/* the bands with .layer: their rows and offsets at v; false if none */
static bool chk_bands(int32_t v, chk_bands_t *cb)
{
    memset(cb, 0, sizeof(*cb));
    for (int i = 0; i < s_sl.n && cb->n < CHK_BANDS; i++) {
        const ui_band_t *b = &s_sl.band[i];
        if (!b->layer) continue;
        int32_t k = band_k(b, v);
        if (!cb->n || b->clip0 < cb->clip0) cb->clip0 = b->clip0;
        if (!cb->n || b->clip1 > cb->clip1) cb->clip1 = b->clip1;
        cb->y0[cb->n] = b->y0;
        cb->y1[cb->n] = b->y1;
        cb->dy[cb->n] = b->dy0 + (b->dy1 - b->dy0) * k / 1024;
        cb->n++;
    }
    return cb->n > 0;
}

static void chk_frame(int32_t v)
{
    if (!s_chk.active) return;
    chk_bands_t cb;
    if (!chk_bands(v, &cb)) return;
    q_wait();               /* the frame whole */
    uint32_t n = 0;
    uint32_t bad = chk_compare(s_dst.buf, s_dst.stride, s_dst.h, s_dst.ox, s_dst.oy, &cb, &n);
    s_chk.frames++;
    if (bad) s_chk.bad_frames++;
    s_chk.bad_sum += bad;
    if (bad > s_chk.bad_max) s_chk.bad_max = bad;
    if (!s_chk.checked_min || n < s_chk.checked_min) s_chk.checked_min = n;
    if (n > s_chk.checked_max) s_chk.checked_max = n;
}

static lv_draw_buf_t *snap_live(ui_page_t *p);

/* at the slide's end: the page as it is now against the picture before,
 * and the counts */
static void chk_report(void)
{
    if (!s_chk.active || !s_sl.page) return;
    s_chk.active = false;
    chk_bands_t cb;
    bool b = chk_bands((int32_t)s_tr.total, &cb);
    uint32_t n_after = 0;
    if (b) {
        lv_obj_remove_local_style_prop(s_sl.page->root, LV_STYLE_OPA, 0);
        lv_draw_buf_t *now = snap_live(s_sl.page);
        lv_obj_set_style_opa(s_sl.page->root, LV_OPA_TRANSP, 0);
        if (now) {
            s_chk.after_bad = (int32_t)chk_compare(now->data, now->header.stride, now->header.h, 0, 0, &cb,
                                                   &n_after);
            drop_buf(&now);
        }
    }
    ESP_LOGI(TAG, "frame check (%s): %lu frames compared with the picture before, %lu px each (min %lu), "
             "%lu with differences (largest %lu px, %llu in all); the page after: %ld of %lu px differ",
             s_lay_off ? "the old picture moves" : "the rows over the background",
             (unsigned long)s_chk.frames, (unsigned long)s_chk.checked_max, (unsigned long)s_chk.checked_min,
             (unsigned long)s_chk.bad_frames, (unsigned long)s_chk.bad_max, (unsigned long long)s_chk.bad_sum,
             (long)s_chk.after_bad, (unsigned long)n_after);
    if (s_chk.after_bad > 0)
        ESP_LOGI(TAG, "frame check: the page after differs in x %ld..%ld, y %ld..%ld", (long)s_chk.bad_box.x1,
                 (long)s_chk.bad_box.x2, (long)s_chk.bad_box.y1, (long)s_chk.bad_box.y2);
}

static bool el_is_msg(const el_t *el)
{
    return el->kind == UI_RISE_MSG || el->kind == UI_RISE_MSG_OUT;
}

static void slide_stop(void);

static void slide_press(lv_event_t *e)
{
    (void)e;
    slide_stop();
}

static void slide_hook(bool on)
{
    if (on == s_sl.hooked) return;
    s_sl.hooked = on;
    for (lv_indev_t *i = lv_indev_get_next(NULL); i; i = lv_indev_get_next(i)) {
        if (on) lv_indev_add_event_cb(i, slide_press, LV_EVENT_PRESSED, NULL);
        else lv_indev_remove_event_cb_with_user_data(i, slide_press, NULL);
    }
}

/* the page as it is again (tr_free) */
static void slide_release(void)
{
    slide_hook(false);
    if (s_tr.wipe) wipe_buf(s_sl.lay);
    drop_buf(&s_sl.lay);
    if (s_sl.page) {
        lv_obj_remove_local_style_prop(s_sl.page->root, LV_STYLE_OPA, 0);
        lv_obj_invalidate(s_sl.page->root);
        if (s_sl.dock_back) ui_go_set_mode(go_of(s_sl.page));
    }
    s_sl.dock_back = false;
    slide_els_forget();
    s_sl.page = NULL;
    s_sl.live = NULL;
}

/* at once, not later: what the press does comes after it */
static void slide_stop(void)
{
    if (!s_tr.on || s_tr.tr != UI_TR_SLIDE) return;
    lv_anim_delete(&s_tr, NULL);
    tr_free();
    s_tr.on = false;
    render_full(false);
}

/* a sheet's element at time v: false when it does not show */
/* Phone 24b: how far the lifted message (the hole) is from its place this frame */
static int32_t s_hole_dy;

static bool sheet_el(const el_t *el, int32_t v, int32_t *panel_dy, int32_t *x, int32_t *y, uint32_t *opa)
{
    *x = el->x;
    *y = el->y;
    *opa = 255;
    if (el->kind == EL_SHEET_IN || el->kind == EL_SHEET_OUT) {
        /* from (to) the snapshot's top at the screen's bottom edge */
        int32_t k = SHEET_E(prog(v, 0, (int32_t)s_sl.ms));
        int32_t way = s_tr.sheet_floor - el->y;
        *panel_dy = el->kind == EL_SHEET_IN ? way * (1024 - k) / 1024 : way * k / 1024;
        *y += *panel_dy;
        return true;
    }
    if (el->kind == EL_SHEET_FADE_IN || el->kind == EL_SHEET_FADE_OUT) {
        int32_t k = SHEET_E(prog(v, 0, (int32_t)s_sl.ms));
        *opa = (uint32_t)(255 * (el->kind == EL_SHEET_FADE_IN ? k : 1024 - k) / 1024);
        *y += s_hole_dy;                /* the corners of the lifted message move with it */
        return *opa > 0;
    }
    /* Phone 24b: the parts are the panel's: the whole menu rises straight up
     * from the bottom as one block, nothing comes in from the sides */
    *y += *panel_dy;
    return true;
}

/* Phone 22a: the screen rows [a, b) of band i that no later band covers
 * whole (a plain band that does not move sideways: it writes every pixel
 * of its rows over the full width), in up to RUNS_MAX runs: the PPA draws
 * each row once instead of the old and the new page over each other */
#define RUNS_MAX (UI_BAND_MAX + 2)
static int band_runs(int i, int32_t v, int32_t a, int32_t b, int32_t *ra, int32_t *rb)
{
    int n = 0;
    if (b > a) {
        ra[0] = a;
        rb[0] = b;
        n = 1;
    }
    for (int j = i + 1; j < s_sl.n && n > 0; j++) {
        const ui_band_t *c = &s_sl.band[j];
        if (c->layer || c->over) continue;
        int32_t k = band_k(c, v);
        if (c->dx0 + (c->dx1 - c->dx0) * k / 1024 != 0) continue;
        int32_t dy = c->dy0 + (c->dy1 - c->dy0) * k / 1024;
        int32_t ca = LV_MAX(c->y0 + dy, c->clip0), cb = LV_MIN(c->y1 + dy, c->clip1);
        if (cb <= ca) continue;
        int32_t na[RUNS_MAX], nb[RUNS_MAX];
        int m = 0;
        for (int r = 0; r < n; r++) {
            if (cb <= ra[r] || ca >= rb[r]) {
                na[m] = ra[r];
                nb[m++] = rb[r];
                continue;
            }
            if (ra[r] < ca && m < RUNS_MAX) {
                na[m] = ra[r];
                nb[m++] = ca;
            }
            if (cb < rb[r] && m < RUNS_MAX) {
                na[m] = cb;
                nb[m++] = rb[r];
            }
        }
        memcpy(ra, na, sizeof(int32_t) * (size_t)m);
        memcpy(rb, nb, sizeof(int32_t) * (size_t)m);
        n = m;
    }
    return n;
}

/* Phone 24b: a layer that is only an outline (the live lift's rim) is
 * blended by its edges: the corner bands and the side strips, not the whole
 * empty block */
#define RING_BAND   18
#define RING_SIDE   4
static void el_ring(el_t *el)
{
    const lv_draw_buf_t *b = el->buf;
    if (!b || el->w < 4 * RING_BAND || el->h < 4 * RING_BAND) return;
    size_t st = b->header.stride;
    int32_t xs[3] = { el->w / 4, el->w / 2, el->w * 3 / 4 };
    for (int i = 0; i < 3; i++) {
        int32_t y = el->sy + el->h / 2, x = el->sx + xs[i];
        if (b->data[(size_t)y * st + (size_t)x * 4 + 3] >= 2) return;
    }
    el->ring = true;
}

static void slide_layers(int32_t v)
{
    int32_t r0 = s_row0, r1 = s_row1;
    /* Phone 24b: a sheet's panel is opaque below its rounded top: the page is
     * drawn only above it (half the screen's blend less per frame) */
    int32_t sheet_lim = INT32_MAX;
    if (s_tr.sheet_y > 0 && s_tr.n_el > 0 && s_tr.el[0].kind >= EL_SHEET_IN) {
        int32_t pdy = 0, x, y;
        uint32_t o;
        sheet_el(&s_tr.el[0], v, &pdy, &x, &y, &o);
        sheet_lim = s_tr.sheet_y + pdy;
    }
    for (int i = 0; i < s_sl.n; i++) {
        const ui_band_t *b = &s_sl.band[i];
        const lv_draw_buf_t *src = b->from_new && !b->layer ? s_tr.buf_over : s_tr.buf_under;
        int32_t k = band_k(b, v);
        int32_t dy = b->dy0 + (b->dy1 - b->dy0) * k / 1024;
        int32_t dx = b->dx0 + (b->dx1 - b->dx0) * k / 1024;
        int32_t veil = b->veil0 + ((int32_t)b->veil1 - b->veil0) * k / 1024;
        s_row0 = LV_MAX(r0, b->clip0);
        s_row1 = LV_MIN(LV_MIN(r1, b->clip1), sheet_lim);
        if (b->fade) {
            /* Phone 22a: the old rows turn into the new ones over the
             * motion (clamped: a spring's overshoot holds the end) */
            int32_t f = LV_CLAMP(0, k, 1024);
            s_sl.live_k = k;
            if (s_row1 > s_row0 && b->y1 > b->y0)
                ppa_cross(b->y0 + dy, b->y0, b->y0 + b->fade_ny, b->y1 - b->y0, (uint32_t)(255 * f / 1024));
            continue;
        }
        if (b->layer && b->over) {
            /* Phone 18s: only the layer's rows, over what is drawn */
            if (s_row1 <= s_row0) continue;
            if (!s_sl.lay || s_lay_off) {
                ppa_page_c(s_tr.buf_under, 0, b->y0 + dy, 0, b->y0, UI_W, b->y1 - b->y0,
                           (uint32_t)LV_CLAMP(0, veil, 255), UI_C_DIM);
                continue;
            }
            int32_t sy = b->y0 - s_sl.lay_y, h = b->y1 - b->y0, y = b->y0 + dy;
            if (sy < 0) {
                h += sy;
                y -= sy;
                sy = 0;
            }
            h = LV_MAX(0, LV_MIN(h, (int32_t)s_sl.lay->header.h - sy));
            uint32_t opa = (uint32_t)LV_CLAMP(0, 255 - veil, 255);
            if (h > 0 && opa > 0)
                ppa_argb_blk(s_sl.lay, 0, sy, (int32_t)s_sl.lay->header.w, h, s_sl.lay_x, y, opa);
            continue;
        }
        if (b->layer) {
            /* the band draws all its screen rows [clip0, clip1): the new
             * picture (taken without the layer: the background), and the
             * layer's rows [y0, y1) at dy over it, in one pass */
            if (s_row1 <= s_row0) continue;
            if (!s_sl.lay || s_lay_off) {
                /* as before addendum 3: the old picture's rows move */
                ppa_page_c(s_tr.buf_over, 0, s_row0, 0, s_row0, UI_W, s_row1 - s_row0, 0, UI_C_DIM);
                ppa_page_c(s_tr.buf_under, 0, b->y0 + dy, 0, b->y0, UI_W, b->y1 - b->y0, 0, UI_C_DIM);
                continue;
            }
            int32_t sy = b->y0 - s_sl.lay_y, h = b->y1 - b->y0, y = b->y0 + dy;
            if (sy < 0) {
                h += sy;
                y -= sy;
                sy = 0;
            }
            h = LV_MAX(0, LV_MIN(h, (int32_t)s_sl.lay->header.h - sy));
            int32_t ly0 = LV_MAX(y, s_row0), ly1 = LV_MIN(y + h, s_row1);
            if (ly1 <= ly0) {
                ppa_page_c(s_tr.buf_over, 0, s_row0, 0, s_row0, UI_W, s_row1 - s_row0, 0, UI_C_DIM);
                continue;
            }
            int32_t lw = (int32_t)s_sl.lay->header.w;
            if (s_sl.lay_x > 0 || s_sl.lay_x + lw < UI_W) {
                /* a layer narrower than the screen: the background, then the rows */
                ppa_page_c(s_tr.buf_over, 0, s_row0, 0, s_row0, UI_W, s_row1 - s_row0, 0, UI_C_DIM);
                ppa_argb_blk(s_sl.lay, 0, sy, lw, h, s_sl.lay_x, y, 255);
                continue;
            }
            if (ly0 > s_row0) ppa_page_c(s_tr.buf_over, 0, s_row0, 0, s_row0, UI_W, ly0 - s_row0, 0, UI_C_DIM);
            ppa_argb_over(s_sl.lay, -s_sl.lay_x, sy + (ly0 - y), UI_W, ly1 - ly0, 0, ly0, s_tr.buf_over);
            if (ly1 < s_row1) ppa_page_c(s_tr.buf_over, 0, ly1, 0, ly1, UI_W, s_row1 - ly1, 0, UI_C_DIM);
            continue;
        }
        if (s_row1 > s_row0 && b->y1 > b->y0) {
            /* only its rows no later band draws over */
            int32_t ra[RUNS_MAX], rb[RUNS_MAX];
            int nr = band_runs(i, v, LV_MAX(b->y0 + dy, s_row0), LV_MIN(b->y1 + dy, s_row1), ra, rb);
            for (int r = 0; r < nr; r++)
                ppa_page_c(src, dx, ra[r], 0, ra[r] - dy, UI_W, rb[r] - ra[r], (uint32_t)LV_CLAMP(0, veil, 255),
                           UI_C_DIM);
        }
    }
    s_row0 = r0;
    s_row1 = r1;
    s_hole_dy = 0;
    if (s_tr.has_hole && s_tr.buf_under) {
        /* Phone 24b: the live lift's rows stay as the page shows them, not
         * dimmed; with the chat moving, they move with it */
        const lv_draw_buf_t *hs = s_tr.buf_under;
        int32_t c0 = r0, c1 = r1;
        if (s_tr.hole_band >= 0 && s_tr.hole_band < s_sl.n) {
            const ui_band_t *hb = &s_sl.band[s_tr.hole_band];
            int32_t k = band_k(hb, v);
            s_hole_dy = hb->dy0 + (hb->dy1 - hb->dy0) * k / 1024;
            if (hb->from_new) hs = s_tr.buf_over;
            c0 = LV_MAX(c0, hb->clip0);
            c1 = LV_MIN(c1, hb->clip1);
        }
        if (hs) {
            s_row0 = c0;
            s_row1 = c1;
            ppa_page_c(hs, s_tr.hole.x1, s_tr.hole.y1 + s_hole_dy, s_tr.hole.x1, s_tr.hole.y1,
                       lv_area_get_width(&s_tr.hole), lv_area_get_height(&s_tr.hole), 0, UI_C_DIM);
            s_row0 = r0;
            s_row1 = r1;
        }
    }
    /* the messages scaled by the CPU while the PPA composes the bands */
    int32_t mdy[UI_RISE_MAX], mopa[UI_RISE_MAX];
    bool scaled[UI_RISE_MAX];
    for (int i = 0; i < s_tr.n_el; i++) {
        el_t *el = &s_tr.el[i];
        scaled[i] = false;
        if (!el_is_msg(el)) continue;
        el_state(el, v, false, &mdy[i], &mopa[i]);
        if (!el->sbuf || mopa[i] <= 0) continue;
        float sc = el_scale(el, v);
        float span = (float)LV_MAX(el->w, el->h);
        if (fabsf(sc - 1.0f) * span < 0.25f) continue;
        scaled[i] = true;
        if (fabsf(sc - el->qs) * span < 0.1f) continue;
        el_scale_draw(el, sc);
    }
    int32_t panel_dy = 0;
    for (int i = 0; i < s_tr.n_el; i++) {
        el_t *el = &s_tr.el[i];
        if (el->kind >= EL_SHEET_IN) {
            int32_t x, y;
            uint32_t o;
            if (sheet_el(el, v, &panel_dy, &x, &y, &o)) {
                if (el->body && el->kind <= EL_SHEET_OUT) {
                    ppa_argb_blk(el->buf, el->sx, el->sy, el->w, el->body_dy, x, y, o);
                    ppa_page_c(el->body, 0, y + el->body_dy, 0, 0, UI_W, (int32_t)el->body->header.h, 0, UI_C_DIM);
                } else if (el->ring) {
                    int32_t mid = el->h - 2 * RING_BAND;
                    ppa_argb_blk(el->buf, el->sx, el->sy, el->w, RING_BAND, x, y, o);
                    ppa_argb_blk(el->buf, el->sx, el->sy + RING_BAND, RING_SIDE, mid, x, y + RING_BAND, o);
                    ppa_argb_blk(el->buf, el->sx + el->w - RING_SIDE, el->sy + RING_BAND, RING_SIDE, mid,
                                 x + el->w - RING_SIDE, y + RING_BAND, o);
                    ppa_argb_blk(el->buf, el->sx, el->sy + el->h - RING_BAND, el->w, RING_BAND, x,
                                 y + el->h - RING_BAND, o);
                } else {
                    ppa_argb_blk(el->buf, el->sx, el->sy, el->w, el->h, x, y, o);
                }
            }
            continue;
        }
        if (el_is_msg(el)) {
            uint32_t o = (uint32_t)(255 * LV_CLAMP(0, mopa[i], 1024) / 1024);
            if (!o) continue;
            if (scaled[i]) ppa_argb_blk(el->sbuf, 0, 0, el->qw, el->qh, el->qx, el->qy + mdy[i], o);
            else ppa_argb_blk(el->buf, el->sx, el->sy, el->w, el->h, el->x, el->y + mdy[i], o);
            continue;
        }
        if (el->kind == UI_RISE_SHIFT_DOWN || el->kind == UI_RISE_SHIFT_UP) {
            if (!el->buf) continue;
            int32_t e = ui_bezier(prog(v, 0, (int32_t)s_sl.ms), 0.32f, 0.72f, 0.0f, 1.0f);
            int32_t d = (int32_t)el->delay * (1024 - e) / 1024;
            ppa_argb_blk(el->buf, el->sx, el->sy, el->w, el->h, el->x, el->y + (el->kind == UI_RISE_SHIFT_DOWN ? -d : d), 255);
            continue;
        }
        int32_t q = SLIDE_E(prog(v, el->delay, TILE_MS));
        if (q <= 0 || !el->buf) continue;
        int32_t d0 = el->kind == UI_RISE_DROP10 ? -10 : el->kind == UI_RISE_UP14 ? 14
                   : el->kind == UI_RISE_UP10 ? 10 : TILE_DY;
        int32_t dy = d0 * (1024 - q) / 1024;
        ppa_argb_blk(el->buf, el->sx, el->sy, el->w, el->h, el->x, el->y + dy, (uint32_t)(255 * LV_MIN(q, 1024) / 1024));
    }
}

/* With the dock live (as STAGE): the rows its parts spill over are
 * composed first, the rest goes to the queue while LVGL draws the dock;
 * the flush waits for the queue. Without: composed, then waited for. */
static void slide_apply(int32_t v)
{
    if (s_tr.dock_y >= UI_H || !s_ppa_q) {
        s_q_on = s_sl.q;
        slide_layers(v);
        if (s_q_on) q_wait();
        s_q_on = false;
        chk_frame(v);
        return;
    }
    int32_t top = s_tr.spill[1] < s_tr.spill[3] ? s_tr.spill[1] : s_tr.dock_y;
    top &= ~3;
    s_q_on = true;
    s_row0 = top;
    s_row1 = s_tr.dock_y;
    slide_layers(v);
    q_wait();
    s_row0 = 0;
    s_row1 = top;
    slide_layers(v);
    s_row1 = INT32_MAX;
    s_q_on = false;
    /* LVGL draws over the frame (the fold chevron): the PPA first */
    if (s_sl.live) q_wait();
    else s_tr.q_flush = true;
    chk_frame(v);
}

/* the top page as it shows now, without the dock (it stays live) */
static lv_draw_buf_t *snap_live(ui_page_t *p)
{
    /* a chat's sky as the screen gets it next (written out of the cache:
     * the snapshot's blit reads it from PSRAM) */
    ui_bg_settle();
    lv_obj_update_layout(p->root);
    lv_draw_buf_t *b = ui_big_snap(p->root, FB_CF);
    if (b) cache_out(b, 0, b->header.h - 1);
    return b;
}

static void live_stop(void);
static bool wait_pending(void);
static bool slide_go(ui_page_t *p, uint32_t total, int64_t t);

bool ui_nav_slide(ui_page_t *p, void (*change)(ui_page_t *p), const ui_band_t *bands, int n,
                  lv_obj_t *const *els, const uint16_t *delays, const uint8_t *kinds, int n_els, uint32_t ms)
{
    live_stop();
    lv_obj_t *lo = s_lay_next;
    s_lay_next = NULL;
    ui_slide_live_cb_t live = s_live_next;
    s_live_next = NULL;
    bool can = p && p == ui_nav_top() && !s_tr.on && !wait_pending() && n > 0 && n <= UI_BAND_MAX &&
               n_els <= UI_SLIDE_EL_MAX && !lv_obj_is_hidden(p->root) && ppa_ready();
    int64_t t = esp_timer_get_time();
    lv_draw_buf_t *old = can ? snap_live(p) : NULL;
    int64_t t_old = esp_timer_get_time();
    /* the layer as it was: its own pixels (addendum 3) */
    lv_draw_buf_t *lay = NULL;
    int32_t lay_x = 0, lay_y = 0;
    if (old && lo) {
        lay = ui_big_snap(lo, LV_COLOR_FORMAT_ARGB8888);
        if (lay) {
            lv_area_t a;
            lv_obj_get_coords(lo, &a);
            int32_t ext = lv_obj_get_ext_draw_size(lo);
            lay_x = a.x1 - ext;
            lay_y = a.y1 - ext;
            cache_out(lay, 0, (int32_t)lay->header.h - 1);
        }
    }
    int64_t t_ch = esp_timer_get_time();
    if (change) change(p);
    if (!old) return false;
    int64_t t_new = esp_timer_get_time();
    /* bands change() laid out without the layer: the page as before */
    bool used = false;
    for (int i = 0; i < n; i++) used = used || bands[i].layer;
    if (lay && !used) drop_buf(&lay);
    memset(&s_tr, 0, sizeof(s_tr));
    s_sl.lay = lay;
    s_sl.lay_x = lay_x;
    s_sl.lay_y = lay_y;
    s_tr.trig = t;
    s_tr.tr = UI_TR_SLIDE;
    s_tr.show = p;
    s_tr.dock_live = true;
    s_tr.buf_under = old;
    /* the new picture without its rising elements, then their images */
    for (int i = 0; i < n_els; i++) {
        if (els[i]) lv_obj_set_style_opa(els[i], LV_OPA_TRANSP, 0);
    }
    if (lay) lv_obj_set_style_opa(lo, LV_OPA_TRANSP, 0);      /* the background without the rows */
    s_tr.buf_over = snap_live(p);
    if (lay) lv_obj_remove_local_style_prop(lo, LV_STYLE_OPA, 0);
    for (int i = 0; i < n_els; i++) {
        if (els[i]) lv_obj_remove_local_style_prop(els[i], LV_STYLE_OPA, 0);
    }
    if (!s_tr.buf_over) {
        tr_free();
        return false;
    }
    int64_t t_els = esp_timer_get_time();
    if (n_els) lv_obj_update_layout(p->root);
    uint32_t total = ms;
    bool msgs = false;
    memset(s_sl.wait, 0, sizeof(s_sl.wait));
    s_sl.n_wait = s_sl.n_late = s_sl.n_later = 0;
    s_sl.take_frame = ui_fps_frames();
    for (int i = 0; i < n_els; i++) {
        el_t *el = &s_tr.el[s_tr.n_el];
        memset(el, 0, sizeof(*el));
        if (!els[i] || lv_obj_is_hidden(els[i])) continue;
        el->delay = delays ? delays[i] : 0;
        el->kind = kinds ? kinds[i] : UI_RISE_ITEM;
        /* Phone 22a: an element that rises later than the first frames
         * has its picture taken while the slide runs (slide_els_take) */
        if (!el_is_msg(el) && el->delay >= EL_LATER_MS && !s_chk.on) {
            s_sl.wait[s_tr.n_el] = els[i];
            s_sl.n_wait++;
            lv_obj_add_event_cb(els[i], wait_gone, LV_EVENT_DELETE, &s_sl.wait[s_tr.n_el]);
            total = LV_MAX(total, (uint32_t)el->delay + TILE_MS);
            s_tr.n_el++;
            continue;
        }
        if (!snap_el(els[i], el)) continue;
        if (el_is_msg(el)) {
            /* transform-origin: 100% 100% for an own message, 0% 100% else */
            if (el->kind == UI_RISE_MSG_OUT) {
                lv_area_t a;
                lv_obj_get_coords(els[i], &a);
                el->px = a.x2 + 1;
            }
            msgs = true;
            total = LV_MAX(total, ui_ms(el->delay) + LV_MAX(ui_spring_ms(UI_SPRING_MSG), ui_ms(200)));
        } else if (el->kind != UI_RISE_SHIFT_DOWN && el->kind != UI_RISE_SHIFT_UP) {
            total = LV_MAX(total, (uint32_t)el->delay + TILE_MS);
        }
        s_tr.n_el++;
    }
    for (int i = 0; i < n; i++) {
        if (bands[i].curve == UI_BAND_MSG) total = LV_MAX(total, ui_spring_ms(UI_SPRING_MSG));
        if (bands[i].curve == UI_BAND_ITEM) total = LV_MAX(total, ui_spring_ms(UI_SPRING_ITEM));
        if (bands[i].curve == UI_BAND_STAGE) total = LV_MAX(total, ui_spring_ms(UI_SPRING_STAGE));
    }
    /* queued blends, so the CPU scales the messages and LVGL draws the
     * dock while they run */
    s_sl.q = msgs && q_ready() && scale_ready();
    for (int i = 0; s_sl.q && i < s_tr.n_el; i++) {
        el_t *el = &s_tr.el[i];
        if (!el_is_msg(el)) continue;
        /* a little larger: the spring overshoots */
        el->sbuf = ui_big_buf((uint32_t)el->w + 6, (uint32_t)el->h + 6, LV_COLOR_FORMAT_ARGB8888);
        if (!el->sbuf) continue;
        el->qs = 0.0f;
        el_bleed(el);
    }
    memcpy(s_sl.band, bands, sizeof(ui_band_t) * (size_t)n);
    s_sl.n = n;
    s_sl.ms = ms;
    s_sl.live = live;
    s_sl.live_k = 0;
    /* where the time to the first frame goes */
    int64_t t_end = esp_timer_get_time();
    s_sl.t_old = (uint32_t)(t_old - t + (t_ch - t_old));
    s_sl.t_change = (uint32_t)(t_new - t_ch);
    s_sl.t_new = (uint32_t)(t_els - t_new);
    s_sl.t_els = (uint32_t)(t_end - t_els);
    /* the check: the elements' paths (a message rises 28 px, a tile 9 px,
     * a little wider for the scaling's overshoot) */
    memset(&s_chk.el, 0, sizeof(s_chk.el));
    s_chk.n_el = 0;
    s_chk.frames = s_chk.bad_frames = s_chk.bad_max = s_chk.checked_min = s_chk.checked_max = 0;
    s_chk.bad_sum = 0;
    s_chk.after_bad = -1;
    s_chk.active = s_chk.on && s_sl.lay;
    for (int i = 0; s_chk.active && i < s_tr.n_el; i++) {
        const el_t *el = &s_tr.el[i];
        s_chk.el[s_chk.n_el++] = (lv_area_t){ el->x - 4, el->y - 4, el->x + el->w + 3, el->y + el->h + 28 + 3 };
    }
    return slide_go(p, total, t);
}

/* the slide set up in s_tr and s_sl starts: total ms at normal speed,
 * t its trigger */
static bool slide_go(ui_page_t *p, uint32_t total, int64_t t)
{
    lv_obj_t *dock = ui_go_dock();
    if (q_ready() && dock && !lv_obj_is_hidden(dock)) {
        dock_rows();
    } else {
        s_tr.dock_y = UI_H;
        memset(s_tr.spill, 0, sizeof(s_tr.spill));
    }
    /* Phone 22a: an opaque dock stays as the frame buffers hold it (see
     * render_full); only the rows above it are drawn again */
    s_tr.dock_still = s_tr.dock_y < UI_H && !s_still_off;
    lv_display_t *d = lv_display_get_default();
    if (s_tr.dock_still) lv_display_enable_invalidation(d, false);
    s_sl.page = p;
    s_tr.total = ui_ms(total);
    /* the layer draws the frame; the page under it takes the touches */
    s_tr.layer = ui_box(s_screen);
    lv_obj_set_size(s_tr.layer, UI_W, s_tr.dock_still ? s_tr.dock_y : UI_H);
    lv_obj_set_clickable(s_tr.layer, false);
    canvas_setup();
    lv_obj_set_style_opa(p->root, LV_OPA_TRANSP, 0);
    ui_go_front();
    if (s_tr.dock_still) lv_display_enable_invalidation(d, true);
    still_start();
    slide_hook(true);
    s_tr.on = true;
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
    ESP_LOGI(TAG, "transition slide: snapshots %d ms (old %d, change %d, new %d, elements %d), %d element(s), "
             "dock %s", (int)((s_tr.t0 - t) / 1000), (int)(s_sl.t_old / 1000), (int)(s_sl.t_change / 1000),
             (int)(s_sl.t_new / 1000), (int)(s_sl.t_els / 1000), s_tr.n_el,
             s_tr.dock_still ? "still" : s_tr.dock_y < UI_H ? "live" : "none");  // log-ok: timings only
    return true;
}

static void sheet_cover(ui_page_t *p, bool on)
{
    if (on) {
        if (p->sheets++ == 0) {
            p->go_under = p->go;
            p->go = UI_GO_OFF;
        }
    } else if (p->sheets && --p->sheets == 0) {
        p->go = p->go_under;
    }
}

ui_page_t *ui_nav_page_of(const lv_obj_t *root)
{
    for (int i = 0; root && i < s_depth; i++) {
        if (s_stack[i]->root == root) return s_stack[i];
    }
    return NULL;
}

/* Phone 24b: the dock's top row, UI_H when the page's dock is not showing */
int32_t ui_nav_dock_top(ui_page_t *p)
{
    lv_obj_t *dock = ui_go_dock();
    if (!p || p != ui_nav_top() || !has_dock(p) || !dock || lv_obj_is_hidden(dock)) return UI_H;
    lv_area_t a;
    lv_obj_get_coords(dock, &a);
    return LV_CLAMP(0, a.y1, UI_H);
}

/* GO is a red X while a menu out of the dock is open; the look it had comes back */
static ui_go_look_t s_dm_look = UI_GO_LOOK_REST;
static bool s_dm_on;

static void dm_look(ui_page_t *p, bool open)
{
    /* the page's own look is the X meanwhile: whatever shows the page again keeps it */
    if (open) {
        if (!s_dm_on) s_dm_look = p->go_look;
        s_dm_on = true;
        p->go_look = UI_GO_LOOK_CANCEL;
        ui_go_pose(go_of(p), UI_GO_LOOK_CANCEL);
    } else if (s_dm_on) {
        s_dm_on = false;
        p->go_look = s_dm_look;
        ui_go_pose(go_of(p), s_dm_look);
    }
}

void ui_nav_sheet_gone(ui_page_t *p, bool dm)
{
    if (!p) return;
    if (dm) {
        dm_look(p, false);
        return;
    }
    sheet_cover(p, false);
    if (p == ui_nav_top() && !s_tr.on) ui_go_set_mode(go_of(p));
}

/* the page under a sheet: with its dock (at rest) if it has one */
static lv_draw_buf_t *sheet_under(ui_page_t *p, bool dock)
{
    if (!dock) return snap_live(p);
    lv_draw_buf_t *b = snap(p, true, false, false);
    lv_obj_set_hidden(p->root, false);
    return b;
}

/* Phone 24b: the panel's rows below its rounded corners, opaque, in the
 * framebuffer's format; the ARGB picture is then drawn for the top strip only */
static void panel_body(el_t *el)
{
    lv_draw_buf_t *src = el->buf;
    if (!src || el->x > 0) return;
    int32_t strip = s_tr.sheet_y + 2 - el->y;          /* the rows above the body: shadow, the rounded top */
    int32_t col0 = el->sx - el->x;                     /* the screen's column 0 in the picture */
    if (strip < 0 || strip >= el->h - 8 || col0 < 0 || col0 + UI_W > (int32_t)src->header.w) {
        return;
    }
    /* the rows that lie on the screen at rest (the panel's rounded lower corners lie below it) */
    int32_t hb = LV_MIN(el->h - strip, s_tr.sheet_floor - el->y - strip);
    if (hb <= 0) return;
    lv_draw_buf_t *b = ui_big_buf(UI_W, (uint32_t)hb, FB_CF);
    if (!b) return;
    bool opaque = true;
    size_t st = src->header.stride, dt = b->header.stride;
    for (int32_t y = 0; y < hb && opaque; y++) {
        const uint8_t *s = src->data + (size_t)(el->sy + strip + y) * st + (size_t)col0 * 4;
        uint8_t *d = b->data + (size_t)y * dt;
        for (int32_t x = 0; x < UI_W; x++) {
            if (s[3] != 255) {
                opaque = false;
                break;
            }
            d[0] = s[0];
            d[1] = s[1];
            d[2] = s[2];
            s += 4;
            d += 3;
        }
    }
    if (!opaque) {
        lv_draw_buf_destroy(b);
        return;
    }
    cache_out(b, 0, b->header.h - 1);
    el->body = b;
    el->body_dy = strip;
}

/* Phone 24b: the chat moves with the sheet (the message menu brings its
 * message above the panel, and back) */
static struct {
    lv_obj_t *list;
    int32_t dy, y0, y1;
} s_scr;

void ui_nav_sheet_scroll(lv_obj_t *list, int32_t dy, int32_t y0, int32_t y1)
{
    s_scr.list = list;
    s_scr.dy = dy;
    s_scr.y0 = y0;
    s_scr.y1 = y1;
}

bool ui_nav_sheet(ui_page_t *p, lv_obj_t *bd, lv_obj_t *pn, lv_obj_t *const *parts, int n, bool in, uint32_t ms)
{
    return ui_nav_sheet_ex(p, bd, pn, parts, n, NULL, 0, NULL, false, in, ms);
}

bool ui_nav_sheet_ex(ui_page_t *p, lv_obj_t *bd, lv_obj_t *pn, lv_obj_t *const *parts, int n, lv_obj_t *const *fades,
                     int nf, const lv_area_t *hole, bool dm, bool in, uint32_t ms)
{
    live_stop();
    /* Phone 24b: the menu rises as one block: its parts are in the panel's picture */
    n = 0;
    (void)parts;
    lv_obj_t *sc_list = s_scr.list && lv_obj_is_valid(s_scr.list) && s_scr.dy ? s_scr.list : NULL;
    int32_t sc_dy = s_scr.dy, sc0 = LV_MAX(s_scr.y0, 0), sc1 = LV_MIN(s_scr.y1, UI_H);
    memset(&s_scr, 0, sizeof(s_scr));
    bool can = p && p == ui_nav_top() && bd && pn && !s_tr.on && !wait_pending() && n >= 0 && nf >= 0 &&
               n + nf < UI_RISE_MAX - 1 &&
               !lv_obj_is_hidden(p->root) && ppa_ready();
    /* the sheet covers the page's dock too: the dock is in the page's
     * picture under the dim, and off while the sheet shows */
    bool top = p && p == ui_nav_top();
    dm = dm && top && has_dock(p) && ui_nav_dock_top(p) < UI_H;
    if (p && !in && !dm) sheet_cover(p, false);
    if (dm) {
        dm_look(p, in);
        lv_refr_now(NULL);      /* the dock is kept as the screen shows it: it shows GO or the X first */
    }
    bool dock = top && has_dock(p) && !dm;     /* dm: the dock stays live above the sheet */
    if (!can) {
        if (sc_list) lv_obj_scroll_by(sc_list, 0, sc_dy, LV_ANIM_OFF);
        if (bd) lv_obj_set_hidden(bd, !in);
        if (p && in && !dm) sheet_cover(p, true);
        if (top && !dm) ui_go_set_mode(go_of(p));
        return false;
    }
    int64_t t = esp_timer_get_time();
    memset(&s_tr, 0, sizeof(s_tr));
    s_tr.trig = t;
    s_tr.tr = UI_TR_SLIDE;
    s_tr.show = p;
    s_tr.dock_live = true;
    if (hole) {
        s_tr.hole = *hole;
        s_tr.has_hole = true;
    }
    s_tr.hole_band = -1;
    s_tr.sheet_y = lv_obj_get_y(pn) + UI_RADIUS_SHEET;
    s_tr.sheet_floor = dm ? ui_nav_dock_top(p) : UI_H;
    el_t *panel = &s_tr.el[0];
    memset(panel, 0, sizeof(*panel));
    bool ok;
    uint32_t total = ms;
    if (in) {
        /* the page without the sheet; the panel without its parts, then
         * the parts */
        lv_obj_set_hidden(bd, true);
        if (sc_list) {
            /* the page before the chat moves (buf_over), then after it */
            s_tr.buf_over = sheet_under(p, dock);
            lv_obj_scroll_by(sc_list, 0, sc_dy, LV_ANIM_OFF);
            lv_obj_update_layout(p->root);
            if (!s_tr.buf_over) sc_list = NULL;
        }
        s_tr.buf_under = sheet_under(p, dock);
        lv_obj_set_hidden(bd, false);
        if (!dm) {
            sheet_cover(p, true);
            ui_go_set_mode(go_of(p));
        }
        lv_obj_update_layout(p->root);
        for (int i = 0; i < n; i++) lv_obj_set_style_opa(parts[i], LV_OPA_TRANSP, 0);
        ok = s_tr.buf_under && snap_el(pn, panel);
        if (ok) panel_body(panel);
        for (int i = 0; i < n; i++) lv_obj_remove_local_style_prop(parts[i], LV_STYLE_OPA, 0);
        if (ok) {
            panel->kind = EL_SHEET_IN;
            s_tr.n_el = 1;
            for (int i = 0; i < n; i++) {
                el_t *el = &s_tr.el[s_tr.n_el];
                memset(el, 0, sizeof(*el));
                if (!snap_el(parts[i], el)) continue;
                el->kind = (s_tr.n_el - 1) & 1 ? EL_SHEET_ROW_L : EL_SHEET_ROW;
                s_tr.n_el++;
            }
            for (int i = 0; i < nf; i++) {
                el_t *el = &s_tr.el[s_tr.n_el];
                memset(el, 0, sizeof(*el));
                if (!snap_el(fades[i], el)) continue;
                el_ring(el);
                el->kind = EL_SHEET_FADE_IN;
                s_tr.n_el++;
            }
        }
    } else {
        /* the panel as it is, then the page without the sheet */
        ok = snap_el(pn, panel);
        if (ok) panel_body(panel);
        if (ok) {
            panel->kind = EL_SHEET_OUT;
            s_tr.n_el = 1;
            for (int i = 0; i < nf; i++) {
                el_t *el = &s_tr.el[s_tr.n_el];
                memset(el, 0, sizeof(*el));
                if (!snap_el(fades[i], el)) continue;
                el_ring(el);
                el->kind = EL_SHEET_FADE_OUT;
                s_tr.n_el++;
            }
        }
        lv_obj_set_hidden(bd, true);
        if (ok && sc_list) {
            /* Phone 24b: the chat moving back: the page before it moves, then after */
            s_tr.buf_over = sheet_under(p, dock);
            lv_obj_scroll_by(sc_list, 0, sc_dy, LV_ANIM_OFF);
            lv_obj_update_layout(p->root);
            if (!s_tr.buf_over) sc_list = NULL;
        }
        if (ok) {
            s_tr.buf_under = sheet_under(p, dock);
            ok = s_tr.buf_under != NULL;
        }
    }
    if (!ok) {
        tr_free();
        ui_go_set_mode(go_of(p));
        return false;
    }
    /* the dim: the page's picture veiled towards UI_C_DIM */
    uint8_t v0 = in ? 0 : UI_C_DIM_OPA, v1 = in ? UI_C_DIM_OPA : 0;
    s_sl.band[0] = (ui_band_t){
        .y0 = 0, .y1 = UI_H, .clip0 = 0, .clip1 = UI_H, .veil0 = v0, .veil1 = v1, .curve = UI_BAND_OUT,
    };
    s_sl.n = 1;
    if (sc_list && sc1 > sc0) {
        /* Phone 24b: the chat's rows move by sc_dy (the old picture out, the
         * new one in after it), the rest of the page stays; both dim */
        int16_t a0 = (int16_t)sc0, a1 = (int16_t)sc1, d = (int16_t)sc_dy;
        s_sl.band[0] = (ui_band_t){ .y0 = 0, .y1 = a0, .clip0 = 0, .clip1 = a0, .veil0 = v0, .veil1 = v1,
                                    .curve = UI_BAND_OUT };
        s_sl.band[1] = (ui_band_t){ .y0 = a0, .y1 = a1, .dy0 = 0, .dy1 = d, .clip0 = a0, .clip1 = a1, .veil0 = v0,
                                    .veil1 = v1, .from_new = true, .curve = UI_BAND_OUT };
        s_sl.band[2] = (ui_band_t){ .y0 = a0, .y1 = a1, .dy0 = (int16_t)-d, .dy1 = 0, .clip0 = a0, .clip1 = a1,
                                    .veil0 = v0, .veil1 = v1, .curve = UI_BAND_OUT };
        s_sl.band[3] = (ui_band_t){ .y0 = a1, .y1 = UI_H, .clip0 = a1, .clip1 = UI_H, .veil0 = v0, .veil1 = v1,
                                    .curve = UI_BAND_OUT };
        s_sl.n = 4;
        /* the lifted message: in the new picture opening (it arrives), in the old one closing (it leaves) */
        s_tr.hole_band = in ? 2 : 1;
    }
    s_sl.ms = ms;
    s_sl.q = false;
    bool go = slide_go(p, total, t);
    s_sl.dock_back = !in && dock;
    return go;
}

/* a slide or the rows end where they are (the stack changes) */
static void live_stop(void)
{
    slide_stop();
    if (s_tr.tr == UI_TR_ROWS || s_lr.on) rows_stop();
}

/* the transition set up in s_tr (kind, direction, buffers) starts */
static bool tr_go(ui_page_t *under, ui_page_t *over, ui_page_t *show, int32_t ox, int32_t oy, int snap_ms)
{
    ui_tr_t tr = s_tr.tr;
    bool reverse = s_tr.reverse;
    int64_t t_go = esp_timer_get_time();
    /* the layer takes every touch while it runs; the canvas covers the
     * screen, so neither the layer nor the screen draws a ground */
    s_tr.layer = ui_box(s_screen);
    lv_obj_set_size(s_tr.layer, UI_W, UI_H);
    lv_obj_set_clickable(s_tr.layer, true);
    bool ok = ppa_ready();
    if (!ok) {
        ESP_LOGW(TAG, "no PPA: no transition");
    } else if (tr == UI_TR_PUSH || tr == UI_TR_COVER) {
        ok = push_setup(under, over);
    } else if (tr == UI_TR_STAGE || tr == UI_TR_BOARD) {
        ok = stage_setup();
    } else if (tr == UI_TR_FADE) {
        ok = fade_setup();
    } else if (tr == UI_TR_OPEN) {
        ok = open_setup();
    } else {
        s_tr.cx = ox;
        s_tr.cy = oy;
        s_tr.wave = !reverse;
        ok = reveal_setup();
    }
    if (!ok) {
        tr_free();
        rows_free();
        return false;
    }
    s_tr.on = true;
    if (s_tr.dock_live && show) {
        /* the dock stays: it takes the new page's kind now (the chevrons
         * fade while the pages move) */
        ui_go_set_mode(go_of(show));
        ui_go_set_open(show->def->go_open);
        ui_go_set_look(show->go_look);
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
    if (s_lr.on) s_lr.t0 = s_tr.t0 + (int64_t)(tr == UI_TR_REVEAL ? s_tr.total : ui_ms(ROW_IN_PUSH)) * 1000;
    lv_anim_start(&a);
    ESP_LOGI(TAG, "transition %d%s: snapshots %d ms (elements %d, old page %d, new page %d), setup %d ms, %d element(s)",
             tr, reverse ? " back" : "", snap_ms, s_dbg_el, s_dbg_un, s_dbg_ov,
             (int)((esp_timer_get_time() - t_go) / 1000), s_tr.n_el);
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

/* a push waits for its page */
static bool wait_pending(void)
{
    return s_wait.page != NULL;
}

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

/* Phone 19d: while the Tor start screen locks the UI, no other page opens
 * (a chat, settings, a warning that wants to come up) */
static bool tor_locked(const ui_page_def_t *def)
{
    if (!ui_torstart_locked() || def == &ui_pg_torstart) return false;
    /* addendum 1: "Network settings" opens the Wi-Fi list, nothing else */
    if (def == &ui_pg_wifi || def == &ui_pg_password) return false;
    ESP_LOGW(TAG, "locked by the Tor start: %s not opened", def ? def->name : "?");  // log-ok: fixed page name
    return true;
}

ui_page_t *ui_nav_push(const ui_page_def_t *def, intptr_t arg, ui_tr_t tr)
{
    live_stop();
    if (tor_locked(def)) return NULL;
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
    live_stop();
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
    live_stop();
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
    live_stop();
    if (tor_locked(def)) return;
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
    live_stop();
    if (tor_locked(def)) return;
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

void ui_nav_rows_play(ui_page_t *p, lv_obj_t *box)
{
    if (!box && p) box = p->rows_box;
    if (s_hold || !p || !box || p != ui_nav_top() || ui_nav_busy() || s_wait.page) return;
    rows_stop();
    rows_snap(p, box);
    if (!s_lr.on) return;
    /* the dock stays live above the composition */
    lv_draw_buf_t *bare = snap(p, false, false, false);
    lv_obj_set_hidden(p->root, false);
    rows_unbare();
    s_lr.t0 = esp_timer_get_time();
    rows_go(bare);
}

/* ======================================================================
 * PIECE (Phone 17c): a small picture over the live screen, drawn by its
 * owner once per panel frame (see ui_nav_piece). It is an image on the
 * top layer: LVGL stays in direct mode and draws only its rectangle
 * again, the page and the keys under it as they are, the picture above.
 * ====================================================================*/

#define PIECE_MAX_PX    (480 * 160)     /* up to an accent row the full width */

static struct {
    bool on, moving, keep, hooked;
    const char *name;
    lv_obj_t *img;
    lv_image_dsc_t dsc;
    uint8_t *px;
    size_t bytes;
    int32_t w, h;
    ui_piece_draw_cb_t draw;
    ui_piece_end_cb_t end;
    void *user;
    lv_timer_t *timer;
    int64_t t0;
    uint32_t last_frame;        /* ui_fps_frames() at the last drawing */
    /* its frames while it moves: count, drawing time, gaps */
    uint32_t n, us, max_us, gap_max, late, mframes;
    int64_t frame_last, mfirst, mlast;
} s_pc;

static void piece_frame(void)
{
    if (!s_pc.on || !s_pc.moving) {
        s_pc.frame_last = 0;
        return;
    }
    int64_t now = esp_timer_get_time();
    if (!s_pc.mfirst) s_pc.mfirst = now;
    s_pc.mlast = now;
    s_pc.mframes++;
    if (s_pc.frame_last) {
        uint32_t gap = (uint32_t)(now - s_pc.frame_last);
        if (gap > s_pc.gap_max) s_pc.gap_max = gap;
        if (gap > 20000) s_pc.late++;
    }
    s_pc.frame_last = now;
}

static void piece_press(lv_event_t *e);

static void piece_hook(bool on)
{
    if (on == s_pc.hooked) return;
    s_pc.hooked = on;
    for (lv_indev_t *i = lv_indev_get_next(NULL); i; i = lv_indev_get_next(i)) {
        if (on) lv_indev_add_event_cb(i, piece_press, LV_EVENT_PRESSED, NULL);
        else lv_indev_remove_event_cb_with_user_data(i, piece_press, NULL);
    }
}

static void piece_moving(bool on)
{
    if (on == s_pc.moving) return;
    s_pc.moving = on;
    ui_nav_every_frame(on);
    if (s_pc.timer) {
        if (on) lv_timer_resume(s_pc.timer);
        else lv_timer_pause(s_pc.timer);
    }
}

/* one drawing of the picture; false: it ended */
static bool piece_draw(void)
{
    int64_t t = esp_timer_get_time();
    int32_t v = (int32_t)((t - s_pc.t0) / 1000);
    int st = (int)s_pc.draw(s_pc.px, s_pc.w, s_pc.h, v, s_pc.user);
    if (st == UI_PIECE_END) return false;
    if (!(st & UI_PIECE_SAME)) {
        esp_cache_msync(s_pc.px, s_pc.bytes, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
        lv_obj_invalidate(s_pc.img);
    }
    st &= ~UI_PIECE_SAME;
    s_pc.last_frame = ui_fps_frames();
    uint32_t us = (uint32_t)(esp_timer_get_time() - t);
    if (s_pc.moving) {
        s_pc.n++;
        s_pc.us += us;
        if (us > s_pc.max_us) s_pc.max_us = us;
    }
    piece_moving(st == UI_PIECE_MOVE);
    return true;
}

static void piece_tick(lv_timer_t *tm)
{
    (void)tm;
    if (!s_pc.on) return;
    /* once per panel frame: the last picture is on the panel */
    if (ui_fps_frames() == s_pc.last_frame) return;
    if (!piece_draw()) ui_nav_piece_stop(NULL);
}

void ui_nav_piece_stop(void *user)
{
    if (!s_pc.on || (user && user != s_pc.user)) return;
    /* the frames while it moved (a still piece sends none) */
    uint32_t frames = s_pc.mframes;
    uint32_t ms = (uint32_t)((s_pc.mlast - s_pc.mfirst) / 1000);
    if (s_pc.n) {
        ESP_LOGI(TAG, "piece %s: %lu frames in %lu ms moving (%lu fps), drawing %lu us per frame (max %lu), "  // log-ok: fixed piece name, timings only
                 "longest gap between frames %lu us, %lu later than 20 ms",
                 s_pc.name, (unsigned long)frames, (unsigned long)ms,
                 (unsigned long)(ms && frames > 1 ? (frames - 1) * 1000 / ms : 0),
                 (unsigned long)(s_pc.us / s_pc.n), (unsigned long)s_pc.max_us, (unsigned long)s_pc.gap_max,
                 (unsigned long)s_pc.late);
    }
    s_pc.on = false;
    piece_moving(false);
    piece_hook(false);
    if (s_pc.timer) lv_timer_delete(s_pc.timer);
    s_pc.timer = NULL;
    if (s_pc.img) lv_obj_delete(s_pc.img);
    s_pc.img = NULL;
    /* the picture can show what was typed */
    if (s_pc.px) {
        memset(s_pc.px, 0, s_pc.bytes);
        heap_caps_free(s_pc.px);
    }
    s_pc.px = NULL;
    ui_piece_end_cb_t end = s_pc.end;
    void *u = s_pc.user;
    s_pc.end = NULL;
    s_pc.user = NULL;
    if (end) end(u);
}

static void piece_press(lv_event_t *e)
{
    (void)e;
    if (s_pc.on && !s_pc.keep) ui_nav_piece_stop(NULL);
}

bool ui_nav_piece(const char *name, const lv_area_t *a, bool keep, ui_piece_draw_cb_t draw,
                  ui_piece_end_cb_t end, void *user)
{
    ui_nav_piece_stop(NULL);
    int32_t w = lv_area_get_width(a), h = lv_area_get_height(a);
    if (s_hold || !draw || w <= 0 || h <= 0 || w * h > PIECE_MAX_PX || s_tr.on) return false;
    size_t bytes = (size_t)w * h * 4;
    uint8_t *px = heap_caps_aligned_calloc(64, 1, (bytes + 63) & ~(size_t)63, MALLOC_CAP_SPIRAM);
    if (!px) return false;
    memset(&s_pc, 0, sizeof(s_pc));
    s_pc.on = true;
    s_pc.keep = keep;
    s_pc.name = name;
    s_pc.px = px;
    s_pc.bytes = bytes;
    s_pc.w = w;
    s_pc.h = h;
    s_pc.draw = draw;
    s_pc.end = end;
    s_pc.user = user;
    s_pc.dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    s_pc.dsc.header.cf = LV_COLOR_FORMAT_ARGB8888;
    s_pc.dsc.header.w = (uint32_t)w;
    s_pc.dsc.header.h = (uint32_t)h;
    s_pc.dsc.header.stride = (uint32_t)w * 4;
    s_pc.dsc.data = px;
    s_pc.dsc.data_size = (uint32_t)bytes;
    s_pc.img = lv_image_create(lv_layer_top());
    lv_obj_remove_style_all(s_pc.img);
    lv_obj_set_clickable(s_pc.img, false);
    lv_obj_set_pos(s_pc.img, a->x1, a->y1);
    lv_obj_set_size(s_pc.img, w, h);
    lv_image_set_src(s_pc.img, &s_pc.dsc);
    s_pc.t0 = esp_timer_get_time();
    s_pc.timer = lv_timer_create(piece_tick, 1, NULL);
    lv_timer_pause(s_pc.timer);         /* runs while it moves */
    piece_hook(true);
    if (!piece_draw()) {
        ui_nav_piece_stop(NULL);
        return false;
    }
    return true;
}

void ui_nav_piece_poke(void)
{
    /* drawn now: a still piece has no frames that would draw it */
    if (s_pc.on && !piece_draw()) ui_nav_piece_stop(NULL);
}

void ui_nav_piece_look(int32_t dy, lv_opa_t opa)
{
    if (!s_pc.on) return;
    if (lv_obj_get_style_translate_y(s_pc.img, 0) != dy) lv_obj_set_style_translate_y(s_pc.img, dy, 0);
    if (lv_obj_get_style_opa(s_pc.img, 0) != opa) lv_obj_set_style_opa(s_pc.img, opa, 0);
}

void ui_nav_piece_release(void)
{
    s_pc.keep = false;
}

/* ---- the calculator lock (ui_lock.c) ---- */

lv_draw_buf_t *ui_nav_snap_obj(lv_obj_t *obj)
{
    bool hidden = lv_obj_is_hidden(obj);
    lv_obj_set_hidden(obj, false);
    lv_obj_update_layout(obj);
    lv_draw_buf_t *b = ui_big_snap(obj, FB_CF);
    lv_obj_set_hidden(obj, hidden);
    if (b) cache_out(b, 0, b->header.h - 1);
    return b;
}

/* a running transition ends where it is (the lock) */
static void tr_abort(void)
{
    if (s_tr.on && s_tr.tr == UI_TR_ROWS) {
        rows_stop();
        return;
    }
    rows_free();
    if (!s_tr.on) return;
    lv_anim_delete(&s_tr, NULL);
    ui_page_t *show = s_tr.show;
    void (*done)(void) = s_tr.done;
    tr_free();
    s_tr.on = false;
    render_full(false);
    show_page(show);
    if (done) done();
}

void ui_nav_snap_free(lv_draw_buf_t **b)
{
    if (!b || !*b) return;
    wipe_buf(*b);
    drop_buf(b);
}

/* Unlock: the push between the lock's image, which is not a page, and the
 * chats with their rows; with parts (the calculator's keys) the grand
 * opening (ui_opening.h) instead */
static bool unlock_go(lv_draw_buf_t *calc, void (*done)(void));

bool ui_nav_unlock_push(lv_draw_buf_t *calc, void (*done)(void))
{
    s_open_parts = NULL;
    return unlock_go(calc, done);
}

bool ui_nav_unlock_open(lv_draw_buf_t *calc, const ui_open_part_t *parts, int n, void (*done)(void))
{
    s_open_parts = parts;
    s_open_n = n;
    bool ok = unlock_go(calc, done);
    s_open_parts = NULL;
    return ok;
}

static bool unlock_go(lv_draw_buf_t *calc, void (*done)(void))
{
    ui_page_t *top = s_wait.page ? s_wait.old : ui_nav_top();
    bool ok = false;
    if (!s_tr.on && top && calc) {
        int64_t t = esp_timer_get_time();
        wait_cancel();
        /* behind the opening circle everything is there already */
        const bool open = s_open_parts != NULL;
        if (top->rows_box && !open) rows_snap(top, top->rows_box);
        lv_draw_buf_t *over = snap(top, has_dock(top), false, false);
        if (!open) {
            rows_bare_snap(top, has_dock(top));
            rows_unbare();
        }
        memset(&s_tr, 0, sizeof(s_tr));
        s_tr.trig = t;
        s_tr.tr = open ? UI_TR_OPEN : UI_TR_PUSH;
        s_tr.show = top;
        s_tr.wipe = true;
        s_tr.buf_under = calc;
        s_tr.done = done;
        s_tr.buf_over = over;
        for (int i = 0; i < s_depth; i++) lv_obj_set_hidden(s_stack[i]->root, true);
        if (!over) {
            ESP_LOGW(TAG, "snapshot failed: no transition");
            s_tr.buf_under = NULL;      /* the caller's: freed below */
            tr_free();
        } else {
            ok = tr_go(NULL, NULL, top, 0, 0, (int)((esp_timer_get_time() - t) / 1000));
            calc = NULL;                /* the transition's now */
        }
    }
    if (!ok) {
        /* not started: the image goes now, the page shows as it is */
        ui_nav_snap_free(&calc);
        show_page(ui_nav_top());
    }
    return ok;
}

void ui_nav_lock_cut(void)
{
    ui_nav_piece_stop(NULL);
    wait_cancel();
    tr_abort();
    for (int i = 0; i < s_depth; i++) lv_obj_set_hidden(s_stack[i]->root, true);
    /* Phone 17b: the dock goes too (its pulse stops) */
    ui_go_set_mode(UI_GO_OFF);
}

void ui_nav_hold(bool on)
{
    s_hold = on;
}

bool ui_nav_held(void)
{
    return s_hold;
}

void ui_nav_drop_from(bool (*match)(const ui_page_def_t *def))
{
    int keep = s_depth;
    for (int i = 0; i < s_depth; i++) {
        if (match(s_stack[i]->def)) {
            keep = i;
            break;
        }
    }
    /* the first page always stays (the chats) */
    if (keep < 1) keep = 1;
    while (s_depth > keep) {
        page_free(s_stack[--s_depth]);
        s_stack[s_depth] = NULL;
    }
    show_page(ui_nav_top());
}

void ui_nav_wipe(void)
{
    s_hold = false;
    ui_nav_piece_stop(NULL);
    wait_cancel();
    s_tr.done = NULL;
    tr_abort();
    while (s_depth > 0) {
        page_free(s_stack[--s_depth]);
        s_stack[s_depth] = NULL;
    }
    show_page(NULL);
    /* the reveal's buffers went with the transition (tr_abort); the
     * scaling's rows held parts of a message */
    if (s_sc_row[0]) memset(s_sc_row[0], 0, SC_W * (2 + 2 + 8));
    if (s_screen) lv_obj_invalidate(s_screen);
}

void ui_nav_fade(void (*change)(void))
{
    live_stop();
    ui_page_t *top = ui_nav_top();
    lv_draw_buf_t *old = NULL;
    int64_t t = esp_timer_get_time();
    if (top && !s_tr.on && !s_wait.page) old = snap(top, has_dock(top), false, false);
    if (change) change();
    for (int i = 0; i < s_depth; i++) s_stack[i]->dirty = true;
    if (top) {
        show_dirty(top);
        ui_go_set_mode(go_of(top));
        ui_go_set_look(top->go_look);
    }
    lv_draw_buf_t *now = old ? snap(top, has_dock(top), false, false) : NULL;
    if (!now) {
        drop_buf(&old);
        show_page(top);
        return;
    }
    memset(&s_tr, 0, sizeof(s_tr));
    s_tr.trig = t;
    s_tr.tr = UI_TR_FADE;
    s_tr.show = top;
    s_tr.buf_under = now;
    s_tr.buf_over = old;
    for (int i = 0; i < s_depth; i++) lv_obj_set_hidden(s_stack[i]->root, true);
    if (!tr_go(NULL, NULL, top, 0, 0, (int)((esp_timer_get_time() - t) / 1000))) show_page(top);
}

void ui_nav_rebuild(ui_page_t *p)
{
    live_stop();
    if (!p) return;
    page_clean(p);
    page_build(p);
}

void ui_nav_rebuild_below(void)
{
    for (int i = 0; i < s_depth - 1; i++) s_stack[i]->dirty = true;
}

void ui_nav_rebuild_kind(const ui_page_def_t *def)
{
    for (int i = 0; i < s_depth - 1; i++) {
        if (s_stack[i]->def == def) s_stack[i]->dirty = true;
    }
}

void ui_nav_rebuild_all(void)
{
    for (int i = 0; i < s_depth; i++) s_stack[i]->dirty = true;
    ui_page_t *top = ui_nav_top();
    if (top) show_dirty(top);
    /* the dock's labels follow the language */
    if (top) ui_go_set_mode(go_of(top));
}

static bool page_open(const ui_page_t *p)
{
    for (int i = 0; i < s_depth; i++) {
        if (s_stack[i] == p) return true;
    }
    return false;
}

void ui_nav_event(const sg_event_t *e)
{
    /* a handler may close pages: the link page goes back to the chats
     * when its invitation was used, the menu below it with it. The
     * pages open when the event came, each only while still open */
    ui_page_t *pages[STACK_MAX];
    int n = s_depth;
    memcpy(pages, s_stack, sizeof(pages[0]) * (size_t)n);
    for (int i = n - 1; i >= 0; i--) {
        ui_page_t *p = pages[i];
        if (page_open(p) && p->def->event) p->def->event(p, e);
    }
}

void ui_nav_back(void)
{
    live_stop();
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

/* the shared block is needed at once (Argon2id got no memory): the
 * running transition and the rows end where they are, their images go */
static void big_release(void)
{
    ESP_LOGW(TAG, "the shared block is needed at once: the transition ends here");
    tr_abort();
}

void ui_nav_init(lv_obj_t *screen)
{
    if (s_screen) return;              /* again after an unlock: all kept */
    s_screen = screen;
    s_pages = ui_box(screen);
    lv_obj_set_size(s_pages, UI_W, UI_H);
    ui_spring_init();
    ui_big_init(big_release);
    lv_timer_create(tick_cb, 1000, NULL);
    lv_display_add_event_cb(lv_display_get_default(), frame_cb, LV_EVENT_REFR_READY, NULL);
    lv_display_add_event_cb(lv_display_get_default(), render_cb, LV_EVENT_RENDER_START, NULL);
    lv_display_add_event_cb(lv_display_get_default(), render_cb, LV_EVENT_RENDER_READY, NULL);
    lv_display_add_event_cb(lv_display_get_default(), render_cb, LV_EVENT_FLUSH_START, NULL);
}

/* tests (Phone 24b): a frame series grabs a frame only once the PPA has composed all of it */
void ui_nav_ppa_wait(void)
{
    if (s_ppa_q) q_wait();
}
