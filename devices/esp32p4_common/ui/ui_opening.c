/**
 * SimpleGo - ui_opening.c
 * The grand opening (ui_opening.h)
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_opening.h"
#include "ui_spring.h"
#include "theme/ui_theme.h"

#include <math.h>
#include <stdio.h>
#include <stdatomic.h>
#include <string.h>
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "UI_OPEN";

#define PX          3
#define W           UI_W
#define H           UI_H
#define STRIP       16                  /* rows one core takes at a time */
#define STRIPS      ((H + STRIP - 1) / STRIP)
#define BUFS        3
#define HELPER_PRIO 10

/* the drawing's times (ms) */
#define T_HOLE      420                 /* the circle starts */
#define T_HOLE_LEN  1500
#define T_GLOW_LEN  980                 /* the key charges */
#define T_KEY       180                 /* the first key; + .42 ms per px of distance */
#define T_KEY_LEN   820
#define T_TEXT      300
#define T_TEXT_LEN  520
#define T_EQ_LEN    520
#define T_SPARK     380

#define EDGE_IN     70                  /* the light inside the circle's edge (px) */
#define EDGE_OUT    64                  /* and outside it */
#define GLOW_MAX    300                 /* the charge's largest radius (px) */
#define DIST_MAX    1200
#define SPARKS      30

typedef struct {
    float x, y;                         /* the middle, at rest */
    int w, h, sx, sy;                   /* its place in the calculator's picture */
    float dx, dy, far;                  /* from the "=" key: direction, distance */
    float turn;                         /* degrees at the end */
    int t0, len;
    bool text, eq;
} part_t;

typedef struct {
    float px, py, ca, sa, inv;          /* the middle; the turn; 1 / scale */
    uint32_t gain;                      /* light, 256: as it is */
    lv_area_t box;                      /* what it covers now */
    bool draw, moved;
    bool straight;                      /* not turned, not scaled: its corner at (ox, oy) */
    int ox, oy;
} pose_t;

typedef struct {
    lv_area_t box;
    float x0, y0, x1, y1;
    uint32_t light;                     /* 0..256 */
    bool thick, pale;
} spark_t;

/* what a frame buffer shows from its last time */
typedef struct {
    uint8_t *fb;
    bool fresh;                         /* never written yet: the whole calculator first */
    int hi;                             /* the light reached this far from the key */
    int done;                           /* inside it the messenger is final */
    lv_area_t part[UI_OPEN_PARTS_MAX];
    lv_area_t spark[SPARKS];
} seen_t;

typedef struct {
    const uint8_t *calc, *msg;
    uint32_t cstride, mstride;
    part_t part[UI_OPEN_PARTS_MAX];
    int n;
    float cx, cy, rmax;
    bool alone;                         /* no helper: this core does it all */
    uint8_t base[3], pale[3];           /* the accent, its light tone (B, G, R) */
    seen_t seen[BUFS];
    /* the frame being written */
    uint8_t *fb;
    uint32_t stride;
    seen_t *s;
    pose_t pose[UI_OPEN_PARTS_MAX];
    spark_t spark[SPARKS];
    int R, lo, hi, from;                /* the circle; the light's range; the messenger is written from here on */
    int clear;                          /* black again up to here (the light that was there) */
    uint8_t lut[DIST_MAX][3];
    /* measuring */
    uint32_t frames, us_max;
    uint64_t us;
    uint32_t part_us[24], part_n[24];   /* by the time in the opening, 80 ms each */
} open_t;

static open_t *O;
static atomic_int s_strip;
static TaskHandle_t s_helper;
static SemaphoreHandle_t s_go, s_ready;

/* ---- small maths ---- */

static inline float clampf(float v, float a, float b)
{
    return v < a ? a : v > b ? b : v;
}

static inline float lerp(float a, float b, float t)
{
    return a + (b - a) * t;
}

/* progress 0..1 of a piece that starts at t0 and takes len */
static float prog(int32_t t, int t0, int len)
{
    return clampf((float)(t - t0) / (float)len, 0, 1);
}

static float bez(float t, float x1, float y1, float x2, float y2)
{
    return (float)ui_bezier((int32_t)(t * 1024), x1, y1, x2, y2) / 1024.f;
}

static lv_area_t box_none(void)
{
    return (lv_area_t){ 0, 0, -1, -1 };
}

static lv_area_t box_of(float x0, float y0, float x1, float y1)
{
    lv_area_t a = { LV_MAX((int32_t)floorf(x0), 0), LV_MAX((int32_t)floorf(y0), 0),
                    LV_MIN((int32_t)ceilf(x1), W - 1), LV_MIN((int32_t)ceilf(y1), H - 1) };
    return a.x1 > a.x2 || a.y1 > a.y2 ? box_none() : a;
}

/* the circle's columns [x0, x1) in row y for radius r; false: none */
static inline bool span(int y, int r, int *x0, int *x1)
{
    float dy = (float)y + 0.5f - O->cy, q = (float)r * (float)r - dy * dy;
    if (r <= 0 || q <= 0) return false;
    float h = sqrtf(q);
    int a = (int)(O->cx - h), b = (int)(O->cx + h) + 1;
    *x0 = LV_CLAMP(0, a, W);
    *x1 = LV_CLAMP(0, b, W);
    return *x1 > *x0;
}

/* ---- writing rows ---- */

static inline void put_msg(int y, int x0, int x1)
{
    if (x1 > x0) memcpy(O->fb + (size_t)y * O->stride + x0 * PX, O->msg + (size_t)y * O->mstride + x0 * PX, (size_t)(x1 - x0) * PX);
}

static inline void put_black(int y, int x0, int x1)
{
    if (x1 > x0) memset(O->fb + (size_t)y * O->stride + x0 * PX, 0, (size_t)(x1 - x0) * PX);
}

/* [x0, x1) of row y as it is without parts, light and sparks: the
 * messenger inside the circle, black outside */
static void restore(int y, int x0, int x1)
{
    int a, b;
    if (!span(y, O->R, &a, &b)) {
        put_black(y, x0, x1);
        return;
    }
    put_black(y, x0, LV_MIN(x1, a));
    put_msg(y, LV_MAX(x0, a), LV_MIN(x1, b));
    put_black(y, LV_MAX(x0, b), x1);
}

/* n pixels of a part in its first moments: not turned, not scaled, only
 * brighter (g: the light's table) */
static void IRAM_ATTR part_straight(uint8_t *q, const uint8_t *c, int n, const uint8_t *g)
{
    for (; n > 0; n--, q += PX, c += PX) {
        uint32_t c0 = c[0], c1 = c[1], c2 = c[2];
        if (!(c0 | c1 | c2)) continue;              /* the ground beside a round key */
        q[0] = g[c0];
        q[1] = g[c1];
        q[2] = g[c2];
    }
}

/* n pixels of a turned part: u, v and their steps in 1/65536 px; every one
 * lies inside the picture (part_row) */
static void IRAM_ATTR part_turned(uint8_t *q, const uint8_t *pic, uint32_t st, int32_t u, int32_t v, int32_t iu, int32_t iv,
                                  int n, const uint8_t *g)
{
    for (; n > 0; n--, q += PX, u += iu, v += iv) {
        const uint8_t *c = pic + (uint32_t)(v >> 16) * st + (uint32_t)(u >> 16) * PX;
        uint32_t c0 = c[0], c1 = c[1], c2 = c[2];
        if (!(c0 | c1 | c2)) continue;
        q[0] = g[c0];
        q[1] = g[c1];
        q[2] = g[c2];
    }
}

/* a moving part in row y; only outside the circle */
static void part_row(const part_t *p, const pose_t *o, int y, const uint8_t *g)
{
    int x0 = o->box.x1, x1 = o->box.x2 + 1, h0, h1;
    float u0 = 0, v0 = 0, du = 0, dv = 0;
    const uint8_t *pic = O->calc + (size_t)p->sy * O->cstride + p->sx * PX;
    if (!o->straight) {
        /* the picture's (u, v) under the screen's (x, y) grows linearly
         * along the row: the columns where both are inside it */
        float ry = (float)y + 0.5f - o->py, rx0 = 0.5f - o->px;
        du = o->ca * o->inv;
        dv = -o->sa * o->inv;
        u0 = (rx0 * o->ca + ry * o->sa) * o->inv + (float)p->w * 0.5f;
        v0 = (-rx0 * o->sa + ry * o->ca) * o->inv + (float)p->h * 0.5f;
        float a = (float)x0, b = (float)x1;
        const float lim[2] = { (float)p->w, (float)p->h }, at[2] = { u0, v0 }, d[2] = { du, dv };
        for (int k = 0; k < 2; k++) {
            if (fabsf(d[k]) < 1e-4f) {
                if (at[k] < 0.5f || at[k] >= lim[k] - 0.5f) return;
                continue;
            }
            float t0 = -at[k] / d[k], t1 = (lim[k] - at[k]) / d[k];
            a = fmaxf(a, fminf(t0, t1) + 0.1f);
            b = fminf(b, fmaxf(t0, t1) - 0.1f);
        }
        x0 = LV_MAX(x0, (int)ceilf(a));
        x1 = LV_MIN(x1, (int)floorf(b));
    } else if (y - o->oy < 0 || y - o->oy >= p->h) {
        return;
    }
    if (x1 <= x0) return;
    int seg[2][2] = { { x0, x1 }, { 0, 0 } };
    if (span(y, O->R, &h0, &h1)) {
        seg[0][1] = LV_MIN(x1, h0);
        seg[1][0] = LV_MAX(x0, h1);
        seg[1][1] = x1;
    }
    uint8_t *r = O->fb + (size_t)y * O->stride;
    for (int k = 0; k < 2; k++) {
        int x = seg[k][0], n = seg[k][1] - x;
        if (n <= 0) continue;
        if (o->straight) {
            part_straight(r + x * PX, pic + (size_t)(y - o->oy) * O->cstride + (x - o->ox) * PX, n, g);
        } else {
            part_turned(r + x * PX, pic, O->cstride, (int32_t)((u0 + du * (float)x) * 65536.f),
                        (int32_t)((v0 + dv * (float)x) * 65536.f), (int32_t)(du * 65536.f), (int32_t)(dv * 65536.f), n, g);
        }
    }
}

/* a part at rest: its place in the calculator's picture as it is (black
 * beside a round key, as the ground) */
static void rest_row(const part_t *p, int y)
{
    int x0 = p->sx, x1 = p->sx + p->w, h0, h1;
    const uint8_t *c = O->calc + (size_t)y * O->cstride;
    uint8_t *q = O->fb + (size_t)y * O->stride;
    if (!span(y, O->R, &h0, &h1)) h0 = h1 = x1;
    int a = LV_MIN(x1, h0), b = LV_MAX(x0, h1);
    if (a > x0) memcpy(q + x0 * PX, c + x0 * PX, (size_t)(a - x0) * PX);
    if (x1 > b) memcpy(q + b * PX, c + b * PX, (size_t)(x1 - b) * PX);
}

/* one side of a row's light, from its inner end outward, two pixels at a
 * time (step +-1 pixel): by the distance from the key */
static void IRAM_ATTR light_side(uint8_t *q, int step, int x, int n, uint32_t dy2)
{
    uint32_t d2 = (uint32_t)(x * x) + dy2;
    uint32_t d = (uint32_t)sqrtf((float)d2);
    const uint8_t (*lut)[3] = (const uint8_t (*)[3])O->lut;
    const int one = step * PX, two = 2 * one;
    for (; n > 0; n -= 2, q += two) {
        while ((d + 1) * (d + 1) <= d2) d++;
        if (d >= DIST_MAX) return;
        const uint8_t *l = lut[d];
        uint8_t a = l[0], b = l[1], c = l[2];
        q[0] = a;
        q[1] = b;
        q[2] = c;
        q[one] = a;
        q[one + 1] = b;
        q[one + 2] = c;
        d2 += (uint32_t)(4 * x + 4);
        x += 2;
    }
}

/* dst + src, each byte at most 255, four bytes at a time */
static void IRAM_ATTR add_sat(uint32_t *d, const uint32_t *s, int words)
{
    const uint32_t m = 0x80808080u;
    for (; words > 0; words--, d++, s++) {
        uint32_t b = *s;
        if (!b) continue;
        uint32_t a = *d, t0 = (a ^ b) & m, t1 = a & b & m, x = (a & ~m) + (b & ~m);
        t1 |= t0 & x;
        t1 = (t1 << 1) - (t1 >> 7);
        *d = (x ^ t0) | t1;
    }
}

static void light_row(int y)
{
    int o0, o1, i0 = 0, i1 = 0;
    if (O->hi <= O->lo || !span(y, O->hi, &o0, &o1)) return;
    int cx = (int)O->cx, dy = y - (int)O->cy;
    bool inner = O->lo > 0 && span(y, O->lo, &i0, &i1);
    if (!inner) i0 = i1 = LV_CLAMP(o0, cx, o1);
    /* the row's light first (a word over at both ends), then added */
    uint32_t line[(W * PX + 32) / 4];
    uint8_t *l = (uint8_t *)line + 8;
    uint32_t dy2 = (uint32_t)(dy * dy);
    uint32_t *r = (uint32_t *)(O->fb + (size_t)y * O->stride);
    const int run[2][2] = { { o0, i0 }, { i1, o1 } };
    for (int k = 0; k < 2; k++) {
        int a = run[k][0], b = run[k][1];
        if (b <= a) continue;
        int w0 = a * PX / 4, w1 = LV_MIN((b * PX + 3) / 4, W * PX / 4);
        line[2 + w0] = 0;
        line[2 + w1 - 1] = 0;
        if (k) light_side(l + a * PX, 1, LV_MAX(a - cx, 0), b - a, dy2);
        else light_side(l + (b - 1) * PX, -1, LV_MAX(cx - b + 1, 0), b - a, dy2);
        /* the pair at the outer end may have written one pixel too many */
        if ((b - a) & 1) memset(l + (k ? b : a - 1) * PX, 0, PX);
        if (k) memset(l + b * PX, 0, 4);
        else if (a > 0) memset(l + a * PX - 4, 0, 4);
        add_sat(r + w0, line + 2 + w0, w1 - w0);
    }
}

/* a spark: a short stroke of light */
static void spark_rows(const spark_t *s, int y0, int y1)
{
    const uint8_t *c = s->pale ? O->pale : O->base;
    float dx = s->x1 - s->x0, dy = s->y1 - s->y0;
    int n = (int)(fmaxf(fabsf(dx), fabsf(dy))) + 1;
    for (int i = 0; i <= n; i++) {
        float t = (float)i / (float)n;
        int x = (int)(s->x0 + dx * t), y = (int)(s->y0 + dy * t);
        /* brighter in its middle */
        uint32_t l = s->light * (uint32_t)(256 - (int)(fabsf(t - 0.5f) * 320.f)) >> 8;
        for (int k = 0; k < (s->thick ? 9 : 4); k++) {
            int xx = x + (s->thick ? k % 3 - 1 : k & 1), yy = y + (s->thick ? k / 3 - 1 : k >> 1);
            if (xx < 0 || xx >= W || yy < y0 || yy >= y1) continue;
            uint8_t *q = O->fb + (size_t)yy * O->stride + xx * PX;
            for (int b = 0; b < 3; b++) {
                uint32_t v = q[b] + (c[b] * l >> 8);
                q[b] = (uint8_t)(v > 255 ? 255 : v);
            }
        }
    }
}

/* ---- one strip of rows ---- */

static inline bool rows_meet(const lv_area_t *a, int y0, int y1)
{
    return a->y2 >= y0 && a->y1 < y1 && a->x2 >= a->x1;
}

static void strip_write(int k)
{
    const int y0 = k * STRIP, y1 = LV_MIN(y0 + STRIP, H);
    seen_t *s = O->s;
    if (s->fresh) {
        for (int y = y0; y < y1; y++) memcpy(O->fb + (size_t)y * O->stride, O->calc + (size_t)y * O->cstride, W * PX);
    }
    /* 1. what the last time left behind goes, the messenger's new part comes */
    for (int y = y0; y < y1; y++) {
        int a, b, i0, i1;
        if (!span(y, LV_MAX(O->clear, O->R), &a, &b)) continue;
        if (O->from > 0 && span(y, O->from, &i0, &i1)) {
            restore(y, a, i0);
            restore(y, i1, b);
        } else {
            restore(y, a, b);
        }
    }
    for (int i = 0; i < O->n; i++) {
        /* a part that moved (its place at rest is black under it) */
        if (!O->pose[i].moved || !rows_meet(&s->part[i], y0, y1)) continue;
        for (int y = LV_MAX(y0, s->part[i].y1); y < LV_MIN(y1, s->part[i].y2 + 1); y++) {
            restore(y, s->part[i].x1, s->part[i].x2 + 1);
        }
    }
    for (int i = 0; i < SPARKS; i++) {
        if (!rows_meet(&s->spark[i], y0, y1)) continue;
        for (int y = LV_MAX(y0, s->spark[i].y1); y < LV_MIN(y1, s->spark[i].y2 + 1); y++) {
            restore(y, s->spark[i].x1, s->spark[i].x2 + 1);
        }
    }
    /* 2. the parts (parts_needed) */
    for (int i = 0; i < O->n; i++) {
        const pose_t *o = &O->pose[i];
        if (!o->draw || !rows_meet(&o->box, y0, y1)) continue;
        const int a = LV_MAX(y0, o->box.y1), b = LV_MIN(y1, o->box.y2 + 1);
        if (o->moved) {
            uint8_t g[256];
            for (uint32_t c = 0; c < 256; c++) g[c] = (uint8_t)LV_MIN(c * o->gain >> 8, 255u);
            for (int y = a; y < b; y++) part_row(&O->part[i], o, y, g);
        } else {
            for (int y = a; y < b; y++) rest_row(&O->part[i], y);
        }
    }
    /* 3. the light, 4. the sparks */
    for (int y = y0; y < y1; y++) light_row(y);
    for (int i = 0; i < SPARKS; i++) {
        if (O->spark[i].light && rows_meet(&O->spark[i].box, y0, y1)) spark_rows(&O->spark[i], y0, y1);
    }
}

static void strips(void)
{
    for (int k; (k = atomic_fetch_add(&s_strip, 1)) < STRIPS;) strip_write(k);
}

/* the other core */
static void helper(void *arg)
{
    (void)arg;
    for (;;) {
        xSemaphoreTake(s_go, portMAX_DELAY);
        strips();
        xSemaphoreGive(s_ready);
    }
}

/* ---- the frame at t ---- */

static void pose_part(int i, int32_t t)
{
    const part_t *p = &O->part[i];
    pose_t *o = &O->pose[i];
    float k = prog(t, p->t0, p->len), x = 0, y = 0, turn = 0, scale = 1, light = 1;
    bool straight = false;
    if (p->eq) {
        k = bez(k, 0.42f, 0, 0.58f, 1);
        scale = k < 0.3f ? lerp(1, 0.9f, k / 0.3f) : lerp(0.9f, 1.35f, (k - 0.3f) / 0.7f);
        light = lerp(1, 1.1f, k);       /* the charge adds the rest */
    } else if (p->text) {
        k = bez(k, 0.42f, 0, 1, 1);
        y = -26 * k;
        light = 1 - k;
        straight = true;
    } else if (k > 0) {
        k = bez(k, 0.45f, 0.02f, 0.6f, 1);
        if (k < 0.22f) {
            float q = k / 0.22f;
            x = p->dx * -10 * q;
            y = p->dy * -10 * q;
            light = lerp(1, 1.9f, q);
            straight = true;            /* the drawing's scale(.97) is not seen in 10 px */
        } else {
            float q = (k - 0.22f) / 0.78f;
            x = lerp(p->dx * -10, p->dx * (240 + p->far * 0.5f), q);
            y = lerp(p->dy * -10, p->dy * (200 + p->far * 0.35f) - 60, q);
            scale = lerp(1, 0.45f, q);
            turn = p->turn * q;
            light = lerp(1.9f, 2.2f, q) * (1 - q);
        }
    }
    o->gain = (uint32_t)(light * 256);
    o->draw = o->gain > 20;
    o->straight = straight;
    float r = turn * 0.0174533f;
    o->ca = cosf(r);
    o->sa = sinf(r);
    o->inv = 1.f / scale;
    o->px = p->x + x;
    o->py = p->y + y;
    if (straight) {
        o->ox = p->sx + (int)lroundf(x);
        o->oy = p->sy + (int)lroundf(y);
        o->box = o->draw ? box_of((float)o->ox, (float)o->oy, (float)(o->ox + p->w - 1), (float)(o->oy + p->h - 1)) : box_none();
        if (o->box.x2 < o->box.x1) o->draw = false;
        return;
    }
    float hw = (fabsf(o->ca) * p->w + fabsf(o->sa) * p->h) * 0.5f * scale;
    float hh = (fabsf(o->sa) * p->w + fabsf(o->ca) * p->h) * 0.5f * scale;
    o->box = o->draw ? box_of(o->px - hw, o->py - hh, o->px + hw, o->py + hh) : box_none();
    if (o->box.x2 < o->box.x1) o->draw = false;
}

static void pose_spark(int i, int32_t t)
{
    spark_t *s = &O->spark[i];
    float k = prog(t, T_SPARK + i % 9 * 26, 900 + i % 7 * 90);
    s->light = 0;
    s->box = box_none();
    if (k <= 0 || k >= 1) return;
    k = bez(k, 0.12f, 0.7f, 0.3f, 1);
    /* the key sits in the corner: they go where the screen is, left and up */
    float a = 2.75f + fmodf((float)i * 0.61803f, 1.f) * 2.3f, far = 220 + (float)(i * 53 % 560);
    float x = cosf(a) * far, y = sinf(a) * far, len = 8 + (float)(i % 5) * 5, m;
    float light, sx, px, py;
    if (k < 0.25f) {
        m = k / 0.25f;
        px = x * 0.35f * m;
        py = y * 0.35f * m;
        light = m;
        sx = lerp(0.2f, 1.6f, m);
    } else {
        m = (k - 0.25f) / 0.75f;
        px = lerp(x * 0.35f, x, m);
        py = lerp(y * 0.35f, y + 90, m);
        light = 1 - m;
        sx = lerp(1.6f, 0.3f, m);
        a += 0.25f * m;
    }
    float hx = cosf(a) * len * sx * 0.5f, hy = sinf(a) * len * sx * 0.5f;
    s->x0 = O->cx + px - hx;
    s->y0 = O->cy + py - hy;
    s->x1 = O->cx + px + hx;
    s->y1 = O->cy + py + hy;
    s->light = (uint32_t)(light * 256);
    s->thick = i % 3 == 0;
    s->pale = i % 4 == 0;
    s->box = box_of(fminf(s->x0, s->x1) - 2, fminf(s->y0, s->y1) - 2, fmaxf(s->x0, s->x1) + 2, fmaxf(s->y0, s->y1) + 2);
    if (s->box.x2 < s->box.x1) s->light = 0;
}

/* a piecewise line through (at[i], v[i]) */
static float line(const float *at, const float *v, int n, float x)
{
    if (x <= at[0]) return v[0];
    for (int i = 1; i < n; i++) {
        if (x < at[i]) return lerp(v[i - 1], v[i], (x - at[i - 1]) / (at[i] - at[i - 1]));
    }
    return v[n - 1];
}

/* how much light at each distance: the charging key and the burning edge */
static void light_make(int32_t t)
{
    /* the charge: up to full at 42 %, then wider and gone */
    float k = bez(prog(t, 0, T_GLOW_LEN), 0, 0, 0.58f, 1);
    float gs = k < 0.42f ? lerp(0.2f, 1, k / 0.42f) : lerp(1, 2.6f, (k - 0.42f) / 0.58f);
    float go = t >= T_GLOW_LEN ? 0 : k < 0.42f ? k / 0.42f : 1 - (k - 0.42f) / 0.58f;
    /* the edge */
    float e = prog(t, T_HOLE, T_HOLE_LEN);
    float eo = t < T_HOLE ? 0 : e < 0.12f ? e / 0.12f : e < 0.75f ? 1 : (1 - e) / 0.25f;
    int glow_to = go > 0.01f ? (int)fminf(330 * gs, GLOW_MAX) : 0;
    int e0 = O->R - EDGE_IN, e1 = O->R + EDGE_OUT;
    O->lo = eo > 0.01f && glow_to == 0 ? LV_MAX(e0, 0) : glow_to ? 0 : 0;
    O->hi = LV_MAX(glow_to, eo > 0.01f ? e1 : 0);
    if (O->hi >= DIST_MAX) O->hi = DIST_MAX - 1;
    static const float ga[] = { 0, 46, 150, 330 }, gv[] = { 1, 0.75f, 0.22f, 0 };
    static const float ea[] = { -EDGE_IN, -40, -10, 0, 6, 30, EDGE_OUT }, ev[] = { 0, 0.12f, 0.55f, 1, 0.7f, 0.25f, 0 };
    for (int d = O->lo; d <= O->hi; d++) {
        float g = go > 0 ? line(ga, gv, 4, (float)d / gs) * go : 0;
        if (d > GLOW_MAX - 60) g *= clampf((float)(GLOW_MAX - d) / 60, 0, 1);
        float gp = go > 0 && (float)d / gs < 120 ? 1 - (float)d / gs / 120 : 0;   /* pale in the middle */
        float r = (float)(d - O->R), w = eo > 0 ? line(ea, ev, 7, r) * eo : 0;
        float wp = fabsf(r) < 7 ? 1 - fabsf(r) / 7 : 0;
        for (int b = 0; b < 3; b++) {
            float v = g * lerp(O->base[b], O->pale[b], gp) + w * lerp(O->base[b], O->pale[b], wp);
            O->lut[d][b] = (uint8_t)fminf(v, 255);
        }
    }
}

static bool meet(const lv_area_t *a, const lv_area_t *b)
{
    return a->x1 <= b->x2 && b->x1 <= a->x2 && a->y1 <= b->y2 && b->y1 <= a->y2;
}

/* a part at rest is there already: drawn again only where the light is or
 * was, or where something beside it was taken away */
static void parts_needed(void)
{
    const seen_t *s = O->s;
    for (int i = 0; i < O->n; i++) {
        pose_t *o = &O->pose[i];
        o->moved = o->inv != 1.f || o->gain != 256 || memcmp(&s->part[i], &o->box, sizeof(lv_area_t)) != 0;
    }
    float r = (float)LV_MAX(O->clear, O->hi);
    for (int i = 0; i < O->n; i++) {
        pose_t *o = &O->pose[i];
        if (!o->draw || o->moved) continue;
        float dx = fmaxf(fmaxf((float)o->box.x1 - O->cx, O->cx - (float)o->box.x2), 0);
        float dy = fmaxf(fmaxf((float)o->box.y1 - O->cy, O->cy - (float)o->box.y2), 0);
        bool need = dx * dx + dy * dy <= r * r;
        for (int k = 0; k < O->n && !need; k++) {
            need = O->pose[k].moved && (meet(&s->part[k], &o->box) || (O->pose[k].draw && meet(&O->pose[k].box, &o->box)));
        }
        for (int k = 0; k < SPARKS && !need; k++) need = meet(&s->spark[k], &o->box);
        o->draw = need;
    }
}

void ui_opening_frame(uint8_t *fb, uint32_t stride, int32_t ms)
{
    if (!O) return;
    int64_t t0 = esp_timer_get_time();
    /* the other core than LVGL's, so made here and not in ui_opening_begin,
     * which any task may call. Above the network task, which connects
     * meanwhile: a strip the helper holds must not wait for a handshake */
    if (!s_helper && !O->alone &&
        xTaskCreatePinnedToCore(helper, "ui_open", 4096, NULL, HELPER_PRIO, &s_helper, xPortGetCoreID() ^ 1) != pdPASS) {
        s_helper = NULL;
        O->alone = true;
        ESP_LOGW(TAG, "one core only");
    }
    O->fb = fb;
    O->stride = stride;
    seen_t *s = NULL;
    for (int i = 0; i < BUFS && !s; i++) {
        if (O->seen[i].fb == fb) s = &O->seen[i];
        else if (!O->seen[i].fb) {
            /* its first time: the whole calculator */
            s = &O->seen[i];
            s->fb = fb;
            s->fresh = true;
            for (int k = 0; k < O->n; k++) {
                const part_t *p = &O->part[k];
                s->part[k] = box_of(p->x - p->w * 0.5f, p->y - p->h * 0.5f, p->x + p->w * 0.5f, p->y + p->h * 0.5f);
            }
            for (int k = 0; k < SPARKS; k++) s->spark[k] = box_none();
        }
    }
    if (!s) s = &O->seen[0];
    O->s = s;
    /* the circle: 120 px at 22 % of its way, then all of the screen */
    float k = ms < T_HOLE ? 0 : bez(prog(ms, T_HOLE, T_HOLE_LEN), 0.5f, 0.02f, 0.35f, 1);
    O->R = (int)(k < 0.22f ? 120 * k / 0.22f : lerp(120, O->rmax, (k - 0.22f) / 0.78f));
    light_make(ms);
    for (int i = 0; i < O->n; i++) pose_part(i, ms);
    for (int i = 0; i < SPARKS; i++) pose_spark(i, ms);
    O->from = LV_MIN(s->done, O->R);
    O->clear = s->hi + 1;
    parts_needed();
    atomic_store(&s_strip, 0);
    if (s_helper) xSemaphoreGive(s_go);
    strips();
    if (s_helper) xSemaphoreTake(s_ready, portMAX_DELAY);
    s->fresh = false;
    s->hi = O->hi;
    s->done = O->hi > O->lo ? O->lo : O->R;
    for (int i = 0; i < O->n; i++) s->part[i] = O->pose[i].box;
    for (int i = 0; i < SPARKS; i++) s->spark[i] = O->spark[i].light ? O->spark[i].box : box_none();
    uint32_t us = (uint32_t)(esp_timer_get_time() - t0);
    O->frames++;
    O->us += us;
    if (us > O->us_max) O->us_max = us;
    int slot = LV_CLAMP(0, ms / 80, 23);
    O->part_us[slot] += us;
    O->part_n[slot]++;
}

uint32_t ui_opening_ms(void)
{
    return T_HOLE + T_HOLE_LEN;
}

bool ui_opening_begin(const lv_draw_buf_t *under, const lv_draw_buf_t *over, const ui_open_part_t *parts, int n)
{
    if (O || !under || !over || n < 1 || n > UI_OPEN_PARTS_MAX) return false;
    O = heap_caps_calloc(1, sizeof(*O), MALLOC_CAP_SPIRAM);
    if (!O) return false;
    if (!s_go) {
        s_go = xSemaphoreCreateBinary();
        s_ready = xSemaphoreCreateBinary();
    }
    O->calc = under->data;
    O->cstride = under->header.stride;
    O->msg = over->data;
    O->mstride = over->header.stride;
    const lv_area_t *q = &parts[n - 1].a;
    O->cx = (float)(q->x1 + q->x2 + 1) * 0.5f;
    O->cy = (float)(q->y1 + q->y2 + 1) * 0.5f;
    O->rmax = hypotf(fmaxf(O->cx, W - O->cx), fmaxf(O->cy, H - O->cy)) + EDGE_IN + 4;
    lv_color_t b = UI_COL(UI_C_ACC), l = UI_COL(UI_C_ACC_LIGHT);
    O->base[0] = b.blue; O->base[1] = b.green; O->base[2] = b.red;
    O->pale[0] = l.blue; O->pale[1] = l.green; O->pale[2] = l.red;
    int texts = 0;
    for (int i = 0; i < n; i++) {
        part_t *p = &O->part[O->n];
        lv_area_t a = parts[i].a;
        a.x1 = LV_MAX(a.x1, 0);
        a.y1 = LV_MAX(a.y1, 0);
        a.x2 = LV_MIN(a.x2, W - 1);
        a.y2 = LV_MIN(a.y2, H - 1);
        if (a.x2 <= a.x1 || a.y2 <= a.y1) continue;
        p->sx = a.x1;
        p->sy = a.y1;
        p->w = a.x2 - a.x1 + 1;
        p->h = a.y2 - a.y1 + 1;
        p->x = (float)a.x1 + p->w * 0.5f;
        p->y = (float)a.y1 + p->h * 0.5f;
        p->text = parts[i].text;
        p->eq = i == n - 1;
        float dx = p->x - O->cx, dy = p->y - O->cy;
        p->far = fmaxf(hypotf(dx, dy), 1);
        p->dx = dx / p->far;
        p->dy = dy / p->far;
        p->turn = ((float)(i * 37 % 23) / 23.f - 0.5f) * 130;
        p->t0 = p->eq ? 0 : p->text ? T_TEXT + 60 * texts++ : T_KEY + (int)(p->far * 0.42f);
        p->len = p->eq ? T_EQ_LEN : p->text ? T_TEXT_LEN : T_KEY_LEN;
        O->n++;
    }
    return true;
}

void ui_opening_end(void)
{
    if (!O) return;
    if (O->frames) ESP_LOGI(TAG, "opening: %lu frames, %lu us each (max %lu)", (unsigned long)O->frames,
                            (unsigned long)(O->us / O->frames), (unsigned long)O->us_max);  // log-ok: frame counts and times
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
    char t[24 * 6 + 1];
    int at = 0;
    for (int i = 0; i < 24; i++) {
        at += snprintf(t + at, sizeof(t) - at, " %lu", (unsigned long)(O->part_n[i] ? O->part_us[i] / O->part_n[i] / 100 : 0));
    }
    ESP_LOGI(TAG, "  per frame in 0.1 ms, every 80 ms:%s", t);  // log-ok: times
#endif
    if (s_helper) {
        vTaskDelete(s_helper);          /* it waits for the next frame */
        s_helper = NULL;
    }
    heap_caps_free(O);
    O = NULL;
}
