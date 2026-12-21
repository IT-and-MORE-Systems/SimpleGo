/**
 * SimpleGo - ui_bcache.c
 * Phone 19i: a conversation's message bubbles as finished pictures (see
 * ui_bcache.h).
 *
 * How a bubble is drawn from its pictures, and why it is the same frame:
 * - LVGL mixes colours in an ARGB8888 buffer with a rounded division by
 *   255 and in the RGB888 frame with a shift by 8, so a picture with an
 *   alpha channel would not give the same pixels. The pictures are RGB888,
 *   drawn by LVGL's own units into a buffer at the bubble's place, and only
 *   the pixels that do not depend on what lies under the bubble are copied
 *   from them: per row one run, the bubble minus its antialiased corners.
 * - Those corners (the squares of the radius at each corner) are drawn by
 *   LVGL as before, over the sky: the bubble's background and its corner
 *   piece, the same draw calls LVGL makes, only clipped to the squares.
 *   Then the run is copied over them. The copy runs on draw units of their
 *   own (CPU memcpy on their own tasks, beside LVGL's software units).
 * - Each picture is checked when it is made: outside its runs, in the
 *   corner squares, the full bubble must equal its background and corner
 *   piece alone (no text reaches a pixel that shows the sky), and the runs
 *   must cover everything outside the squares. A bubble that fails is left
 *   to LVGL.
 * - A bubble is drawn from its pictures only on an RGB888 layer at full
 *   opacity without recolour (not while it fades or scales in).
 * - Phone 24f: the sky under a bubble's inner rows (all but the corner
 *   squares' rows: one run of the whole width each) is overwritten by the
 *   copy anyway. ui_bcache_cover tells the sky, as it is drawn, which inner
 *   rows will be copied in this pass (the same checks bc_draw makes, along
 *   the bubble's parents); the sky leaves them out and draws the rest of
 *   those rows as narrow parts, which the copy units copy too. Such a part
 *   and a bubble's inner band do not overlap, so neither waits for the
 *   other (before, each band waited for the sky's strip under it, and the
 *   sky is one PPA copy after the other). A bubble foretold but not drawn
 *   from its pictures has the sky drawn under it first (ui_bcache_under).
 * - Phone 24f: the CPU copies in PSRAM at about 40 MB/s per unit (a write
 *   first reads its cache line), the PPA about four times that. An inner
 *   band (all its rows one run of the whole width) is marked to wait for
 *   everything before it in its rows (its task's area: the whole rows);
 *   its rows from a multiple of 4 to before the next (whole 128 byte cache
 *   lines, no line shared with another row) are written back, copied by
 *   the PPA and dropped from the cache; the rows at its ends by the CPU.
 *   Nothing else writes those rows meanwhile (they wait for it).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_bcache.h"
#include "ui_nav.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "sodium.h"
#include "misc/lv_area_private.h"
#include "display/lv_display_private.h"
#include "core/lv_obj_private.h"
#include "core/lv_refr_private.h"
#include "draw/lv_draw_private.h"
#include "draw/lv_draw_image_private.h"
#include "core/lv_obj_draw_private.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "p4_broker.h"
#include "esp_cache.h"
#include "driver/ppa.h"

/* LVGL's own (lv_draw.c), used by its snapshot the same way */
void lv_draw_dispatch_wait_for_request(void);
void lv_draw_unit_send_event(const char *name, lv_event_code_t code, void *param);

static const char *TAG = "UI_BCACHE";

#define TILE_ROWS       96              /* rows per picture tile */
#define CAP_BYTES       (1536u * 1024u) /* all tiles together, never more */
#define KEEP_BYTES      (1024u * 1024u) /* tiles out of the near range stay up to this */
#include "sdkconfig.h"
/* Phone 24f, tests: "bcache ppa 0": inner bands by the CPU; "bcache cover 0":
 * the sky drawn whole (both 0: the drawing as before this branch) */
static bool s_t_noppa, s_t_nocover;
static volatile uint32_t s_tm_ppa_rows; /* Phone 24f, tests: rows the PPA copied */
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
/* Phone 24e, tests: "bcache cap KB KEEPKB", "bcache tall PX" (bubbles taller left to LVGL; 0: none) */
static uint32_t s_t_cap = CAP_BYTES, s_t_keep = KEEP_BYTES;
static int32_t s_t_tall;
#undef CAP_BYTES
#undef KEEP_BYTES
#define CAP_BYTES s_t_cap
#define KEEP_BYTES s_t_keep
void ui_bcache_test(const char *s)
{
    unsigned a = 0, b = 0;
    int t = 0;
    if (sscanf(s, "cap %u %u", &a, &b) == 2 && a >= 256 && b <= a) {
        s_t_cap = a * 1024u;
        s_t_keep = b * 1024u;
    } else if (sscanf(s, "tall %d", &t) == 1 && t >= 0) {
        s_t_tall = t;
    } else if (sscanf(s, "cover %d", &t) == 1) {
        s_t_nocover = t == 0;
    } else if (sscanf(s, "ppa %d", &t) == 1) {
        s_t_noppa = t == 0;
    }
    ESP_LOGI(TAG, "bcache test: cap %u KB, keep %u KB, taller than %ld px left to LVGL, sky beside the bubbles %s, "
             "inner bands by the PPA %s", (unsigned)(s_t_cap / 1024), (unsigned)(s_t_keep / 1024), (long)s_t_tall,
             s_t_nocover ? "off" : "on", s_t_noppa ? "off" : "on");
}
#endif
#define TICK_MS         16
#define BUILD_US_IDLE   10000           /* tile making per tick, list at rest */
#define BUILD_US_MOVING 3000            /* while it scrolls: only what is about to show */
#define BC_UNIT_ID      92
#define BC_SCORE        40              /* LVGL's PPA unit 70, the sky's strips 60 */
#define BC_UNITS        2
#define BAND_ROWS       32              /* a copy task's rows: follows the sky's strips down */
#define SW_UNIT_ID      1               /* LVGL's software units (lv_draw_sw.c) */

typedef struct bc_s {
    struct bc_s *next;
    lv_image_dsc_t img;                 /* the copy task's source: names this entry */
    lv_obj_t *obj, *corner, *corner2;   /* Phone 24: a block has up to two corner pieces */
    int32_t w, h, r;                    /* the size the tiles are for; the corner square */
    uint16_t ntiles;
    uint8_t **tile;                     /* RGB888, w * 3 per row, NULL: not made */
    int16_t *run;                       /* per row: first and end column copied */
    size_t bytes;
    bool bad;                           /* left to LVGL until it changes */
    bool held;                          /* ui_bcache_hold */
    /* Phone 24f: the inner rows the sky left out in this pass (cv_layer) */
    lv_layer_t *cv_layer;
    lv_area_t cv_rect;
    bool cv_hit;                        /* drawn from its pictures there */
} bc_t;

static bc_t *s_all;
static lv_obj_t *s_list;
static lv_timer_t *s_timer;
static bool s_off;                      /* tests: pictures not used */
static bool s_paused;                   /* Phone 24a: Standby: no picture is held or made */
static bool s_snap;                     /* a picture is being drawn: the bubble draws itself */
static size_t s_bytes;
static int32_t s_last_scroll;
static uint32_t s_hits, s_miss, s_made, s_failed, s_freed;
static int64_t s_make_us, s_make_max_us;
/* Phone 24f: the sky's narrow parts (plain RGB888 pictures copied by the
 * copy units) and how the sky is drawn under a bubble that was foretold */
static bool (*s_plain)(const void *src);
static void (*s_under)(lv_layer_t *layer, const lv_area_t *area);
static uint32_t s_cv_marked, s_cv_lost, s_cv_under;

/* ---- memory ---- */

static void zfree(void *p, size_t n)
{
    if (!p) return;
    sodium_memzero(p, n);
    heap_caps_free(p);
}

static size_t tile_bytes(const bc_t *c, int i)
{
    int32_t rows = LV_MIN(TILE_ROWS, c->h - i * TILE_ROWS);
    return (size_t)c->w * 3 * (size_t)rows;
}

static void tile_free(bc_t *c, int i)
{
    if (!c->tile || !c->tile[i]) return;
    size_t n = tile_bytes(c, i);
    zfree(c->tile[i], n);
    c->tile[i] = NULL;
    c->bytes -= n;
    s_bytes -= n;
    s_freed++;
}

/* every tile, the run table, the size: made anew when next wanted */
static void drop(bc_t *c)
{
    if (c->tile) {
        for (int i = 0; i < c->ntiles; i++) tile_free(c, i);
        heap_caps_free(c->tile);
    }
    if (c->run) heap_caps_free(c->run);
    c->tile = NULL;
    c->run = NULL;
    c->ntiles = 0;
    c->w = c->h = 0;
    c->bad = false;
}

/* everything under o drawn within co (the bubble shows overflow: a child
 * outside it would be missing from its pictures) */
static bool inside(lv_obj_t *o, const lv_area_t *co)
{
    uint32_t n = lv_obj_get_child_count(o);
    for (uint32_t i = 0; i < n; i++) {
        lv_obj_t *ch = lv_obj_get_child(o, (int32_t)i);
        if (lv_obj_is_hidden(ch)) continue;
        lv_area_t a = ch->coords;
        int32_t ext = lv_obj_get_ext_draw_size(ch);
        lv_area_increase(&a, ext, ext);
        /* Phone 19j: an object that clips (a sideways scroller) shows
         * nothing outside itself, whatever its content's size */
        if (!lv_area_is_in(&a, co, 0) || (lv_obj_is_overflow_visible(ch) && !inside(ch, co))) return false;
    }
    return true;
}

static bool shape(bc_t *c)
{
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
    if (s_t_tall > 0 && lv_area_get_height(&c->obj->coords) > s_t_tall) return false;
#endif
    lv_obj_t *b = c->obj;
    int32_t w = lv_obj_get_width(b), h = lv_obj_get_height(b);
    int32_t r = lv_obj_get_style_radius(b, LV_PART_MAIN);
    if (w <= 0 || h <= 0 || r <= 0 || 2 * r > w || 2 * r > h || lv_obj_get_ext_draw_size(b) ||
        !inside(b, &b->coords))
        return false;
    c->w = w;
    c->h = h;
    c->r = r;
    c->ntiles = (uint16_t)((h + TILE_ROWS - 1) / TILE_ROWS);
    c->tile = heap_caps_calloc(c->ntiles, sizeof(uint8_t *), MALLOC_CAP_SPIRAM);
    c->run = heap_caps_malloc((size_t)h * 2 * sizeof(int16_t), MALLOC_CAP_SPIRAM);
    if (!c->tile || !c->run) {
        drop(c);
        return false;
    }
    for (int32_t y = 0; y < h; y++) {
        c->run[2 * y] = 0;
        c->run[2 * y + 1] = (int16_t)w;
    }
    c->img.header.magic = LV_IMAGE_HEADER_MAGIC;
    c->img.header.cf = LV_COLOR_FORMAT_RGB888;
    c->img.header.w = (uint32_t)w;
    c->img.header.h = (uint32_t)h;
    c->img.header.stride = (uint32_t)w * 3;
    c->img.data = (const uint8_t *)c;   /* never decoded: the copy units read the tiles */
    c->img.data_size = 0;
    return true;
}

/* ---- drawing the corners as LVGL draws them ---- */

/* the bubble's background and its corner piece, as lv_obj draws them,
 * clipped to the corner squares (squares) or not */
static void shape_draw(bc_t *c, lv_layer_t *layer, bool squares)
{
    lv_obj_t *b = c->obj;
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.base.layer = layer;
    lv_obj_init_draw_rect_dsc(b, LV_PART_MAIN, &d);
    lv_obj_t *kk[2] = { c->corner, c->corner2 };
    lv_draw_rect_dsc_t dk[2];
    for (int j = 0; j < 2; j++) {
        if (kk[j] && lv_obj_is_hidden(kk[j])) kk[j] = NULL;
        if (!kk[j]) continue;
        lv_draw_rect_dsc_init(&dk[j]);
        dk[j].base.layer = layer;
        lv_obj_init_draw_rect_dsc(kk[j], LV_PART_MAIN, &dk[j]);
    }
    lv_area_t co = b->coords, clip0 = layer->_clip_area;
    if (!squares) {
        lv_draw_rect(layer, &d, &co);
        for (int j = 0; j < 2; j++)
            if (kk[j]) lv_draw_rect(layer, &dk[j], &kk[j]->coords);
        return;
    }
    int32_t r = c->r;
    const lv_area_t sq[4] = {
        { co.x1, co.y1, co.x1 + r - 1, co.y1 + r - 1 },
        { co.x2 - r + 1, co.y1, co.x2, co.y1 + r - 1 },
        { co.x1, co.y2 - r + 1, co.x1 + r - 1, co.y2 },
        { co.x2 - r + 1, co.y2 - r + 1, co.x2, co.y2 },
    };
    for (int i = 0; i < 4; i++) {
        lv_area_t in;
        if (!lv_area_intersect(&in, &clip0, &sq[i])) continue;
        layer->_clip_area = in;
        lv_draw_rect(layer, &d, &co);
        for (int j = 0; j < 2; j++)
            if (kk[j] && lv_area_is_on(&kk[j]->coords, &in)) lv_draw_rect(layer, &dk[j], &kk[j]->coords);
        /* Phone 24f: a corner's tasks draw only in its square: what waits for
         * them is what overlaps the square, not the whole bubble (its inner
         * bands would wait for the sky under its last corner). The tasks
         * with this square as their clip (finished ones may already be
         * gone from the list: it is walked from its head, on LVGL's task) */
        for (lv_draw_task_t *t = s_t_nocover ? NULL : layer->draw_task_head; t; t = t->next) {
            lv_area_t ra;
            if (t->state != LV_DRAW_TASK_STATE_FINISHED && lv_area_is_equal(&t->clip_area, &in) &&
                lv_area_intersect(&ra, &t->_real_area, &t->clip_area))
                t->_real_area = ra;
        }
    }
    layer->_clip_area = clip0;
}

/* rows y0..y0+rows-1 of the bubble into buf (RGB888, filled with fill
 * first) by LVGL's units, at the bubble's place on the screen: all of it
 * (full) or only its background and corner piece */
static bool render(bc_t *c, bool full, int32_t y0, int32_t rows, uint8_t *buf, uint8_t fill)
{
    lv_obj_t *b = c->obj;
    uint32_t stride = (uint32_t)c->w * 3;
    memset(buf, fill, (size_t)stride * (size_t)rows);
    lv_draw_buf_t db;
    if (lv_draw_buf_init(&db, (uint32_t)c->w, (uint32_t)rows, LV_COLOR_FORMAT_RGB888, stride, buf,
                         stride * (uint32_t)rows) != LV_RESULT_OK)
        return false;
    lv_area_t a = { b->coords.x1, b->coords.y1 + y0, b->coords.x2, b->coords.y1 + y0 + rows - 1 };
    lv_layer_t layer;
    lv_layer_init(&layer);
    layer.draw_buf = &db;
    layer.display = lv_obj_get_display(b);
    layer.buf_area = a;
    layer.color_format = LV_COLOR_FORMAT_RGB888;
    layer._clip_area = a;
    layer.phy_clip_area = a;
    lv_draw_unit_send_event(NULL, LV_EVENT_CHILD_CREATED, &layer);
    lv_display_t *disp = layer.display;
    lv_display_t *disp_old = lv_refr_get_disp_refreshing();
    lv_layer_t *head_old = disp->layer_head;
    disp->layer_head = &layer;
    lv_refr_set_disp_refreshing(disp);
    s_snap = true;
    if (full) lv_obj_redraw(&layer, b);
    else shape_draw(c, &layer, false);
    layer.all_tasks_added = true;
    while (layer.draw_task_head) {
        lv_draw_dispatch_wait_for_request();
        lv_draw_dispatch();
    }
    s_snap = false;
    disp->layer_head = head_old;
    lv_refr_set_disp_refreshing(disp_old);
    lv_draw_unit_send_event(NULL, LV_EVENT_SCREEN_LOAD_START, &layer);
    lv_draw_unit_send_event(NULL, LV_EVENT_CHILD_DELETED, &layer);
    return true;
}

static inline bool same(const uint8_t *a, const uint8_t *b, int32_t x)
{
    return a[3 * x] == b[3 * x] && a[3 * x + 1] == b[3 * x + 1] && a[3 * x + 2] == b[3 * x + 2];
}

/* rows [a, e) of the corner bands: their runs, and the check that what
 * lies outside them is the background and corner piece alone */
static bool band(bc_t *c, const uint8_t *full, int32_t y0, int32_t a, int32_t e)
{
    if (a >= e) return true;
    int32_t rows = e - a, w = c->w, r = c->r;
    size_t stride = (size_t)w * 3, n = stride * (size_t)rows;
    uint8_t *kb = heap_caps_aligned_alloc(LV_DRAW_BUF_ALIGN, n, MALLOC_CAP_SPIRAM);
    uint8_t *kw = heap_caps_aligned_alloc(LV_DRAW_BUF_ALIGN, n, MALLOC_CAP_SPIRAM);
    bool ok = kb && kw && render(c, false, a, rows, kb, 0x00) && render(c, false, a, rows, kw, 0xFF);
    for (int32_t y = a; ok && y < e; y++) {
        const uint8_t *pb = kb + (size_t)(y - a) * stride, *pw = kw + (size_t)(y - a) * stride;
        const uint8_t *pf = full + (size_t)(y - y0) * stride;
        /* a pixel that is the same over black and over white does not
         * depend on what lies under it: the run, from the middle out */
        int32_t l = w / 2, e2 = w / 2;
        while (l > 0 && same(pb, pw, l - 1)) l--;
        while (e2 < w && same(pb, pw, e2)) e2++;
        if (l > r || e2 < w - r) {
            ok = false;                 /* a gap outside the corner squares */
            break;
        }
        for (int32_t x = 0; x < w && ok; x++)
            if ((x < l || x >= e2) && !same(pf, pb, x)) ok = false;   /* something more than the shape */
        c->run[2 * y] = (int16_t)l;
        c->run[2 * y + 1] = (int16_t)e2;
    }
    zfree(kb, n);
    zfree(kw, n);
    return ok;
}

static bool tile_make(bc_t *c, int i)
{
    int64_t t0 = esp_timer_get_time();
    int32_t y0 = i * TILE_ROWS, rows = LV_MIN(TILE_ROWS, c->h - y0);
    size_t n = tile_bytes(c, i);
    uint8_t *px = heap_caps_aligned_alloc(LV_DRAW_BUF_ALIGN, n, MALLOC_CAP_SPIRAM);
    bool ok = px && render(c, true, y0, rows, px, 0x00);
    if (ok) ok = band(c, px, y0, y0, LV_MIN(y0 + rows, c->r)) &&
                 band(c, px, y0, LV_MAX(y0, c->h - c->r), y0 + rows);
    if (!ok) {
        zfree(px, n);
        if (px) {
            /* not a lack of memory: this bubble stays with LVGL */
            c->bad = true;
            s_failed++;
            for (int k = 0; k < c->ntiles; k++) tile_free(c, k);
        }
        return false;
    }
    c->tile[i] = px;
    c->bytes += n;
    s_bytes += n;
    s_made++;
    int64_t us = esp_timer_get_time() - t0;
    s_make_us += us;
    if (us > s_make_max_us) s_make_max_us = us;
    return true;
}

/* ---- the copy units ---- */

typedef struct {
    lv_draw_unit_t base;
    lv_draw_task_t *volatile task_act;
    SemaphoreHandle_t go, done;
    ppa_client_handle_t ppa;            /* Phone 24f: inner bands */
} bc_unit_t;

#define CACHE_LINE      128             /* the PSRAM cache line */

static int s_units;

static bc_t *bc_of_src(const void *src)
{
    for (bc_t *c = s_all; c; c = c->next)
        if (src == &c->img) return c;
    return NULL;
}

/* Phone 24f: a narrow part of the sky: an opaque RGB888 picture with its
 * own stride, drawn 1:1 at full opacity onto an RGB888 layer (a plain copy) */
static bool plain_ok(const lv_draw_task_t *t)
{
    const lv_draw_image_dsc_t *d = t->draw_dsc;
    if (!s_plain || !s_plain(d->src)) return false;
    const lv_image_dsc_t *s = d->src;
    lv_layer_t *layer = t->target_layer;
    return s->header.cf == LV_COLOR_FORMAT_RGB888 && layer && layer->color_format == LV_COLOR_FORMAT_RGB888 &&
           d->opa >= LV_OPA_MAX && t->opa >= LV_OPA_MAX && d->rotation == 0 && d->scale_x == LV_SCALE_NONE &&
           d->scale_y == LV_SCALE_NONE && d->skew_x == 0 && d->skew_y == 0 && d->recolor_opa <= LV_OPA_MIN &&
           d->blend_mode == LV_BLEND_MODE_NORMAL && !d->bitmap_mask_src && !d->tile && !d->colorkey &&
           d->clip_radius == 0 &&
           lv_area_get_width(&t->area) == (int32_t)s->header.w && lv_area_get_height(&t->area) == (int32_t)s->header.h;
}

static int32_t bc_evaluate(lv_draw_unit_t *u, lv_draw_task_t *t)
{
    (void)u;
    if (s_snap && (t->type == LV_DRAW_TASK_TYPE_FILL || t->type == LV_DRAW_TASK_TYPE_IMAGE)) {
        /* a picture being made: LVGL's software units, not its PPA unit.
         * The PPA lost rows in a buffer whose rows do not start on a cache
         * line (the first two rows of a chat picture, seen in 19i); what
         * it takes are plain copies and opaque fills, the same bytes */
        t->preference_score = 0;
        t->preferred_draw_unit_id = SW_UNIT_ID;
        return 1;
    }
    if (t->type != LV_DRAW_TASK_TYPE_IMAGE) return 0;
    const lv_draw_image_dsc_t *d = t->draw_dsc;
    if (!bc_of_src(d->src) && !plain_ok(t)) return 0;
    if (t->preference_score > BC_SCORE) {
        t->preference_score = BC_SCORE;
        t->preferred_draw_unit_id = BC_UNIT_ID;
    }
    return 1;
}

static int32_t bc_dispatch(lv_draw_unit_t *du, lv_layer_t *layer)
{
    bc_unit_t *u = (bc_unit_t *)du;
    if (u->task_act) return 0;
    lv_draw_task_t *t = NULL;
    do {
        t = lv_draw_get_available_task(layer, t, BC_UNIT_ID);
    } while (t && t->preferred_draw_unit_id != BC_UNIT_ID);
    if (!t) return LV_DRAW_UNIT_IDLE;
    if (lv_draw_layer_alloc_buf(layer) == NULL) {
        t->state = LV_DRAW_TASK_STATE_FAILED;
        return LV_DRAW_UNIT_IDLE;
    }
    t->state = LV_DRAW_TASK_STATE_IN_PROGRESS;
    t->draw_unit = du;
    u->task_act = t;
    xSemaphoreGive(u->go);
    return 1;
}

static int32_t bc_wait(lv_draw_unit_t *du)
{
    bc_unit_t *u = (bc_unit_t *)du;
    while (u->task_act) xSemaphoreTake(u->done, pdMS_TO_TICKS(5));
    return 0;
}

static void bc_copy(lv_draw_task_t *t)
{
    const lv_draw_image_dsc_t *d = t->draw_dsc;
    lv_layer_t *layer = t->target_layer;
    lv_draw_buf_t *buf = layer->draw_buf;
    lv_area_t a;
    if (!lv_area_intersect(&a, &t->area, &t->clip_area) || !lv_area_intersect(&a, &a, &layer->buf_area)) return;
    uint32_t stride = buf->header.stride;
    if (!bc_of_src(d->src)) {
        /* Phone 24f: a narrow part of the sky, row by row */
        const lv_image_dsc_t *s = d->src;
        size_t n = (size_t)lv_area_get_width(&a) * 3;
        for (int32_t y = a.y1; y <= a.y2; y++)
            memcpy(buf->data + (size_t)(y - layer->buf_area.y1) * stride + (size_t)(a.x1 - layer->buf_area.x1) * 3,
                   s->data + (size_t)(y - t->area.y1) * s->header.stride + (size_t)(a.x1 - t->area.x1) * 3, n);
        return;
    }
    const bc_t *c = (const bc_t *)((const uint8_t *)d->src - offsetof(bc_t, img));
    /* the bubble's place: its band is t->area */
    int32_t bx = d->image_area.x1, by = d->image_area.y1, tstride = c->w * 3;
    /* Phone 24f: an inner band (its task waits for the whole rows): the rows
     * of whole cache lines by the PPA, within one tile */
    int32_t m1 = a.y2 + 1, m2 = a.y2;
    bc_unit_t *u = (bc_unit_t *)t->draw_unit;
    if (u && u->ppa && !s_t_noppa && t->_real_area.x1 <= layer->buf_area.x1 && t->_real_area.x2 >= layer->buf_area.x2 &&
        stride == (uint32_t)lv_area_get_width(&layer->buf_area) * 3 && !((uintptr_t)buf->data & (CACHE_LINE - 1)) &&
        (stride * 4) % CACHE_LINE == 0) {
        int32_t b1 = a.y1 - layer->buf_area.y1, b2 = a.y2 - layer->buf_area.y1;   /* buffer rows */
        int32_t q1 = (b1 + 3) & ~3, q2 = ((b2 + 1) & ~3) - 1;
        int32_t ry1 = q1 + layer->buf_area.y1 - by, ry2 = q2 + layer->buf_area.y1 - by;   /* bubble rows */
        if (q2 >= q1 && ry1 / TILE_ROWS == ry2 / TILE_ROWS && c->tile[ry1 / TILE_ROWS]) {
            int32_t l = LV_MAX(0, a.x1 - bx), e = LV_MIN(c->w, a.x2 - bx + 1);
            bool full = e > l;
            for (int32_t ry = ry1; full && ry <= ry2; ry++) full = c->run[2 * ry] == 0 && c->run[2 * ry + 1] == c->w;
            if (full) {
                uint8_t *dst = buf->data + (size_t)q1 * stride;
                size_t n = (size_t)(q2 - q1 + 1) * stride;
                esp_cache_msync(dst, n, ESP_CACHE_MSYNC_FLAG_DIR_C2M);      /* what the sky's parts wrote */
                const uint8_t *px = c->tile[ry1 / TILE_ROWS];
                int32_t th = LV_MIN(TILE_ROWS, c->h - (ry1 / TILE_ROWS) * TILE_ROWS);
                ppa_blend_oper_config_t pc = {
                    .in_bg = { .buffer = px, .pic_w = (uint32_t)c->w, .pic_h = (uint32_t)th,
                               .block_w = (uint32_t)(e - l), .block_h = (uint32_t)(q2 - q1 + 1),
                               .block_offset_x = (uint32_t)l, .block_offset_y = (uint32_t)(ry1 % TILE_ROWS),
                               .blend_cm = PPA_BLEND_COLOR_MODE_RGB888 },
                    .bg_alpha_update_mode = PPA_ALPHA_FIX_VALUE, .bg_alpha_fix_val = 0xFF,
                    .in_fg = { .buffer = buf->data, .pic_w = buf->header.w, .pic_h = buf->header.h,
                               .block_w = (uint32_t)(e - l), .block_h = (uint32_t)(q2 - q1 + 1),
                               .block_offset_x = (uint32_t)(bx + l - layer->buf_area.x1), .block_offset_y = (uint32_t)q1,
                               .blend_cm = PPA_BLEND_COLOR_MODE_A8 },
                    .fg_alpha_update_mode = PPA_ALPHA_FIX_VALUE, .fg_alpha_fix_val = 0,
                    .out = { .buffer = buf->data, .buffer_size = buf->data_size, .pic_w = buf->header.w,
                             .pic_h = buf->header.h, .block_offset_x = (uint32_t)(bx + l - layer->buf_area.x1),
                             .block_offset_y = (uint32_t)q1, .blend_cm = PPA_BLEND_COLOR_MODE_RGB888 },
                    .mode = PPA_TRANS_MODE_BLOCKING,
                };
                if (ppa_do_blend(u->ppa, &pc) == ESP_OK) {
                    esp_cache_msync(dst, n, ESP_CACHE_MSYNC_FLAG_DIR_M2C);
                    s_tm_ppa_rows += (uint32_t)(q2 - q1 + 1);
                    m1 = q1 + layer->buf_area.y1;
                    m2 = q2 + layer->buf_area.y1;
                }
            }
        }
    }
    for (int32_t y = a.y1; y <= a.y2; y++) {
        if (y >= m1 && y <= m2) continue;       /* by the PPA */
        int32_t ry = y - by;
        const uint8_t *px = c->tile[ry / TILE_ROWS];
        if (!px) continue;              /* checked when the task was made */
        int32_t l = LV_MAX(c->run[2 * ry], a.x1 - bx), e = LV_MIN(c->run[2 * ry + 1], a.x2 - bx + 1);
        if (l >= e) continue;
        memcpy(buf->data + (size_t)(y - layer->buf_area.y1) * stride + (size_t)(bx + l - layer->buf_area.x1) * 3,
               px + (size_t)(ry % TILE_ROWS) * (size_t)tstride + (size_t)l * 3, (size_t)(e - l) * 3);
    }
}

#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
/* Phone 24f, tests: what the copy units did since ui_bcache_timing(true) */
static volatile uint32_t s_tm_n, s_tm_us[BC_UNITS];
static volatile uint64_t s_tm_bytes;
static bc_unit_t *s_tm_unit[BC_UNITS];

void ui_bcache_timing(bool reset)
{
    if (!reset) {
        ESP_LOGI(TAG, "copy units: %lu tasks, busy %lu + %lu us, %llu KB copied (%lu rows by the PPA); inner rows "
                 "left out by the sky: %lu, not drawn from pictures %lu, sky drawn under them %lu", (unsigned long)s_tm_n,
                 (unsigned long)s_tm_us[0], (unsigned long)s_tm_us[1], (unsigned long long)(s_tm_bytes / 1024),
                 (unsigned long)s_tm_ppa_rows, (unsigned long)s_cv_marked, (unsigned long)s_cv_lost,
                 (unsigned long)s_cv_under);
    }
    s_tm_ppa_rows = 0;
    s_cv_marked = s_cv_lost = s_cv_under = 0;
    s_tm_n = 0;
    s_tm_bytes = 0;
    for (int i = 0; i < BC_UNITS; i++) s_tm_us[i] = 0;
}

static size_t copy_bytes(lv_draw_task_t *t)
{
    lv_area_t a;
    if (!lv_area_intersect(&a, &t->area, &t->clip_area)) return 0;
    return (size_t)lv_area_get_size(&a) * 3;
}
#endif

static void bc_task(void *arg)
{
    bc_unit_t *u = arg;
    for (;;) {
        xSemaphoreTake(u->go, portMAX_DELAY);
        lv_draw_task_t *t = u->task_act;
        if (!t) continue;
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
        int64_t tm0 = esp_timer_get_time();
#endif
        bc_copy(t);
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
        int ui = u == s_tm_unit[1] ? 1 : 0;
        s_tm_us[ui] += (uint32_t)(esp_timer_get_time() - tm0);
        s_tm_bytes += copy_bytes(t);
        s_tm_n++;
#endif
        t->state = LV_DRAW_TASK_STATE_FINISHED;
        u->task_act = NULL;
        xSemaphoreGive(u->done);
        lv_draw_dispatch_request();
    }
}

static const p4_holder_t s_holder;      /* Phone 19w (below) */

static void units_init(void)
{
    static bool tried;
    if (tried) return;
    tried = true;
    p4_broker_add(&s_holder);
    for (int i = 0; i < BC_UNITS; i++) {
        bc_unit_t *u = lv_draw_create_unit(sizeof(bc_unit_t));
        u->base.name = "SG_BUBBLES";
        ppa_client_config_t pcfg = { .oper_type = PPA_OPERATION_BLEND, .max_pending_trans_num = 1,
                                     .data_burst_length = PPA_DATA_BURST_LENGTH_128 };
        size_t f0 = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
        if (ppa_register_client(&pcfg, &u->ppa) != ESP_OK) u->ppa = NULL;     /* Phone 24f: inner bands */
        ESP_LOGI(TAG, "copy unit %d: PPA client %s (internal RAM %d bytes)", i, u->ppa ? "registered" : "missing",
                 (int)(f0 - heap_caps_get_free_size(MALLOC_CAP_INTERNAL)));
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
        s_tm_unit[i] = u;
#endif
        u->go = xSemaphoreCreateBinary();
        u->done = xSemaphoreCreateBinary();
        if (!u->go || !u->done ||
            xTaskCreatePinnedToCore(bc_task, "sg_bubbles", 3072, u, 3, NULL, i) != pdPASS) {
            ESP_LOGW(TAG, "no task for a bubbles' copy unit");
            continue;                   /* takes no task */
        }
        u->base.evaluate_cb = bc_evaluate;
        u->base.dispatch_cb = bc_dispatch;
        u->base.wait_for_finish_cb = bc_wait;
        s_units++;
    }
}

/* ---- the bubble's events ---- */

/* Phone 24f: a bubble the sky left its inner rows to is not drawn from its
 * pictures after all: the sky under them first (the same pixels as before) */
static void not_drawn(bc_t *c, lv_layer_t *layer)
{
    if (c->cv_layer != layer) return;
    lv_area_t a;
    if (s_under && lv_area_intersect(&a, &c->cv_rect, &layer->_clip_area)) {
        s_under(layer, &a);
        s_cv_under++;
    }
    c->cv_layer = NULL;
}

static void bc_draw(lv_event_t *e)
{
    bc_t *c = lv_event_get_user_data(e);
    lv_layer_t *layer = lv_event_get_layer(e);
    if (s_snap || s_off || !s_units || !s_list || c->bad || c->held || !c->tile) {
        not_drawn(c, layer);
        return;
    }
    lv_obj_t *b = c->obj;
    lv_area_t co = b->coords, in;
    if (!lv_area_intersect(&in, &co, &layer->_clip_area)) return;
    if (layer->color_format != LV_COLOR_FORMAT_RGB888 || layer->opa != LV_OPA_COVER || layer->recolor.alpha ||
        lv_area_get_width(&co) != c->w || lv_area_get_height(&co) != c->h) {
        s_miss++;
        not_drawn(c, layer);
        return;
    }
    for (int32_t i = (in.y1 - co.y1) / TILE_ROWS; i <= (in.y2 - co.y1) / TILE_ROWS; i++)
        if (!c->tile[i]) {
            s_miss++;
            not_drawn(c, layer);
            return;
        }
    s_hits++;
    if (c->cv_layer == layer) c->cv_hit = true;
    shape_draw(c, layer, true);
    lv_draw_image_dsc_t d;
    lv_draw_image_dsc_init(&d);
    d.src = &c->img;
    d.base.obj = b;
    d.image_area = co;
    /* in bands of screen rows: each waits only for the sky under it, and
     * the two copy units share them */
    for (int32_t y = in.y1 - LV_ABS(in.y1) % BAND_ROWS; y <= in.y2; y += BAND_ROWS) {
        lv_area_t band = { co.x1, LV_MAX(y, co.y1), co.x2, LV_MIN(y + BAND_ROWS - 1, co.y2) };
        lv_area_t part;
        if (!lv_area_intersect(&part, &band, &in)) continue;
        lv_draw_image(layer, &d, &band);
        /* Phone 24f: an inner band waits for everything before it in its rows
         * and everything after it there waits for it: the PPA copies its rows
         * of whole cache lines (bc_copy) */
        if (!s_t_noppa && part.y1 >= co.y1 + c->r && part.y2 <= co.y2 - c->r && lv_area_get_height(&part) >= 4) {
            lv_draw_task_t *tl = layer->draw_task_head;
            while (tl && tl->next) tl = tl->next;
            if (tl && tl->type == LV_DRAW_TASK_TYPE_IMAGE && ((lv_draw_image_dsc_t *)tl->draw_dsc)->src == &c->img) {
                tl->_real_area.x1 = layer->buf_area.x1;
                tl->_real_area.x2 = layer->buf_area.x2;
            }
        }
    }
    /* no class drawing, and no children: lv_obj_redraw skips them at a
     * layer opacity of 0, lv_obj_refr puts the opacity back after it */
    layer->opa = LV_OPA_TRANSP;
    lv_event_stop_processing(e);
}

static void bc_sized(lv_event_t *e)
{
    drop(lv_event_get_user_data(e));
}

static void bc_deleted(lv_event_t *e)
{
    bc_t *c = lv_event_get_user_data(e);
    drop(c);
    for (bc_t **pp = &s_all; *pp; pp = &(*pp)->next) {
        if (*pp == c) {
            *pp = c->next;
            break;
        }
    }
    heap_caps_free(c);
}

/* ---- which tiles are kept ---- */

static bool in_list(const bc_t *c)
{
    lv_obj_t *row = lv_obj_get_parent(c->obj);
    if (!row || lv_obj_is_hidden(c->obj)) return false;
    /* Phone 18f: a row of the list itself (the picker's), not only a
     * bubble in a row of it */
    if (row == s_list) return true;
    return lv_obj_get_parent(row) == s_list && !lv_obj_is_hidden(row);
}

/* how far rows [y1, y2] (screen) are from the visible part */
static int32_t gap(int32_t y1, int32_t y2, const lv_area_t *v)
{
    if (y2 < v->y1) return v->y1 - y2;
    if (y1 > v->y2) return y1 - v->y2;
    return 0;
}

/* the tile farthest from the visible part, beyond near: freed */
static bool evict_farthest(const lv_area_t *v, int32_t near)
{
    bc_t *wc = NULL;
    int wi = 0;
    int32_t wg = near;
    for (bc_t *c = s_all; c; c = c->next) {
        for (int i = 0; c->tile && i < c->ntiles; i++) {
            if (!c->tile[i]) continue;
            int32_t y1 = c->obj->coords.y1 + i * TILE_ROWS, g = gap(y1, y1 + TILE_ROWS - 1, v);
            if (g > wg) {
                wg = g;
                wc = c;
                wi = i;
            }
        }
    }
    if (!wc) return false;
    tile_free(wc, wi);
    return true;
}

static void tick(lv_timer_t *t)
{
    (void)t;
    if (!s_list || s_off || s_paused || !s_units) return;
    if (ui_nav_busy()) return;          /* a page moves: its rows are pictures of their own */
    ui_page_t *top = ui_nav_top();
    lv_obj_t *o = s_list;
    while (o && (!top || o != top->root)) o = lv_obj_get_parent(o);
    if (!o) return;                     /* another page over the conversation */
    lv_obj_update_layout(s_list);
    lv_area_t v;
    lv_obj_get_coords(s_list, &v);
    /* Phone 24: blocks are wider and taller than the old bubbles: the first
     * scroll after the chat opened finds pictures for 3/4 of a screen ahead */
    int32_t vh = lv_area_get_height(&v), near = vh * 3 / 4, far = 2 * vh;
    int32_t sy = lv_obj_get_scroll_y(s_list);
    bool moving = sy != s_last_scroll;
    s_last_scroll = sy;
    /* tiles of bubbles gone from the list, and far ones, go */
    for (bc_t *c = s_all; c; c = c->next) {
        if (!c->tile) continue;
        bool mine = in_list(c);
        for (int i = 0; i < c->ntiles; i++) {
            if (!c->tile[i]) continue;
            int32_t y1 = c->obj->coords.y1 + i * TILE_ROWS;
            if (!mine || gap(y1, y1 + TILE_ROWS - 1, &v) > far) tile_free(c, i);
        }
    }
    /* out of the near range they stay while all of them fit (no making
     * again when the finger goes back and forth) */
    while (s_bytes > KEEP_BYTES && evict_farthest(&v, near)) {
    }
    /* Phone 19w: none made while Tor's heavy phases need the memory (the
     * bubbles are drawn by LVGL meanwhile, with the same pixels) */
    if (p4_broker_under_pressure()) return;
    /* the nearest missing tiles are made, in this tick's time; while the
     * list moves only the ones about to show, one per tick */
    int32_t want = moving ? vh / 4 : near;
    int64_t until = esp_timer_get_time() + (moving ? BUILD_US_MOVING : BUILD_US_IDLE);
    for (;;) {
        bc_t *best = NULL;
        int bi = 0;
        int32_t bg = INT32_MAX;
        for (bc_t *c = s_all; c; c = c->next) {
            if (c->bad || c->held || !in_list(c)) continue;
            lv_area_t co = c->obj->coords;
            if (gap(co.y1, co.y2, &v) > want) continue;
            if (!c->tile) {
                if (lv_area_get_width(&co) <= 0) continue;
                if (!shape(c)) {
                    c->bad = true;      /* too small for its corners (or no memory) */
                    continue;
                }
            }
            if (c->w != lv_area_get_width(&co) || c->h != lv_area_get_height(&co)) {
                drop(c);
                continue;               /* made at the next tick */
            }
            for (int i = 0; i < c->ntiles; i++) {
                if (c->tile[i]) continue;
                int32_t y1 = co.y1 + i * TILE_ROWS, g = gap(y1, LV_MIN(y1 + TILE_ROWS - 1, co.y2), &v);
                if (g <= want && g < bg) {
                    bg = g;
                    best = c;
                    bi = i;
                }
            }
        }
        if (!best) break;
        while (s_bytes + tile_bytes(best, bi) > CAP_BYTES && evict_farthest(&v, near)) {
        }
        if (s_bytes + tile_bytes(best, bi) > CAP_BYTES) break;
        bool ok = tile_make(best, bi);
        if (ok) lv_obj_invalidate(best->obj);   /* drawn from it from now on (same pixels) */
        if (moving || esp_timer_get_time() >= until) break;
        if (!ok && !best->bad) break;   /* out of memory */
    }
}

/* ---- Phone 24f: the inner rows the sky may leave out ---- */

/* b and its parents up to (not with) stop: drawn on the same layer at full
 * opacity without recolour, visible; *a narrowed by the parents' clipping */
static bool chain_ok(lv_obj_t *b, lv_obj_t *stop, lv_area_t *a)
{
    for (lv_obj_t *o = b; o && o != stop; o = lv_obj_get_parent(o)) {
        if (lv_obj_is_hidden(o) || lv_obj_get_layer_type(o) != LV_LAYER_TYPE_NONE ||
            lv_obj_get_style_opa(o, LV_PART_MAIN) < LV_OPA_MAX ||
            lv_obj_get_style_recolor_opa(o, LV_PART_MAIN) > LV_OPA_TRANSP)
            return false;
        if (o == b) continue;
        /* a parent that clips its children to round corners draws them on a
         * layer of their own */
        if (lv_obj_get_style_clip_corner(o, LV_PART_MAIN) && lv_obj_get_style_radius(o, LV_PART_MAIN)) return false;
        if (!lv_obj_is_overflow_visible(o) && !lv_area_intersect(a, a, &o->coords)) return false;
    }
    return true;
}

int ui_bcache_cover(lv_layer_t *layer, lv_obj_t *sky, lv_area_t *out, int max)
{
    /* the pass before: a bubble foretold and not drawn from its pictures
     * (counted; tests) */
    for (bc_t *c = s_all; c; c = c->next) {
        if (c->cv_layer && !c->cv_hit) s_cv_lost++;
        c->cv_layer = NULL;
        c->cv_hit = false;
    }
    if (s_snap || s_off || !s_units || !s_list || !layer || !sky || max <= 0) return 0;
    if (s_t_nocover) return 0;
    if (layer->color_format != LV_COLOR_FORMAT_RGB888 || layer->opa != LV_OPA_COVER || layer->recolor.alpha) return 0;
    /* the bubbles' and the sky's parents above this one are the same */
    lv_obj_t *stop = lv_obj_get_parent(sky);
    if (!stop || lv_obj_get_parent(s_list) != stop) return 0;
    int n = 0;
    for (bc_t *c = s_all; c && n < max; c = c->next) {
        if (c->bad || c->held || !c->tile) continue;
        lv_obj_t *b = c->obj;
        lv_area_t co = b->coords;
        if (lv_area_get_width(&co) != c->w || lv_area_get_height(&co) != c->h) continue;
        lv_area_t inner = { co.x1, co.y1 + c->r, co.x2, co.y2 - c->r }, a;
        if (inner.y1 > inner.y2 || !lv_area_intersect(&a, &inner, &layer->_clip_area)) continue;
        /* every tile bc_draw may ask for in this layer: those of the rows
         * of the bubble in the layer's buffer (more than its clip) */
        lv_area_t rows;
        if (!lv_area_intersect(&rows, &co, &layer->buf_area)) continue;
        bool tiles = true;
        for (int32_t i = (rows.y1 - co.y1) / TILE_ROWS; tiles && i <= (rows.y2 - co.y1) / TILE_ROWS; i++)
            tiles = c->tile[i] != NULL;
        if (!tiles || !chain_ok(b, stop, &a)) continue;
        c->cv_layer = layer;
        c->cv_rect = a;
        out[n++] = a;
        s_cv_marked++;
    }
    return n;
}

void ui_bcache_sky(bool (*plain)(const void *src), void (*under)(lv_layer_t *layer, const lv_area_t *area))
{
    s_plain = plain;
    s_under = under;
}

/* ---- API ---- */

void ui_bcache_attach2(lv_obj_t *bubble, lv_obj_t *corner, lv_obj_t *corner2)
{
    if (!bubble) return;
    units_init();
    if (!s_units) return;
    bc_t *c = heap_caps_calloc(1, sizeof(*c), MALLOC_CAP_SPIRAM);
    if (!c) return;
    c->obj = bubble;
    c->corner = corner;
    c->corner2 = corner2;
    c->next = s_all;
    s_all = c;
    lv_obj_add_event_cb(bubble, bc_draw, LV_EVENT_DRAW_MAIN | LV_EVENT_PREPROCESS, c);
    lv_obj_add_event_cb(bubble, bc_sized, LV_EVENT_SIZE_CHANGED, c);
    lv_obj_add_event_cb(bubble, bc_deleted, LV_EVENT_DELETE, c);
}

void ui_bcache_attach(lv_obj_t *bubble, lv_obj_t *corner)
{
    ui_bcache_attach2(bubble, corner, NULL);
}

void ui_bcache_dirty(lv_obj_t *bubble)
{
    for (bc_t *c = s_all; c; c = c->next)
        if (c->obj == bubble) drop(c);
}

static bc_t *bc_find(const lv_obj_t *bubble)
{
    for (bc_t *c = s_all; c; c = c->next)
        if (c->obj == bubble) return c;
    return NULL;
}

void ui_bcache_set_corner(lv_obj_t *bubble, lv_obj_t *corner)
{
    bc_t *c = bc_find(bubble);
    if (!c) return;
    drop(c);
    c->corner = corner;
}

void ui_bcache_hold(lv_obj_t *bubble, bool held)
{
    bc_t *c = bc_find(bubble);
    if (!c || c->held == held) return;
    drop(c);
    c->held = held;
}

void ui_bcache_view(lv_obj_t *list)
{
    s_list = list;
    s_last_scroll = list ? lv_obj_get_scroll_y(list) : 0;
    if (!list) {
        ui_bcache_free_all();
        if (s_timer) lv_timer_pause(s_timer);
        return;
    }
    if (!s_timer) s_timer = lv_timer_create(tick, TICK_MS, NULL);
    else lv_timer_resume(s_timer);
}

void ui_bcache_pause(bool paused)
{
    s_paused = paused;
    if (paused) ui_bcache_free_all();
}

void ui_bcache_free_all(void)
{
    size_t had = s_bytes;
    for (bc_t *c = s_all; c; c = c->next) drop(c);
    if (had) ESP_LOGI(TAG, "pictures freed and zeroed: %u bytes", (unsigned)had);
}

/* ---- Phone 19w: a holder of the memory broker ----
 * Transparent: without its pictures every bubble is drawn by LVGL with the
 * same pixels, only slower; so all of it may go, shown or not. It fills
 * again on its own (tick) while the conversation is on top and no pressure
 * is on. */
static size_t holder_held(void)
{
    return s_bytes;
}

static size_t holder_release(void)
{
    size_t had = s_bytes;
    if (had) ui_bcache_free_all();
    return had;
}

static const p4_holder_t s_holder = {
    .what = "bubble cache",
    .held = holder_held,
    .release = holder_release,
    .order = 10,
};

void ui_bcache_enable(bool on)
{
    s_off = !on;
    if (!on) ui_bcache_free_all();
    if (s_list) lv_obj_invalidate(s_list);
    ESP_LOGI(TAG, "bubble pictures %s", on ? "on" : "off");
}

size_t ui_bcache_bytes(void)
{
    return s_bytes;
}

void ui_bcache_report(void)
{
    int n = 0, tiles = 0, bad = 0;
    for (bc_t *c = s_all; c; c = c->next) {
        n++;
        if (c->bad) bad++;
        for (int i = 0; c->tile && i < c->ntiles; i++) tiles += c->tile[i] != NULL;
    }
    ESP_LOGI(TAG, "bcache: %s, %d bubbles (%d left to LVGL), %d tiles, %u bytes; drawn from pictures %lu, "
             "by LVGL %lu; tiles made %lu (failed %lu, freed %lu), %lld us each on average, longest %lld us",
             s_off ? "off" : "on", n, bad, tiles, (unsigned)s_bytes, (unsigned long)s_hits,
             (unsigned long)s_miss, (unsigned long)s_made, (unsigned long)s_failed, (unsigned long)s_freed,
             (long long)(s_made ? s_make_us / (int64_t)s_made : 0), (long long)s_make_max_us);
}
