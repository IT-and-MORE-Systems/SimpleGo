/**
 * SimpleGo - ui_kb_fx.c
 * The keyboard's turn and accent row (Phone 17c); see ui_kb_fx.h.
 *
 * The pictures (the key's two faces, its shadow, the row and its chosen
 * cell) are drawn once by LVGL when the movement starts: the front face
 * is a snapshot of the key itself, the rest is drawn on a canvas. Per
 * frame the CPU puts them together into the piece's picture: the turn
 * is a perspective warp, row by row (each row of the face is one row of
 * the source, scaled), the row is two copies. All in premultiplied
 * alpha, turned into LVGL's straight ARGB8888 at the end.
 *
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_kb_fx.h"
#include "ui_nav.h"
#include "ui_spring.h"
#include "theme/ui_theme.h"

#include <math.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "sdkconfig.h"
#include <string.h>

/* the turn */
#define TURN_SCALE_N    5       /* the item spring at 2.5 x its speed: 95 % */
#define TURN_SCALE_D    2       /* of the way in 120 ms (its curve, pressed) */
#define TURN_MS         120     /* the turn counts as done (the return may start) */
#define PERSP           2.4f    /* perspective: 2.4 x the key's height */
#define LIFT            6       /* the new face 6 px up (up) or down (down) */
#define SH_OFS          7       /* its shadow: 0 7px 12px rgba(0,0,0,.5) */
#define SH_BLUR         12
#define SH_M            14      /* the shadow picture's margin around the key */
#define FACE_RADIUS     10
#define FACE_TEXT       0x0A0A0B
/* the piece around the key: the face grows by up to a quarter as it
 * tilts, it lifts, its shadow falls below */
#define TURN_MX         10
#define TURN_MT         18
#define TURN_MB         32

/* the accent row */
#define CELL_W          44
#define CELL_H          52
#define CELL_GAP        2
#define ROW_PAD         4
#define ROW_RADIUS      14
#define ROW_BG          0x2E2E33
#define ROW_EDGE        6       /* from the screen's edges */
#define ROW_ABOVE       2       /* its bottom above the key's top */
#define ROW_RM          24      /* the picture's margins for the shadow */
#define ROW_RT          16
#define ROW_RB          40
#define ROW_DY          8       /* it comes in from 8 px lower */
#define ROW_MAX         8
#define ROW_FONT        (&ui_font_inter_500_22)

typedef enum { FX_NONE = 0, FX_TURN, FX_ROW } fx_kind_t;

static struct {
    fx_kind_t kind;
    lv_obj_t *key;
    bool key_hidden;
    lv_area_t ka;               /* the key on the screen */
    lv_area_t area;             /* the piece */
    /* the turn */
    bool up;
    lv_draw_buf_t *front, *back, *shadow;
    int32_t rel_v;              /* when the finger went (ms in the piece), -1: still down */
    /* the row */
    lv_draw_buf_t *row, *cells;     /* the row; its cells chosen, side by side */
    uint8_t *row_st;            /* the row in straight alpha (the picture's base) */
    int n, sel, drawn_sel;
    bool drawn;
    lv_area_t box;              /* the row's box on the screen */
} s_fx;

/* ---- pictures ---- */

static void buf_free(lv_draw_buf_t **b)
{
    if (!*b) return;
    /* a face shows what was typed */
    memset((*b)->data, 0, (*b)->data_size);
    lv_draw_buf_destroy(*b);
    *b = NULL;
}

/* straight to premultiplied alpha (ARGB8888: B, G, R, A in memory) */
static void premul(lv_draw_buf_t *b)
{
    for (uint32_t y = 0; y < b->header.h; y++) {
        uint8_t *p = b->data + (size_t)y * b->header.stride;
        for (uint32_t x = 0; x < b->header.w; x++, p += 4) {
            uint32_t a = p[3];
            if (a == 255) continue;
            p[0] = (uint8_t)((p[0] * a + 127) / 255);
            p[1] = (uint8_t)((p[1] * a + 127) / 255);
            p[2] = (uint8_t)((p[2] * a + 127) / 255);
        }
    }
}

static lv_draw_buf_t *pic_new(int32_t w, int32_t h)
{
    lv_draw_buf_t *b = lv_draw_buf_create((uint32_t)w, (uint32_t)h, LV_COLOR_FORMAT_ARGB8888, LV_STRIDE_AUTO);
    if (b) lv_draw_buf_clear(b, NULL);
    return b;
}

/* draw into b with draw(layer, user) on a canvas made for it */
static void pic_draw(lv_draw_buf_t *b, void (*draw)(lv_layer_t *l, void *user), void *user)
{
    lv_obj_t *cv = lv_canvas_create(lv_layer_sys());
    lv_obj_set_hidden(cv, true);
    lv_canvas_set_draw_buf(cv, b);
    lv_layer_t layer;
    lv_canvas_init_layer(cv, &layer);
    draw(&layer, user);
    lv_canvas_finish_layer(cv, &layer);
    lv_obj_delete(cv);
    premul(b);
}

static void text_at(lv_layer_t *l, const lv_font_t *font, uint32_t color, const char *t, int32_t x, int32_t y,
                    int32_t w)
{
    lv_draw_label_dsc_t d;
    lv_draw_label_dsc_init(&d);
    d.font = font;
    d.color = UI_COL(color);
    d.text = t;
    d.align = LV_TEXT_ALIGN_CENTER;
    int32_t lh = lv_font_get_line_height(font);
    lv_area_t a = { x, y, x + w - 1, y + lh - 1 };
    lv_draw_label(l, &d, &a);
}

/* the accent's gradient (#EACB6B 0, #D4AF37 55 %, #B8952A 100 % for gold) */
static void grad_rect(lv_layer_t *l, const lv_area_t *a, int32_t radius)
{
    lv_draw_rect_dsc_t r;
    lv_draw_rect_dsc_init(&r);
    r.radius = radius;
    r.bg_opa = LV_OPA_COVER;
    r.bg_grad.dir = LV_GRAD_DIR_VER;
    r.bg_grad.stops_count = 3;
    r.bg_grad.stops[0].color = UI_COL(UI_C_ACC_TOP);
    r.bg_grad.stops[0].opa = LV_OPA_COVER;
    r.bg_grad.stops[0].frac = 0;
    r.bg_grad.stops[1].color = UI_COL(UI_C_ACC);
    r.bg_grad.stops[1].opa = LV_OPA_COVER;
    r.bg_grad.stops[1].frac = 140;
    r.bg_grad.stops[2].color = UI_COL(UI_C_ACC_BOTTOM);
    r.bg_grad.stops[2].opa = LV_OPA_COVER;
    r.bg_grad.stops[2].frac = 255;
    lv_draw_rect(l, &r, a);
}

typedef struct {
    int32_t w, h;
    const char *text;
} face_t;

static void back_draw(lv_layer_t *l, void *user)
{
    const face_t *f = user;
    lv_area_t a = { 0, 0, f->w - 1, f->h - 1 };
    grad_rect(l, &a, FACE_RADIUS);
    text_at(l, UI_F_KEY, FACE_TEXT, f->text, 0, (f->h - lv_font_get_line_height(UI_F_KEY)) / 2, f->w);
}

static void shadow_draw(lv_layer_t *l, void *user)
{
    const face_t *f = user;
    lv_draw_rect_dsc_t r;
    lv_draw_rect_dsc_init(&r);
    r.radius = FACE_RADIUS;
    r.bg_opa = LV_OPA_TRANSP;
    r.shadow_width = SH_BLUR;
    r.shadow_color = lv_color_black();
    r.shadow_opa = LV_OPA_50;
    lv_area_t a = { SH_M, SH_M, SH_M + f->w - 1, SH_M + f->h - 1 };
    lv_draw_rect(l, &r, &a);
}

/* the key as it looks, not pressed */
static lv_draw_buf_t *front_snap(lv_obj_t *key)
{
    bool pressed = lv_obj_has_state(key, LV_STATE_PRESSED);
    if (pressed) lv_obj_remove_state(key, LV_STATE_PRESSED);
    lv_opa_t opa = lv_obj_get_style_opa(key, 0);
    if (opa != LV_OPA_COVER) lv_obj_set_style_opa(key, LV_OPA_COVER, 0);
    lv_draw_buf_t *b = lv_snapshot_take(key, LV_COLOR_FORMAT_ARGB8888);
    if (opa != LV_OPA_COVER) lv_obj_set_style_opa(key, opa, 0);
    if (pressed) lv_obj_add_state(key, LV_STATE_PRESSED);
    if (b) premul(b);
    return b;
}

/* ---- putting it together (premultiplied, into the piece's picture) ---- */

/* the part of p from column sx, pw wide, over the picture at (x, y),
 * times alpha (0..256) */
static void blit_part(uint8_t *px, int32_t w, int32_t h, const lv_draw_buf_t *p, int32_t sx, int32_t pw, int32_t x,
                      int32_t y, uint32_t alpha)
{
    if (!p || alpha == 0) return;
    int32_t ph = (int32_t)p->header.h;
    int32_t x0 = LV_MAX(0, x), y0 = LV_MAX(0, y), x1 = LV_MIN(w, x + pw), y1 = LV_MIN(h, y + ph);
    for (int32_t yy = y0; yy < y1; yy++) {
        const uint8_t *s = p->data + (size_t)(yy - y) * p->header.stride + (size_t)(sx + x0 - x) * 4;
        uint8_t *d = px + ((size_t)yy * w + x0) * 4;
        for (int32_t xx = x0; xx < x1; xx++, s += 4, d += 4) {
            uint32_t sa = s[3] * alpha >> 8;
            if (!sa) continue;
            uint32_t inv = 255 - sa;
            d[0] = (uint8_t)((s[0] * alpha >> 8) + (d[0] * inv + 127) / 255);
            d[1] = (uint8_t)((s[1] * alpha >> 8) + (d[1] * inv + 127) / 255);
            d[2] = (uint8_t)((s[2] * alpha >> 8) + (d[2] * inv + 127) / 255);
            d[3] = (uint8_t)(sa + (d[3] * inv + 127) / 255);
        }
    }
}

static void blit(uint8_t *px, int32_t w, int32_t h, const lv_draw_buf_t *p, int32_t x, int32_t y, uint32_t alpha)
{
    if (p) blit_part(px, w, h, p, 0, (int32_t)p->header.w, x, y, alpha);
}

/* 255 / a in 16.16 (no division per pixel) */
static uint32_t s_inv[256];

static void inv_init(void)
{
    if (s_inv[1]) return;
    for (uint32_t a = 1; a < 256; a++) s_inv[a] = ((255u << 16) + a / 2) / a;
}

/* premultiplied to LVGL's straight alpha, the rectangle x0..x1-1,
 * y0..y1-1 of a picture w wide */
static void unpremul_rect(uint8_t *px, int32_t w, int32_t x0, int32_t y0, int32_t x1, int32_t y1)
{
    inv_init();
    for (int32_t y = y0; y < y1; y++) {
        uint8_t *p = px + ((size_t)y * w + x0) * 4;
        for (int32_t x = x0; x < x1; x++, p += 4) {
            uint32_t a = p[3];
            if (a == 0 || a == 255) continue;
            uint32_t iv = s_inv[a];
            p[0] = (uint8_t)LV_MIN(255u, (p[0] * iv + 32768) >> 16);
            p[1] = (uint8_t)LV_MIN(255u, (p[1] * iv + 32768) >> 16);
            p[2] = (uint8_t)LV_MIN(255u, (p[2] * iv + 32768) >> 16);
        }
    }
}

static void unpremul(uint8_t *px, int32_t w, int32_t h)
{
    unpremul_rect(px, w, 0, 0, w, h);
}

/* one premultiplied pixel of p at (fx, fy) in 8.8 fixed point, bilinear,
 * transparent outside */
static inline void sample(const lv_draw_buf_t *p, int32_t fx, int32_t fy, uint32_t o[4])
{
    int32_t x = fx >> 8, y = fy >> 8;
    uint32_t ax = (uint32_t)(fx & 255), ay = (uint32_t)(fy & 255);
    int32_t w = (int32_t)p->header.w, h = (int32_t)p->header.h;
    o[0] = o[1] = o[2] = o[3] = 0;
    for (int k = 0; k < 4; k++) {
        int32_t sx = x + (k & 1), sy = y + (k >> 1);
        if (sx < 0 || sy < 0 || sx >= w || sy >= h) continue;
        uint32_t wt = ((k & 1) ? ax : 256 - ax) * ((k >> 1) ? ay : 256 - ay);
        if (!wt) continue;
        const uint8_t *s = p->data + (size_t)sy * p->header.stride + (size_t)sx * 4;
        o[0] += s[0] * wt;
        o[1] += s[1] * wt;
        o[2] += s[2] * wt;
        o[3] += s[3] * wt;
    }
    for (int c = 0; c < 4; c++) o[c] = (o[c] + 32768) >> 16;
}

/* face f turned by a (radians, about its horizontal axis; + : its top
 * away), its centre at (cx, cy) of the picture, times alpha (0..256) */
static void warp(uint8_t *px, int32_t w, int32_t h, const lv_draw_buf_t *f, float a, float cx, float cy,
                 uint32_t alpha)
{
    if (!f || alpha == 0) return;
    float fw = (float)f->header.w, fh = (float)f->header.h;
    float hw = fw / 2, hh = fh / 2, P = PERSP * fh;
    float c = cosf(a), s = sinf(a);
    if (c < 0.02f) return;                      /* edge on */
    float ytop = -hh * c * P / (P + hh * s), ybot = hh * c * P / (P - hh * s);
    int32_t r0 = LV_MAX(0, (int32_t)floorf(cy + ytop) - 1), r1 = LV_MIN(h - 1, (int32_t)ceilf(cy + ybot) + 1);
    for (int32_t row = r0; row <= r1; row++) {
        float Y = (float)row + 0.5f - cy;
        float den = c * P + Y * s;
        if (den <= 0) continue;
        float y = Y * P / den;
        if (y < -hh - 1 || y > hh + 1) continue;
        float k = P / (P - y * s);
        int32_t fy = (int32_t)lroundf((y + hh - 0.5f) * 256);
        float half = hw * k + 1;
        int32_t c0 = LV_MAX(0, (int32_t)floorf(cx - half)), c1 = LV_MIN(w - 1, (int32_t)ceilf(cx + half));
        /* x = X / k, linear along the row */
        float inv = 1.0f / k;
        int32_t fx = (int32_t)lroundf((((float)c0 + 0.5f - cx) * inv + hw - 0.5f) * 256);
        int32_t dfx = (int32_t)lroundf(inv * 256);
        uint8_t *d = px + ((size_t)row * w + c0) * 4;
        for (int32_t col = c0; col <= c1; col++, fx += dfx, d += 4) {
            uint32_t o[4];
            sample(f, fx, fy, o);
            uint32_t sa = o[3] * alpha >> 8;
            if (!sa) continue;
            uint32_t iv = 255 - LV_MIN(255u, sa);
            d[0] = (uint8_t)LV_MIN(255u, (o[0] * alpha >> 8) + (d[0] * iv + 127) / 255);
            d[1] = (uint8_t)LV_MIN(255u, (o[1] * alpha >> 8) + (d[1] * iv + 127) / 255);
            d[2] = (uint8_t)LV_MIN(255u, (o[2] * alpha >> 8) + (d[2] * iv + 127) / 255);
            d[3] = (uint8_t)LV_MIN(255u, sa + (d[3] * iv + 127) / 255);
        }
    }
}

/* the item spring pressed into the turn's time: 0..1 (a little over
 * while it overshoots) */
static float turn_prog(int32_t t)
{
    if (t <= 0) return 0;
    return (float)ui_spring_at(UI_SPRING_ITEM, t * TURN_SCALE_N / TURN_SCALE_D) / 1024.0f;
}

static bool turn_settled(int32_t t)
{
    return t * TURN_SCALE_N / TURN_SCALE_D >= (int32_t)ui_spring_ms(UI_SPRING_ITEM);
}

/* ---- the piece ---- */

static void key_show(void)
{
    if (s_fx.key && s_fx.key_hidden) lv_obj_remove_local_style_prop(s_fx.key, LV_STYLE_OPA, 0);
    s_fx.key_hidden = false;
}

static void key_gone(lv_event_t *e);

static void fx_free(void)
{
    key_show();
    if (s_fx.key) lv_obj_remove_event_cb(s_fx.key, key_gone);
    s_fx.key = NULL;
    buf_free(&s_fx.front);
    buf_free(&s_fx.back);
    buf_free(&s_fx.shadow);
    buf_free(&s_fx.row);
    buf_free(&s_fx.cells);
    if (s_fx.row_st) heap_caps_free(s_fx.row_st);
    s_fx.row_st = NULL;
    s_fx.kind = FX_NONE;
}

static void fx_end(void *user)
{
    (void)user;
    fx_free();
}

/* the key is deleted while its piece shows (the keyboard goes) */
static void key_gone(lv_event_t *e)
{
    (void)e;
    s_fx.key = NULL;
    s_fx.key_hidden = false;
    ui_nav_piece_stop(&s_fx);
}

static ui_piece_st_t turn_draw(uint8_t *px, int32_t w, int32_t h, int32_t v, void *user)
{
    (void)user;
    if (s_fx.rel_v == INT32_MAX) s_fx.rel_v = v;
    memset(px, 0, (size_t)w * h * 4);
    float pt = turn_prog(v);
    float lf = LV_CLAMP(0.0f, pt, 1.0f);
    float r = 0;                                /* the return: 0 .. 1 */
    bool end = false;
    int32_t turned = (int32_t)ui_ms(TURN_MS);
    if (s_fx.rel_v >= 0) {
        int32_t start = LV_MAX(s_fx.rel_v, turned);
        if (v >= start) {
            r = LV_CLAMP(0.0f, turn_prog(v - start), 1.0f);
            end = turn_settled(v - start);
        }
    }
    if (end) return UI_PIECE_END;
    int32_t kw = lv_area_get_width(&s_fx.ka), kh = lv_area_get_height(&s_fx.ka);
    float cx = (float)(s_fx.ka.x1 - s_fx.area.x1) + kw / 2.0f;
    float cy0 = (float)(s_fx.ka.y1 - s_fx.area.y1) + kh / 2.0f;
    float lift = (s_fx.up ? -LIFT : LIFT) * lf * (1 - r);
    float cy = cy0 + lift;
    /* the shadow under the lifted face */
    float sh = lf * (1 - r);
    if (s_fx.shadow && sh > 0) {
        blit(px, w, h, s_fx.shadow, (int32_t)lroundf(cx - kw / 2.0f) - SH_M,
             (int32_t)lroundf(cy0 - kh / 2.0f + SH_OFS * lf) - SH_M, (uint32_t)(sh * 256));
    }
    /* the return: the key as it is now comes in under the fading face */
    if (r > 0) blit(px, w, h, s_fx.front, s_fx.ka.x1 - s_fx.area.x1, s_fx.ka.y1 - s_fx.area.y1, (uint32_t)(r * 256));
    float th = (float)M_PI * pt * (s_fx.up ? 1 : -1);
    uint32_t fa = (uint32_t)((1 - r) * 256);
    if (fabsf(th) <= (float)M_PI / 2) warp(px, w, h, s_fx.front, th, cx, cy, fa);
    else warp(px, w, h, s_fx.back, th - (s_fx.up ? (float)M_PI : -(float)M_PI), cx, cy, fa);
    unpremul(px, w, h);
    /* turned and held: still until the finger goes */
    if (s_fx.rel_v < 0 && v >= turned && pt > 0.995f && pt < 1.005f && turn_settled(v)) return UI_PIECE_STILL;
    return UI_PIECE_MOVE;
}

static bool fx_key(lv_obj_t *key)
{
    ui_kb_fx_end();
    s_fx.key = key;
    lv_obj_add_event_cb(key, key_gone, LV_EVENT_DELETE, NULL);
    lv_obj_get_coords(key, &s_fx.ka);
    return true;
}

bool ui_kb_fx_turn(lv_obj_t *key, bool up, const char *face)
{
    if (!key || !face) return false;
    int64_t t0 = esp_timer_get_time();
    fx_key(key);
    int32_t kw = lv_area_get_width(&s_fx.ka), kh = lv_area_get_height(&s_fx.ka);
    face_t f = { kw, kh, face };
    s_fx.front = front_snap(key);
    s_fx.back = pic_new(kw, kh);
    s_fx.shadow = pic_new(kw + 2 * SH_M, kh + 2 * SH_M);
    if (!s_fx.front || !s_fx.back || !s_fx.shadow) {
        fx_free();
        return false;
    }
    pic_draw(s_fx.back, back_draw, &f);
    pic_draw(s_fx.shadow, shadow_draw, &f);
    s_fx.kind = FX_TURN;
    s_fx.up = up;
    s_fx.rel_v = -1;
    s_fx.area = (lv_area_t){ s_fx.ka.x1 - TURN_MX, s_fx.ka.y1 - TURN_MT, s_fx.ka.x2 + TURN_MX, s_fx.ka.y2 + TURN_MB };
    lv_obj_set_style_opa(key, LV_OPA_TRANSP, 0);
    s_fx.key_hidden = true;
    if (!ui_nav_piece("key turn", &s_fx.area, true, turn_draw, fx_end, &s_fx)) {
        fx_free();
        return false;
    }
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
    ESP_LOGI("UI_KB", "key turn made in %lu us", (unsigned long)(esp_timer_get_time() - t0));  // log-ok: a timing
#else
    (void)t0;
#endif
    return true;
}

void ui_kb_fx_turn_release(void)
{
    if (s_fx.kind != FX_TURN || s_fx.rel_v >= 0) return;
    /* the key as it is now (a shift that went changed its letter) */
    if (s_fx.key) {
        lv_draw_buf_t *now = front_snap(s_fx.key);
        if (now) {
            buf_free(&s_fx.front);
            s_fx.front = now;
        }
    }
    /* the piece's time of it: taken at its next drawing (now, the poke) */
    s_fx.rel_v = INT32_MAX;
    ui_nav_piece_release();
    ui_nav_piece_poke();
}

/* ---- the accent row ---- */

typedef struct {
    int n;
    const char *const *chars;
    int32_t bw;
} row_t;

static void row_draw_base(lv_layer_t *l, void *user)
{
    const row_t *r = user;
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.radius = ROW_RADIUS;
    d.bg_color = UI_COL(ROW_BG);
    d.bg_opa = LV_OPA_COVER;
    d.shadow_width = 30;
    d.shadow_offset_y = 10;
    d.shadow_color = lv_color_black();
    d.shadow_opa = 153;
    lv_area_t a = { ROW_RM, ROW_RT, ROW_RM + r->bw - 1, ROW_RT + CELL_H + 2 * ROW_PAD - 1 };
    lv_draw_rect(l, &d, &a);
    int32_t ty = ROW_RT + ROW_PAD + (CELL_H - lv_font_get_line_height(ROW_FONT)) / 2;
    for (int i = 0; i < r->n; i++) {
        text_at(l, ROW_FONT, UI_C_TEXT, r->chars[i], ROW_RM + ROW_PAD + i * (CELL_W + CELL_GAP), ty, CELL_W);
    }
}

static void row_draw_cells(lv_layer_t *l, void *user)
{
    const row_t *r = user;
    for (int i = 0; i < r->n; i++) {
        lv_draw_rect_dsc_t d;
        lv_draw_rect_dsc_init(&d);
        d.radius = FACE_RADIUS;
        d.bg_color = UI_COL(UI_C_ACC);
        d.bg_opa = LV_OPA_COVER;
        lv_area_t a = { i * CELL_W, 0, i * CELL_W + CELL_W - 1, CELL_H - 1 };
        lv_draw_rect(l, &d, &a);
        text_at(l, ROW_FONT, FACE_TEXT, r->chars[i], i * CELL_W, (CELL_H - lv_font_get_line_height(ROW_FONT)) / 2,
                CELL_W);
    }
}

/* The row's picture changes only with its choice: the base in straight
 * alpha, the chosen cell over it (inside the opaque row: only its
 * rectangle is turned back into straight alpha). Coming in, the picture
 * moves and fades as the image's look (LVGL draws it). */
static ui_piece_st_t row_draw(uint8_t *px, int32_t w, int32_t h, int32_t v, void *user)
{
    (void)user;
    float pt = turn_prog(v);
    float a = LV_CLAMP(0.0f, pt, 1.0f);
    ui_nav_piece_look((int32_t)lroundf(ROW_DY * (1 - pt)), (lv_opa_t)lroundf(a * 255));
    int st = turn_settled(v) ? UI_PIECE_STILL : UI_PIECE_MOVE;
    if (s_fx.drawn && s_fx.drawn_sel == s_fx.sel) return (ui_piece_st_t)(st | UI_PIECE_SAME);
    size_t row_bytes = (size_t)w * 4;
    int32_t cx = ROW_RM + ROW_PAD + s_fx.drawn_sel * (CELL_W + CELL_GAP), cy = ROW_RT + ROW_PAD;
    if (!s_fx.drawn) {
        memcpy(px, s_fx.row_st, row_bytes * h);
    } else if (s_fx.drawn_sel >= 0) {
        /* the cell chosen before goes back to the base */
        for (int32_t y = cy; y < cy + CELL_H; y++) {
            memcpy(px + y * row_bytes + cx * 4, s_fx.row_st + y * row_bytes + cx * 4, CELL_W * 4);
        }
    }
    if (s_fx.sel >= 0 && s_fx.sel < s_fx.n) {
        cx = ROW_RM + ROW_PAD + s_fx.sel * (CELL_W + CELL_GAP);
        /* the base there to premultiplied (opaque: the same), the cell over it */
        blit_part(px, w, h, s_fx.cells, s_fx.sel * CELL_W, CELL_W, cx, cy, 256);
        unpremul_rect(px, w, cx, cy, cx + CELL_W, cy + CELL_H);
    }
    s_fx.drawn = true;
    s_fx.drawn_sel = s_fx.sel;
    return (ui_piece_st_t)st;
}

bool ui_kb_fx_row(lv_obj_t *key, const char *const *chars, int n, int sel)
{
    if (!key || !chars || n <= 0 || n > ROW_MAX) return false;
    int64_t t0 = esp_timer_get_time();
    fx_key(key);
    row_t r = { n, chars, n * CELL_W + (n - 1) * CELL_GAP + 2 * ROW_PAD };
    int32_t bh = CELL_H + 2 * ROW_PAD;
    s_fx.row = pic_new(r.bw + 2 * ROW_RM, bh + ROW_RT + ROW_RB);
    if (!s_fx.row) {
        fx_free();
        return false;
    }
    pic_draw(s_fx.row, row_draw_base, &r);
    size_t sz = (size_t)s_fx.row->header.w * s_fx.row->header.h * 4;
    s_fx.row_st = heap_caps_malloc(sz, MALLOC_CAP_SPIRAM);
    if (!s_fx.row_st) {
        fx_free();
        return false;
    }
    for (uint32_t y = 0; y < s_fx.row->header.h; y++) {
        memcpy(s_fx.row_st + (size_t)y * s_fx.row->header.w * 4, s_fx.row->data + (size_t)y * s_fx.row->header.stride,
               (size_t)s_fx.row->header.w * 4);
    }
    unpremul(s_fx.row_st, (int32_t)s_fx.row->header.w, (int32_t)s_fx.row->header.h);
    s_fx.cells = pic_new(n * CELL_W, CELL_H);
    if (!s_fx.cells) {
        fx_free();
        return false;
    }
    pic_draw(s_fx.cells, row_draw_cells, &r);
    s_fx.kind = FX_ROW;
    s_fx.n = n;
    s_fx.sel = sel;
    s_fx.drawn = false;
    s_fx.drawn_sel = -1;
    /* centred over the key, clamped to the screen */
    int32_t kcx = (s_fx.ka.x1 + s_fx.ka.x2 + 1) / 2;
    int32_t bx = LV_CLAMP(ROW_EDGE, kcx - r.bw / 2, UI_W - ROW_EDGE - r.bw);
    int32_t by = s_fx.ka.y1 - ROW_ABOVE - bh;
    s_fx.box = (lv_area_t){ bx, by, bx + r.bw - 1, by + bh - 1 };
    s_fx.area = (lv_area_t){ bx - ROW_RM, by - ROW_RT, bx - ROW_RM + (int32_t)s_fx.row->header.w - 1,
                             by - ROW_RT + (int32_t)s_fx.row->header.h - 1 };
    if (!ui_nav_piece("accent row", &s_fx.area, true, row_draw, fx_end, &s_fx)) {
        fx_free();
        return false;
    }
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
    ESP_LOGI("UI_KB", "accent row made in %lu us", (unsigned long)(esp_timer_get_time() - t0));  // log-ok: a timing
#else
    (void)t0;
#endif
    return true;
}

int ui_kb_fx_row_hit(const lv_point_t *p)
{
    if (s_fx.kind != FX_ROW || !p) return -1;
    /* the row and the key under it, with half a cell around */
    if (p->x < s_fx.box.x1 - CELL_W / 2 || p->x > s_fx.box.x2 + CELL_W / 2) return -1;
    if (p->y < s_fx.box.y1 - CELL_H / 2 || p->y > s_fx.ka.y2 + CELL_H / 2) return -1;
    int i = (p->x - (s_fx.box.x1 + ROW_PAD)) / (CELL_W + CELL_GAP);
    return LV_CLAMP(0, i, s_fx.n - 1);
}

void ui_kb_fx_row_sel(int sel)
{
    if (s_fx.kind != FX_ROW || sel == s_fx.sel) return;
    s_fx.sel = sel;
    ui_nav_piece_poke();
}

void ui_kb_fx_end(void)
{
    if (s_fx.kind != FX_NONE) ui_nav_piece_stop(&s_fx);
    fx_free();
}
