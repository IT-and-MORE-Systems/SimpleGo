/**
 * SimpleGo - ui_bg.c
 * Phone 17b: the living backgrounds (see ui_bg.h).
 *
 * The starry sky is the website's (SimpleGo-Film-Portrait-CinemaSky.html,
 * the sg-v3-sky script) as the approved design draws it (MainSky,
 * ConvSkyChat): star tints white, cool blue, light blue, warm and gold
 * (55, 20, 10, 9, 6 %); most stars small and far away (d = rnd^2,
 * r = 0.35 + 1.35 d); the big ones (r > 1.2) with a soft halo (the
 * design's box-shadow 0 0 4r 0.4r at .35, no glint); each
 * twinkling between .45 and 1 of its brightness (0.4 to 2.2 rad/s, random
 * phase); the whole field drifting (-6,-3) to (6,4) px over 40 s and back;
 * a nebula of three soft clouds breathing (.7 to 1 over 18 s). The gold
 * dust is the preview of SettingsBackgrounds, as wide as its area. The
 * aurora goes further than its preview (Sascha, on the device: the
 * preview's three clouds barely moved and left the edges black): five
 * tall clouds (teal, violet, the accent, green, indigo) that overlap to
 * the edges, each wandering on its own slow path (14 to 31 s) and
 * breathing in strength. Shooting stars cross a shown background now and then, short
 * and calm (the website's, slower and shorter for a 480 px screen).
 *
 * How a layer is drawn, about every 33 ms (an LVGL timer):
 *   base   the ground with the nebula or the aurora, a band of rows of it
 *          made again per frame (the whole in 2 to 32 frames: they change
 *          slowly);
 *   px     the picture LVGL draws: base, the band copied in, the stars,
 *          sparks and the shooting star added on top; only what they
 *          covered the frame before is copied back from base first.
 * px is written back from the cache in 8 KB steps (each a short critical
 * section) and LVGL's PPA blit puts it on the frame; the area is
 * invalidated, nothing else. A chat's area has the messages over it, so
 * redrawing it costs far more: it is shown 10 times a second, its work
 * spread over the frames between (chat_tick), and it holds still while a
 * finger is on the screen.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_bg.h"
#include "ui_bcache.h"
#include "ui_go.h"
#include "ui_nav.h"
#include "ui_main.h"
#include "theme/ui_theme.h"
#include "p4_broker.h"

#include <math.h>
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_random.h"
#include "esp_heap_caps.h"
#include "esp_cache.h"
#include "misc/lv_area_private.h"         /* lv_area_intersect */
#include "display/lv_display_private.h"   /* rendering_in_progress */
#include "core/lv_obj_event_private.h"     /* lv_cover_check_info_t */
#include "draw/lv_draw_private.h"          /* a draw unit of our own */
#include "draw/lv_draw_image_private.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "driver/ppa.h"

static const char *TAG = "UI_BG";

#define FRAME_MS        33              /* about 30 frames a second */
#define TPL_FRAME_MS    16              /* template release 1: the Dock's sky at 60 */
#define SYNC_CHUNK      (8 * 1024)      /* bytes per cache write-back step */
#define ALIGN           128             /* the PSRAM cache line */
#define TWO_PI          6.2831853f
#define CHAT_EVERY      3               /* a chat shown every 3rd frame (10 a second) */
#define CHAT_QUIET_MS   400             /* a chat's light holds still so long after a touch */
#define STRIP_ROWS      40              /* view_draw: rows per strip */
#define STRIP_MAX       24
#define PART_MAX        128             /* Phone 24f: a chat's strips in parts beside the bubbles */
#define COVER_MAX       16              /* ... the bubbles' inner rows left out in one pass */

#define GROUND_SKY      UI_BG_DOCK_GROUND /* MainSky's dock */
#define GROUND_AURORA   0x0A0E1C        /* the aurora: a night blue, never black */
#define GROUND_DUST     0x08070A        /* the gold dust's preview */

/* px^2 of area per star or spark: the design's densities (MainSky 78 in
 * 480 x 104, ConvSkyChat 228 in 480 x 524, the previews about 24) */
static const int STAR_AREA[3] = { 640, 1100, 240 };
static const int DUST_AREA[3] = { 1250, 3300, 400 };
/* chats: Subtle (about 55 %, ConvSkyChat), Medium, Full; of 256 */
static const int STRENGTH[3] = { 141, 200, 256 };

typedef enum { ROLE_DOCK = 0, ROLE_CHAT, ROLE_TILE } role_t;

/* ---- sprites: A8 pictures of a star or a spark at a quarter-pixel
 * offset, made when first needed ---- */

enum {
    SPR_STAR = 0,               /* 8 sizes without halo */
    SPR_HALO = 8,               /* 8 sizes with the halo */
    SPR_SPARK = 16,             /* 4 sizes of gold sparks with their glow */
    SPR_TPL = 20,               /* template release 1: 8 sizes with the Dock's glow */
    SPR_N = 28,
};

typedef struct {
    uint8_t *a;                 /* size x size */
    uint8_t size, c;            /* the centre's pixel (at offset 0) */
} spr_t;

static spr_t s_spr[SPR_N][16];

static float spr_radius(int cls)
{
    if (cls >= SPR_TPL) return 0.35f + (cls - SPR_TPL) * (1.35f / 7.0f);
    if (cls >= SPR_SPARK) return 0.5f + (cls - SPR_SPARK) * 0.233f;   /* 1 to 2.4 px wide */
    return 0.35f + (cls % 8) * (1.35f / 7.0f);
}

static const spr_t *spr_get(int cls, int q)
{
    spr_t *s = &s_spr[cls][q];
    if (s->a) return s;
    float r = spr_radius(cls);
    bool halo = cls >= SPR_HALO && cls < SPR_SPARK;
    bool spark = cls >= SPR_SPARK && cls < SPR_TPL;
    bool tpl = cls >= SPR_TPL;
    float ext = r + 1.0f;
    if (halo) ext = 4.5f * r + 1.0f;      /* the halo under 2 levels beyond */
    if (tpl) ext = 5.0f * r + 1.0f;
    if (spark) ext = r + 5.0f;
    int R = (int)ceilf(ext);
    int n = 2 * R + 2;          /* one more for the offset */
    uint8_t *a = heap_caps_calloc(1, (size_t)n * n, MALLOC_CAP_SPIRAM);
    if (!a) return NULL;
    float ox = R + (q & 3) * 0.25f, oy = R + (q >> 2) * 0.25f;
    for (int j = 0; j < n; j++) {
        for (int i = 0; i < n; i++) {
            float dx = i - ox, dy = j - oy;
            /* the disc's cover, 8 x 8 samples */
            int in = 0;
            for (int sy = 0; sy < 8; sy++) {
                float yy = dy + (sy + 0.5f) / 8.0f - 0.5f;
                for (int sx = 0; sx < 8; sx++) {
                    float xx = dx + (sx + 0.5f) / 8.0f - 0.5f;
                    if (xx * xx + yy * yy <= r * r) in++;
                }
            }
            float v = in / 64.0f;
            float d = sqrtf(dx * dx + dy * dy);
            if (halo) {
                /* box-shadow 0 0 4r 0.4r at .35: a disc of 1.4 r blurred
                 * with sigma 2 r, its peak 1 - e^(-1.96/8) of .35 */
                v += 0.076f * expf(-d * d / (8.98f * r * r));
            }
            if (tpl) {
                /* template release 1: box-shadow 0 0 (2 x size) (0.4 x size)
                 * at .35, size = 2r: a disc of 1.8 r blurred with sigma 2 r,
                 * its peak 1 - e^(-3.24/8) of .35 */
                v += 0.1166f * expf(-d * d / (9.62f * r * r));
            }
            if (spark) {
                /* box-shadow 0 0 4px at .6: the disc blurred with sigma
                 * 2, its peak 1 - e^(-r^2/8) of .6 */
                float s2 = 4.0f + r * r / 4.0f;
                v += 0.6f * (1.0f - expf(-r * r / 8.0f)) * expf(-d * d / (2.0f * s2));
            }
            a[j * n + i] = (uint8_t)(fminf(v, 1.0f) * 255.0f + 0.5f);
        }
    }
    s->a = a;
    s->size = (uint8_t)n;
    s->c = (uint8_t)R;
    return s;
}

/* ---- the layers ---- */

typedef struct {
    float x, y;                 /* in the field, before the drift */
    float w, ph;                /* twinkle: rad/s and phase */
    uint8_t a, cls;
    uint8_t col[3];             /* B, G, R */
} star_t;

typedef struct {
    float x, y0, rise, dur, t;  /* px, px, px, s, s into its rise */
    uint8_t a, cls;
} spark_t;

typedef struct {
    bool on;
    float x, y, vx, vy;         /* px, px per ms */
    float life, max, len;       /* ms, ms, px */
    bool gold;
    bool tpl;                   /* the Dock's (template release 1): a plain line */
} meteor_t;

typedef struct {
    int16_t x0, y0, x1, y1;     /* x1, y1 exclusive; x1 == x0: none */
} rect_t;

typedef struct {
    float cx, cy, rx, ry;       /* px */
    uint8_t col[3];             /* B, G, R */
    float a;
} blob_t;

typedef struct bg_view {
    lv_obj_t *obj, *clip;
    role_t role;
    ui_bg_kind_t fixed;         /* a preview's kind */
    ui_bg_kind_t kind;          /* what the layer holds now */
    int strength;               /* of 256 */
    int32_t w, h, radius;
    uint32_t ground;
    uint8_t *px, *base;         /* base: Phone 19w, only in the check (bgcheck on, tests) */
    size_t stride, bytes;
    struct motion *sets;        /* Phone 19w: the motions the base rows were made with (a ring) */
    uint8_t *row_set;           /* per row: its set in the ring */
    uint8_t set_next;
    lv_image_dsc_t dsc;
    star_t *stars;
    int n_stars;
    spark_t *sparks;
    int n_sparks;
    meteor_t met;
    rect_t *last;               /* n_stars + n_sparks + 1 */
    int band, band_rows;
    float drift_x, drift_y;     /* the drift the light was put with */
    int tick;                   /* a chat: its step, 0 .. CHAT_EVERY - 1 */
    float chat_ms, part_ms[2];  /* a chat: its time, and when each half of its light moved */
    bool dirty;                 /* a chat: changed since it was last shown */
    uint32_t seed;
    lv_image_dsc_t strips[STRIP_MAX];   /* the picture in strips (view_draw) */
    lv_image_dsc_t *parts;              /* Phone 24f: a chat's strips around the bubbles (PART_MAX, PSRAM) */
    int nparts;
    bool released;              /* Phone 19w: its pictures given to the broker (hidden until made again) */
    /* Phone 19w: a layer drawn in strips (the dock, a chat) keeps its picture
     * in blocks of STRIP_ROWS rows, one per strip: made again after a need,
     * it finds room between the blocks of a heap in pieces (px: the first) */
    uint8_t *chunk[STRIP_MAX];
    uint8_t nchunk;
    struct bg_view *next;
} bg_view_t;

static bg_view_t *s_views;

/* row y of the picture */
static inline uint8_t *ROW(const bg_view_t *v, int y)
{
    if (v->nchunk) return v->chunk[y / STRIP_ROWS] + (size_t)(y % STRIP_ROWS) * v->stride;
    return v->px + (size_t)y * v->stride;
}
/* Template release 1, section 2: the Dock's starry sky has the template's
 * own values (no nebula, no gold, 32 stars per 480 x 104, its sizes,
 * colours, twinkle and shooting star) and moves at 60 frames a second. A
 * conversation's sky and the previews stay as they were. */
static inline bool tpl_sky(const bg_view_t *v)
{
    return v->role == ROLE_DOCK && v->kind == UI_BG_STARS;
}
static const p4_holder_t s_holder;      /* Phone 19w: the broker's holder (below) */
struct bg_view;
static bool remake(struct bg_view *v);
static bool place_shown(const struct bg_view *v);
static bool s_strips_off;               /* Phone 19h, tests: as one picture, as before */
static lv_timer_t *s_timer;
static int64_t s_last_us;
/* the motions every layer shares (so the dock and a preview agree) */
static float s_drift_u, s_breath_u;                 /* 0..1 of their period */
#define AUR_N 5
static float s_aur_ph[AUR_N][3];                    /* the aurora's clouds: x, y, strength (rad) */
/* Phone 19w: the motions a band of base rows was made with: its rows can be
 * made again, byte for byte, where a light or a shooting star covered them,
 * so the base itself (a second picture of the layer) is not kept */
struct motion {
    float breath_u;
    float aur[AUR_N][3];
    uint32_t acc;                                   /* the accent then (the aurora's third cloud) */
};
#define SETS 256                                    /* a chat's base is made in 64 to 65 parts */
static bool s_check;                                /* tests: the base kept too, every remake compared */
static struct {
    uint32_t rects, rows, diff_px, max_diff;
} s_chk;
static int64_t s_next_meteor_us;
static uint8_t s_lut[1024];                         /* 1 - d / 0.7 at d^2 = i / 1024 * 0.49 */

/* the measurement (test builds) */
static struct {
    bool on;
    int64_t t0;
    uint32_t frames, sky_n, sky_max, sync_max, draw_max, draws;
    uint64_t sky_us, draw_us;
    uint64_t part_us[4];        /* the base band, the copies, the light, the cache */
    uint64_t write_us;          /* of the base band: its rows written to PSRAM */
    uint32_t meteors, meteors_gold;
    int64_t draw_t0;
    lv_timer_t *end;
} s_m;

static inline uint32_t rnd32(uint32_t *s)
{
    uint32_t x = *s;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return *s = x;
}

static inline float rndf(uint32_t *s, float a, float b)
{
    return a + (rnd32(s) >> 8) * (1.0f / 16777216.0f) * (b - a);
}

static inline float urand(float a, float b)
{
    return a + (esp_random() >> 8) * (1.0f / 16777216.0f) * (b - a);
}

/* CSS ease-in-out over an alternating animation: u is 0..1 of the whole
 * period (there and back) */
static float swing(float u)
{
    float t = u < 0.5f ? 2.0f * u : 2.0f - 2.0f * u;
    return t * t * (3.0f - 2.0f * t);
}

static void bgr(uint32_t rgb, uint8_t out[3])
{
    out[0] = rgb & 0xFF;
    out[1] = (rgb >> 8) & 0xFF;
    out[2] = (rgb >> 16) & 0xFF;
}

static bool shown(lv_obj_t *o)
{
    for (; o; o = lv_obj_get_parent(o)) {
        if (lv_obj_is_hidden(o)) return false;
    }
    return true;
}

static ui_bg_kind_t wanted(const bg_view_t *v, int *strength)
{
    const ui_bg_prefs_t *p = ui_bg_prefs();
    *strength = 256;
    if (v->role == ROLE_TILE) return v->fixed;
    if (v->role == ROLE_DOCK) return p->dock < UI_BG_KINDS ? (ui_bg_kind_t)p->dock : UI_BG_OFF;
    *strength = STRENGTH[p->strength < 3 ? p->strength : 0];
    return p->chat < UI_BG_KINDS ? (ui_bg_kind_t)p->chat : UI_BG_OFF;
}

/* ---- making a layer ---- */

static void free_parts(bg_view_t *v)
{
    /* Phone 33: a chat's strips around the bubbles go with the picture (made
     * again when it is drawn) */
    heap_caps_free(v->parts);
    v->parts = NULL;
    v->nparts = 0;
    if (v->nchunk) {
        for (int i = 0; i < v->nchunk; i++) heap_caps_free(v->chunk[i]);
        memset(v->chunk, 0, sizeof(v->chunk));
        v->nchunk = 0;
    } else {
        heap_caps_free(v->px);
    }
    heap_caps_free(v->base);
    heap_caps_free(v->sets);
    heap_caps_free(v->row_set);
    v->sets = NULL;
    v->row_set = NULL;
    heap_caps_free(v->stars);
    heap_caps_free(v->sparks);
    heap_caps_free(v->last);
    v->px = v->base = NULL;
    v->stars = NULL;
    v->sparks = NULL;
    v->last = NULL;
    v->n_stars = v->n_sparks = 0;
    v->met.on = false;
}

static void tint(uint32_t *seed, uint8_t col[3])
{
    static const uint32_t T[5] = { 0xFFFFFF, 0xD6E2FF, 0xBED2FF, 0xFFECC8, 0xEACB6B };
    float r = rndf(seed, 0, 1);
    int k = r < 0.55f ? 0 : r < 0.75f ? 1 : r < 0.85f ? 2 : r < 0.94f ? 3 : 4;
    bgr(T[k], col);
}

static void spark_new(bg_view_t *v, spark_t *s, uint32_t *seed, bool anywhere)
{
    s->x = rndf(seed, 0, (float)v->w);
    s->y0 = rndf(seed, v->h * 0.3f, v->h + 8.0f);
    s->rise = 68.0f;
    s->dur = rndf(seed, 5.9f, 8.6f);
    s->t = anywhere ? rndf(seed, 0, s->dur) : 0;
    s->a = (uint8_t)rndf(seed, 0.44f * 255, 0.9f * 255);
    s->cls = (uint8_t)(SPR_SPARK + (rnd32(seed) & 3));
}

/* Template release 1, section 2: about 32 stars per 480 x 104 u; sizes
 * (diameter) 75 % 0.7 to 1.3 u, 18 % 1.4 to 2.2 u, 7 % 2.4 to 3.2 u (these
 * with their glow); white 50 %, #D6E2FF 30 %, #BED2FF 10 %, #FFECC8 10 %;
 * alpha 0.45 to 0.98; twinkle 0.45 to 1, alternating, 2.4 to 6.4 s a way */
static void tpl_stars(bg_view_t *v, uint32_t *seed)
{
    static const uint32_t T[4] = { 0xFFFFFF, 0xD6E2FF, 0xBED2FF, 0xFFECC8 };
    v->kind = UI_BG_STARS;
    v->n_stars = (int)lroundf((float)v->w * (float)v->h * 32.0f / (480.0f * 104.0f));
    v->stars = heap_caps_malloc(sizeof(star_t) * v->n_stars, MALLOC_CAP_SPIRAM);
    for (int i = 0; v->stars && i < v->n_stars; i++) {
        star_t *s = &v->stars[i];
        float c = rndf(seed, 0, 1), d;
        bool glow = false;
        if (c < 0.75f) {
            d = rndf(seed, 0.7f, 1.3f);
        } else if (c < 0.93f) {
            d = rndf(seed, 1.4f, 2.2f);
        } else {
            d = rndf(seed, 2.4f, 3.2f);
            glow = true;
        }
        s->x = rndf(seed, -6, v->w + 6.0f);
        s->y = rndf(seed, -4, v->h + 4.0f);
        s->a = (uint8_t)(rndf(seed, 0.45f, 0.98f) * 255);
        s->w = 3.14159265f / rndf(seed, 2.4f, 6.4f);
        s->ph = rndf(seed, 0, TWO_PI);
        float t = rndf(seed, 0, 1);
        bgr(T[t < 0.5f ? 0 : t < 0.8f ? 1 : t < 0.9f ? 2 : 3], s->col);
        int k = (int)lroundf((d * 0.5f - 0.35f) / 1.35f * 7.0f);
        k = k < 0 ? 0 : k > 7 ? 7 : k;
        s->cls = (uint8_t)((glow ? SPR_TPL : SPR_STAR) + k);
    }
}

static bool build(bg_view_t *v, ui_bg_kind_t kind, int strength)
{
    free_parts(v);
    v->kind = kind;
    v->strength = strength;
    if (kind == UI_BG_OFF) return true;
    v->stride = (size_t)v->w * 3;
    v->bytes = (v->stride * v->h + ALIGN - 1) & ~(size_t)(ALIGN - 1);
    if (v->radius == 0 && v->h > STRIP_ROWS && v->h <= STRIP_MAX * STRIP_ROWS) {
        /* in the strips' blocks (Phone 19w) */
        int n = (int)(v->h + STRIP_ROWS - 1) / STRIP_ROWS;
        bool ok = true;
        for (int i = 0; i < n; i++) {
            size_t rows = (size_t)LV_MIN(STRIP_ROWS, v->h - i * STRIP_ROWS);
            v->chunk[i] = heap_caps_aligned_calloc(ALIGN, 1, (rows * v->stride + ALIGN - 1) & ~(size_t)(ALIGN - 1),
                                                   MALLOC_CAP_SPIRAM);
            v->nchunk = (uint8_t)(i + 1);
            if (!v->chunk[i]) {
                ok = false;
                break;
            }
        }
        v->px = ok ? v->chunk[0] : NULL;
    } else {
        v->px = heap_caps_aligned_calloc(ALIGN, 1, v->bytes, MALLOC_CAP_SPIRAM);
    }
    v->base = s_check ? heap_caps_malloc(v->bytes, MALLOC_CAP_SPIRAM) : NULL;
    v->sets = heap_caps_malloc(sizeof(struct motion) * SETS, MALLOC_CAP_SPIRAM);
    v->row_set = heap_caps_calloc((size_t)v->h, 1, MALLOC_CAP_SPIRAM);
    v->set_next = 0;
    uint32_t seed = v->seed;
    if (kind == UI_BG_STARS && v->role == ROLE_DOCK) {
        tpl_stars(v, &seed);
    } else if (kind == UI_BG_STARS) {
        v->n_stars = (int)((v->w + 12) * (v->h + 8) / STAR_AREA[v->role]);
        v->stars = heap_caps_malloc(sizeof(star_t) * v->n_stars, MALLOC_CAP_SPIRAM);
        for (int i = 0; v->stars && i < v->n_stars; i++) {
            star_t *s = &v->stars[i];
            float d = rndf(&seed, 0, 1);
            d *= d;                         /* most stars far away */
            float r = 0.35f + d * 1.35f;
            s->x = rndf(&seed, -6, v->w + 6.0f);
            s->y = rndf(&seed, -4, v->h + 4.0f);
            float a = rndf(&seed, 0.45f, 1.0f);
            s->a = (uint8_t)(a * 255);
            s->w = rndf(&seed, 0.4f, 2.2f);
            s->ph = rndf(&seed, 0, TWO_PI);
            tint(&seed, s->col);
            int k = (int)lroundf((r - 0.35f) / 1.35f * 7.0f);
            s->cls = (uint8_t)((r > 1.2f ? SPR_HALO : SPR_STAR) + k);
        }
    } else if (kind == UI_BG_DUST) {
        v->n_sparks = (int)(v->w * v->h / DUST_AREA[v->role]);
        if (v->n_sparks < 6) v->n_sparks = 6;
        v->sparks = heap_caps_malloc(sizeof(spark_t) * v->n_sparks, MALLOC_CAP_SPIRAM);
        for (int i = 0; v->sparks && i < v->n_sparks; i++) spark_new(v, &v->sparks[i], &seed, true);
    }
    v->last = heap_caps_calloc(v->n_stars + v->n_sparks + 1, sizeof(rect_t), MALLOC_CAP_SPIRAM);
    if (!v->px || (s_check && !v->base) || !v->sets || !v->row_set || !v->last || (v->n_stars && !v->stars) ||
        (v->n_sparks && !v->sparks)) {
        ESP_LOGW(TAG, "no memory for a %dx%d layer", (int)v->w, (int)v->h);
        free_parts(v);          /* kind stays: no new try until the choice changes */
        return false;
    }
    v->ground = v->role == ROLE_CHAT ? UI_C_BACKGROUND
              : kind == UI_BG_DUST ? GROUND_DUST : kind == UI_BG_AURORA ? GROUND_AURORA : GROUND_SKY;
    v->dsc = (lv_image_dsc_t){
        .header = {
            .magic = LV_IMAGE_HEADER_MAGIC,
            .cf = LV_COLOR_FORMAT_RGB888,
            .w = (uint32_t)v->w,
            .h = (uint32_t)v->h,
            .stride = (uint32_t)v->stride,
        },
        .data_size = (uint32_t)(v->stride * v->h),
        .data = v->px,
    };
    /* the whole base is made again in 8 frames (the dock), 32 (a chat, of
     * its 10 a second) or 4 (a preview): the nebula changes by less than a
     * level in that time. The aurora's clouds wander faster (up to about
     * 20 px/s): its whole base for every picture shown (a chat: half of it
     * in each of the two frames before; base_rows makes a line for every
     * 4th row) */
    static const int BAND[2][3] = { { 8, 32, 4 }, { 1, 1, 1 } };
    int parts = BAND[kind == UI_BG_AURORA][v->role];
    v->band_rows = (int)(v->h + parts - 1) / parts;
    v->band = 0;
    return true;
}

/* ---- the base: ground plus soft clouds ---- */

static void lut_init(void)
{
    if (s_lut[0]) return;
    for (int i = 0; i < 1024; i++) {
        float d = sqrtf(i / 1024.0f * 0.49f);
        float f = 1.0f - d / 0.7f;
        s_lut[i] = (uint8_t)(fmaxf(f, 0) * 255.0f + 0.5f);
    }
}

/* the aurora's clouds: centre and radii (of W and H), strength, colour (0:
 * the accent), the swing of the centre (of W and H) and the periods of x,
 * y and the strength (s) */
static const struct {
    float cx, cy, rx, ry, a;
    uint32_t col;
    float ax, ay;
    float tx, ty, ta;
} AUR[AUR_N] = {
    { 0.18f, 0.55f, 0.55f, 1.60f, 0.55f, 0x35C2CF, 0.14f, 0.25f, 19, 13, 9 },
    { 0.52f, 0.40f, 0.52f, 1.60f, 0.50f, 0xA97CF0, 0.16f, 0.30f, 23, 17, 11 },
    { 0.84f, 0.60f, 0.48f, 1.50f, 0.36f, 0, 0.12f, 0.25f, 17, 15, 7 },
    { 0.97f, 0.30f, 0.45f, 1.40f, 0.42f, 0x43D6A8, 0.10f, 0.30f, 29, 14, 10 },
    { 0.03f, 0.30f, 0.45f, 1.40f, 0.42f, 0x6A6FF0, 0.10f, 0.30f, 31, 19, 8 },
};

/* the clouds of the layer now: radial gradients (rx, ry at a), linear to
 * nothing at 70 % of their radius, as CSS draws them */
static void motion_now(struct motion *m)
{
    m->breath_u = s_breath_u;
    memcpy(m->aur, s_aur_ph, sizeof(m->aur));
    m->acc = UI_C_ACC;
}

static int blobs_of(const bg_view_t *v, const struct motion *m, blob_t *b)
{
    float W = (float)v->w, H = (float)v->h;
    if (tpl_sky(v)) return 0;          /* template release 1: no nebula */
    if (v->kind == UI_BG_STARS) {
        float k = 0.7f + 0.3f * swing(m->breath_u);
        b[0] = (blob_t){ 0.82f * W, 0.30f * H, 0.60f * W, 1.20f * H, { 0 }, 0.16f * k };
        bgr(0x3C5AAA, b[0].col);
        b[1] = (blob_t){ 0.15f * W, 0.90f * H, 0.50f * W, 1.20f * H, { 0 }, 0.12f * k };
        bgr(0x7846A0, b[1].col);
        b[2] = (blob_t){ 0.45f * W, 0.10f * H, 0.40f * W, 0.90f * H, { 0 }, 0.07f * k };
        bgr(0xBEC4D2, b[2].col);
        return 3;
    }
    if (v->kind == UI_BG_AURORA) {
        for (int i = 0; i < AUR_N; i++) {
            b[i].cx = (AUR[i].cx + AUR[i].ax * sinf(m->aur[i][0])) * W;
            b[i].cy = (AUR[i].cy + AUR[i].ay * sinf(m->aur[i][1])) * H;
            b[i].rx = AUR[i].rx * W;
            b[i].ry = AUR[i].ry * H;
            b[i].a = AUR[i].a * (0.75f + 0.25f * sinf(m->aur[i][2]));
            bgr(AUR[i].col ? AUR[i].col : m->acc, b[i].col);
        }
        return AUR_N;
    }
    return 0;
}

/* rows y0 .. y0 + n of the base: the ground and the clouds, made in
 * internal RAM and written once into the base and once into the picture
 * (no PSRAM to PSRAM copy). The clouds are smooth over hundreds of
 * pixels: they are worked out at every 4th pixel and the pixels between
 * are interpolated. The aurora's clouds are taller than the screen: they
 * are worked out at every 16th row, a line is interpolated for every 4th
 * row and shown on four (it changes by less than a level over them), so
 * its whole base is made again for every picture shown (Phone 17b, Sascha on the device: made a
 * band at a time, its fast clouds left a step at the band's edge that
 * ran down the screen, "a board sliding over the next"). */
#define SUB 4
#define SUBY 16
#define REPY 4
#define NS_MAX (480 / SUB + 2)

/* the clouds' sum at every SUB-th pixel of the row at yc (8.8, from the
 * ground); false: no cloud reaches the row (acc untouched) */
static bool sample_row(const bg_view_t *v, float yc, const blob_t *b, int nb, const uint8_t g[3], int32_t *acc,
                       int ns)
{
    bool any = false;
    for (int k = 0; k < nb; k++) {
        float dy = (yc - b[k].cy) / b[k].ry;
        float qy = dy * dy;
        if (qy >= 0.49f) continue;
        float half = b[k].rx * sqrtf(0.49f - qy);
        int i0 = (int)ceilf((b[k].cx - half - 0.5f) / SUB), i1 = (int)floorf((b[k].cx + half - 0.5f) / SUB);
        if (i0 < 0) i0 = 0;
        if (i1 > ns - 1) i1 = ns - 1;
        if (i0 > i1) continue;
        if (!any) memset(acc, 0, sizeof(int32_t) * 3 * ns);
        any = true;
        /* d^2 in 1024ths of 0.49 */
        float sx = 1024.0f / 0.49f / (b[k].rx * b[k].rx);
        int iqy = (int)(qy * (1024.0f / 0.49f));
        int amp = (int)(b[k].a * v->strength + 0.5f);          /* of 256 */
        int dc0 = b[k].col[0] - g[0], dc1 = b[k].col[1] - g[1], dc2 = b[k].col[2] - g[2];
        float dx = i0 * SUB + 0.5f - b[k].cx;
        int32_t *p = &acc[i0 * 3];
        for (int i = i0; i <= i1; i++, dx += SUB, p += 3) {
            int q = iqy + (int)(dx * dx * sx);
            if (q >= 1024) continue;
            int f = s_lut[q] * amp;                             /* of 65536 */
            p[0] += (dc0 * f) >> 8;
            p[1] += (dc1 * f) >> 8;
            p[2] += (dc2 * f) >> 8;
        }
    }
    return any;
}

/* a row out of the sums (any false: the bare ground) into line; plain:
 * line holds the bare ground */
static void build_line(const bg_view_t *v, const int32_t *acc, bool any, const uint8_t g[3], uint8_t *line,
                       bool *plain)
{
    int w = (int)v->w;
    if (any) {
        /* span by span, in 8.8: additions only; a span whose ends are in
         * 0..255 needs no clamping */
        uint8_t *o = line;
        const int G0 = g[0] << 8, G1 = g[1] << 8, G2 = g[2] << 8, TOP = 255 << 8;
        for (int x = 0; x < w; x += SUB) {
            const int32_t *p = &acc[(x / SUB) * 3];
            int m = w - x < SUB ? w - x : SUB;
            int e0 = G0 + p[0], e1 = G1 + p[1], e2 = G2 + p[2];
            int f0 = G0 + p[3], f1 = G1 + p[4], f2 = G2 + p[5];
            if (e0 >= 0 && e1 >= 0 && e2 >= 0 && f0 >= 0 && f1 >= 0 && f2 >= 0 && e0 <= TOP && e1 <= TOP &&
                e2 <= TOP && f0 <= TOP && f1 <= TOP && f2 <= TOP) {
                int d0 = (f0 - e0) / SUB, d1 = (f1 - e1) / SUB, d2 = (f2 - e2) / SUB;
                for (int k = 0; k < m; k++, o += 3) {
                    o[0] = (uint8_t)(e0 >> 8);
                    o[1] = (uint8_t)(e1 >> 8);
                    o[2] = (uint8_t)(e2 >> 8);
                    e0 += d0;
                    e1 += d1;
                    e2 += d2;
                }
            } else {
                for (int k = 0; k < m; k++, o += 3) {
                    int c0 = (e0 + (f0 - e0) * k / SUB) >> 8, c1 = (e1 + (f1 - e1) * k / SUB) >> 8,
                        c2 = (e2 + (f2 - e2) * k / SUB) >> 8;
                    o[0] = (uint8_t)(c0 < 0 ? 0 : c0 > 255 ? 255 : c0);
                    o[1] = (uint8_t)(c1 < 0 ? 0 : c1 > 255 ? 255 : c1);
                    o[2] = (uint8_t)(c2 < 0 ? 0 : c2 > 255 ? 255 : c2);
                }
            }
        }
        *plain = false;
    } else if (!*plain) {
        for (int x = 0; x < w; x++) {
            line[x * 3] = g[0];
            line[x * 3 + 1] = g[1];
            line[x * 3 + 2] = g[2];
        }
        *plain = true;
    }
}

/* the base is read only to put back what a light or a shooting star
 * covered, and a preview's corners: the aurora has no lights, so its
 * base is kept only while a shooting star crosses it (the star shows
 * once the base is whole again: meteor_start) */
static bool base_live(const bg_view_t *v)
{
    return v->kind != UI_BG_AURORA || v->role == ROLE_TILE || v->met.on;
}

/* line into row y of the picture (and the base) */
static void put_row(bg_view_t *v, int y, const uint8_t *line)
{
    size_t bytes = (size_t)v->w * 3;
    int64_t t = s_m.on ? esp_timer_get_time() : 0;
    if (v->base && base_live(v)) memcpy(v->base + (size_t)y * v->stride, line, bytes);
    memcpy(ROW(v, y), line, bytes);
    if (s_m.on) s_m.write_us += (uint64_t)(esp_timer_get_time() - t);
}

static void base_rows(bg_view_t *v, int y0, int n)
{
    static int32_t acc[NS_MAX * 3], sa[NS_MAX * 3], sb[NS_MAX * 3];     /* 8.8: off the 4 px grid */
    static uint8_t line[480 * 3];
    /* Phone 19w: the motions now, kept for these rows (base_seg) */
    uint8_t slot = v->set_next++;
    motion_now(&v->sets[slot]);
    memset(v->row_set + y0, slot, (size_t)n);
    blob_t b[AUR_N];
    int nb = blobs_of(v, &v->sets[slot], b);
    uint8_t g[3];
    bgr(v->ground, g);
    int w = (int)v->w;
    int ns = (w + SUB - 1) / SUB + 1;           /* samples at 0, 4, .. past the end */
    for (int x = 0; x < w; x++) {
        line[x * 3] = g[0];
        line[x * 3 + 1] = g[1];
        line[x * 3 + 2] = g[2];
    }
    bool plain = true;          /* the line holds the bare ground */
    if (v->kind != UI_BG_AURORA) {
        for (int y = y0; y < y0 + n; y++) {
            bool any = sample_row(v, y + 0.5f, b, nb, g, acc, ns);
            build_line(v, acc, any, g, line, &plain);
            put_row(v, y, line);
        }
        return;
    }
    /* the aurora: rows s and s + SUBY worked out, a line made between
     * them for every REPY rows and put on all of them (the grid is the
     * view's, so two parts of a base fit) */
    int32_t *a = sa, *c = sb;
    int ya = INT32_MIN;
    bool any_a = false, any_c = false;
    for (int y = y0; y < y0 + n;) {
        int gy = (y / REPY) * REPY;
        int s = (gy / SUBY) * SUBY;
        if (s != ya) {
            if (s == ya + SUBY) {
                int32_t *t = a;
                a = c;
                c = t;
                any_a = any_c;
            } else {
                any_a = sample_row(v, s + 0.5f, b, nb, g, a, ns);
                if (!any_a) memset(a, 0, sizeof(int32_t) * 3 * ns);
            }
            any_c = sample_row(v, s + SUBY + 0.5f, b, nb, g, c, ns);
            if (!any_c) memset(c, 0, sizeof(int32_t) * 3 * ns);
            ya = s;
        }
        bool any = any_a || any_c;
        if (any) {
            int f = (gy + REPY / 2 - s) * 256 / SUBY;
            for (int i = 0; i < 3 * ns; i++) acc[i] = a[i] + (((c[i] - a[i]) * f) >> 8);
        }
        build_line(v, acc, any, g, line, &plain);
        int end = gy + REPY < y0 + n ? gy + REPY : y0 + n;
        for (; y < end; y++) put_row(v, y, line);
    }
}

/* ---- Phone 19w: a part of a base row made again ----
 * The same work as base_rows for the samples a part needs, with the
 * motions its row was made with: the same bytes. The clouds' samples step
 * along the row by adding SUB to dx; the remake does the same additions
 * from the cloud's first sample (a float sum depends on its start). */

/* the samples j0 .. j1 of the row at yc (8.8, from the ground), zero where
 * no cloud reaches; the return as sample_row's (a cloud reaches the row) */
static bool sample_rng(const bg_view_t *v, float yc, const blob_t *b, int nb, const uint8_t g[3], int32_t *acc,
                       int ns, int j0, int j1)
{
    bool any = false;
    memset(&acc[j0 * 3], 0, sizeof(int32_t) * 3 * (size_t)(j1 - j0 + 1));
    for (int k = 0; k < nb; k++) {
        float dy = (yc - b[k].cy) / b[k].ry;
        float qy = dy * dy;
        if (qy >= 0.49f) continue;
        float half = b[k].rx * sqrtf(0.49f - qy);
        int i0 = (int)ceilf((b[k].cx - half - 0.5f) / SUB), i1 = (int)floorf((b[k].cx + half - 0.5f) / SUB);
        if (i0 < 0) i0 = 0;
        if (i1 > ns - 1) i1 = ns - 1;
        if (i0 > i1) continue;
        any = true;
        float sx = 1024.0f / 0.49f / (b[k].rx * b[k].rx);
        int iqy = (int)(qy * (1024.0f / 0.49f));
        int amp = (int)(b[k].a * v->strength + 0.5f);
        int dc0 = b[k].col[0] - g[0], dc1 = b[k].col[1] - g[1], dc2 = b[k].col[2] - g[2];
        float dx = i0 * SUB + 0.5f - b[k].cx;
        for (int i = i0; i <= i1; i++, dx += SUB) {
            if (i < j0) continue;
            if (i > j1) break;
            int q = iqy + (int)(dx * dx * sx);
            if (q >= 1024) continue;
            int f = s_lut[q] * amp;
            int32_t *p = &acc[i * 3];
            p[0] += (dc0 * f) >> 8;
            p[1] += (dc1 * f) >> 8;
            p[2] += (dc2 * f) >> 8;
        }
    }
    return any;
}

/* pixels x0 .. x1 - 1 of a line out of the sums, as build_line makes them */
static void build_seg(const int32_t *acc, bool any, const uint8_t g[3], int x0, int x1, uint8_t *o)
{
    const int G0 = g[0] << 8, G1 = g[1] << 8, G2 = g[2] << 8, TOP = 255 << 8;
    for (int x = x0; x < x1; x++, o += 3) {
        if (!any) {
            o[0] = g[0];
            o[1] = g[1];
            o[2] = g[2];
            continue;
        }
        const int32_t *p = &acc[(x / SUB) * 3];
        int k = x % SUB;
        int e0 = G0 + p[0], e1 = G1 + p[1], e2 = G2 + p[2];
        int f0 = G0 + p[3], f1 = G1 + p[4], f2 = G2 + p[5];
        if (e0 >= 0 && e1 >= 0 && e2 >= 0 && f0 >= 0 && f1 >= 0 && f2 >= 0 && e0 <= TOP && e1 <= TOP &&
            e2 <= TOP && f0 <= TOP && f1 <= TOP && f2 <= TOP) {
            o[0] = (uint8_t)((e0 + k * ((f0 - e0) / SUB)) >> 8);
            o[1] = (uint8_t)((e1 + k * ((f1 - e1) / SUB)) >> 8);
            o[2] = (uint8_t)((e2 + k * ((f2 - e2) / SUB)) >> 8);
        } else {
            int c0 = (e0 + (f0 - e0) * k / SUB) >> 8, c1 = (e1 + (f1 - e1) * k / SUB) >> 8,
                c2 = (e2 + (f2 - e2) * k / SUB) >> 8;
            o[0] = (uint8_t)(c0 < 0 ? 0 : c0 > 255 ? 255 : c0);
            o[1] = (uint8_t)(c1 < 0 ? 0 : c1 > 255 ? 255 : c1);
            o[2] = (uint8_t)(c2 < 0 ? 0 : c2 > 255 ? 255 : c2);
        }
    }
}

/* pixels x0 .. x1 - 1 of base row y into out */
static void base_seg(const bg_view_t *v, int y, int x0, int x1, uint8_t *out)
{
    static int32_t acc[NS_MAX * 3], sa[NS_MAX * 3], sc[NS_MAX * 3];
    blob_t b[AUR_N];
    int nb = blobs_of(v, &v->sets[v->row_set[y]], b);
    uint8_t g[3];
    bgr(v->ground, g);
    int ns = ((int)v->w + SUB - 1) / SUB + 1;
    int j0 = x0 / SUB, j1 = (x1 - 1) / SUB + 1;
    if (j1 > ns - 1) j1 = ns - 1;
    bool any;
    if (v->kind != UI_BG_AURORA) {
        any = sample_rng(v, y + 0.5f, b, nb, g, acc, ns, j0, j1);
    } else {
        int gy = (y / REPY) * REPY;
        int s = (gy / SUBY) * SUBY;
        bool any_a = sample_rng(v, s + 0.5f, b, nb, g, sa, ns, j0, j1);
        bool any_c = sample_rng(v, s + SUBY + 0.5f, b, nb, g, sc, ns, j0, j1);
        any = any_a || any_c;
        if (any) {
            int f = (gy + REPY / 2 - s) * 256 / SUBY;
            for (int i = j0 * 3; i < (j1 + 1) * 3; i++) acc[i] = sa[i] + (((sc[i] - sa[i]) * f) >> 8);
        }
    }
    build_seg(acc, any, g, x0, x1, out);
}

/* ---- adding light on top ---- */

static void rect_none(rect_t *r)
{
    r->x0 = r->x1 = r->y0 = r->y1 = 0;
}

/* a sprite at (x, y) (its centre), alpha of 256; only inside clip, if
 * given (the rect it covers in out, unclipped by clip) */
static void put(bg_view_t *v, int cls, float x, float y, const uint8_t col[3], int alpha, rect_t *out,
                const rect_t *clip)
{
    rect_none(out);
    if (alpha <= 0) return;
    int ix = (int)floorf(x), iy = (int)floorf(y);
    int q = (int)((x - ix) * 4) | ((int)((y - iy) * 4) << 2);
    const spr_t *s = spr_get(cls, q & 15);
    if (!s) return;
    int x0 = ix - s->c, y0 = iy - s->c, n = s->size;
    int a0 = x0 < 0 ? -x0 : 0, b0 = y0 < 0 ? -y0 : 0;
    int a1 = x0 + n > v->w ? (int)v->w - x0 : n, b1 = y0 + n > v->h ? (int)v->h - y0 : n;
    if (a0 >= a1 || b0 >= b1) return;
    rect_t full = { (int16_t)(x0 + a0), (int16_t)(y0 + b0), (int16_t)(x0 + a1), (int16_t)(y0 + b1) };
    if (clip) {
        if (a0 < clip->x0 - x0) a0 = clip->x0 - x0;
        if (a1 > clip->x1 - x0) a1 = clip->x1 - x0;
        if (b0 < clip->y0 - y0) b0 = clip->y0 - y0;
        if (b1 > clip->y1 - y0) b1 = clip->y1 - y0;
    }
    uint32_t cb = col[0] * alpha, cg = col[1] * alpha, cr = col[2] * alpha;     /* of 65536 */
    for (int j = b0; j < b1; j++) {
        const uint8_t *sa = s->a + j * n;
        uint8_t *p = ROW(v, y0 + j) + (size_t)(x0 + a0) * 3;
        for (int i = a0; i < a1; i++, p += 3) {
            uint32_t k = sa[i];
            if (!k) continue;
            uint32_t b = p[0] + ((cb * k) >> 16), gg = p[1] + ((cg * k) >> 16), r = p[2] + ((cr * k) >> 16);
            p[0] = b > 255 ? 255 : (uint8_t)b;
            p[1] = gg > 255 ? 255 : (uint8_t)gg;
            p[2] = r > 255 ? 255 : (uint8_t)r;
        }
    }
    *out = full;
}

/* one point of a line, spread over the four pixels around it */
static void dot(bg_view_t *v, float x, float y, const uint8_t col[3], int alpha)
{
    int ix = (int)floorf(x - 0.5f), iy = (int)floorf(y - 0.5f);
    float fx = x - 0.5f - ix, fy = y - 0.5f - iy;
    float w[4] = { (1 - fx) * (1 - fy), fx * (1 - fy), (1 - fx) * fy, fx * fy };
    for (int k = 0; k < 4; k++) {
        int px = ix + (k & 1), py = iy + (k >> 1);
        if (px < 0 || py < 0 || px >= v->w || py >= v->h) continue;
        uint32_t a = (uint32_t)(w[k] * alpha);
        uint8_t *p = ROW(v, py) + (size_t)px * 3;
        for (int c = 0; c < 3; c++) {
            uint32_t n = p[c] + ((col[c] * a) >> 8);
            p[c] = n > 255 ? 255 : (uint8_t)n;
        }
    }
}

static void meteor_draw(bg_view_t *v, rect_t *out)
{
    meteor_t *m = &v->met;
    rect_none(out);
    if (!m->on || m->life < 0) return;
    float life = m->life / m->max;
    if (life >= 1.0f) {
        m->on = false;
        return;
    }
    float fade = life < 0.15f ? life / 0.15f : 1.0f - (life - 0.15f) / 0.85f;
    float sp = sqrtf(m->vx * m->vx + m->vy * m->vy);
    float ux = m->vx / sp, uy = m->vy / sp;
    uint8_t col[3];
    if (m->tpl) {
        /* template release 1: 70 x 1 u, white at the head to nothing */
        bgr(0xFFFFFF, col);
        int steps = (int)(m->len / 0.5f);
        for (int i = 0; i < steps; i++) {
            float t = (float)i / steps;
            int a = (int)(fade * (1.0f - t) * 0.5f * 256);
            if (a > 0) dot(v, m->x - ux * i * 0.5f, m->y - uy * i * 0.5f, col, a);
        }
        float tx = m->x - ux * m->len, ty = m->y - uy * m->len;
        int x0 = (int)floorf(fminf(m->x, tx)) - 2, x1 = (int)ceilf(fmaxf(m->x, tx)) + 3;
        int y0 = (int)floorf(fminf(m->y, ty)) - 2, y1 = (int)ceilf(fmaxf(m->y, ty)) + 3;
        if (x0 < 0) x0 = 0;
        if (y0 < 0) y0 = 0;
        if (x1 > v->w) x1 = (int)v->w;
        if (y1 > v->h) y1 = (int)v->h;
        if (x0 < x1 && y0 < y1) *out = (rect_t){ (int16_t)x0, (int16_t)y0, (int16_t)x1, (int16_t)y1 };
        return;
    }
    bgr(m->gold ? 0xEACB6B : 0xEBF2FF, col);
    int str = v->strength;
    /* the tail: 0.9 at the head to nothing, 1.4 px wide */
    int steps = (int)(m->len / 0.5f);
    for (int i = 0; i < steps; i++) {
        float t = (float)i / steps;
        int a = (int)(0.9f * fade * (1.0f - t) * 1.4f * 0.5f * str);
        if (a > 0) dot(v, m->x - ux * i * 0.5f, m->y - uy * i * 0.5f, col, a);
    }
    uint8_t white[3] = { 255, 255, 255 };
    rect_t head;
    put(v, SPR_STAR + 5, m->x, m->y, white, (int)(fade * str), &head, NULL);
    float tx = m->x - ux * m->len, ty = m->y - uy * m->len;
    int x0 = (int)floorf(fminf(m->x, tx)) - 4, x1 = (int)ceilf(fmaxf(m->x, tx)) + 5;
    int y0 = (int)floorf(fminf(m->y, ty)) - 4, y1 = (int)ceilf(fmaxf(m->y, ty)) + 5;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > v->w) x1 = (int)v->w;
    if (y1 > v->h) y1 = (int)v->h;
    if (x0 < x1 && y0 < y1) *out = (rect_t){ (int16_t)x0, (int16_t)y0, (int16_t)x1, (int16_t)y1 };
}

static void restore(bg_view_t *v, const rect_t *r)
{
    if (r->x1 <= r->x0) return;
    size_t off = (size_t)r->x0 * 3, len = (size_t)(r->x1 - r->x0) * 3;
    if (!v->base) {
        /* Phone 19w: made again (the base is not kept) */
        for (int y = r->y0; y < r->y1; y++) base_seg(v, y, r->x0, r->x1, ROW(v, y) + off);
        return;
    }
    /* the check (tests): the stored base as before, and the remake compared with it where the base is kept up to date */
    static uint8_t seg[480 * 3];
    bool cmp = base_live(v);
    if (cmp) s_chk.rects++;
    for (int y = r->y0; y < r->y1; y++) {
        size_t o = (size_t)y * v->stride + off;
        if (cmp) {
            base_seg(v, y, r->x0, r->x1, seg);
            s_chk.rows++;
            for (size_t i = 0; i < len; i++) {
                int d = (int)seg[i] - (int)v->base[o + i];
                if (d < 0) d = -d;
                if (d) {
                    s_chk.diff_px++;
                    if ((uint32_t)d > s_chk.max_diff) s_chk.max_diff = (uint32_t)d;
                }
            }
        }
        memcpy(ROW(v, y) + off, v->base + o, len);
    }
}

/* a preview's corners: rounded against the page's ground */
static void corners(bg_view_t *v)
{
    int R = (int)v->radius;
    if (R <= 0) return;
    uint8_t g[3];
    bgr(UI_C_BACKGROUND, g);
    for (int j = 0; j < R; j++) {
        for (int i = 0; i < R; i++) {
            /* the cover of the pixel by the rounded corner, 4 x 4 samples */
            int in = 0;
            for (int s = 0; s < 16; s++) {
                float dx = R - (i + ((s & 3) + 0.5f) / 4.0f), dy = R - (j + ((s >> 2) + 0.5f) / 4.0f);
                if (dx * dx + dy * dy <= (float)R * R) in++;
            }
            if (in == 16) continue;
            int xs[2] = { i, (int)v->w - 1 - i }, ys[2] = { j, (int)v->h - 1 - j };
            for (int k = 0; k < 4; k++) {
                uint8_t *p = ROW(v, ys[k >> 1]) + (size_t)xs[k & 1] * 3;
                for (int c = 0; c < 3; c++) p[c] = (uint8_t)((p[c] * in + g[c] * (16 - in)) / 16);
            }
        }
    }
}

/* ---- the shooting stars: one at a time, in a layer that shows ---- */

static void meteor_plan(int64_t now)
{
    static const int RANGE[3][2] = { { 20000, 40000 }, { 8000, 16000 }, { 3000, 6000 } };
    const ui_bg_prefs_t *p = ui_bg_prefs();
    int o = p->often < 3 ? p->often : 0;
    s_next_meteor_us = now + (int64_t)(urand((float)RANGE[o][0], (float)RANGE[o][1]) * 1000.0f);
}

static void meteor_start(bg_view_t *v)
{
    const ui_bg_prefs_t *p = ui_bg_prefs();
    meteor_t *m = &v->met;
    /* where the layer is seen: a chat's list may be shorter than it */
    float H = (float)v->h;
    if (v->clip) {
        lv_area_t a, c;
        lv_obj_get_coords(v->obj, &a);
        lv_obj_get_coords(v->clip, &c);
        H = (float)(c.y2 + 1 - a.y1);
        if (H > v->h) H = (float)v->h;
        if (H < 40) return;
    }
    if (tpl_sky(v)) {
        /* template release 1: rotate(-155deg), the white head ahead: down
         * and to the right at 25 degrees, 170 u in 1 s */
        float a = 25.0f * TWO_PI / 360.0f;
        m->tpl = true;
        m->gold = false;
        m->vx = cosf(a) * 0.17f;
        m->vy = sinf(a) * 0.17f;
        m->x = urand(0.05f, 0.65f) * v->w;
        m->y = urand(-0.2f, 0.25f) * v->h;
        m->life = 0;
        m->max = 1000.0f;
        m->len = 70;
        m->on = true;
        return;
    }
    m->tpl = false;
    bool left = urand(0, 1) < 0.5f;
    float ang = urand(0.35f, 0.6f), sp = urand(0.16f, 0.24f);
    m->x = left ? urand(-0.1f, 0.5f) * v->w : urand(0.5f, 1.1f) * v->w;
    m->y = urand(-0.05f, 0.35f) * H;
    m->vx = (left ? 1 : -1) * cosf(ang) * sp;
    m->vy = sinf(ang) * sp;
    m->life = 0;
    m->max = urand(900, 1400);
    m->len = v->role == ROLE_CHAT ? 100 : 60;
    m->gold = p->colour == UI_BG_METEOR_GOLD || (p->colour == UI_BG_METEOR_BOTH && urand(0, 1) < 0.4f);
    /* the aurora's base is kept from now on (base_live) and is whole
     * again after 100 ms (a chat's two halves): the star waits for it */
    if (!base_live(v)) m->life = -100.0f;
    m->on = true;
    if (s_m.on) {
        s_m.meteors++;
        s_m.meteors_gold += m->gold;
    }
}

/* template release 1: the Dock's shooting star, one every 18 to 28 s,
 * only in an area larger than 20000 u^2 */
static int64_t s_next_dock_us;
static void dock_meteor_tick(int64_t now)
{
    if (!s_next_dock_us) s_next_dock_us = now + (int64_t)(urand(18000, 28000) * 1000.0f);
    if (now < s_next_dock_us) return;
    s_next_dock_us = now + (int64_t)(urand(18000, 28000) * 1000.0f);
    for (bg_view_t *v = s_views; v; v = v->next) {
        if (!tpl_sky(v) || !v->px || v->met.on || !shown(v->obj) || v->w * v->h <= 20000) continue;
        meteor_start(v);
    }
}

static void meteor_tick(int64_t now)
{
    const ui_bg_prefs_t *p = ui_bg_prefs();
    static uint8_t often = 0xFF;
    if (!p->meteors) {
        s_next_meteor_us = 0;
        s_next_dock_us = 0;
        return;
    }
    dock_meteor_tick(now);
    /* a new "how often" counts from now, not after the old wait */
    if (!s_next_meteor_us || p->often != often) meteor_plan(now);
    often = p->often;
    if (now < s_next_meteor_us) return;
    meteor_plan(now);
    /* the dock or a chat (by their size), not a preview */
    bg_view_t *pick = NULL;
    float total = 0;
    for (bg_view_t *v = s_views; v; v = v->next) {
        if (v->role == ROLE_TILE || tpl_sky(v) || v->kind == UI_BG_OFF || !v->px || v->met.on ||
            !shown(v->obj))
            continue;
        float a = (float)(v->w * v->h);
        total += a;
        if (urand(0, total) < a) pick = v;
    }
    if (pick) meteor_start(pick);
}

/* ---- a frame ---- */

/* rows y0 .. y1 of the picture out of the cache, in short steps */
static void sync_span(uint8_t *base, size_t from, size_t end)
{
    for (size_t o = from; o < end; o += SYNC_CHUNK) {
        size_t n = end - o < SYNC_CHUNK ? end - o : SYNC_CHUNK;
        int64_t t = s_m.on ? esp_timer_get_time() : 0;
        esp_cache_msync(base + o, n, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
        if (s_m.on) {
            uint32_t us = (uint32_t)(esp_timer_get_time() - t);
            if (us > s_m.sync_max) s_m.sync_max = us;
        }
    }
}

static void sync_rows(bg_view_t *v, int y0, int y1)
{
    if (y1 > v->h) y1 = (int)v->h;
    if (!v->nchunk) {
        size_t end = (size_t)y1 * v->stride;
        if (end > v->bytes) end = v->bytes;
        sync_span(v->px, (size_t)y0 * v->stride, end);
        return;
    }
    /* block by block (Phone 19w) */
    for (int y = y0; y < y1;) {
        int c = y / STRIP_ROWS, r0 = y % STRIP_ROWS;
        int r1 = LV_MIN(STRIP_ROWS, y1 - c * STRIP_ROWS);
        sync_span(v->chunk[c], (size_t)r0 * v->stride, (size_t)r1 * v->stride);
        y = c * STRIP_ROWS + r1;
    }
}

static void sync_out(bg_view_t *v)
{
    sync_rows(v, 0, (int)v->h);
}

static bool s_own;                  /* a layer's own invalidation (ahead_cb) */

/* the layer's rect r (all of it without one) on the screen again, where
 * its clip lets it show */
static void invalidate_rect(bg_view_t *v, const rect_t *r)
{
    lv_area_t a;
    lv_obj_get_coords(v->obj, &a);
    if (r) {
        if (r->x1 <= r->x0) return;
        lv_area_t o = a;
        a = (lv_area_t){ o.x1 + r->x0, o.y1 + r->y0, o.x1 + r->x1 - 1, o.y1 + r->y1 - 1 };
    }
    if (v->clip) {
        lv_area_t c, r;
        lv_obj_get_coords(v->clip, &c);
        if (!lv_area_intersect(&r, &a, &c)) return;
        a = r;
    }
    s_own = true;           /* not another's drawing (ahead_cb) */
    lv_obj_invalidate_area(v->obj, &a);
    s_own = false;
}

static void invalidate(bg_view_t *v)
{
    invalidate_rect(v, NULL);
}

/* ---- a chat's picture ahead of the screen (Phone 18 addendum 3) ----
 * Between the pictures a chat shows (10 a second), its light moves on in
 * px (chat_tick). When LVGL draws part of the chat's area for something
 * else (a message's state, a bubble), that part would show the light as
 * it is now and the rest as it was: a patch of sky that jumps. So an
 * invalidation that meets a chat whose picture is ahead shows the whole
 * picture in the same frame. */
static bool s_freeze;               /* test: the backgrounds' time holds */
static struct {
    uint32_t met;                   /* invalidations that met a picture ahead */
    uint32_t whole;                 /* of them: the whole picture shown with it */
    bool off;                       /* test: the fix off (to see the patch) */
} s_ahead;

static void show_whole(bg_view_t *v)
{
    sync_out(v);
    invalidate(v);
    v->dirty = false;
}

static void ahead_cb(lv_event_t *e)
{
    if (s_own) return;
    /* LVGL asks with a made-up area while it draws (its rounding) */
    lv_display_t *d = lv_event_get_current_target(e);
    if (!d || d->rendering_in_progress) return;
    const lv_area_t *a = lv_event_get_param(e);
    if (!a) return;
    for (bg_view_t *v = s_views; v; v = v->next) {
        if (v->role != ROLE_CHAT || !v->dirty || !v->px || !shown(v->obj)) continue;
        lv_area_t c, r;
        lv_obj_get_coords(v->clip ? v->clip : v->obj, &c);
        if (!lv_area_intersect(&r, a, &c)) continue;
        s_ahead.met++;
        if (s_ahead.off) continue;
        show_whole(v);
        s_ahead.whole++;
    }
}

void ui_bg_settle(void)
{
    for (bg_view_t *v = s_views; v; v = v->next) {
        if (v->role == ROLE_CHAT && v->dirty && v->px && shown(v->obj)) show_whole(v);
    }
}

void ui_bg_freeze(bool on)
{
    if (on) ui_bg_settle();
    s_freeze = on;
    ESP_LOGI(TAG, "backgrounds' time %s", on ? "held" : "running");
    if (!on) ui_bg_kick();
}

void ui_bg_strips(bool on)
{
    s_strips_off = !on;
    for (bg_view_t *v = s_views; v; v = v->next) {
        if (v->obj && v->px) lv_obj_invalidate(v->obj);
    }
    ESP_LOGI(TAG, "layers %s", on ? "in strips" : "as one picture");
}

void ui_bg_ahead_fix(bool on)
{
    s_ahead.off = !on;
    ESP_LOGI(TAG, "a chat's picture ahead of the screen: %s", on ? "shown whole" : "not handled (test)");
}

void ui_bg_ahead_report(bool reset)
{
    ESP_LOGI(TAG, "a chat's picture ahead of the screen: %lu invalidation(s) met it, %lu of them showed it whole",
             (unsigned long)s_ahead.met, (unsigned long)s_ahead.whole);
    if (reset) s_ahead.met = s_ahead.whole = 0;
}

static inline bool meets(const rect_t *a, const rect_t *b)
{
    return a->x1 > a->x0 && a->x1 > b->x0 && a->x0 < b->x1 && a->y1 > b->y0 && a->y0 < b->y1;
}

/* light i (the stars, then the sparks) moved on by dt_ms */
static void light_advance(bg_view_t *v, int i, float dt_ms, uint32_t *seed)
{
    if (i < v->n_stars) {
        star_t *s = &v->stars[i];
        s->ph += s->w * dt_ms * 0.001f;
        while (s->ph > TWO_PI) s->ph -= TWO_PI;
    } else {
        spark_t *s = &v->sparks[i - v->n_stars];
        s->t += dt_ms * 0.001f;
        if (s->t >= s->dur) spark_new(v, s, seed, false);
    }
}

/* light i put on the picture as it is now: its rect kept, or only inside
 * clip (the rect it covers then stays as it was) */
static void light_put(bg_view_t *v, int i, const rect_t *clip)
{
    rect_t dummy;
    int str = v->strength;
    if (i < v->n_stars) {
        star_t *s = &v->stars[i];
        float tw = 0.725f + 0.275f * sinf(s->ph);       /* 0.45 to 1 */
        put(v, s->cls, s->x + v->drift_x, s->y + v->drift_y, s->col, (int)(s->a * tw * str / 255.0f),
            clip ? &dummy : &v->last[i], clip);
    } else {
        static uint8_t gold[3];
        if (!gold[0]) bgr(0xEACB6B, gold);
        spark_t *s = &v->sparks[i - v->n_stars];
        float u = s->t / s->dur;
        float op = u < 0.2f ? u / 0.2f : 1.0f - (u - 0.2f) / 0.8f;
        float y = s->y0 + 8 - (s->rise + 8) * u;
        put(v, s->cls, s->x, y, gold, (int)(s->a * op * str / 255.0f), clip ? &dummy : &v->last[i], clip);
    }
}

/* the stars and sparks put on the picture: advanced by dt_ms, at the
 * drift now, their rects kept; or, with clip, put again inside clip as
 * they are (where something was taken away under them) */
static void light(bg_view_t *v, float dt_ms, const rect_t *clip)
{
    if (!clip) {
        v->drift_x = -6 + 12 * swing(s_drift_u);
        v->drift_y = -3 + 7 * swing(s_drift_u);
    }
    uint32_t seed = esp_random() | 1;
    int n = v->n_stars + v->n_sparks;
    for (int i = 0; i < n; i++) {
        if (clip) {
            if (!meets(&v->last[i], clip)) continue;
        } else {
            light_advance(v, i, dt_ms, &seed);
        }
        light_put(v, i, clip);
    }
}

/* every parts-th light from part on, moved on by dt_ms and put again; the
 * picture stays whole after each: what a light's old rect took from its
 * neighbours is put back inside that rect */
static void light_part(bg_view_t *v, int part, int parts, float dt_ms)
{
    uint32_t seed = esp_random() | 1;
    int n = v->n_stars + v->n_sparks;
    for (int i = part; i < n; i += parts) {
        rect_t old = v->last[i];
        restore(v, &old);
        light_advance(v, i, dt_ms, &seed);
        light_put(v, i, NULL);
        if (old.x1 <= old.x0) continue;
        for (int j = 0; j < n; j++) {
            if (j != i && meets(&v->last[j], &old)) light_put(v, j, &old);
        }
    }
}

/* a chat between its full frames: only the shooting star moves, in its
 * own small rect (taken away, the light under it put back, drawn anew) */
static void meteor_only(bg_view_t *v)
{
    rect_t *ml = &v->last[v->n_stars + v->n_sparks];
    rect_t old = *ml;
    if (!v->met.on && old.x1 <= old.x0) return;
    restore(v, &old);
    if (old.x1 > old.x0) light(v, 0, &old);
    meteor_draw(v, ml);
    rect_t u = old;
    if (ml->x1 > ml->x0) {
        if (u.x1 <= u.x0) {
            u = *ml;
        } else {
            if (ml->x0 < u.x0) u.x0 = ml->x0;
            if (ml->y0 < u.y0) u.y0 = ml->y0;
            if (ml->x1 > u.x1) u.x1 = ml->x1;
            if (ml->y1 > u.y1) u.y1 = ml->y1;
        }
    }
    sync_rows(v, u.y0, u.y1);
    invalidate_rect(v, &u);
}

static inline int64_t m_part(int i, int64_t t)
{
    if (!s_m.on) return 0;
    int64_t now = esp_timer_get_time();
    if (t) s_m.part_us[i] += (uint64_t)(now - t);
    return now;
}

static void render(bg_view_t *v, float dt_ms, bool full)
{
    int64_t t = m_part(0, 0);
    /* 1. a band of the base, or all of it */
    if (full) {
        base_rows(v, 0, (int)v->h);
    } else {
        int n = v->band_rows, y = v->band;
        if (y + n > v->h) n = (int)v->h - y;
        base_rows(v, y, n);
        t = m_part(0, t);
        v->band = (y + n) % (int)v->h;
        /* 2. what the light covered, back from the base (the band is
         * already in the picture) */
        int ne = v->n_stars + v->n_sparks + 1;
        for (int i = 0; i < ne; i++) restore(v, &v->last[i]);
        if (v->radius > 0) {
            /* the rounded corners are made again from the base */
            int16_t R = (int16_t)v->radius, W = (int16_t)v->w, H = (int16_t)v->h;
            rect_t c[4] = { { 0, 0, R, R }, { (int16_t)(W - R), 0, W, R },
                            { 0, (int16_t)(H - R), R, H }, { (int16_t)(W - R), (int16_t)(H - R), W, H } };
            for (int i = 0; i < 4; i++) restore(v, &c[i]);
        }
        t = m_part(1, t);
    }
    /* 3. the light */
    light(v, dt_ms, NULL);
    meteor_draw(v, &v->last[v->n_stars + v->n_sparks]);
    corners(v);
    t = m_part(2, t);
    /* 4. out of the cache, onto the frame */
    sync_out(v);
    invalidate(v);
    m_part(3, t);
}

/* a chat redraws its whole area with the messages over it, so its light
 * is shown 10 times a second, and its work is spread over the 30 frames:
 * frame 0 shows the picture, frames 1 and 2 each make half a band of the
 * base and move half the light on; the picture is whole after every
 * step. The shooting star moves at 30 in its own rect. While a finger is
 * on the screen and just after (a key, a tap), the light holds still. */
static void chat_tick(bg_view_t *v, float dt)
{
    int64_t t = m_part(0, 0);
    int k = v->tick;
    v->tick = (v->tick + 1) % CHAT_EVERY;
    v->chat_ms += dt;
    bool hold = lv_display_get_inactive_time(NULL) < CHAT_QUIET_MS;
    if (k == 0) {
        if (v->dirty) {
            sync_out(v);
            invalidate(v);
            v->dirty = false;
        }
        t = m_part(3, t);
    } else if (!hold) {
        {
            /* half a band in each of the two steps */
            int n = (v->band_rows + 1) / 2, y = v->band;
            if (y + n > v->h) n = (int)v->h - y;
            base_rows(v, y, n);
            v->band = (y + n) % (int)v->h;
            rect_t band = { 0, (int16_t)y, (int16_t)v->w, (int16_t)(y + n) };
            v->drift_x = -6 + 12 * swing(s_drift_u);
            v->drift_y = -3 + 7 * swing(s_drift_u);
            light(v, 0, &band);
            t = m_part(0, t);
        }
        float pdt = v->chat_ms - v->part_ms[k - 1];
        v->part_ms[k - 1] = v->chat_ms;
        if (pdt > 200) pdt = 200;           /* after a hold: no jump */
        light_part(v, k - 1, CHAT_EVERY - 1, pdt);
        v->dirty = true;
        t = m_part(2, t);
    }
    meteor_only(v);
    m_part(1, t);
}

static void frame_cb(lv_timer_t *t)
{
    (void)t;
    int64_t now = esp_timer_get_time();
    float dt = s_last_us ? (now - s_last_us) / 1000.0f : FRAME_MS;
    if (dt > 100) dt = 100;
    s_last_us = now;
    /* a transition, a scroll or an effect at 60 fps: the layers wait */
    if (!ui_nav_calm() || s_freeze) return;
    s_drift_u += dt / 80000.0f;
    s_breath_u += dt / 36000.0f;
    {
        for (int i = 0; i < AUR_N; i++) {
            for (int k = 0; k < 3; k++) {
                float T = k == 0 ? AUR[i].tx : k == 1 ? AUR[i].ty : AUR[i].ta;
                s_aur_ph[i][k] += TWO_PI * dt / (1000.0f * T);
                if (s_aur_ph[i][k] >= TWO_PI) s_aur_ph[i][k] -= TWO_PI;
            }
        }
    }
    if (s_drift_u >= 1) s_drift_u -= 1;
    if (s_breath_u >= 1) s_breath_u -= 1;
    bool any = false, fast = false;
    int64_t t0 = esp_timer_get_time();
    meteor_tick(now);
    /* template release 1: the timer runs at 60 while the Dock's sky shows;
     * every other layer keeps its 30 (its time adds up between its turns) */
    static float s_slow_ms;
    s_slow_ms += dt;
    bool slow_turn = s_slow_ms >= FRAME_MS - 4;
    float slow_dt = s_slow_ms;
    if (slow_turn) s_slow_ms = 0;
    for (bg_view_t *v = s_views; v; v = v->next) {
        bool tpl = tpl_sky(v);
        if (!tpl && !slow_turn && !v->released) {
            if (v->kind != UI_BG_OFF && v->px && shown(v->obj)) any = true;
            continue;
        }
        float vdt = tpl ? dt : slow_dt;
        if (v->released) {
            /* Phone 19w: made again before it shows (p4_broker_before_show);
             * if that found no room, again here once a second */
            static int64_t s_retry_us;
            if (place_shown(v) && now - s_retry_us > 1000000) {
                s_retry_us = now;
                if (remake(v)) any = true;
            }
            continue;
        }
        int str;
        ui_bg_kind_t k = wanted(v, &str);
        if (k != v->kind || str != v->strength) {
            if (!build(v, k, str)) k = UI_BG_OFF;
            lv_obj_set_hidden(v->obj, k == UI_BG_OFF);
            if (k != UI_BG_OFF) {
                lv_image_set_src(v->obj, &v->dsc);
                render(v, dt, true);
            }
            any = any || k != UI_BG_OFF;
            continue;
        }
        if (k == UI_BG_OFF || !v->px || !shown(v->obj)) continue;
        any = true;
        fast = fast || tpl_sky(v);
        meteor_t *m = &v->met;
        /* it flies once it shows (an aurora's waits for its base) */
        if (m->on && (m->life += vdt) > 0) {
            m->x += m->vx * vdt;
            m->y += m->vy * vdt;
        }
        if (v->role == ROLE_CHAT) {
            chat_tick(v, vdt);
            continue;
        }
        render(v, vdt, false);
    }
    lv_timer_set_period(s_timer, fast ? TPL_FRAME_MS : FRAME_MS);
    if (s_m.on && any) {
        uint32_t us = (uint32_t)(esp_timer_get_time() - t0);
        s_m.sky_us += us;
        s_m.sky_n++;
        if (us > s_m.sky_max) s_m.sky_max = us;
    }
    if (!any) {
        lv_timer_pause(s_timer);
        s_last_us = 0;
    }
}

void ui_bg_kick(void)
{
    if (s_timer && s_views) lv_timer_resume(s_timer);
}

/* ---- Phone 24f: a chat's sky beside the bubbles ----
 * The rows of a strip are cut where a bubble's inner rows (cov) begin or
 * end; each piece of rows is drawn where no bubble covers it: the whole
 * width (the strips' unit, as before) or the parts beside the bubbles (the
 * bubbles' copy units, ui_bcache_sky). Each part is a picture of its own
 * place (its own stride), so a task's area is only that part: a bubble's
 * inner band never waits for the sky beside it. */
static bg_view_t *s_cover_v;            /* the chat whose sky left rows out (ui_bcache's under) */

static bool part_draw(bg_view_t *v, lv_layer_t *layer, lv_obj_t *o, const lv_area_t *co, int32_t x1, int32_t y1,
                      int32_t x2, int32_t y2, lv_opa_t opa)
{
    if (v->nparts >= PART_MAX) return false;
    lv_image_dsc_t *st = &v->parts[v->nparts++];
    int32_t w = x2 - x1 + 1, h = y2 - y1 + 1;
    *st = v->dsc;
    st->header.w = (uint32_t)w;
    st->header.h = (uint32_t)h;
    st->header.stride = (uint32_t)v->stride;
    st->data = ROW(v, y1 - co->y1) + (size_t)(x1 - co->x1) * 3;
    st->data_size = (uint32_t)(v->stride * (size_t)(h - 1) + (size_t)w * 3);
    lv_draw_image_dsc_t d;
    lv_draw_image_dsc_init(&d);
    d.src = st;
    d.base.obj = o;
    d.opa = opa;
    lv_area_t a = { x1, y1, x2, y2 };
    lv_draw_image(layer, &d, &a);
    return true;
}

/* the strip's part in (redrawn) without the inner rows in cov; false: too
 * many parts, the caller draws the strip whole (the same pixels) */
static bool strip_parts(bg_view_t *v, lv_layer_t *layer, lv_obj_t *o, const lv_area_t *co, const lv_area_t *in,
                        lv_opa_t opa, const lv_area_t *cov, int ncov)
{
    /* the rows where what covers the strip changes */
    int32_t cut[2 * COVER_MAX + 2];
    int nc = 0;
    cut[nc++] = in->y1;
    cut[nc++] = in->y2 + 1;
    for (int i = 0; i < ncov; i++) {
        if (cov[i].y1 > in->y1 && cov[i].y1 <= in->y2) cut[nc++] = cov[i].y1;
        if (cov[i].y2 + 1 > in->y1 && cov[i].y2 + 1 <= in->y2) cut[nc++] = cov[i].y2 + 1;
    }
    for (int i = 1; i < nc; i++)
        for (int j = i; j > 0 && cut[j - 1] > cut[j]; j--) {
            int32_t t = cut[j];
            cut[j] = cut[j - 1];
            cut[j - 1] = t;
        }
    for (int k = 0; k + 1 < nc; k++) {
        int32_t y1 = cut[k], y2 = cut[k + 1] - 1;
        if (y2 < y1) continue;
        /* the inner rows over all of these rows, left to right */
        lv_area_t xs[COVER_MAX];
        int nx = 0;
        for (int i = 0; i < ncov; i++) {
            if (cov[i].y1 > y1 || cov[i].y2 < y2) continue;
            int j = nx++;
            while (j > 0 && xs[j - 1].x1 > cov[i].x1) {
                xs[j] = xs[j - 1];
                j--;
            }
            xs[j] = cov[i];
        }
        int32_t x = in->x1;
        for (int i = 0; i <= nx; i++) {
            int32_t e = i < nx ? LV_MIN(xs[i].x1 - 1, in->x2) : in->x2;
            /* out of parts: the parts drawn so far stay (their tasks hold
             * them), the whole strip goes over them, the same pixels */
            if (e >= x && !part_draw(v, layer, o, co, x, y1, e, y2, opa)) return false;
            if (i < nx) x = LV_MAX(x, xs[i].x2 + 1);
        }
    }
    return true;
}

/* a new frame: the parts' places are free again (LVGL adds the tasks of all
 * the tiles of an area before it waits for them: a part's place is not
 * taken again within a frame) */
static void parts_reset(lv_event_t *e)
{
    (void)e;
    for (bg_view_t *v = s_views; v; v = v->next) v->nparts = 0;
}

/* a narrow part: the copy units take it (a whole-width one stays with the
 * strips' unit) */
static bool sky_plain(const void *src)
{
    for (bg_view_t *v = s_views; v; v = v->next) {
        if (!v->parts) continue;
        const lv_image_dsc_t *p = src;
        if (p >= v->parts && p < v->parts + PART_MAX) return (int32_t)p->header.w != v->w;
    }
    return false;
}

/* a bubble foretold but not drawn from its pictures: the sky under its
 * inner rows first (its strips, clipped to them) */
static void sky_under(lv_layer_t *layer, const lv_area_t *area)
{
    bg_view_t *v = s_cover_v;
    if (!v || !v->px) return;
    lv_obj_t *o = v->obj;
    lv_area_t co, clip0 = layer->_clip_area;
    lv_obj_get_coords(o, &co);
    lv_opa_t opa = lv_obj_get_style_image_opa(o, LV_PART_MAIN);
    for (int n = 0, y = 0; y < v->h && n < STRIP_MAX; n++) {
        int32_t rows = n == STRIP_MAX - 1 ? v->h - y : LV_MIN(STRIP_ROWS, v->h - y);
        lv_area_t a = { co.x1, co.y1 + y, co.x1 + v->w - 1, co.y1 + y + rows - 1 }, in;
        y += rows;
        if (!lv_area_intersect(&in, &a, area) || !lv_area_intersect(&in, &in, &clip0)) continue;
        /* a part of its own (the copy units), else the strip clipped to it */
        if (v->parts && part_draw(v, layer, o, &co, in.x1, in.y1, in.x2, in.y2, opa)) continue;
        layer->_clip_area = in;
        lv_draw_image_dsc_t d;
        lv_draw_image_dsc_init(&d);
        d.src = &v->strips[n];
        d.base.obj = o;
        d.opa = lv_obj_get_style_image_opa(o, LV_PART_MAIN);
        lv_draw_image(layer, &d, &a);
    }
    layer->_clip_area = clip0;
}

/* Phone 19h: a layer without corners is drawn as strips of STRIP_ROWS rows,
 * each its own draw task, instead of one picture. The PPA copies one task
 * at a time and holds LVGL's dispatch while it does; with the whole layer
 * as one task (a chat's: 480 x 556 at about 5 ms) everything over it (the
 * messages, their text) waited for all of it. In strips, the software
 * units draw over the first strips while the PPA copies the next. The
 * pixels and their place are the same. */
static void view_draw(lv_event_t *e)
{
    bg_view_t *v = lv_event_get_user_data(e);
    lv_obj_t *o = v->obj;
    if (!v->px) return;
    /* a picture in blocks is always drawn in its strips (Phone 19w), at
     * the object's opacity */
    if (!v->nchunk && (s_strips_off || v->radius || v->h <= STRIP_ROWS ||
                       lv_obj_get_style_image_opa(o, LV_PART_MAIN) < LV_OPA_MAX ||
                       lv_obj_get_style_image_recolor_opa(o, LV_PART_MAIN) > LV_OPA_MIN))
        return;                 /* lv_image draws it as one */
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t co;
    lv_obj_get_coords(o, &co);
    lv_opa_t opa = v->nchunk ? lv_obj_get_style_image_opa(o, LV_PART_MAIN) : LV_OPA_COVER;
    /* Phone 24f: a chat's sky leaves out the bubbles' inner rows that their
     * copies will overwrite in this pass */
    lv_area_t cov[COVER_MAX];
    int ncov = 0;
    if (v->role == ROLE_CHAT && v->nchunk && opa >= LV_OPA_MAX) {
        if (!v->parts) v->parts = heap_caps_calloc(PART_MAX, sizeof(lv_image_dsc_t), MALLOC_CAP_SPIRAM);
        if (v->parts) ncov = ui_bcache_cover(layer, o, cov, COVER_MAX);
        if (ncov) s_cover_v = v;
    }
    int n = 0;
    for (int32_t y = 0; y < v->h && n < STRIP_MAX; n++) {
        int32_t rows = n == STRIP_MAX - 1 ? v->h - y : LV_MIN(STRIP_ROWS, v->h - y);
        lv_image_dsc_t *st = &v->strips[n];
        *st = v->dsc;
        st->header.h = (uint32_t)rows;
        st->data = ROW(v, y);
        st->data_size = (uint32_t)(v->stride * rows);
        lv_area_t a = { co.x1, co.y1 + y, co.x1 + v->w - 1, co.y1 + y + rows - 1 };
        y += rows;
        /* only the strips in what is redrawn: LVGL would make a task of
         * the others too, and its PPA unit waits for all units to be idle
         * before it finds there is nothing to copy */
        lv_area_t in;
        if (!lv_area_intersect(&in, &a, &layer->_clip_area)) continue;
        if (ncov && strip_parts(v, layer, o, &co, &in, opa, cov, ncov)) continue;
        lv_draw_image_dsc_t d;
        lv_draw_image_dsc_init(&d);
        d.src = st;
        d.base.obj = o;
        if (v->nchunk) d.opa = opa;
        lv_draw_image(layer, &d, &a);
    }
    lv_event_stop_processing(e);
}

/* ---- the strips' own draw unit (Phone 19h) ----
 * LVGL's PPA unit copies a picture only while no other unit draws: it
 * writes back and drops the cache lines of the rows it writes, and a line
 * shared with the next row would lose what the software units drew there.
 * Rows of a strip that spans the frame's whole width, from a row that is
 * a multiple of 4 to before the next such row, are a run of whole 128 byte
 * cache lines (a row is 1,440 bytes): no line holds anything else. This
 * unit copies those rows with the PPA on its own task while the software
 * units go on with the rows above (whose strips are done): the lines are
 * dropped before (an older frame's pixels must not be written back over
 * the copy) and after (nothing read early may stay). The up to three rows
 * at either end of a strip's part are copied by the CPU through the
 * cache. A picture that does not span the width stays with LVGL's units. */
#define STRIP_UNIT_ID   91
#define STRIP_SCORE     60              /* LVGL's PPA unit takes pictures at 70 */

typedef struct {
    lv_draw_unit_t base;
    lv_draw_task_t *volatile task_act;
    SemaphoreHandle_t go, done;
    ppa_client_handle_t ppa;
} strip_unit_t;

static strip_unit_t *s_su;

static bool strip_src(const void *src)
{
    for (bg_view_t *v = s_views; v; v = v->next) {
        const lv_image_dsc_t *a = &v->strips[0];
        if (src >= (const void *)a && src < (const void *)(a + STRIP_MAX)) return true;
        if (v->parts && src >= (const void *)v->parts && src < (const void *)(v->parts + PART_MAX)) return true;
    }
    return false;
}

/* the part of t on its layer's buffer, if it spans the buffer's width */
static bool strip_lines(lv_draw_task_t *t, lv_area_t *out)
{
    lv_layer_t *layer = t->target_layer;
    lv_draw_buf_t *buf = layer ? layer->draw_buf : NULL;
    if (!buf || buf->header.cf != LV_COLOR_FORMAT_RGB888) return false;
    lv_area_t a;
    if (!lv_area_intersect(&a, &t->area, &t->clip_area)) return false;
    lv_area_move(&a, -layer->buf_area.x1, -layer->buf_area.y1);
    uint32_t w = buf->header.w;
    if (a.x1 != 0 || a.x2 != (int32_t)w - 1 || buf->header.stride != w * 3) return false;
    if ((uintptr_t)buf->data & (ALIGN - 1)) return false;
    *out = a;
    return true;
}

static int32_t strip_evaluate(lv_draw_unit_t *u, lv_draw_task_t *t)
{
    (void)u;
    if (t->type != LV_DRAW_TASK_TYPE_IMAGE) return 0;
    const lv_draw_image_dsc_t *d = t->draw_dsc;
    lv_area_t a;
    if (!strip_src(d->src) || d->opa < LV_OPA_MAX || !strip_lines(t, &a)) return 0;
    if (t->preference_score > STRIP_SCORE) {
        t->preference_score = STRIP_SCORE;
        t->preferred_draw_unit_id = STRIP_UNIT_ID;
    }
    return 1;
}

static int32_t strip_dispatch(lv_draw_unit_t *du, lv_layer_t *layer)
{
    strip_unit_t *u = (strip_unit_t *)du;
    if (u->task_act) return 0;
    lv_draw_task_t *t = lv_draw_get_available_task(layer, NULL, STRIP_UNIT_ID);
    if (!t || t->preferred_draw_unit_id != STRIP_UNIT_ID) return LV_DRAW_UNIT_IDLE;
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

static int32_t strip_wait(lv_draw_unit_t *du)
{
    strip_unit_t *u = (strip_unit_t *)du;
    while (u->task_act) xSemaphoreTake(u->done, pdMS_TO_TICKS(5));
    return 0;
}

/* rows of the strip by the CPU, through the cache (the rows at either end
 * that share a cache line with the next row) */
static void strip_rows_cpu(uint8_t *dst, const uint8_t *src, uint32_t stride, uint32_t src_stride, int32_t rows)
{
    for (int32_t y = 0; y < rows; y++) memcpy(dst + (size_t)y * stride, src + (size_t)y * src_stride, stride);
}

static void strip_copy(strip_unit_t *u, lv_draw_task_t *t)
{
    const lv_draw_image_dsc_t *d = t->draw_dsc;
    const lv_image_dsc_t *src = d->src;
    lv_layer_t *layer = t->target_layer;
    lv_draw_buf_t *buf = layer->draw_buf;
    lv_area_t a;
    if (!strip_lines(t, &a)) return;    /* evaluated so: cannot change */
    uint32_t stride = buf->header.stride, ss = src->header.stride;
    /* the strip's row at the part's first row */
    int32_t sy = a.y1 + layer->buf_area.y1 - t->area.y1;
    const uint8_t *sp = (const uint8_t *)src->data + (size_t)sy * ss;
    /* whole cache lines: rows from a multiple of 4 to before one */
    int32_t m1 = (a.y1 + 3) & ~3, m2 = ((a.y2 + 1) & ~3) - 1;
    if (m2 < m1) {
        strip_rows_cpu(buf->data + (size_t)a.y1 * stride, sp, stride, ss, a.y2 - a.y1 + 1);
        return;
    }
    if (m1 > a.y1) strip_rows_cpu(buf->data + (size_t)a.y1 * stride, sp, stride, ss, m1 - a.y1);
    if (m2 < a.y2)
        strip_rows_cpu(buf->data + (size_t)(m2 + 1) * stride, sp + (size_t)(m2 + 1 - a.y1) * ss, stride, ss,
                       a.y2 - m2);
    int32_t rows = m2 - m1 + 1;
    uint8_t *dst = buf->data + (size_t)m1 * stride;
    size_t n = (size_t)rows * stride;
    esp_cache_msync(dst, n, ESP_CACHE_MSYNC_FLAG_DIR_M2C);
    /* a blend with an empty foreground: the fastest plain copy the PPA
     * has here (480 x 546: 4.9 ms, its scale unit 6.0 ms) */
    ppa_blend_oper_config_t c = {
        .in_bg = { .buffer = src->data, .pic_w = src->header.w, .pic_h = src->header.h,
                   .block_w = buf->header.w, .block_h = (uint32_t)rows, .block_offset_y = (uint32_t)(sy + m1 - a.y1),
                   .blend_cm = PPA_BLEND_COLOR_MODE_RGB888 },
        .bg_alpha_update_mode = PPA_ALPHA_FIX_VALUE, .bg_alpha_fix_val = 0xFF,
        .in_fg = { .buffer = buf->data, .pic_w = buf->header.w, .pic_h = buf->header.h,
                   .block_w = buf->header.w, .block_h = (uint32_t)rows, .block_offset_y = (uint32_t)m1,
                   .blend_cm = PPA_BLEND_COLOR_MODE_A8 },
        .fg_alpha_update_mode = PPA_ALPHA_FIX_VALUE, .fg_alpha_fix_val = 0,
        .out = { .buffer = buf->data, .buffer_size = buf->data_size, .pic_w = buf->header.w,
                 .pic_h = buf->header.h, .block_offset_y = (uint32_t)m1, .blend_cm = PPA_BLEND_COLOR_MODE_RGB888 },
        .mode = PPA_TRANS_MODE_BLOCKING,
    };
    if (!u->ppa || ppa_do_blend(u->ppa, &c) != ESP_OK) {
        strip_rows_cpu(dst, sp + (size_t)(m1 - a.y1) * ss, stride, ss, rows);
        return;
    }
    esp_cache_msync(dst, n, ESP_CACHE_MSYNC_FLAG_DIR_M2C);
}

#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
/* Phone 24f, tests: what the strips' unit did since ui_bg_timing(true) */
static volatile uint32_t s_tm_n, s_tm_us, s_tm_rows;

void ui_bg_timing(bool reset)
{
    if (!reset)
        ESP_LOGI(TAG, "strips' unit: %lu tasks, busy %lu us, %lu rows", (unsigned long)s_tm_n, (unsigned long)s_tm_us,
                 (unsigned long)s_tm_rows);
    s_tm_n = s_tm_us = s_tm_rows = 0;
}
#endif

static void strip_task(void *arg)
{
    strip_unit_t *u = arg;
    for (;;) {
        xSemaphoreTake(u->go, portMAX_DELAY);
        lv_draw_task_t *t = u->task_act;
        if (!t) continue;
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
        int64_t tm0 = esp_timer_get_time();
        lv_area_t tma;
        if (strip_lines(t, &tma)) s_tm_rows += (uint32_t)lv_area_get_height(&tma);
#endif
        strip_copy(u, t);
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
        s_tm_us += (uint32_t)(esp_timer_get_time() - tm0);
        s_tm_n++;
#endif
        t->state = LV_DRAW_TASK_STATE_FINISHED;
        u->task_act = NULL;
        xSemaphoreGive(u->done);
        lv_draw_dispatch_request();
    }
}

static void strip_unit_init(void)
{
    if (s_su) return;
    strip_unit_t *u = lv_draw_create_unit(sizeof(strip_unit_t));
    u->base.name = "SG_STRIPS";
    u->base.evaluate_cb = strip_evaluate;
    u->base.dispatch_cb = strip_dispatch;
    u->base.wait_for_finish_cb = strip_wait;
    u->go = xSemaphoreCreateBinary();
    u->done = xSemaphoreCreateBinary();
    ppa_client_config_t cfg = { .oper_type = PPA_OPERATION_BLEND, .max_pending_trans_num = 1,
                                .data_burst_length = PPA_DATA_BURST_LENGTH_128 };
    if (ppa_register_client(&cfg, &u->ppa) != ESP_OK) u->ppa = NULL;
    if (!u->go || !u->done ||
        xTaskCreatePinnedToCore(strip_task, "sg_strips", 3072, u, 3, NULL, tskNO_AFFINITY) != pdPASS) {
        /* never takes a task: LVGL's units draw the strips */
        u->base.evaluate_cb = NULL;
        ESP_LOGW(TAG, "no task for the strips' unit");
    }
    s_su = u;
}

/* lv_image tells LVGL it covers its area only with an opaque background
 * of its own; this layer's picture is opaque and fills it, so LVGL starts
 * drawing at the layer and not at the page and the screen below it (two
 * fills of the whole area on every frame of a chat's scroll) */
static void view_cover(lv_event_t *e)
{
    bg_view_t *v = lv_event_get_user_data(e);
    lv_cover_check_info_t *info = lv_event_get_param(e);
    if (!info || info->res == LV_COVER_RES_MASKED) return;
    lv_obj_t *o = v->obj;
    if (s_strips_off || !v->px || v->radius || lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN) ||
        lv_obj_get_style_image_opa(o, LV_PART_MAIN) < LV_OPA_MAX ||
        lv_obj_get_style_opa(o, LV_PART_MAIN) < LV_OPA_MAX ||
        lv_obj_get_style_image_recolor_opa(o, LV_PART_MAIN) > LV_OPA_MIN)
        return;
    lv_area_t co;
    lv_obj_get_coords(o, &co);
    if (lv_area_get_width(&co) != v->w || lv_area_get_height(&co) != v->h) return;
    if (lv_area_is_in(info->area, &co, 0)) info->res = LV_COVER_RES_COVER;
}

static void view_deleted(lv_event_t *e)
{
    bg_view_t *v = lv_event_get_user_data(e);
    for (bg_view_t **pp = &s_views; *pp; pp = &(*pp)->next) {
        if (*pp == v) {
            *pp = v->next;
            break;
        }
    }
    free_parts(v);
    if (v == s_cover_v) s_cover_v = NULL;
    heap_caps_free(v);
}

static lv_obj_t *view_new(lv_obj_t *parent, role_t role, ui_bg_kind_t fixed, int32_t w, int32_t h, uint32_t seed)
{
    lut_init();
    static bool hooked;
    if (!hooked) {
        lv_display_add_event_cb(lv_display_get_default(), ahead_cb, LV_EVENT_INVALIDATE_AREA, NULL);
        lv_display_add_event_cb(lv_display_get_default(), parts_reset, LV_EVENT_RENDER_START, NULL);  /* Phone 24f */
        p4_broker_add(&s_holder);       /* Phone 19w */
        hooked = true;
    }
    bg_view_t *v = heap_caps_calloc(1, sizeof(*v), MALLOC_CAP_SPIRAM);
    if (!v) return NULL;
    v->role = role;
    v->fixed = fixed;
    v->kind = UI_BG_OFF;
    v->w = w;
    v->h = h;
    v->seed = seed;
    v->obj = lv_image_create(parent);
    lv_obj_set_clickable(v->obj, false);
    lv_obj_set_scrollable(v->obj, false);
    lv_obj_set_ignore_layout(v->obj, true);
    lv_obj_set_size(v->obj, w, h);
    lv_obj_set_hidden(v->obj, true);
    lv_obj_add_event_cb(v->obj, view_deleted, LV_EVENT_DELETE, v);
    strip_unit_init();
    ui_bcache_sky(sky_plain, sky_under);        /* Phone 24f */
    lv_obj_add_event_cb(v->obj, view_draw, LV_EVENT_DRAW_MAIN | LV_EVENT_PREPROCESS, v);
    lv_obj_add_event_cb(v->obj, view_cover, LV_EVENT_COVER_CHECK, v);
    v->next = s_views;
    s_views = v;
    /* the first picture at once (the page is shown with it) */
    int str;
    ui_bg_kind_t k = wanted(v, &str);
    if (k != UI_BG_OFF && build(v, k, str)) {
        lv_image_set_src(v->obj, &v->dsc);
        lv_obj_set_hidden(v->obj, false);
        render(v, 0, true);
    }
    if (!s_timer) s_timer = lv_timer_create(frame_cb, FRAME_MS, NULL);
    ui_bg_kick();
    return v->obj;
}

/* ---- Phone 19w: the layers' pictures as a holder of the memory broker ----
 * A chat's sky that does not show (its page under another) gives its
 * picture back when Tor needs the memory, and is made again, whole, before
 * it shows: the first frame that shows it is the one it would have shown. */

static size_t view_bytes(const bg_view_t *v)
{
    if (!v->px) return 0;
    size_t n = v->bytes * (v->base ? 2 : 1) + sizeof(struct motion) * SETS + (size_t)v->h;
    n += sizeof(star_t) * (size_t)v->n_stars + sizeof(spark_t) * (size_t)v->n_sparks;
    n += sizeof(rect_t) * (size_t)(v->n_stars + v->n_sparks + 1);
    return n;
}

static size_t holder_held(void)
{
    size_t n = 0;
    for (bg_view_t *v = s_views; v; v = v->next) n += view_bytes(v);
    return n;
}

/* the layer would show if its own object showed (it is hidden while released) */
static bool place_shown(const bg_view_t *v)
{
    return shown(lv_obj_get_parent(v->obj));
}

static size_t holder_release(void)
{
    size_t n = 0;
    /* only for Tor's needs (else the memory may not be there when the layer
     * shows again, as a viewer's picture still held during the way back),
     * and only a chat's sky: the dock and the previews are small and come
     * back at once */
    if (!p4_broker_for_tor()) return 0;
    for (bg_view_t *v = s_views; v; v = v->next) {
        if (v->role != ROLE_CHAT || v->released || !v->px || place_shown(v)) continue;
        size_t b = view_bytes(v);
        /* zeroed: a chat's sky is not secret, but nothing of a page stays */
        for (int y = 0; y < v->h; y += v->nchunk ? STRIP_ROWS : (int)v->h)
            memset(ROW(v, y), 0, v->nchunk ? (size_t)LV_MIN(STRIP_ROWS, v->h - y) * v->stride : v->bytes);
        free_parts(v);
        v->dsc.data = NULL;
        v->released = true;
        lv_obj_set_hidden(v->obj, true);
        n += b;
    }
    return n;
}

static bool inside(lv_obj_t *o, lv_obj_t *root)
{
    for (; o; o = lv_obj_get_parent(o)) {
        if (o == root) return true;
        if (lv_obj_is_hidden(o)) return false;
    }
    return false;
}

/* a released layer made whole again (shown or about to show); the broker
 * is asked for room if the first try finds none (what else does not show,
 * and the transparent holders, go). False: still no room (tried again
 * every second while it would show) */
static bool remake(bg_view_t *v)
{
    int str;
    ui_bg_kind_t k = wanted(v, &str);
    if (k == UI_BG_OFF) {
        v->released = false;
        v->kind = k;
        lv_obj_set_hidden(v->obj, true);
        return true;
    }
    bool ok = build(v, k, str);
    if (!ok) {
        /* still marked released: the broker does not take it again */
        size_t need = v->bytes + sizeof(struct motion) * SETS + 256u * 1024u;
        p4_broker_need(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) + need, (size_t)STRIP_ROWS * v->stride + 4096,
                       "a background made again", 0);
        ok = build(v, k, str);
    }
    if (!ok) {
        free_parts(v);
        ESP_LOGW(TAG, "a %dx%d layer: no room to make it again yet", (int)v->w, (int)v->h);
        return false;
    }
    v->released = false;
    lv_image_set_src(v->obj, &v->dsc);
    lv_obj_set_hidden(v->obj, false);
    render(v, 0, true);
    ESP_LOGI(TAG, "a %dx%d layer made again before it shows", (int)v->w, (int)v->h);
    return true;
}

static void holder_before_show(lv_obj_t *root)
{
    for (bg_view_t *v = s_views; v; v = v->next) {
        if (!v->released) continue;
        if (root ? !inside(lv_obj_get_parent(v->obj), root) : !place_shown(v)) continue;
        remake(v);
    }
    ui_bg_kick();
}

static const p4_holder_t s_holder = {
    .what = "backgrounds",
    .held = holder_held,
    .release = holder_release,
    .before_show = holder_before_show,
    .order = 20,
};

/* ---- the three places ---- */

static lv_obj_t *s_dock_view;

void ui_bg_dock_sync(void)
{
    lv_obj_t *dock = ui_go_dock();
    if (!dock) return;
    if (!s_dock_view) {
        /* under the dock's 1 px line, behind the chevrons, Back and GO */
        s_dock_view = view_new(dock, ROLE_DOCK, UI_BG_OFF, UI_W, UI_DOCK_H - 1, 0x5EED0D0C);
        if (!s_dock_view) return;
        lv_obj_set_pos(s_dock_view, 0, 1);
        lv_obj_move_to_index(s_dock_view, 0);
    }
    ui_bg_kick();
}

lv_obj_t *ui_bg_chat(lv_obj_t *parent, int32_t y, int32_t h, lv_obj_t *clip)
{
    lv_obj_t *o = view_new(parent, ROLE_CHAT, UI_BG_OFF, UI_W, h, 0xC4A75EED);
    if (!o) return NULL;
    for (bg_view_t *v = s_views; v; v = v->next) {
        if (v->obj == o) v->clip = clip;
    }
    lv_obj_set_pos(o, 0, y);
    lv_obj_move_to_index(o, 0);
    return o;
}

lv_obj_t *ui_bg_preview(lv_obj_t *parent, ui_bg_kind_t kind, int32_t w, int32_t h, int32_t radius)
{
    lv_obj_t *o = view_new(parent, ROLE_TILE, kind, w, h, 0x7111E000u + (uint32_t)kind);
    if (!o) return NULL;
    for (bg_view_t *v = s_views; v; v = v->next) {
        if (v->obj == o && v->radius != radius) {
            v->radius = radius;
            if (v->px) {
                corners(v);
                sync_out(v);
            }
        }
    }
    return o;
}

/* ---- the measurement ---- */

static void m_draw(lv_event_t *e)
{
    if (!s_m.on) return;
    lv_event_code_t c = lv_event_get_code(e);
    int64_t now = esp_timer_get_time();
    if (c == LV_EVENT_RENDER_START) {
        s_m.draw_t0 = now;
    } else if (c == LV_EVENT_FLUSH_START && s_m.draw_t0) {
        uint32_t us = (uint32_t)(now - s_m.draw_t0);
        s_m.draw_us += us;
        s_m.draws++;
        if (us > s_m.draw_max) s_m.draw_max = us;
        s_m.draw_t0 = 0;
    } else if (c == LV_EVENT_REFR_READY) {
        s_m.frames++;
    }
}

static void m_end(lv_timer_t *t)
{
    (void)t;
    s_m.on = false;
    s_m.end = NULL;
    uint32_t ms = (uint32_t)((esp_timer_get_time() - s_m.t0) / 1000);
    if (!ms) return;
    uint64_t busy = s_m.sky_us + s_m.draw_us;
    ESP_LOGI(TAG, "measure %lu ms: %lu frames (%lu fps), layer %lu us (longest %lu, %lu times), "
             "LVGL draw %lu us (longest %lu), longest cache step %lu us, CPU 1 busy drawing %lu.%lu %%",
             (unsigned long)ms, (unsigned long)s_m.frames, (unsigned long)(s_m.frames * 1000 / ms),
             (unsigned long)(s_m.sky_n ? s_m.sky_us / s_m.sky_n : 0), (unsigned long)s_m.sky_max,
             (unsigned long)s_m.sky_n, (unsigned long)(s_m.draws ? s_m.draw_us / s_m.draws : 0),
             (unsigned long)s_m.draw_max, (unsigned long)s_m.sync_max,
             (unsigned long)(busy / ms / 10), (unsigned long)(busy / ms % 10));
    if (s_m.sky_n) {
        ESP_LOGI(TAG, "measure: layer per frame: base band %lu us (writing it %lu us), copies %lu us, light %lu us, "
                 "cache %lu us",
                 (unsigned long)(s_m.part_us[0] / s_m.sky_n), (unsigned long)(s_m.write_us / s_m.sky_n), (unsigned long)(s_m.part_us[1] / s_m.sky_n),
                 (unsigned long)(s_m.part_us[2] / s_m.sky_n), (unsigned long)(s_m.part_us[3] / s_m.sky_n));
    }
    ESP_LOGI(TAG, "measure: %lu shooting star(s), %lu of them gold", (unsigned long)s_m.meteors,
             (unsigned long)s_m.meteors_gold);
}

void ui_bg_measure(uint32_t ms)
{
    static bool hooked;
    lv_display_t *d = lv_display_get_default();
    if (!hooked) {
        lv_display_add_event_cb(d, m_draw, LV_EVENT_RENDER_START, NULL);
        lv_display_add_event_cb(d, m_draw, LV_EVENT_FLUSH_START, NULL);
        lv_display_add_event_cb(d, m_draw, LV_EVENT_REFR_READY, NULL);
        hooked = true;
    }
    if (s_m.end) lv_timer_delete(s_m.end);
    memset(&s_m, 0, sizeof(s_m));
    s_m.on = true;
    s_m.t0 = esp_timer_get_time();
    s_m.end = lv_timer_create(m_end, ms, NULL);
    lv_timer_set_repeat_count(s_m.end, 1);
}

/* Phone 19w, tests "bgtime set MS": the shared motions as at MS after
 * the start, held (screens of two builds compared at the same moment) */
void ui_bg_time(uint32_t ms)
{
    double t = (double)ms;
    s_drift_u = (float)fmod(t / 80000.0, 1.0);
    s_breath_u = (float)fmod(t / 36000.0, 1.0);
    for (int i = 0; i < AUR_N; i++) {
        for (int k = 0; k < 3; k++) {
            float T = k == 0 ? AUR[i].tx : k == 1 ? AUR[i].ty : AUR[i].ta;
            s_aur_ph[i][k] = (float)fmod(2.0 * 3.14159265358979 * t / (1000.0 * T), 2.0 * 3.14159265358979);
        }
    }
    s_freeze = true;
    /* every layer made whole at this moment */
    for (bg_view_t *v = s_views; v; v = v->next) {
        if (!v->px || v->released) continue;
        v->met.on = false;
        int str = v->strength;
        if (build(v, v->kind, str)) {
            lv_image_set_src(v->obj, &v->dsc);
            render(v, 0, true);
        }
    }
    ESP_LOGI(TAG, "backgrounds' time set to %lu ms and held", (unsigned long)ms);
}

/* Phone 19w, tests "bgcost": what a whole chat layer costs to make, as a
 * picture drawn at every frame would (its base and its light) */
void ui_bg_cost(void)
{
    for (bg_view_t *v = s_views; v; v = v->next) {
        if (v->role != ROLE_CHAT || !v->px || v->released) continue;
        int64_t t0 = esp_timer_get_time();
        base_rows(v, 0, (int)v->h);
        int64_t t1 = esp_timer_get_time();
        light(v, 0, NULL);
        meteor_draw(v, &v->last[v->n_stars + v->n_sparks]);
        int64_t t2 = esp_timer_get_time();
        sync_out(v);
        int64_t t3 = esp_timer_get_time();
        invalidate(v);
        ESP_LOGI(TAG, "cost of a whole %dx%d chat layer (kind %d): base %lld us, light %lld us (%d stars, %d sparks), "
                 "cache write-back %lld us", (int)v->w, (int)v->h, (int)v->kind, (long long)(t1 - t0),
                 (long long)(t2 - t1), v->n_stars, v->n_sparks, (long long)(t3 - t2));
    }
}

/* Phone 19w, tests "bgcheck on|off|report": the base kept as before and
 * every remake compared with it (layers made from now on) */
void ui_bg_check(int mode)
{
    if (mode == 2) {
        ESP_LOGI(TAG, "check: %s; %lu rect(s), %lu row part(s) made again and compared, %lu byte(s) differ, "
                 "largest difference %lu", s_check ? "on" : "off", (unsigned long)s_chk.rects,
                 (unsigned long)s_chk.rows, (unsigned long)s_chk.diff_px, (unsigned long)s_chk.max_diff);
        return;
    }
    s_check = mode == 1;
    memset(&s_chk, 0, sizeof(s_chk));
    /* the layers are made again with or without the base */
    for (bg_view_t *v = s_views; v; v = v->next) {
        if (!v->px || v->released) continue;
        int str = v->strength;
        if (build(v, v->kind, str)) {
            lv_image_set_src(v->obj, &v->dsc);
            render(v, 0, true);
        }
    }
    ESP_LOGI(TAG, "check %s: the base %s", s_check ? "on" : "off", s_check ? "kept, remakes compared" : "made again where needed");
}
