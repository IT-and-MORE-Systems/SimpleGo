/**
 * SimpleGo - ui_fx.c
 * The reaction effects of ConversationReference-approved-390x844.dc.html
 * (playEffect, particles): rising hearts, bursting stars, confetti, a ring
 * with stars, falling drops, the rocket and its trail, rings.
 *
 * The layout comes from the reference's seeded random numbers, in the
 * same order, on its 390 x 844 artboard scaled to the 480 x 800 screen
 * (positions and paths; the particles keep their size). The particles are
 * the pre-rendered A8 images of gen_ui_images.py, drawn in their colours.
 * A ring grows to 420 px: it is drawn each frame into an alpha buffer of
 * its own, only along its border (an LVGL border or a scaled image of
 * that size cost up to 25 ms a frame), and copied in its colour. They move along the CSS keyframes (sg-rise,
 * sg-burst, sg-ring, sg-fly): each keyframe step eased by the particle's
 * curve as CSS does, fill mode both (a particle waiting for its delay
 * shows its first keyframe). The effect ends after 3400 ms, as playEffect
 * clears it.
 *
 * Full frame rate: one object over the page draws every particle itself
 * (an LVGL widget per particle cost about 0.1 ms each to move); per frame
 * only what the particles covered and cover now is drawn again, in at most
 * FX_AREAS areas (LVGL draws the whole screen when more than 32 are
 * invalid), a ring as bands around its border. The particles are placed
 * again as each frame is handed to the panel, for the next one, which
 * starts at once (ui_nav_every_frame); an LVGL animation ends the effect.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "widgets/ui_fx.h"
#include "ui_spring.h"
#include "ui_images.h"
#include "ui_accent.h"
#include "ui_nav.h"
#include "misc/lv_area_private.h"               /* lv_area_intersect, lv_area_join */
#include "misc/cache/instance/lv_image_cache.h"    /* lv_image_cache_drop */

#include <math.h>
#include <string.h>
#include "esp_timer.h"
#include "esp_log.h"

static const char *TAG = "UI_FX";

#define FX_MAX      48          /* laugh: 46 chips */
#define FX_CUT      3400        /* playEffect clears the effect */
#define FX_AREAS    20          /* invalid areas per frame, of LVGL's 32 */
#define RING_BANDS  8
#define SX          (480.0f / 390.0f)
#define SY          (800.0f / 844.0f)
#define PI_F        3.14159265f
#define VSYNC_US    16667

enum { A_RISE, A_BURST, A_RING, A_FLY };

/* how a particle is drawn now */
typedef struct {
    bool vis;
    int32_t x, y;           /* the image's top left */
    int32_t sx, sy, rot;    /* scale (256 = 1), 0.1 degrees */
    int32_t d;              /* ring: its square */
    float ro, ri;           /* ring: outer and inner radius */
    lv_opa_t opa;
    lv_area_t box;          /* what it covers */
} look_t;

typedef struct {
    const lv_image_dsc_t *img;
    bool ring;              /* drawn into rbuf, invalidated as bands */
    uint8_t *rbuf;          /* ring: rcap x rcap, A8 */
    int32_t rcap;
    lv_image_dsc_t rdsc;    /* ring: the part of rbuf drawn now */
    lv_color_t color;
    uint8_t anim;
    float cx, cy;           /* centre of the box at rest, screen px */
    float w;
    float dx, dy, g, r, s;  /* screen px, degrees, scale */
    float kx, ky;           /* image to box */
    uint16_t dur, delay;
    const float *ease;      /* cubic-bezier, NULL: linear */
    lv_opa_t alpha;         /* the colour's alpha */
    look_t now;
} part_t;

typedef struct {
    lv_obj_t *layer;
    part_t p[FX_MAX];
    int n;
    uint32_t total;
    int type;
    lv_area_t inv[FX_MAX * 2 * RING_BANDS];
    int n_inv;
    int32_t grow[FX_AREAS * 4][FX_AREAS * 4];     /* inv_flush: joining i and j */
    int64_t t0;             /* the start */
    bool pending;           /* areas invalidated for a frame not begun yet */
    int64_t t_change;       /* when they were */
    /* the frame rate (the log): frames drawn, vsyncs a change waited for
     * more than the one it takes, what a frame costs; the first misses */
    bool moved;
    int64_t last, refr_t0, draw_t0;
    uint32_t frames, missed, worst, place_us, place_n, last_place, draw_us, draw_max, pre_last;
    struct {
        uint16_t at, gap, pre, draw, place;     /* ms, 0.1 ms */
    } miss[8];
    int n_miss;
} fx_ctx_t;

static fx_ctx_t *s_fx;
static uint32_t s_seq;
static int64_t s_seed;

static const char *const s_names[UI_FX_COUNT] = {
    "up", "down", "smile", "laugh", "sad", "heart", "launch", "check",
};

/* the reference's curves */
static const float E_DEF[4] = { 0.2f, 0.8f, 0.2f, 1.0f };
static const float E_HEART[4] = { 0.3f, 0.6f, 0.4f, 1.0f };
static const float E_LAUGH[4] = { 0.15f, 0.7f, 0.3f, 1.0f };
static const float E_RING[4] = { 0.2f, 0.7f, 0.3f, 1.0f };
static const float E_ROCKET[4] = { 0.5f, 0.0f, 0.3f, 1.0f };

/* the effects' gold, or the accent's colours in the same places: base,
 * top, between top and light, bottom; the confetti adds two greys */
static uint32_t GOLD[4];
static uint32_t CONFETTI[6] = { 0, 0, 0, 0, 0xF2F2F2, 0x9C9CA3 };

static void acc_colours(void)
{
    if (ui_accent() == UI_ACCENT_GOLD) {
        GOLD[0] = 0xD4AF37; GOLD[1] = 0xE2C25A; GOLD[2] = 0xF7E7A6; GOLD[3] = 0xBE9A2C;
    } else {
        uint32_t t = UI_C_ACC_TOP, l = UI_C_ACC_LIGHT, m = 0;
        for (int s = 0; s <= 16; s += 8) m |= ((((t >> s) & 0xFF) + ((l >> s) & 0xFF) + 1) / 2) << s;
        GOLD[0] = UI_C_ACC; GOLD[1] = t; GOLD[2] = m; GOLD[3] = UI_C_ACC_BOTTOM;
    }
    memcpy(CONFETTI, GOLD, sizeof(GOLD));
}
static const uint32_t RAIN[] = { 0x9C9CA3, 0xB4B4BA, 0x5C5C62 };
static const uint32_t DRIZZLE[] = { 0x5C5C62, 0x9C9CA3 };

static const lv_image_dsc_t *const HEARTS[] = {
    &ui_img_fx_heart_14, &ui_img_fx_heart_16, &ui_img_fx_heart_18, &ui_img_fx_heart_20,
    &ui_img_fx_heart_22, &ui_img_fx_heart_24, &ui_img_fx_heart_26, &ui_img_fx_heart_28,
    &ui_img_fx_heart_30, &ui_img_fx_heart_32, &ui_img_fx_heart_34,
};
static const lv_image_dsc_t *const DROPS[] = {
    &ui_img_fx_drop_5, &ui_img_fx_drop_6, &ui_img_fx_drop_7, &ui_img_fx_drop_8, &ui_img_fx_drop_9,
    &ui_img_fx_drop_10, &ui_img_fx_drop_11, &ui_img_fx_drop_12, &ui_img_fx_drop_13,
    &ui_img_fx_drop_14, &ui_img_fx_drop_15, &ui_img_fx_drop_16, &ui_img_fx_drop_17,
};

/* ---- the reference's random numbers ---- */

static float rnd(void)
{
    s_seed = (s_seed * 9301 + 49297) % 233280;
    return (float)s_seed / 233280.0f;
}

static float R(float a, float b)
{
    return a + (b - a) * rnd();
}

static uint32_t pick(const uint32_t *list, int n)
{
    int i = (int)(rnd() * (float)n);
    return list[i < n ? i : n - 1];
}

/* ---- building ---- */

/* a particle of kind img at the artboard box (x, y, w, h) */
static part_t *add(fx_ctx_t *f, const lv_image_dsc_t *img, float x, float y, float w, float h, uint32_t color)
{
    if (f->n >= FX_MAX) return NULL;
    part_t *p = &f->p[f->n++];
    *p = (part_t){ .img = img, .color = lv_color_hex(color), .cx = (x + w / 2) * SX, .cy = (y + h / 2) * SY,
                   .w = w, .s = 1.0f, .kx = 1.0f, .ky = 1.0f, .ease = E_DEF, .alpha = LV_OPA_COVER };
    return p;
}

static const lv_image_dsc_t *star_for(float w)
{
    return w <= 14.0f ? &ui_img_fx_star_14 : &ui_img_fx_star_26;
}

/* a star bursting out of (ox, oy) on the artboard */
static void star(fx_ctx_t *f, float x, float y, float w, float dx, float dy, float g, float r, float s, float dur,
                 float delay, uint32_t color)
{
    const lv_image_dsc_t *img = star_for(w * s);
    part_t *p = add(f, img, x, y, w, w, color);
    if (!p) return;
    p->anim = A_BURST;
    p->dx = dx * SX;
    p->dy = dy * SY;
    p->g = g * SY;
    p->r = r;
    p->s = s;
    p->kx = p->ky = w / (float)img->header.w;
    p->dur = (uint16_t)dur;
    p->delay = (uint16_t)delay;
}

static void ring(fx_ctx_t *f, float ox, float oy, float w, float s, float dur, float delay, uint32_t color,
                 lv_opa_t alpha)
{
    /* translate(-50%, -50%): centred on (ox, oy) */
    part_t *p = add(f, NULL, ox - w / 2, oy - w / 2, w, w, color);
    if (!p) return;
    p->rcap = 2 * (int32_t)ceilf(w * s / 2) + 4;
    p->rbuf = lv_malloc_zeroed((size_t)(p->rcap * p->rcap));
    if (!p->rbuf) {
        f->n--;
        return;
    }
    p->img = &p->rdsc;
    p->rdsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    p->rdsc.header.cf = LV_COLOR_FORMAT_A8;
    p->anim = A_RING;
    p->ring = true;
    p->s = s;
    p->dur = (uint16_t)dur;
    p->delay = (uint16_t)delay;
    p->ease = E_RING;
    p->alpha = alpha;
}

static void build(fx_ctx_t *f, int t, bool out)
{
    s_seed = (int64_t)s_seq * 9301 + 49297;
    const float ox = out ? 290.0f : 100.0f, oy = 600.0f;
    if (t == UI_FX_HEART) {
        for (int i = 0; i < 22; i++) {
            float w = R(14, 34);
            float x = R(10, 360 - w), dx = R(-40, 40), dy = -R(700, 950);
            float dur = R(1800, 2800), delay = R(0, 800);
            uint32_t c = pick(GOLD, 4);
            int k = (int)lroundf((w - 14.0f) / 2.0f);
            part_t *p = add(f, HEARTS[k], x, 850, w, w, c);
            if (!p) break;
            p->anim = A_RISE;
            p->dx = dx * SX;
            p->dy = dy * SY;
            p->dur = (uint16_t)dur;
            p->delay = (uint16_t)delay;
            p->ease = E_HEART;
        }
    } else if (t == UI_FX_UP) {
        for (int i = 0; i < 16; i++) {
            float a = R(0, PI_F * 2), d = R(60, 150), w = R(10, 18);
            float s = R(0.8f, 1.4f), dur = R(900, 1300);
            star(f, ox - w / 2, oy - w / 2, w, cosf(a) * d, sinf(a) * d - 40, 30, 90, s, dur, 0, pick(GOLD, 4));
        }
    } else if (t == UI_FX_LAUGH) {
        for (int i = 0; i < 46; i++) {
            float w = R(6, 10), h = R(10, 14), dx = R(-170, 170), dy = -R(140, 380);
            float r = R(180, 540);
            r *= rnd() < 0.5f ? -1.0f : 1.0f;
            float dur = R(1600, 2400);
            uint32_t c = pick(CONFETTI, 6);
            part_t *p = add(f, &ui_img_fx_chip, ox - w / 2, oy, w, h, c);
            if (!p) break;
            p->anim = A_BURST;
            p->dx = dx * SX;
            p->dy = dy * SY;
            p->g = 380 * SY;
            p->r = r;
            p->kx = w / (float)ui_img_fx_chip.header.w;
            p->ky = h / (float)ui_img_fx_chip.header.h;
            p->dur = (uint16_t)dur;
            p->ease = E_LAUGH;
        }
    } else if (t == UI_FX_SMILE) {
        ring(f, ox, oy, 70, 6, 1300, 0, 0xD4AF37, 140);     /* rgba(212,175,55,.55) */
        for (int i = 0; i < 10; i++) {
            float a = R(0, PI_F * 2), d = R(40, 110), w = R(8, 14);
            float dur = R(1000, 1400), delay = R(80, 260);
            star(f, ox - w / 2, oy - w / 2, w, cosf(a) * d, sinf(a) * d - 30, 20, 60, 1, dur, delay, pick(GOLD, 4));
        }
    } else if (t == UI_FX_SAD) {
        for (int i = 0; i < 18; i++) {
            float w = R(8, 14), x = R(10, 370), dx = R(0, 10), dy = R(900, 1000), s = R(0.7f, 1.2f);
            float dur = R(1600, 2400), delay = R(0, 900);
            uint32_t c = pick(RAIN, 3);
            /* the drop keeps its scale: drawn at w * s */
            int k = (int)lroundf(w * s) - 5;
            part_t *p = add(f, DROPS[LV_CLAMP(0, k, 12)], x, -40, w, w, c);
            if (!p) break;
            p->anim = A_RISE;
            p->dx = dx * SX;
            p->dy = dy * SY;
            p->dur = (uint16_t)dur;
            p->delay = (uint16_t)delay;
            p->ease = NULL;
        }
    } else if (t == UI_FX_DOWN) {
        for (int i = 0; i < 10; i++) {
            float w = R(6, 10), dx = R(-60, 60), dy = R(20, 80), dur = R(700, 1000);
            uint32_t c = pick(DRIZZLE, 2);
            part_t *p = add(f, &ui_img_fx_drop_10, ox - w / 2, oy, w, w, c);
            if (!p) break;
            p->anim = A_BURST;
            p->dx = dx * SX;
            p->dy = dy * SY;
            p->g = 40 * SY;
            p->kx = p->ky = w / 10.0f;
            p->dur = (uint16_t)dur;
        }
    } else if (t == UI_FX_LAUNCH) {
        part_t *p = add(f, &ui_img_fx_rocket, 0, 790, 56, 56, 0xD4AF37);
        if (p) {
            p->anim = A_FLY;
            p->dur = 1500;
            p->ease = E_ROCKET;
        }
        for (int i = 0; i < 14; i++) {
            float fr = (float)i / 14.0f, w = R(8, 14), dx = R(-20, 20), dy = R(10, 40);
            star(f, 24 + fr * 380, 810 - fr * 700, w, dx, dy, 30, 90, 1, 700, 300 + fr * 1000, pick(GOLD, 4));
        }
    } else if (t == UI_FX_CHECK) {
        for (int i = 0; i < 3; i++) ring(f, ox, oy, 60, 3.0f + (float)i, 1100, (float)(i * 160), 0xD4AF37, LV_OPA_COVER);
    }
    uint32_t total = 0;
    for (int i = 0; i < f->n; i++) {
        uint32_t e = (uint32_t)f->p[i].delay + f->p[i].dur;
        if (e > total) total = e;
    }
    f->total = LV_MIN(total, FX_CUT);
}

/* ---- running ---- */

static float ez(const part_t *p, float u)
{
    if (u <= 0.0f) return 0.0f;
    if (u >= 1.0f) return 1.0f;
    if (!p->ease) return u;
    return (float)ui_bezier((int32_t)(u * 1024.0f), p->ease[0], p->ease[1], p->ease[2], p->ease[3]) / 1024.0f;
}

/* the look of particle p at v design ms */
static look_t look_at(const part_t *p, float v)
{
    float t = p->dur ? (v - (float)p->delay) / (float)p->dur : 1.0f;
    t = t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t;
    float tx = 0, ty = 0, rot = 0, sc = p->s, op = 1;
    switch (p->anim) {
    case A_RISE: {
        /* 0%: opacity 0; 12%: 1; 100%: translate(dx, dy), 0 */
        float e = ez(p, t);
        tx = p->dx * e;
        ty = p->dy * e;
        op = t < 0.12f ? ez(p, t / 0.12f) : 1.0f - ez(p, (t - 0.12f) / 0.88f);
        break;
    }
    case A_BURST:
        /* 0%: scale .5; 55%: translate(dx, dy) rotate(r) scale(s); 100%:
         * translate(dx, dy + g) rotate(2r), opacity 0 */
        if (t < 0.55f) {
            float e = ez(p, t / 0.55f);
            tx = p->dx * e;
            ty = p->dy * e;
            rot = p->r * e;
            sc = 0.5f + (p->s - 0.5f) * e;
        } else {
            float e = ez(p, (t - 0.55f) / 0.45f);
            tx = p->dx;
            ty = p->dy + p->g * e;
            rot = p->r * (1.0f + e);
            op = 1.0f - e;
        }
        break;
    case A_RING: {
        /* scale .2 -> s, opacity .9 -> 0 */
        float e = ez(p, t);
        sc = 0.2f + (p->s - 0.2f) * e;
        op = 0.9f * (1.0f - e);
        break;
    }
    default: {
        /* sg-fly: translate(420px, -760px), opacity 0 -> 1 at 10% */
        float e = ez(p, t);
        tx = 420.0f * SX * e;
        ty = -760.0f * SY * e;
        op = t < 0.1f ? ez(p, t / 0.1f) : 1.0f;
        break;
    }
    }
    look_t l = { 0 };
    int32_t o8 = (int32_t)lroundf(op * (float)p->alpha);
    if (o8 <= 0) return l;
    l.vis = true;
    l.opa = (lv_opa_t)LV_MIN(o8, 255);
    if (p->ring) {
        /* the 3 px border scales with the ring */
        l.ro = p->w * sc / 2;
        l.ri = l.ro - 3.0f * sc;
        l.d = LV_MIN(2 * (int32_t)ceilf(l.ro) + 2, p->rcap);
        l.sx = l.sy = 256;
        l.x = (int32_t)lroundf(p->cx) - l.d / 2;
        l.y = (int32_t)lroundf(p->cy) - l.d / 2;
        l.box = (lv_area_t){ l.x, l.y, l.x + l.d - 1, l.y + l.d - 1 };
        return l;
    }
    int32_t iw = p->img->header.w, ih = p->img->header.h;
    l.sx = (int32_t)lroundf(256.0f * p->kx * sc);
    l.sy = (int32_t)lroundf(256.0f * p->ky * sc);
    l.rot = (int32_t)lroundf(rot * 10.0f) % 3600;
    if (l.rot < 0) l.rot += 3600;
    float cx = p->cx + tx, cy = p->cy + ty;
    l.x = (int32_t)lroundf(cx - (float)iw / 2);
    l.y = (int32_t)lroundf(cy - (float)ih / 2);
    if (l.sx == 256 && l.sy == 256 && l.rot == 0) {
        l.box = (lv_area_t){ l.x, l.y, l.x + iw - 1, l.y + ih - 1 };
    } else {
        /* turned and scaled about the centre: within half the diagonal */
        float hw = (float)iw * (float)l.sx / 512.0f, hh = (float)ih * (float)l.sy / 512.0f;
        int32_t r = (int32_t)ceilf(l.rot ? sqrtf(hw * hw + hh * hh) : LV_MAX(hw, hh)) + 1;
        int32_t mx = l.x + iw / 2, my = l.y + ih / 2;
        l.box = (lv_area_t){ mx - r, my - r, mx + r, my + r };
    }
    return l;
}

static bool same(const look_t *a, const look_t *b)
{
    if (a->vis != b->vis) return false;
    if (!a->vis) return true;
    return a->x == b->x && a->y == b->y && a->sx == b->sx && a->sy == b->sy && a->rot == b->rot && a->opa == b->opa &&
           a->d == b->d && a->ro == b->ro && a->ri == b->ri;
}

static void inv_add(fx_ctx_t *f, int32_t x1, int32_t y1, int32_t x2, int32_t y2)
{
    if (x2 < x1 || y2 < y1 || f->n_inv >= (int)(sizeof(f->inv) / sizeof(f->inv[0]))) return;
    f->inv[f->n_inv++] = (lv_area_t){ x1, y1, x2, y2 };
}

/* what a ring's border covers, of both looks: bands of the annulus
 * between the larger outer and the smaller inner radius */
static void inv_ring(fx_ctx_t *f, const look_t *a, const look_t *b)
{
    const look_t *o = a->vis ? a : b;
    int32_t cx = o->x + o->d / 2, cy = o->y + o->d / 2;
    float ro = 0, ri = 1e9f;
    for (int k = 0; k < 2; k++) {
        const look_t *l = k ? b : a;
        if (!l->vis) continue;
        ro = LV_MAX(ro, l->ro + 2);
        ri = LV_MIN(ri, l->ri - 2);
    }
    if (ri < 0) ri = 0;
    for (int i = 0; i < RING_BANDS; i++) {
        float y0 = -ro + 2 * ro * (float)i / RING_BANDS, y1 = -ro + 2 * ro * (float)(i + 1) / RING_BANDS;
        float near = (y0 <= 0 && y1 >= 0) ? 0 : LV_MIN(fabsf(y0), fabsf(y1));
        float far = LV_MAX(fabsf(y0), fabsf(y1));
        float wo = sqrtf(LV_MAX(0.0f, ro * ro - near * near));
        float wi = ri > far ? sqrtf(ri * ri - far * far) : 0.0f;
        int32_t by0 = cy + (int32_t)floorf(y0), by1 = cy + (int32_t)ceilf(y1);
        int32_t xo = (int32_t)ceilf(wo), xi = (int32_t)floorf(wi);
        if (xi > 0) {
            inv_add(f, cx - xo, by0, cx - xi, by1);
            inv_add(f, cx + xi, by0, cx + xo, by1);
        } else {
            inv_add(f, cx - xo, by0, cx + xo, by1);
        }
    }
}

static int32_t area_size(const lv_area_t *a)
{
    return (a->x2 - a->x1 + 1) * (a->y2 - a->y1 + 1);
}

static int32_t grow_of(const lv_area_t *a, const lv_area_t *b)
{
    lv_area_t u;
    lv_area_join(&u, a, b);
    return area_size(&u) - area_size(a) - area_size(b);
}

/* at most FX_AREAS areas: the two that grow least when joined, joined,
 * until they are few enough (the costs of all pairs kept in a table).
 * The number of areas invalidated (on the screen) */
static int inv_flush(fx_ctx_t *f)
{
    lv_area_t scr = { 0, 0, lv_obj_get_width(f->layer) - 1, lv_obj_get_height(f->layer) - 1 };
    int n = 0;
    for (int i = 0; i < f->n_inv; i++) {
        lv_area_t a;
        if (lv_area_intersect(&a, &f->inv[i], &scr)) f->inv[n++] = a;
    }
    const int cap = (int)(sizeof(f->grow) / sizeof(f->grow[0]));
    /* more than the table holds: join neighbours in the list first */
    while (n > cap) {
        int m = 0;
        for (int i = 0; i + 1 < n; i += 2) lv_area_join(&f->inv[m++], &f->inv[i], &f->inv[i + 1]);
        if (n & 1) f->inv[m++] = f->inv[n - 1];
        n = m;
    }
    if (n > FX_AREAS) {
        for (int i = 0; i < n; i++) {
            for (int j = i + 1; j < n; j++) f->grow[i][j] = grow_of(&f->inv[i], &f->inv[j]);
        }
        while (n > FX_AREAS) {
            int bi = 0, bj = 1;
            int32_t best = INT32_MAX;
            for (int i = 0; i < n; i++) {
                for (int j = i + 1; j < n; j++) {
                    if (f->grow[i][j] < best) {
                        best = f->grow[i][j];
                        bi = i;
                        bj = j;
                    }
                }
            }
            /* bi takes bj; the last one moves into bj's place */
            lv_area_join(&f->inv[bi], &f->inv[bi], &f->inv[bj]);
            n--;
            if (bj != n) f->inv[bj] = f->inv[n];
            /* the costs of the two changed areas again */
            for (int k = 0; k < n; k++) {
                if (k == bi) continue;
                int a = LV_MIN(k, bi), b = LV_MAX(k, bi);
                f->grow[a][b] = grow_of(&f->inv[a], &f->inv[b]);
            }
            if (bj != n) {
                for (int k = 0; k < n; k++) {
                    if (k == bj) continue;
                    int a = LV_MIN(k, bj), b = LV_MAX(k, bj);
                    f->grow[a][b] = grow_of(&f->inv[a], &f->inv[b]);
                }
            }
        }
    }
    lv_area_t lc;
    lv_obj_get_coords(f->layer, &lc);
    for (int i = 0; i < n; i++) {
        lv_area_move(&f->inv[i], lc.x1, lc.y1);
        lv_obj_invalidate_area(f->layer, &f->inv[i]);
    }
    f->n_inv = 0;
    return n;
}

/* half the width of a circle of radius r at height dy, 0 if it misses */
static float half_w(float r, float dy)
{
    float h2 = r * r - dy * dy;
    return (r > 0.0f && h2 > 0.0f) ? sqrtf(h2) : 0.0f;
}

/* a ring pixel at distance ax from the centre column on a row dy from
 * the centre row: antialiased coverage of the band ri..ro */
static uint8_t ring_px(float ax, float dy, float ro, float ri)
{
    float r = sqrtf(ax * ax + dy * dy);
    float a = LV_CLAMP(0.0f, ro - r + 0.5f, 1.0f), b = LV_CLAMP(0.0f, r - ri + 0.5f, 1.0f);
    return (uint8_t)(a * b * 255.0f + 0.5f);
}

/* the rows of ring look l in p's buffer: cleared or drawn (its border,
 * antialiased; the inside is never written and stays 0). The square is
 * symmetric: each row's left half is worked out, the right one mirrored.
 * Square roots only at the edges; the full parts of the border are
 * runs */
static void ring_rows(const part_t *p, const look_t *l, bool clear)
{
    int32_t d = l->d, off = (p->rcap - d) / 2, h = d / 2;
    float c = (float)h, ro = l->ro, ri = l->ri;
    for (int32_t y = 0; y < d; y++) {
        float dy = (float)y + 0.5f - c;
        float w0 = half_w(ro + 0.5f, dy);           /* outside it: 0 */
        if (w0 <= 0.0f) continue;
        float w1 = half_w(ro - 0.5f, dy);           /* inside it: full */
        float w2 = half_w(ri + 0.5f, dy);           /* inside it: not full */
        float w3 = half_w(ri - 0.5f, dy);           /* inside it: 0 */
        uint8_t *row = p->rbuf + (size_t)(off + y) * (size_t)p->rcap + (size_t)off;
        /* left half: x from x0 to xe - 1, the pixels with ax >= w3 */
        int32_t x0 = LV_MAX(0, (int32_t)floorf(c - w0));
        int32_t xe = w3 > 0.0f ? LV_MIN(h, (int32_t)ceilf(c - w3 - 0.5f)) : h;
        if (xe <= x0) continue;
        if (clear) {
            memset(row + x0, 0, (size_t)(xe - x0));
            memset(row + d - xe, 0, (size_t)(xe - x0));
            continue;
        }
        /* full from xf0 to xf1 - 1: w2 <= ax <= w1 */
        int32_t xf0 = LV_CLAMP(x0, (int32_t)ceilf(c - w1 - 0.5f), xe);
        int32_t xf1 = w2 > 0.0f ? LV_CLAMP(xf0, (int32_t)floorf(c - w2 - 0.5f) + 1, xe) : xe;
        for (int32_t x = x0; x < xe; x++) {
            if (x == xf0 && xf1 > xf0) {
                memset(row + x, 255, (size_t)(xf1 - xf0));
                memset(row + d - xf1, 255, (size_t)(xf1 - xf0));
                x = xf1 - 1;
                continue;
            }
            uint8_t v = ring_px(c - ((float)x + 0.5f), dy, ro, ri);
            row[x] = v;
            row[d - 1 - x] = v;
        }
    }
}

/* ring p from look a to look b: its buffer, the image that shows it */
static void ring_draw(part_t *p, const look_t *a, const look_t *b)
{
    if (a->vis) ring_rows(p, a, true);
    if (!b->vis) return;
    ring_rows(p, b, false);
    int32_t off = (p->rcap - b->d) / 2;
    p->rdsc.header.w = (uint32_t)b->d;
    p->rdsc.header.h = (uint32_t)b->d;
    p->rdsc.header.stride = (uint32_t)p->rcap;
    p->rdsc.data = p->rbuf + (size_t)off * (size_t)p->rcap + (size_t)off;
    /* stride times height: within rbuf, as the square is centred in it */
    p->rdsc.data_size = (uint32_t)(b->d * p->rcap);
    lv_image_cache_drop(&p->rdsc);
}

/* the particles at the time now (design ms, slow motion included) */
static void place(fx_ctx_t *f)
{
    int64_t t = esp_timer_get_time();
    float v = (float)(t - f->t0) / 1000.0f / (float)ui_slow();
    if (v > (float)f->total) v = (float)f->total;
    f->moved = false;
    for (int i = 0; i < f->n; i++) {
        part_t *p = &f->p[i];
        look_t l = look_at(p, v);
        if (same(&l, &p->now)) continue;
        if (p->ring) {
            ring_draw(p, &p->now, &l);
            inv_ring(f, &p->now, &l);
        } else if (p->now.vis && l.vis) {
            /* where it was and where it is, as one */
            lv_area_t u;
            lv_area_join(&u, &p->now.box, &l.box);
            inv_add(f, u.x1, u.y1, u.x2, u.y2);
        } else {
            const lv_area_t *b = l.vis ? &l.box : &p->now.box;
            inv_add(f, b->x1, b->y1, b->x2, b->y2);
        }
        p->now = l;
    }
    /* moved: something on the screen changed */
    if (f->n_inv && inv_flush(f) > 0) {
        f->pending = f->moved = true;
        f->t_change = t;
    }
    f->last_place = (uint32_t)(esp_timer_get_time() - t);
    f->place_us += f->last_place;
    f->place_n++;
}

static void draw_cb(lv_event_t *e)
{
    fx_ctx_t *f = lv_event_get_user_data(e);
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t lc, clip = layer->_clip_area;
    lv_obj_get_coords(f->layer, &lc);
    for (int i = 0; i < f->n; i++) {
        const part_t *p = &f->p[i];
        const look_t *l = &p->now;
        if (!l->vis) continue;
        lv_area_t box = l->box, tmp;
        lv_area_move(&box, lc.x1, lc.y1);
        if (!lv_area_intersect(&tmp, &box, &clip)) continue;
        lv_draw_image_dsc_t d;
        lv_draw_image_dsc_init(&d);
        d.src = p->img;
        d.rotation = l->rot;
        d.scale_x = l->sx;
        d.scale_y = l->sy;
        d.pivot.x = p->img->header.w / 2;
        d.pivot.y = p->img->header.h / 2;
        d.recolor = p->color;
        d.recolor_opa = LV_OPA_COVER;
        d.opa = l->opa;
        lv_area_t a = { lc.x1 + l->x, lc.y1 + l->y, lc.x1 + l->x + p->img->header.w - 1,
                        lc.y1 + l->y + p->img->header.h - 1 };
        lv_draw_image(layer, &d, &a);
    }
}

static void frame_cb(lv_event_t *e)
{
    fx_ctx_t *f = s_fx;
    if (!f) return;
    int64_t now = esp_timer_get_time();
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_REFR_START) {
        f->refr_t0 = now;
        f->pending = false;
        return;
    }
    if (code == LV_EVENT_RENDER_START) {
        f->draw_t0 = now;
        f->pre_last = f->refr_t0 ? (uint32_t)(now - f->refr_t0) : 0;
        return;
    }
    /* LV_EVENT_REFR_READY: a frame drawn (or nothing to draw) */
    if (f->draw_t0) {
        uint32_t us = (uint32_t)(now - f->draw_t0);
        f->draw_us += us;
        if (us > f->draw_max) f->draw_max = us;
        f->draw_t0 = 0;
        if (f->last && f->moved) {
            /* a change placed as the frame before was handed over shows
             * one vsync later: the vsyncs more than that it waited */
            uint32_t gap = (uint32_t)(now - LV_MAX(f->last, f->t_change));
            if (gap > f->worst) f->worst = gap;
            uint32_t vs = (gap + VSYNC_US / 2) / VSYNC_US;
            if (vs > 1) {
                f->missed += vs - 1;
                if (f->n_miss < (int)(sizeof(f->miss) / sizeof(f->miss[0]))) {
                    f->miss[f->n_miss++] = (typeof(f->miss[0])){
                        (uint16_t)((now - f->t0) / 1000), (uint16_t)(gap / 100), (uint16_t)(f->pre_last / 100),
                        (uint16_t)(us / 100), (uint16_t)(f->last_place / 100) };
                }
            }
        }
        f->frames++;
        f->last = now;
    }
    /* the next frame at once, with the particles where they are when it
     * starts: LVGL pauses its refresh until something changes, and the
     * animation's own 15 ms timer would let a vsync pass now and then */
    place(f);
}

/* while no frame is drawn (nothing moved), the animation's timer places
 * the particles; never twice for one frame: LVGL draws the whole screen
 * when more than 32 areas are invalid */
static void fx_exec(void *var, int32_t v)
{
    (void)var;
    (void)v;
    if (s_fx && !s_fx->pending) place(s_fx);
}

/* the layer goes the way it came: only what its particles cover now is
 * drawn again */
static void end(fx_ctx_t *f)
{
    for (int i = 0; i < f->n; i++) {
        part_t *p = &f->p[i];
        look_t none = { 0 };
        if (!p->now.vis) continue;
        if (p->ring) inv_ring(f, &p->now, &none);
        else inv_add(f, p->now.box.x1, p->now.box.y1, p->now.box.x2, p->now.box.y2);
        p->now.vis = false;
    }
    if (f->n_inv) inv_flush(f);
    lv_display_t *d = lv_obj_get_display(f->layer);
    lv_display_enable_invalidation(d, false);
    lv_obj_delete(f->layer);
    lv_display_enable_invalidation(d, true);
}

static void fx_done(lv_anim_t *a)
{
    if (s_fx && s_fx->layer == a->var) end(s_fx);
}

static void layer_deleted(lv_event_t *e)
{
    fx_ctx_t *f = lv_event_get_user_data(e);
    uint32_t ms = (uint32_t)((esp_timer_get_time() - f->t0) / 1000);
    ESP_LOGI(TAG, "effect %s: %d particles, %lu ms, %lu frames drawn, %lu vsyncs missed while they moved "
             "(longest frame %lu us); placing %lu us, drawing %lu us per frame (max %lu)",
             s_names[f->type], f->n, (unsigned long)ms, (unsigned long)f->frames, (unsigned long)f->missed,
             (unsigned long)f->worst, (unsigned long)(f->place_n ? f->place_us / f->place_n : 0),
             (unsigned long)(f->frames ? f->draw_us / f->frames : 0), (unsigned long)f->draw_max);
    for (int i = 0; i < f->n_miss; i++) {
        ESP_LOGI(TAG, "  missed at %u ms: %u.%u ms, before drawing %u.%u ms, drawn in %u.%u ms, placed in %u.%u ms",
                 f->miss[i].at, f->miss[i].gap / 10, f->miss[i].gap % 10, f->miss[i].pre / 10, f->miss[i].pre % 10,
                 f->miss[i].draw / 10, f->miss[i].draw % 10, f->miss[i].place / 10, f->miss[i].place % 10);
    }
    for (int i = 0; i < f->n; i++) {
        if (!f->p[i].rbuf) continue;
        lv_image_cache_drop(&f->p[i].rdsc);
        lv_free(f->p[i].rbuf);
    }
    if (s_fx == f) {
        s_fx = NULL;
        lv_display_remove_event_cb_with_user_data(lv_display_get_default(), frame_cb, NULL);
        ui_nav_every_frame(false);
    }
    lv_free(f);
}

void ui_fx_play(lv_obj_t *parent, ui_fx_t fx, bool out)
{
    if (!parent || fx >= UI_FX_COUNT) return;
    acc_colours();
    if (s_fx) end(s_fx);
    fx_ctx_t *f = lv_malloc_zeroed(sizeof(*f));
    if (!f) return;
    /* z-index 30 above the page, pointer-events none, overflow hidden.
     * The layer draws nothing itself: it comes without invalidating the
     * screen (that would draw the page again as a whole) */
    lv_display_t *d = lv_obj_get_display(parent);
    lv_display_enable_invalidation(d, false);
    lv_obj_t *layer = lv_obj_create(parent);
    lv_obj_remove_style_all(layer);
    lv_obj_set_size(layer, lv_pct(100), lv_pct(100));
    lv_obj_set_floating(layer, true);
    lv_obj_set_clickable(layer, false);
    lv_obj_set_scrollable(layer, false);
    lv_obj_set_pos(layer, 0, 0);
    lv_obj_update_layout(layer);
    lv_display_enable_invalidation(d, true);
    f->layer = layer;
    f->type = fx;
    s_seq++;
    build(f, fx, out);
    lv_obj_add_event_cb(layer, draw_cb, LV_EVENT_DRAW_MAIN, f);
    lv_obj_add_event_cb(layer, layer_deleted, LV_EVENT_DELETE, f);
    s_fx = f;
    lv_display_add_event_cb(d, frame_cb, LV_EVENT_REFR_START, NULL);
    lv_display_add_event_cb(d, frame_cb, LV_EVENT_RENDER_START, NULL);
    lv_display_add_event_cb(d, frame_cb, LV_EVENT_REFR_READY, NULL);
    ui_nav_every_frame(true);
    f->t0 = esp_timer_get_time();
    place(f);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, layer);
    lv_anim_set_values(&a, 0, (int32_t)f->total);
    lv_anim_set_duration(&a, ui_ms(f->total));
    lv_anim_set_exec_cb(&a, fx_exec);
    lv_anim_set_completed_cb(&a, fx_done);
    lv_anim_start(&a);
}
