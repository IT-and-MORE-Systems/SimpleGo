/**
 * SimpleGo - ui_go_open.c
 * Template release 1, addendum 1: GO opens sideways (ui_go.h).
 *
 * GO never moves. Dragged sideways it opens: one gold rim of 2.5 u runs
 * around the circle and a lower extension (32 u high, end radius 16 u, at
 * most 104 u beyond the circle's rim) without a seam where they meet. The
 * union is drawn here as a signed distance field into one ARGB8888 picture
 * of the open GO (circle, extension, rim, the GO ground and the glow), at
 * the panel's resolution, every time the length, the armed state or the
 * press scale changes; while it shows, the pill's own body and glow are
 * hidden and only its label ("GO") stays above it.
 *
 *   rim     2.5 u #D4AF37 (the accent); armed (past 70 u of travel) #F0D77A
 *   ground  radial-gradient(120% 140% at 50% 0%, #2A2416, #0F0F11 70%) of
 *           GO's 66 u box, one field for circle and extension
 *   glow    0 0 8 rgba(212,175,55,.22); armed 0 0 10 rgba(212,175,55,.5)
 *
 * The word (icon, 6 u gap, label) never shows cut (Phone 22a): it shows
 * only from the extension's length at which it fits whole between the
 * circle's rim and the extension's inner end (its width plus the rim),
 * fades in over the next 22 u (at most up to the 104 u end) and follows
 * GO's press scale as the shape does. A word wider than the longest
 * extension never shows.
 *
 * The picture is 205 x 98 px (78 KB in PSRAM, made when GO first opens and
 * freed when it is closed again). Only the columns from GO's centre on
 * towards the open side change with the length; the other half is made
 * again only when the scale or the armed state changes.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
/* sqrtf as the FPU's instruction, not a library call that sets errno */
#pragma GCC optimize("no-math-errno")
#include "ui_go.h"
#include "theme/ui_theme.h"
#include "ui_strings.h"

#include <math.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_cache.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "misc/cache/instance/lv_image_cache.h"    /* lv_image_cache_drop */

static const char *TAG = "UI_GO";

#define GO_D        66
#define GO_R        33.0f
#define EXT_H       32.0f                   /* the extension's height */
#define EXT_MAX     104.0f
#define RIM         2.5f
#define M           16                      /* the glow's margin */
#define BW          (M + GO_D + (int)EXT_MAX + 3 + M)
#define BH          (GO_D + 2 * M)
#define CXB         (M + GO_D / 2)          /* GO's centre in the picture (opening right) */
#define CYB         (M + GO_D / 2)
#define ARMED_RIM   0xF0D77A
#define LUT_N       (M * 4 + 1)             /* the glow per quarter pixel outside the shape */
#define WORD_FADE   22.0f                   /* u of extension the word fades in over */
#define WORD_SPARE  0.5f                    /* u: no pixel of it at the inside's edge */

typedef struct {
    lv_obj_t *img;              /* the picture, under GO's pill */
    lv_obj_t *clip, *word, *icon, *label;
    lv_draw_buf_t *buf;
    int x0;                     /* the picture's place in GO's layer (opening right) */
    int dir;                    /* 1 right, -1 left */
    float len;
    bool armed;
    int32_t scale;              /* 256 = 1 */
    bool shown;
    /* what the half away from the open side was made with */
    bool back_valid;
    bool back_armed;
    int back_dir;
    int clear_from;             /* columns from here on are clear (opening right) */
    uint8_t lut[2][LUT_N];      /* the glow's alpha: at rest, armed */
    int word_w, word_h;
    float word_fit, word_full;  /* u of extension: it fits from here, full from here */
    int32_t word_scale;         /* the scale the word is drawn at */
    uint32_t paint_n, paint_us, paint_max;  /* the pictures painted while GO was open */
} open_t;

static open_t s_o;

static void lut_init(void)
{
    /* box-shadow 0 0 b: a Gaussian of sigma b / 2 over the shape's edge,
     * outside at distance d: peak * erfc(d / (sigma sqrt 2)) / 2 */
    const float sig[2] = { 4.0f, 5.0f }, peak[2] = { 0.22f, 0.5f };
    for (int k = 0; k < 2; k++) {
        for (int i = 0; i < LUT_N; i++) {
            float d = i / 4.0f;
            float v = peak[k] * 0.5f * erfcf(d / (sig[k] * 1.41421356f));
            s_o.lut[k][i] = (uint8_t)(v * 255.0f + 0.5f);
        }
    }
}

static inline float clamp01(float v)
{
    return v < 0 ? 0 : v > 1 ? 1 : v;
}

/* the first column in memory of the range a .. b (drawn opening right):
 * a itself, or for the mirror b */
static inline int o_min(int a, int b, int dir)
{
    return dir > 0 ? a : b;
}

/* what a picture is painted with: the shape at a length and scale */
typedef struct {
    float R, r, rim, E, rx, ry;
    float tr, tg, tb, br, bg, bb, rr, rg, rb, gr, gg, gb;
    const uint8_t *lut;
} paint_t;

static void paint_ctx(paint_t *c, float L, bool armed, float s)
{
    c->R = GO_R * s;
    c->r = EXT_H / 2 * s;
    c->rim = RIM * s;
    c->E = c->R + L * s - c->r;             /* the extension's segment: 0 .. E */
    /* the ground's gradient: centre at the top of GO's box, radii 1.2 and
     * 1.4 of its width, #0F0F11 from 70 % on */
    c->rx = 2.4f * c->R;
    c->ry = 2.8f * c->R;
    uint32_t top = UI_C_ACC_SURFACE, bot = 0x0F0F11;
    uint32_t rimc = armed ? (ui_accent() == UI_ACCENT_GOLD ? ARMED_RIM
                                                           : lv_color_to_u32(lv_color_mix(lv_color_white(),
                                                                                          UI_COL(UI_C_ACC), 90)))
                          : UI_C_ACC;
    c->tr = (top >> 16) & 0xFF, c->tg = (top >> 8) & 0xFF, c->tb = top & 0xFF;
    c->br = (bot >> 16) & 0xFF, c->bg = (bot >> 8) & 0xFF, c->bb = bot & 0xFF;
    c->rr = (rimc >> 16) & 0xFF, c->rg = (rimc >> 8) & 0xFF, c->rb = rimc & 0xFF;
    c->gr = (UI_C_ACC >> 16) & 0xFF, c->gg = (UI_C_ACC >> 8) & 0xFF, c->gb = UI_C_ACC & 0xFF;
    c->lut = s_o.lut[armed];
}

/* one pixel at (X, Y) from GO's centre, B G R A. Only pixels near an edge
 * need a square root: far outside is clear, deep inside is the ground. */
static inline uint32_t shade(const paint_t *c, float X, float Y)
{
    float Y2 = Y * Y, aY = fabsf(Y), q = X * X + Y2;
    float d;
    float Ro = c->R + M, Ri = c->R - c->rim - 1.0f;
    if (X <= 0 || (aY >= c->r + M && X <= c->E)) {
        /* the circle alone decides (the extension is further away) */
        if (q >= Ro * Ro) return 0;
        d = q <= Ri * Ri ? -c->R : sqrtf(q) - c->R;
    } else {
        float dc = X <= c->E ? aY - c->r : sqrtf((X - c->E) * (X - c->E) + Y2) - c->r;
        d = q <= Ri * Ri ? -c->R : q >= Ro * Ro ? (float)M : sqrtf(q) - c->R;
        if (dc < d) d = dc;
    }
    if (d >= M) return 0;
    if (d < -(c->rim + 0.5f)) {
        /* the ground alone */
        float u = X / c->rx, v = (Y + c->R) / c->ry;
        float t = u * u + v * v;
        t = t >= 0.49f ? 1.0f : sqrtf(t) * (1.0f / 0.7f);
        uint32_t B = (uint32_t)(c->tb + (c->bb - c->tb) * t + 0.5f), G = (uint32_t)(c->tg + (c->bg - c->tg) * t + 0.5f),
                 Rr = (uint32_t)(c->tr + (c->br - c->tr) * t + 0.5f);
        return B | (G << 8) | (Rr << 16) | 0xFF000000u;
    }
    float cov = clamp01(0.5f - d), inn = clamp01(0.5f - (d + c->rim));
    float ga = d > -0.5f ? c->lut[d <= 0 ? 0 : (int)(d * 4.0f)] * (1.0f / 255.0f) : 0;
    float pr = 0, pg = 0, pb = 0;
    if (inn > 0) {
        float u = X / c->rx, v = (Y + c->R) / c->ry;
        float t = u * u + v * v;
        t = t >= 0.49f ? 1.0f : sqrtf(t) * (1.0f / 0.7f);
        pr = (c->tr + (c->br - c->tr) * t) * inn;
        pg = (c->tg + (c->bg - c->tg) * t) * inn;
        pb = (c->tb + (c->bb - c->tb) * t) * inn;
    }
    float rc = cov - inn;
    pr += c->rr * rc;
    pg += c->rg * rc;
    pb += c->rb * rc;
    float gu = ga * (1 - cov);
    float A = cov + gu;
    if (A <= 0.002f) return 0;
    float ia = 1.0f / A;
    float cr = (pr + c->gr * gu) * ia, cg = (pg + c->gg * gu) * ia, cb = (pb + c->gb * gu) * ia;
    uint32_t B = (uint32_t)(cb > 255 ? 255 : cb + 0.5f), G = (uint32_t)(cg > 255 ? 255 : cg + 0.5f),
             Rr = (uint32_t)(cr > 255 ? 255 : cr + 0.5f), Aa = (uint32_t)(A * 255.0f + 0.5f);
    return B | (G << 8) | (Rr << 16) | (Aa << 24);
}

static inline uint32_t *px_at(int x, int y)
{
    open_t *o = &s_o;
    int px = o->dir > 0 ? x : BW - 1 - x;
    return (uint32_t *)(o->buf->data + (size_t)y * o->buf->header.stride) + px;
}

/* the ground alone at (X, Y) */
static inline uint32_t ground(const paint_t *c, float X, float Y)
{
    float u = X / c->rx, v = (Y + c->R) / c->ry;
    float t = u * u + v * v;
    t = t >= 0.49f ? 1.0f : sqrtf(t) * (1.0f / 0.7f);
    uint32_t B = (uint32_t)(c->tb + (c->bb - c->tb) * t + 0.5f), G = (uint32_t)(c->tg + (c->bg - c->tg) * t + 0.5f),
             Rr = (uint32_t)(c->tr + (c->br - c->tr) * t + 0.5f);
    return B | (G << 8) | (Rr << 16) | 0xFF000000u;
}

/* the rect x xa .. xb - 1, y ya .. yb - 1 of the picture (as drawn opening
 * right; the left one is its mirror). Per row the spans that are clear or
 * deep inside are found with one square root each; only the pixels near
 * an edge are shaded one by one. */
static void paint_rect(const paint_t *c, int xa, int xb, int ya, int yb)
{
    if (xa < 0) xa = 0;
    if (xb > BW) xb = BW;
    if (ya < 0) ya = 0;
    if (yb > BH) yb = BH;
    float Ro = c->R + M, Ri = c->R - c->rim - 1.0f, ri = c->r - c->rim - 1.0f;
    for (int y = ya; y < yb; y++) {
        float Y = y + 0.5f - CYB, aY = fabsf(Y);
        /* the circle: clear beyond co, ground within ci (from the centre) */
        float co = aY < Ro ? sqrtf(Ro * Ro - Y * Y) : -1.0f;
        float ci = aY < Ri ? sqrtf(Ri * Ri - Y * Y) : -1.0f;
        /* the extension (X > 0): clear beyond eo, ground up to ei */
        float eo = -1.0f, ei = -1.0f;
        if (aY < c->r + M) eo = c->E + sqrtf((c->r + M) * (c->r + M) - Y * Y);
        if (aY < ri) ei = c->E;
        for (int x = xa; x < xb; x++) {
            float X = x + 0.5f - CXB, aX = fabsf(X);
            uint32_t *p = px_at(x, y);
            bool out_c = aX >= co, out_e = X <= 0 || X >= eo;
            if (out_c && out_e) {
                *p = 0;
                continue;
            }
            if (aX < ci || (X > 0 && X < ei)) {
                *p = ground(c, X, Y);
                continue;
            }
            *p = shade(c, X, Y);
        }
    }
}

/* columns xa .. xb - 1 of rows ya .. yb - 1 as the straight part of the
 * extension: every such column is the same (the ground is flat there) */
static void paint_straight(const paint_t *c, int xa, int xb, int ya, int yb)
{
    if (xb > BW) xb = BW;
    if (xa >= xb) return;
    for (int y = ya; y < yb; y++) {
        uint32_t v = shade(c, c->E, y + 0.5f - CYB);     /* a column of the straight part */
        uint32_t *p = px_at(o_min(xa, xb - 1, s_o.dir), y);
        for (int k = 0; k < xb - xa; k++) p[k] = v;
    }
}

static void clear_rect(int xa, int xb, int ya, int yb)
{
    if (xb > BW) xb = BW;
    if (xa >= xb) return;
    for (int y = ya; y < yb; y++) memset(px_at(o_min(xa, xb - 1, s_o.dir), y), 0, (size_t)(xb - xa) * 4);
}

static bool buf_take(void)
{
    open_t *o = &s_o;
    if (o->buf) return true;
    /* 205 x 98 ARGB8888, 78 KB: in PSRAM (below the 256 KB of the 19w rule) */
    o->buf = lv_draw_buf_create(BW, BH, LV_COLOR_FORMAT_ARGB8888, 0);
    if (!o->buf) {
        ESP_LOGW(TAG, "GO open: no memory for its picture");
        return false;
    }
    memset(o->buf->data, 0, (size_t)o->buf->header.stride * BH);
    o->back_valid = false;
    o->clear_from = BW;
    /* the draw buffer itself is the picture (LVGL takes it as an image) */
    lv_image_set_src(o->img, o->buf);
    return true;
}

static void buf_drop(void)
{
    open_t *o = &s_o;
    if (!o->buf) return;
    lv_image_set_src(o->img, NULL);
    lv_image_cache_drop(o->buf);
    lv_draw_buf_destroy(o->buf);
    o->buf = NULL;
}

void ui_go_open_init(lv_obj_t *layer, int32_t go_x, int32_t go_y)
{
    open_t *o = &s_o;
    if (o->img) return;
    lut_init();
    o->scale = 256;
    o->word_scale = 256;
    o->x0 = go_x - M;
    o->img = lv_image_create(layer);
    lv_obj_set_clickable(o->img, false);
    lv_obj_set_pos(o->img, o->x0, go_y - M);
    lv_obj_set_size(o->img, BW, BH);
    lv_obj_set_hidden(o->img, true);
    /* the word and its icon, centred in the visible extension and cut to
     * its inside (it fades in, so a cut word is never seen sharp) */
    o->clip = ui_box(o->img);
    lv_obj_set_clickable(o->clip, false);
    lv_obj_set_hidden(o->clip, true);
    o->word = ui_box(o->clip);
    lv_obj_set_size(o->word, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(o->word, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(o->word, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(o->word, 6, 0);
    lv_obj_set_clickable(o->word, false);
    o->icon = lv_image_create(o->word);
    lv_obj_set_style_image_recolor_opa(o->icon, LV_OPA_COVER, 0);
    o->label = ui_label(o->word, &ui_font_inter_600_14, UI_C_GOLD_LIGHT, 0, "");
}

/* the word for side dir in the language now: laid out once, here, never
 * while GO opens */
static void word_set(int dir)
{
    open_t *o = &s_o;
    bool right = dir > 0;
    lv_obj_t *first = right ? o->icon : o->label;
    lv_obj_move_to_index(first, 0);
    lv_image_set_src(o->icon, right ? &ui_img_go_ic_scan_16 : &ui_img_go_ic_link_16);
    lv_label_set_text(o->label, ui_str(right ? S_GO_SCAN_QR : S_GO_CREATE_LINK));
    lv_obj_set_style_text_color(o->label, UI_COL(UI_C_ACC_LIGHT), 0);
    lv_obj_update_layout(o->word);
    o->word_w = lv_obj_get_width(o->word);
    o->word_h = lv_obj_get_height(o->word);
    /* it fits whole once the inside beyond the circle (the length less
     * the rim at the end) is as wide as the word: the word is scaled with
     * GO, so this holds at every press scale */
    o->word_fit = (float)o->word_w + RIM + WORD_SPARE;
    o->word_full = fminf(o->word_fit + WORD_FADE, EXT_MAX);
    lv_obj_set_style_transform_pivot_x(o->word, o->word_w / 2, 0);
    lv_obj_set_style_transform_pivot_y(o->word, o->word_h / 2, 0);
    if (o->word_fit < EXT_MAX)
        ESP_LOGI(TAG, "GO open: the word is %d px wide, fits from %.1f u, fades in up to %.1f u", o->word_w,
                 (double)o->word_fit, (double)o->word_full);  // log-ok: widths and lengths
    else
        ESP_LOGI(TAG, "GO open: the word is %d px wide, needs %.1f u: never shown (at most %d u)", o->word_w,
                 (double)o->word_fit, (int)EXT_MAX);  // log-ok: widths and lengths
}

/* 0..1: how far the word has faded in at an extension of len u; 0 below
 * the length at which it fits whole */
static float word_opa(float len)
{
    open_t *o = &s_o;
    if (o->word_fit >= EXT_MAX || len < o->word_fit) return 0;
    if (o->word_full <= o->word_fit) return 1;
    return clamp01((len - o->word_fit) / (o->word_full - o->word_fit));
}

void ui_go_open_set(int dir, float len, bool armed, int32_t scale)
{
    open_t *o = &s_o;
    if (!o->img) return;
    if (len < 0) len = 0;
    if (len > EXT_MAX) len = EXT_MAX;
    if (len <= 0.01f) {
        if (o->shown) {
            o->shown = false;
            lv_obj_set_hidden(o->img, true);
            buf_drop();
            ESP_LOGI(TAG, "GO open: %lu pictures, %lu us each, longest %lu us", (unsigned long)o->paint_n,
                     (unsigned long)(o->paint_n ? o->paint_us / o->paint_n : 0),
                     (unsigned long)o->paint_max);  // log-ok: times only
            o->paint_n = o->paint_us = o->paint_max = 0;
        }
        o->len = 0;
        return;
    }
    if (!buf_take()) return;
    if (dir != o->dir) {
        o->dir = dir;
        o->back_valid = false;
        memset(o->buf->data, 0, (size_t)o->buf->header.stride * BH);
        o->clear_from = BW;
        word_set(dir);
        lv_obj_set_x(o->img, dir > 0 ? o->x0 : o->x0 + GO_D + 2 * M - BW);
    }
    if (!o->shown) word_set(dir);
    /* painted at scale 1; GO's press scale is the picture's, drawn scaled
     * by LVGL about GO's centre (a new scale paints nothing) */
    float s = scale / 256.0f;
    paint_t c;
    paint_ctx(&c, len, armed, 1.0f);
    int64_t t0 = esp_timer_get_time();
    if (o->shown && len == o->len && armed == o->armed) goto placed;   /* only the scale moved */
    int reach = CXB + (int)ceilf(GO_R + len) + M + 1;
    if (reach > BW) reach = BW;
    int y0 = 0, y1 = BH;
    if (!o->back_valid || o->back_armed != armed) {
        /* a new scale or look: all of it */
        paint_rect(&c, 0, reach, 0, BH);
        clear_rect(reach, BW, 0, BH);
        o->back_valid = true;
        o->back_armed = armed;
    } else {
        /* only the rows the extension and its glow reach change; there the
         * junction (while the extension is short), the straight part (one
         * column, copied) and the end */
        int band = (int)ceilf(c.r + M) + 1;
        y0 = CYB - band;
        y1 = CYB + band;
        int xs = CXB + 54;
        int xe = CXB + (int)floorf(c.E) - 1;
        if (len < 40.0f || o->len < 40.0f) paint_rect(&c, CXB, xs, y0, y1);
        if (xe > xs) {
            paint_straight(&c, xs, xe, y0, y1);
            paint_rect(&c, xe, reach, y0, y1);
        } else {
            paint_rect(&c, xs, reach, y0, y1);
        }
        if (o->clear_from > reach) clear_rect(reach, o->clear_from, y0, y1);
    }
    o->clear_from = reach;
    o->len = len;
    o->armed = armed;
    o->scale = scale;
    uint32_t stride = o->buf->header.stride;
    esp_cache_msync(o->buf->data + (size_t)y0 * stride, (size_t)(y1 - y0) * stride,
                    ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
    lv_image_cache_drop(o->buf);
placed:
    if (lv_image_get_scale(o->img) != (uint32_t)scale) {
        lv_image_set_pivot(o->img, dir > 0 ? CXB : BW - CXB, CYB);
        lv_image_set_scale(o->img, (uint32_t)scale);
    }
    uint32_t us = (uint32_t)(esp_timer_get_time() - t0);
    o->paint_n++;
    o->paint_us += us;
    if (us > o->paint_max) o->paint_max = us;
    if (!o->shown) {
        o->shown = true;
        lv_obj_set_hidden(o->img, false);
    }
    lv_obj_invalidate(o->img);
    /* the word: only once it fits whole (Phone 22a), centred in the inside
     * of the extension beyond the circle (the picture's own x: mirrored
     * for the left side), scaled with GO */
    float f = word_opa(len);
    lv_obj_set_hidden(o->clip, f <= 0.001f);
    if (f > 0.001f) {
        float a = CXB + GO_R * s, b = CXB + (GO_R + len - RIM) * s;
        float h = (EXT_H - 2 * RIM) * s;
        if (dir < 0) {
            float t = BW - b;
            b = BW - a;
            a = t;
        }
        /* rounded outwards: the clip never takes a pixel of the word */
        int32_t ai = (int32_t)floorf(a), bi = (int32_t)ceilf(b);
        int32_t hy = (int32_t)floorf(CYB - h / 2), hh = (int32_t)ceilf(CYB + h / 2) - hy;
        lv_obj_set_pos(o->clip, ai, hy);
        lv_obj_set_size(o->clip, bi - ai, hh);
        /* the word's centre on the inside's centre; scaled about it */
        float cx = (a + b) / 2 - ai, cy = CYB - hy;
        lv_obj_set_pos(o->word, (int32_t)lroundf(cx - o->word_w / 2.0f), (int32_t)lroundf(cy - o->word_h / 2.0f));
        if (o->word_scale != scale) {
            o->word_scale = scale;
            lv_obj_set_style_transform_scale(o->word, scale, 0);
        }
        lv_obj_set_style_opa(o->clip, (lv_opa_t)lroundf(f * 255), 0);
        lv_obj_set_style_image_recolor(o->icon, armed ? UI_COL(ARMED_RIM) : UI_COL(UI_C_ACC), 0);
    }
}

bool ui_go_open_shown(void)
{
    return s_o.shown;
}

float ui_go_open_len(void)
{
    return s_o.len;
}

void ui_go_open_report(void)
{
    open_t *o = &s_o;
    lv_area_t a;
    if (!o->img) return;
    lv_obj_get_coords(o->img, &a);
    ESP_LOGI(TAG, "GO open: shown %d hidden %d at %d,%d..%d,%d len %d buf %p src %p", o->shown,
             lv_obj_is_hidden(o->img), (int)a.x1, (int)a.y1, (int)a.x2, (int)a.y2, (int)o->len, (void *)o->buf,
             lv_image_get_src(o->img));  // log-ok: test build, positions only
    if (!o->buf) return;
    static const int pt[4][2] = { { CXB, CYB }, { CXB, M + 1 }, { CXB + 40, CYB - 15 }, { CXB + 40, CYB } };
    for (int i = 0; i < 4; i++) {
        int x = o->dir > 0 ? pt[i][0] : BW - 1 - pt[i][0];
        const uint8_t *p = o->buf->data + (size_t)pt[i][1] * o->buf->header.stride + (size_t)x * 4;
        ESP_LOGI(TAG, "GO open: px %d,%d = %02x%02x%02x a %u", x, pt[i][1], p[2], p[1], p[0], p[3]);  // log-ok: test
    }
}
