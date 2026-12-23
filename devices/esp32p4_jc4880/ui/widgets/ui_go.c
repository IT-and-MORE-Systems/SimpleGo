/**
 * SimpleGo - ui_go.c
 * The GO dock and its gestures (see ui_go.h).
 *
 * The button is drawn from pre-rendered parts (gen_ui_images.py): the
 * left and right halves of its body (disc, ring) and of its glow below
 * it, and one centre column of each that is repeated for the stretched
 * middle of the pill. Each half
 * sits in a box that ends at the pill's centre, so a pill narrower than
 * the circle (the go spring overshoots while it snaps back) is drawn as a
 * squeezed circle instead of two overlapping halves. "GO" is one of four
 * label images, blurred 0 to 3 px (CSS filter: blur(out * 3px)).
 *
 * Every value of a drag is computed from the finger's offset in
 * go_apply(), as renderVals() does in the reference; after the release
 * two animations take the offset (go spring) and the labels (260 ms,
 * cubic-bezier(.2,.8,.2,1)) back to rest.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_go.h"
#include "theme/ui_theme.h"
#include "ui_strings.h"
#include "ui_spring.h"
#include "ui_nav.h"
#include "ui_bg.h"
#include "ui_statusbar.h"
#include "ui_globe.h"
#include "ui_main.h"

#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "core/lv_obj_draw_private.h"           /* lv_obj_get_ext_draw_size */
#include "misc/cache/instance/lv_image_cache.h"    /* lv_image_cache_drop */

static const char *TAG = "UI_GO";

#define GO_D        66                              /* template release 1: 66 u (was 72) */
#define GO_TOP      (UI_DOCK_CY - GO_D / 2)         /* in the dock: 13 */
#define GO_HOME_X   ((UI_W - GO_D) / 2)
#define BODY_M      44                              /* glow margin of the body images */
#define DRAG_MIN    10
#define DOWN_FIRE   32
#define SIDE_FIRE   70
#define DOUBLE_MS   280
#define HOLD_MS     420                             /* Phone 17: the hold in a conversation */
#define HOLD_PAGE_MS 2000                           /* Phone 19e: a page with go_hold */
#define FILL_PAD    3                               /* the gold body's ring outside the disc */
#define SCALE_LIT   271                             /* the lit look: scale(1.06) */
#define CHEV_Y      (UI_DOCK_CY - 9)                /* 37: the 18 px chevrons on the centre line */
#define CHEV_M      6                               /* glow margin of the chevron images */
#define LINE_BOX    60                              /* Phone 19: the pulse line's 100 box, px */

typedef struct {
    ui_go_cb_t cb;
    ui_go_mode_t mode;
    lv_obj_t *dock, *midl, *pill, *lbox, *rbox, *cap_l, *cap_r, *mid, *label, *sheen;
    lv_obj_t *glow_l, *glow_r, *glow_mid;   /* the glow below the body */
    lv_obj_t *rclip, *rimg, *lclip, *limg, *search;
    lv_obj_t *chev[6];
    /* Phone 17b: the connection */
    ui_go_status_t st;
    lv_obj_t *ring_l, *ring_r, *ring_mid;   /* the rim alone (connecting) */
    lv_obj_t *line;             /* Phone 19: the pulse line (connecting) */
    lv_obj_t *globe;            /* Phone 19f: the globe (Tor connecting; Phone 18f: any connecting) */
    bool tor;                   /* Tor is what connects now */
    bool globe_ind;             /* the indicator shown is the globe (kept
                                 * while it fades out, connected) */
    lv_obj_t *burst;            /* the light ring when GO connects */
    lv_obj_t *flash_l, *flash_r;    /* the rim glow's flash when GO connects */
    int64_t conn_t0;            /* GO connected: its animation started */
    bool conn_on;               /* the animation runs */
    int32_t line_opa;           /* 0..255: the line fades out when connected */
    int32_t lab_scale, lab_opa; /* "GO" fading in (256, 255 at rest) */
    lv_timer_t *pulse;          /* the pulse and the line, 60 fps */
    int64_t pulse_t0;
    int pulse_k;                /* the pulse glow's step drawn */
    bool pulse_on;
    lv_obj_t *press;            /* the pill's picture while it is scaled */
    /* the gesture */
    lv_point_t start;
    bool pressed, dragging;
    char axis;                  /* 0, 'x' or 'y' */
    int32_t dx, dy;             /* finger offset (x rubber-banded) */
    /* the state drawn */
    int32_t ext;                /* pill stretch, px (negative while the spring overshoots) */
    int32_t dir;                /* -1 left, 1 right */
    int32_t fx;                 /* label factor 0..1024 (1024 = as dragged) */
    int32_t out_r, inn_r, raw_r;
    char axis_r;                /* axis of the drag that is snapping back */
    int32_t chev_opa;           /* 0..255 */
    int32_t scale;              /* 256 = 1 */
    bool press_on;              /* the picture stands for the pill */
    bool press_dirty;           /* the pill changed since its picture */
    bool press_queued;
    bool open;                  /* the menu is open */
    int32_t open_t;             /* its look: 0 at rest .. 255 open */
    int glow_k;                 /* the glow step drawn */
    int64_t last_tap;
    lv_timer_t *tap_wait;       /* a tap waits DOUBLE_MS for a second one */
    lv_timer_t *hold_wait;      /* a press in a conversation: the hold */
    bool held;                  /* this press was a hold: its release is no tap */
    ui_go_look_t look;
    const lv_image_dsc_t *glow_src[3];  /* the glow drawn */
    bool glow_off;              /* no glow (a conversation) */
    /* template release 1, addendum 1: GO opens sideways (ui_go_open.c) */
    int32_t chev_side[2];       /* 0..255: the chevrons of a side as GO opens into it */
    float travel;               /* u of the sideways drag that count (the first 6 do not) */
    float open_len, open_v;     /* the extension, u, and its speed while it springs back */
    int open_dir;
    bool armed;
    lv_timer_t *open_spring;
    int64_t open_last;
    bool open_every;            /* ui_nav_every_frame taken while GO opens */
    uint32_t open_f0;
    int64_t open_t0;
} go_t;

static go_t s_go;

static inline int32_t clamp1024(int32_t v)
{
    return v < 0 ? 0 : v > 1024 ? 1024 : v;
}

/* ---- drawing ---- */

static void press_mark(void);
static inline bool st_shows(ui_go_status_t st);

/* The glow from at rest (GoReference: 0 0 22px .3) to the menu open
 * (Menu.dc.html: 0 10px 32px .35) in pre-rendered steps, its offset, blur
 * and alpha interpolated (a CSS box-shadow transition). One layer: two
 * cross-faded glows would be rounded down twice and darken the ground
 * around GO. */
#define GLOW_STEPS  9
#define GLOW_STEP(k) { &ui_img_go_glow_##k##_l, &ui_img_go_glow_##k##_mid, &ui_img_go_glow_##k##_r }
static const lv_image_dsc_t *const s_glow[GLOW_STEPS][3] = {
    GLOW_STEP(0), GLOW_STEP(1), GLOW_STEP(2), GLOW_STEP(3), GLOW_STEP(4),
    GLOW_STEP(5), GLOW_STEP(6), GLOW_STEP(7), GLOW_STEP(8),
};

/* Phone 17 (Sascha): GO in a conversation has no glow, in any look;
 * Phone 17b: nor offline */
static void glow_show(ui_go_mode_t m)
{
    go_t *g = &s_go;
    bool off = m == UI_GO_CHAT || st_shows(UI_GO_ST_OFFLINE);
    if (!g->glow_mid || g->glow_off == off) return;
    g->glow_off = off;
    lv_obj_set_hidden(g->glow_l, off);
    lv_obj_set_hidden(g->glow_r, off);
    /* the centre column only while the pill is stretched */
    lv_obj_set_hidden(g->glow_mid, off || g->ext <= 0);
    press_mark();
}

/* Phone 17b: the glow of the connecting pulse, from its keyframe 0 % to
 * 50 % (gen_ui_images.py go_pulse_glow) */
#define PULSE_STEPS 9
#define PGLOW_STEP(k) { &ui_img_go_pglow_##k##_l, &ui_img_go_pglow_##k##_mid, &ui_img_go_pglow_##k##_r }
static const lv_image_dsc_t *const s_pglow[PULSE_STEPS][3] = {
    PGLOW_STEP(0), PGLOW_STEP(1), PGLOW_STEP(2), PGLOW_STEP(3), PGLOW_STEP(4),
    PGLOW_STEP(5), PGLOW_STEP(6), PGLOW_STEP(7), PGLOW_STEP(8),
};

/* the status shows: at rest only (the field's looks stay) */
static inline bool st_shows(ui_go_status_t st)
{
    return s_go.st == st && s_go.look == UI_GO_LOOK_REST;
}

static void glow_paint(void)
{
    go_t *g = &s_go;
    int k = (int)((g->open_t * (GLOW_STEPS - 1) + 127) / 255);
    k = LV_CLAMP(0, k, GLOW_STEPS - 1);
    g->glow_k = k;
    const lv_image_dsc_t *const *set = st_shows(UI_GO_ST_CONNECTING) ? s_pglow[g->pulse_k] : s_glow[k];
    if (set[0] == g->glow_src[0] && set[1] == g->glow_src[1]) return;
    memcpy(g->glow_src, set, sizeof(g->glow_src));
    press_mark();
    lv_image_set_src(g->glow_l, set[0]);
    lv_image_set_src(g->glow_mid, set[1]);
    lv_image_set_src(g->glow_r, set[2]);
}

/* the body's parts of the look; the gold body is FILL_PAD larger all round */
static int32_t body_pad(void)
{
    return s_go.look == UI_GO_LOOK_GOLD || s_go.look == UI_GO_LOOK_SMILEY ? FILL_PAD : 0;
}

static void body_paint(void)
{
    go_t *g = &s_go;
    const lv_image_dsc_t *l = &ui_img_go_cap_l, *m = &ui_img_go_mid, *r = &ui_img_go_cap_r;
    bool ring = st_shows(UI_GO_ST_CONNECTING);
    if (g->ring_l) {
        lv_obj_set_hidden(g->ring_l, !ring);
        lv_obj_set_hidden(g->ring_r, !ring);
        lv_obj_set_hidden(g->ring_mid, !ring || g->ext <= 0);
    }
    if (ring) {
        /* the disc; its rim pulses on its own */
        l = &ui_img_go_disc_cap_l;
        m = &ui_img_go_disc_mid;
        r = &ui_img_go_disc_cap_r;
    } else if (st_shows(UI_GO_ST_OFFLINE)) {
        l = &ui_img_go_off_cap_l;
        m = &ui_img_go_off_mid;
        r = &ui_img_go_off_cap_r;
    } else if (g->look == UI_GO_LOOK_LIT) {
        l = &ui_img_go_lit_cap_l;
        m = &ui_img_go_lit_mid;
        r = &ui_img_go_lit_cap_r;
    } else if (body_pad()) {
        l = &ui_img_go_fill_cap_l;
        m = &ui_img_go_fill_mid;
        r = &ui_img_go_fill_cap_r;
    }
    lv_image_set_src(g->cap_l, l);
    lv_image_set_src(g->mid, m);
    lv_image_set_src(g->cap_r, r);
}

/* the scale at rest: 1, or 1.06 lit */
static int32_t rest_scale(void)
{
    return s_go.look == UI_GO_LOOK_LIT ? SCALE_LIT : 256;
}

static void pill_geometry(int32_t ext, int32_t dir)
{
    go_t *g = &s_go;
    int32_t w = GO_D + ext;
    if (w < 40) w = 40;
    /* dragging left, the right edge stays; dragging right, the left edge */
    int32_t x = dir < 0 ? GO_HOME_X + GO_D - w : GO_HOME_X;
    lv_obj_set_pos(g->pill, x, GO_TOP);
    lv_obj_set_size(g->pill, w, GO_D);
    lv_obj_set_style_transform_pivot_x(g->pill, w / 2, 0);
    lv_obj_set_style_transform_pivot_y(g->pill, GO_D / 2, 0);
    int32_t half = w / 2;
    lv_obj_set_pos(g->lbox, -BODY_M, -BODY_M);
    lv_obj_set_size(g->lbox, BODY_M + half, GO_D + 2 * BODY_M);
    lv_obj_set_pos(g->rbox, half, -BODY_M);
    lv_obj_set_size(g->rbox, w - half + BODY_M, GO_D + 2 * BODY_M);
    int32_t pad = body_pad();
    lv_obj_set_pos(g->cap_l, BODY_M - pad, BODY_M - pad);
    lv_obj_set_pos(g->cap_r, w - GO_D / 2 - half, BODY_M - pad);
    lv_obj_set_pos(g->ring_l, BODY_M, BODY_M);
    lv_obj_set_pos(g->ring_r, w - GO_D / 2 - half, BODY_M);
    lv_obj_set_pos(g->glow_l, 0, 0);
    lv_obj_set_pos(g->glow_r, w - GO_D / 2 - half, 0);
    lv_obj_set_pos(g->flash_l, 0, 0);
    lv_obj_set_pos(g->flash_r, w - GO_D / 2 - half, 0);
    if (w > GO_D) {
        lv_obj_set_hidden(g->mid, false);
        lv_obj_set_pos(g->mid, GO_D / 2, -pad);
        lv_obj_set_size(g->mid, w - GO_D, GO_D + 2 * pad);
        lv_obj_set_hidden(g->ring_mid, !st_shows(UI_GO_ST_CONNECTING));
        lv_obj_set_pos(g->ring_mid, GO_D / 2, 0);
        lv_obj_set_size(g->ring_mid, w - GO_D, GO_D);
        lv_obj_set_hidden(g->glow_mid, g->glow_off);
        lv_obj_set_pos(g->glow_mid, GO_D / 2, -BODY_M);
        lv_obj_set_size(g->glow_mid, w - GO_D, GO_D + 2 * BODY_M);
    } else {
        lv_obj_set_hidden(g->mid, true);
        lv_obj_set_hidden(g->glow_mid, true);
        lv_obj_set_hidden(g->ring_mid, true);
    }
    if (g->sheen) lv_obj_set_pos(g->sheen, half - (int32_t)ui_img_sheen.header.w / 2,
                                 GO_D / 2 - (int32_t)ui_img_sheen.header.h / 2);
}

static const lv_image_dsc_t *const s_label_img[4] = {
    &ui_img_go_label_0, &ui_img_go_label_1, &ui_img_go_label_2, &ui_img_go_label_3,
};

/* everything of the current state, as renderVals() */
/* Phone 22a: what go_apply() draws GO with while it opens sideways (the
 * pill and "GO" do not move then): the same again changes nothing, so
 * nothing is set, drawn or pictured again */
typedef struct {
    const void *lsrc;
    int32_t look, st, conn_on, line_opa, lab_scale, lab_opa, globe_ind, tor, glow_off, pad, ext, fx;
} apply_key_t;
static apply_key_t s_akey;
static bool s_akey_ok;

static void go_apply(void)
{
    go_t *g = &s_go;
    char axis = g->dragging ? g->axis : g->axis_r;
    if (axis == 'x') {
        int blur0 = 0;
        apply_key_t k = {
            .lsrc = g->look != UI_GO_LOOK_REST ? (const void *)(intptr_t)g->look
                  : st_shows(UI_GO_ST_OFFLINE) ? (const void *)&ui_img_go_label_off : (const void *)s_label_img[blur0],
            .look = g->look, .st = g->st, .conn_on = g->conn_on, .line_opa = g->line_opa,
            .lab_scale = g->lab_scale, .lab_opa = g->lab_opa, .globe_ind = g->globe_ind, .tor = g->tor,
            .glow_off = g->glow_off, .pad = body_pad(), .ext = g->ext,
            /* Phone 23: the spring back after a sideways drag changes
             * nothing either (no "GO" offset to take back), so GO is not
             * pictured again in its frames */
            .fx = g->dragging || (!g->out_r && !g->inn_r) ? 1024 : g->fx,
        };
        if (s_akey_ok && memcmp(&k, &s_akey, sizeof(k)) == 0) return;
        s_akey = k;
        s_akey_ok = true;
    } else {
        s_akey_ok = false;
    }
    int32_t ext = g->ext;
    int32_t w = GO_D + ext;
    if (w < 40) w = 40;
    int32_t out, inn, raw;
    if (axis == 'x') {
        /* template release 1: GO opens (ui_go_open.c); "GO" stays */
        ext = 0;
        w = GO_D;
    }
    if (g->dragging) {
        raw = axis == 'y' ? LV_MAX(0, g->dy) : 0;
        out = axis == 'y' ? clamp1024(raw * 1024 / 12) : 0;
        inn = axis == 'y' ? clamp1024((raw - 14) * 1024 / 18) : 0;
        g->out_r = out;
        g->inn_r = inn;
        g->raw_r = raw;
    } else {
        out = (g->out_r * g->fx) >> 10;
        inn = (g->inn_r * g->fx) >> 10;
    }
    pill_geometry(ext, g->dir);

    /* "GO": against the drag (x) or down (y), smaller, fainter, blurred */
    int32_t gx = 0, gy = 0;
    if (axis == 'y') gy = out * 18 / 1024;
    else if (axis == 'x') gx = -g->dir * out * 34 / 1024;
    int blur = g->dragging ? (int)((out * 3 + 512) / 1024) : 0;     /* blur has no transition */
    static const lv_image_dsc_t *const look_label[] = {
        NULL, &ui_img_go_label_dark, &ui_img_go_smiley, &ui_img_go_label_lit, &ui_img_go_label_cancel,
    };
    const lv_image_dsc_t *lsrc = g->look != UI_GO_LOOK_REST ? look_label[g->look]
                               : st_shows(UI_GO_ST_OFFLINE) ? &ui_img_go_label_off : s_label_img[blur];
    lv_image_set_src(g->label, lsrc);
    lv_obj_set_pos(g->label, w / 2 - 40 + gx, GO_D / 2 - 32 + gy);
    lv_image_set_scale(g->label, (uint32_t)((256 - (256 * 45 / 100) * out / 1024) * g->lab_scale / 256));
    lv_obj_set_style_image_opa(g->label, (lv_opa_t)((255 - 255 * out / 1024) * g->lab_opa / 255), 0);
    /* Phone 19: connecting, the pulse line stands for "GO" and moves as it
     * would; connected, it fades out while "GO" comes. Phone 19f: while
     * Tor connects, the turning globe stands where the line would */
    bool line = g->look == UI_GO_LOOK_REST && (g->st == UI_GO_ST_CONNECTING || (g->conn_on && g->line_opa > 0));
    lv_obj_set_hidden(g->label, g->look == UI_GO_LOOK_REST && g->st == UI_GO_ST_CONNECTING);
    /* Phone 18f (Sascha 2026-12-14): the globe for every connecting,
     * violet while Tor connects, in the accent colour otherwise; the line
     * only when the globe has no memory */
    if (g->st == UI_GO_ST_CONNECTING) {
        g->globe_ind = true;
        if (g->tor) ui_globe_colours(g->globe, 0xB98BDC, 0x1F132B);
        else ui_globe_colours(g->globe, UI_C_ACC_TOP, UI_C_ACC_SURFACE);
    }
    bool globe = ui_globe_show(g->globe, line && g->globe_ind);
    lv_obj_set_hidden(g->line, !line || globe);
    if (globe) {
        lv_obj_set_pos(g->globe, w / 2 - UI_GLOBE_SIZE / 2 + gx, GO_D / 2 - UI_GLOBE_SIZE / 2 + gy);
        lv_obj_set_style_image_opa(g->globe, (lv_opa_t)((255 - 255 * out / 1024) * g->line_opa / 255), 0);
    } else if (line) {
        lv_obj_set_pos(g->line, w / 2 - LINE_BOX / 2 + gx, GO_D / 2 - LINE_BOX / 2 + gy);
        lv_obj_set_style_opa(g->line, (lv_opa_t)((255 - 255 * out / 1024) * g->line_opa / 255), 0);
    }
    lv_obj_set_pos(g->burst, w / 2 - lv_obj_get_width(g->burst) / 2, GO_D / 2 - lv_obj_get_height(g->burst) / 2);

    /* the action labels: wipe in from the far end, slide in by 26 px */
    int32_t on_r = axis == 'x' && g->dir > 0 ? inn : 0;
    int32_t on_l = axis == 'x' && g->dir < 0 ? inn : 0;
    int32_t span = lv_image_get_src_width(g->rimg) - 20;
    if (on_r > 0) {
        int32_t t = (1024 - on_r) * 26 / 1024;
        int32_t vis = span * on_r / 1024;
        lv_obj_set_hidden(g->rclip, false);
        lv_obj_set_pos(g->rclip, w - 22 - vis + t, GO_D / 2 - 20);
        lv_obj_set_size(g->rclip, LV_MAX(1, vis), 40);
        lv_obj_set_pos(g->rimg, -10 - (span - vis), 0);
    } else {
        lv_obj_set_hidden(g->rclip, true);
    }
    span = lv_image_get_src_width(g->limg) - 20;
    if (on_l > 0) {
        int32_t t = (1024 - on_l) * 26 / 1024;
        int32_t vis = span * on_l / 1024;
        lv_obj_set_hidden(g->lclip, false);
        lv_obj_set_pos(g->lclip, 22 - t, GO_D / 2 - 20);
        lv_obj_set_size(g->lclip, LV_MAX(1, vis), 40);
        lv_obj_set_pos(g->limg, -10, 0);
    } else {
        lv_obj_set_hidden(g->lclip, true);
    }

    /* the search icon of the down drag */
    int32_t d_on = axis == 'y' ? inn : 0;
    if (d_on > 0) {
        lv_obj_set_hidden(g->search, false);
        int32_t sw = (int32_t)ui_img_go_search.header.w;
        lv_obj_set_pos(g->search, w / 2 - sw / 2, GO_D / 2 - sw / 2 - (1024 - d_on) * 18 / 1024);
        lv_image_set_scale(g->search, (uint32_t)(256 * 6 / 10 + (256 * 4 / 10) * d_on / 1024));
        lv_obj_set_style_image_opa(g->search, (lv_opa_t)(255 * d_on / 1024), 0);
    } else {
        lv_obj_set_hidden(g->search, true);
    }
    press_mark();
}

static void chev_paint(void)
{
    static const lv_opa_t base[6] = { 51, 115, 204, 204, 115, 51 };
    for (int i = 0; i < 6; i++) {
        int32_t side = s_go.chev_side[i < 3 ? 0 : 1];
        lv_opa_t o = (lv_opa_t)(base[i] * s_go.chev_opa / 255 * side / 255);
        /* Phone 22a: a chevron whose opacity stays is not drawn again */
        if (lv_obj_get_style_image_opa(s_go.chev[i], LV_PART_MAIN) == o) continue;
        lv_obj_set_style_image_opa(s_go.chev[i], o, 0);
    }
}

static void chev_exec(void *var, int32_t v)
{
    (void)var;
    s_go.chev_opa = v;
    chev_paint();
}

static void chev_fade(bool on)
{
    int32_t to = on ? 255 : 0;
    lv_anim_delete(&s_go.chev_opa, chev_exec);
    if (s_go.chev_opa == to) return;
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, &s_go.chev_opa);
    lv_anim_set_values(&a, s_go.chev_opa, to);
    lv_anim_set_duration(&a, ui_ms(200));
    lv_anim_set_exec_cb(&a, chev_exec);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
    lv_anim_start(&a);
}

static bool chev_wanted(void)
{
    return (s_go.mode == UI_GO_HOME || s_go.mode == UI_GO_CHAT) && !s_go.dragging;
}

/* ---- the menu open: GO's glow goes to its open look with the stage
 * spring of the menu ---- */

static void open_exec(void *var, int32_t v)
{
    (void)var;
    s_go.open_t = v;
    glow_paint();
}

void ui_go_set_open(bool open)
{
    go_t *g = &s_go;
    if (!g->dock || open == g->open) return;
    g->open = open;
    int32_t to = open ? 255 : 0;
    lv_anim_delete(&g->open_t, open_exec);
    if (lv_obj_is_hidden(g->dock)) {
        open_exec(NULL, to);
        return;
    }
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, &g->open_t);
    lv_anim_set_values(&a, g->open_t, to);
    lv_anim_set_exec_cb(&a, open_exec);
    ui_spring_anim(&a, UI_SPRING_STAGE);
    lv_anim_start(&a);
}

/* ---- press scale (press spring) ----
 * LVGL scales a transformed object through a layer: the pill with its
 * glow (176 x 176 px) drawn into an ARGB8888 layer, then transformed,
 * about 7 ms per frame at 24 bit; a menu opened by a tap missed frames
 * while the spring settled. So while the pill is scaled, a picture of it
 * (lv_snapshot, taken again only when something in the pill changed) is
 * drawn scaled in its place, the pill itself transparent (it still takes
 * the touches). */

/* b cut to its pixels (alpha > 0) and a 2 px margin for the scaling;
 * (x0, y0) where the cut starts in b. b itself if the cut saves nothing
 * or there is no memory for it (then b stays, else it is freed). */
static lv_draw_buf_t *press_crop(lv_draw_buf_t *b, int32_t *x0, int32_t *y0)
{
    *x0 = *y0 = 0;
    int32_t w = (int32_t)b->header.w, h = (int32_t)b->header.h;
    int32_t l = w, r = -1, t = h, bt = -1;
    for (int32_t y = 0; y < h; y++) {
        const uint8_t *row = b->data + (size_t)y * b->header.stride;
        for (int32_t x = 0; x < w; x++) {
            if (!row[x * 4 + 3]) continue;
            if (x < l) l = x;
            if (x > r) r = x;
            if (y < t) t = y;
            bt = y;
        }
    }
    if (r < 0) return b;
    l = LV_MAX(0, l - 2);
    t = LV_MAX(0, t - 2);
    r = LV_MIN(w - 1, r + 2);
    bt = LV_MIN(h - 1, bt + 2);
    int32_t cw = r - l + 1, ch = bt - t + 1;
    if (cw * ch > w * h * 3 / 4) return b;
    lv_draw_buf_t *c = lv_draw_buf_create((uint32_t)cw, (uint32_t)ch, LV_COLOR_FORMAT_ARGB8888, 0);
    if (!c) return b;
    for (int32_t y = 0; y < ch; y++)
        memcpy(c->data + (size_t)y * c->header.stride, b->data + (size_t)(t + y) * b->header.stride + (size_t)l * 4,
               (size_t)cw * 4);
    lv_draw_buf_destroy(b);
    *x0 = l;
    *y0 = t;
    return c;
}

static void press_paint(void)
{
    go_t *g = &s_go;
    g->press_queued = false;
    if (g->scale == 256) {
        if (!g->press_on) return;
        g->press_on = false;
        lv_obj_set_hidden(g->press, true);
        lv_obj_set_style_opa(g->pill, LV_OPA_COVER, 0);
        const void *src = lv_image_get_src(g->press);
        lv_image_set_src(g->press, NULL);
        if (src) {
            lv_image_cache_drop(src);
            lv_draw_buf_destroy((lv_draw_buf_t *)src);
        }
        return;
    }
    if (!g->press_on || g->press_dirty) {
        g->press_dirty = false;
        lv_obj_set_style_opa(g->pill, LV_OPA_COVER, 0);
        lv_obj_update_layout(g->pill);
        lv_draw_buf_t *b = lv_snapshot_take(g->pill, LV_COLOR_FORMAT_ARGB8888);
        if (!b) {
            /* no memory for the picture: LVGL scales the pill */
            if (g->press_on) {
                g->press_on = false;
                lv_obj_set_hidden(g->press, true);
            }
            lv_obj_set_style_transform_scale(g->pill, g->scale, 0);
            return;
        }
        lv_obj_set_style_transform_scale(g->pill, 256, 0);
        /* only the part with pixels: LVGL scales every pixel of the
         * picture (without the glow, in a conversation, a fifth of it) */
        int32_t x0, y0;
        b = press_crop(b, &x0, &y0);
        const void *old = lv_image_get_src(g->press);
        lv_image_set_src(g->press, b);
        if (old) {
            lv_image_cache_drop(old);
            lv_draw_buf_destroy((lv_draw_buf_t *)old);
        }
        int32_t ext = lv_obj_get_ext_draw_size(g->pill), w = lv_obj_get_width(g->pill);
        lv_obj_set_pos(g->press, lv_obj_get_x(g->pill) - ext + x0, lv_obj_get_y(g->pill) - ext + y0);
        lv_obj_set_size(g->press, (int32_t)b->header.w, (int32_t)b->header.h);
        lv_image_set_pivot(g->press, ext + w / 2 - x0, ext + GO_D / 2 - y0);
        lv_obj_set_style_opa(g->pill, LV_OPA_TRANSP, 0);
        lv_obj_set_hidden(g->press, false);
        g->press_on = true;
    }
    lv_image_set_scale(g->press, (uint32_t)g->scale);
}

static void press_async(void *arg)
{
    (void)arg;
    if (s_go.press_queued) press_paint();
}

/* something in the pill changed: its picture follows before the next
 * frame (once, however often it changed) */
static void press_mark(void)
{
    go_t *g = &s_go;
    g->press_dirty = true;
    if (g->press_on && !g->press_queued) {
        g->press_queued = true;
        lv_async_call(press_async, NULL);
    }
}

static void open_draw(void);
static void open_stop(void);
static void open_every(bool on);

static void scale_exec(void *var, int32_t v)
{
    (void)var;
    s_go.scale = v;
    press_paint();
    if (ui_go_open_shown()) open_draw();     /* the drawn shape follows the scale */
}

static void scale_to(int32_t to)
{
    lv_anim_delete(&s_go.scale, scale_exec);
    if (s_go.scale == to) return;
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, &s_go.scale);
    lv_anim_set_values(&a, s_go.scale, to);
    lv_anim_set_exec_cb(&a, scale_exec);
    ui_spring_anim(&a, UI_SPRING_PRESS);
    lv_anim_start(&a);
}

/* ---- snapping back ---- */

static void ext_exec(void *var, int32_t v)
{
    (void)var;
    s_go.ext = v;
    go_apply();
}

static void fx_exec(void *var, int32_t v)
{
    (void)var;
    s_go.fx = v;
    go_apply();
}

static int32_t path_260(const lv_anim_t *a)
{
    /* cubic-bezier(.2,.8,.2,1) */
    int32_t t = a->duration ? (int32_t)((int64_t)a->act_time * 1024 / a->duration) : 1024;
    int32_t p = ui_bezier(t, 0.2f, 0.8f, 0.2f, 1.0f);
    return a->start_value + (int32_t)(((int64_t)(a->end_value - a->start_value) * p) >> 10);
}

static void snap_back(void)
{
    go_t *g = &s_go;
    lv_anim_delete(&g->ext, ext_exec);
    lv_anim_delete(&g->fx, fx_exec);
    g->axis_r = g->axis;
    g->fx = 1024;
    lv_anim_t a;
    if (g->ext) {
        lv_anim_init(&a);
        lv_anim_set_var(&a, &g->ext);
        lv_anim_set_values(&a, g->ext, 0);
        lv_anim_set_exec_cb(&a, ext_exec);
        ui_spring_anim(&a, UI_SPRING_GO);
        lv_anim_start(&a);
    }
    lv_anim_init(&a);
    lv_anim_set_var(&a, &g->fx);
    lv_anim_set_values(&a, 1024, 0);
    lv_anim_set_duration(&a, ui_ms(260));
    lv_anim_set_exec_cb(&a, fx_exec);
    lv_anim_set_path_cb(&a, path_260);
    lv_anim_start(&a);
}

void ui_go_rest(void)
{
    go_t *g = &s_go;
    if (!g->dock) return;
    lv_anim_delete(&g->ext, ext_exec);
    lv_anim_delete(&g->fx, fx_exec);
    lv_anim_delete(&g->scale, scale_exec);
    /* a tap still waiting for a second one is dropped */
    g->last_tap = 0;
    lv_timer_pause(g->tap_wait);
    lv_timer_pause(g->hold_wait);
    /* held stays: a hold that opened a page (Phone 19e) still has its
     * finger down, and its release must not count as a tap. The next press
     * clears it. */
    g->pressed = g->dragging = false;
    g->axis = g->axis_r = 0;
    g->ext = 0;
    open_stop();
    g->travel = g->open_len = 0;
    g->armed = false;
    open_draw();
    open_every(false);
    g->fx = 0;
    g->out_r = g->inn_r = g->raw_r = 0;
    scale_exec(NULL, rest_scale());
    go_apply();
}

static void pulse_sync(void);

static void look_apply(ui_go_look_t look, bool anim)
{
    go_t *g = &s_go;
    if (look == g->look) return;
    g->look = look;
    body_paint();
    glow_show(g->mode);
    glow_paint();
    go_apply();
    pulse_sync();
    if (anim && !g->pressed) scale_to(rest_scale());
    else if (!g->pressed) {
        lv_anim_delete(&g->scale, scale_exec);
        scale_exec(NULL, rest_scale());
    }
}

void ui_go_set_look(ui_go_look_t look)
{
    if (!s_go.dock) return;
    look_apply(look, !lv_obj_is_hidden(s_go.dock));
}

ui_go_look_t ui_go_look(void)
{
    return s_go.look;
}

void ui_go_pose(ui_go_mode_t m, ui_go_look_t look)
{
    glow_show(m);
    look_apply(look, false);
    ui_go_rest();
    lv_anim_delete(&s_go.chev_opa, chev_exec);
    s_go.chev_opa = m == UI_GO_HOME || m == UI_GO_CHAT ? 255 : 0;
    chev_paint();
}

/* ---- the connection (Phone 17b) ---- */

#define PULSE_MS    1600
#define TRACE_MS    2800        /* the trace: dashoffset 150 to -150, linear (Sascha: 1.4 s was too fast) */
#define CONN_MS     840         /* GO connected: the light ring's run */
#define LABEL_MS    660         /* "GO" scales .6, 1.08, 1.0 */
#define LINE_OUT_MS 260         /* the line fades out */
#define PULSE_FPS_MS 16        /* Phone 19: the trace moves at 60 fps */

/* MainConnecting's sgpulse: 0 at 0 % and 100 %, 1 at 50 %, ease-in-out
 * on each half (1024 = 1) */
static int32_t pulse_at(int64_t ms)
{
    int32_t t = (int32_t)(ms % PULSE_MS) * 2048 / PULSE_MS;      /* 0..2047 */
    if (t >= 1024) t = 2047 - t;
    return ui_bezier(t, 0.42f, 0.0f, 0.58f, 1.0f);
}

/* one turn of the globe in 12 s from the time GO started connecting */
static void globe_paint(void)
{
    ui_globe_turn(s_go.globe, (esp_timer_get_time() - s_go.pulse_t0) / 1000);
}

static void pulse_paint(void)
{
    go_t *g = &s_go;
    int64_t ms = (esp_timer_get_time() - g->pulse_t0) / 1000;
    int32_t p = pulse_at(ms);
    /* the rim: border-color from gold .45 to gold */
    lv_opa_t ro = (lv_opa_t)(115 + 140 * p / 1024);
    lv_obj_set_style_image_opa(g->ring_l, ro, 0);
    lv_obj_set_style_image_opa(g->ring_r, ro, 0);
    lv_obj_set_style_image_opa(g->ring_mid, ro, 0);
    int k = (int)((p * (PULSE_STEPS - 1) + 512) / 1024);
    if (k != g->pulse_k) {
        g->pulse_k = k;
        glow_paint();
    }
    lv_obj_invalidate(g->line);
    globe_paint();
    press_mark();
}

/* GO connected (Phone 19): the line fades out, "GO" fades in at scale .6,
 * 1.08, 1.0, a light ring grows .9 to 1.35 and fades, the rim glow
 * flashes to 0 0 46px .85 and settles at rest (0 0 18px .35) */
static void conn_paint(void)
{
    go_t *g = &s_go;
    int32_t ms = (int32_t)((esp_timer_get_time() - g->conn_t0) / 1000);
    if (ms >= CONN_MS) {
        g->conn_on = false;
        g->line_opa = 0;
        g->lab_scale = 256;
        g->lab_opa = 255;
        lv_obj_set_hidden(g->burst, true);
        lv_obj_set_hidden(g->flash_l, true);
        lv_obj_set_hidden(g->flash_r, true);
        go_apply();
        pulse_sync();
        return;
    }
    g->line_opa = LV_MAX(0, 255 - 255 * ms / LINE_OUT_MS);
    int32_t u = LV_MIN(1024, ms * 1024 / LABEL_MS);
    int32_t s;                              /* 1024 = 1 */
    if (u < 614) s = 614 + (1106 - 614) * ui_bezier(u * 1024 / 614, 0.0f, 0.0f, 0.58f, 1.0f) / 1024;
    else s = 1106 - 82 * ui_bezier((u - 614) * 1024 / 410, 0.42f, 0.0f, 0.58f, 1.0f) / 1024;
    g->lab_scale = s / 4;
    g->lab_opa = LV_MIN(255, 255 * u / 512);
    int32_t v = ms * 1024 / CONN_MS;
    int32_t e = ui_bezier(v, 0.0f, 0.0f, 0.58f, 1.0f);
    int32_t d = GO_D * (922 + 461 * e / 1024) / 1024;   /* .9 .. 1.35 */
    lv_obj_set_hidden(g->burst, false);
    lv_obj_set_size(g->burst, d, d);
    lv_obj_set_style_opa(g->burst, (lv_opa_t)(255 - 255 * e / 1024), 0);
    lv_opa_t fo = (lv_opa_t)(255 - 255 * e / 1024);
    bool fl = !g->glow_off;
    lv_obj_set_hidden(g->flash_l, !fl);
    lv_obj_set_hidden(g->flash_r, !fl);
    lv_obj_set_style_image_opa(g->flash_l, fo, 0);
    lv_obj_set_style_image_opa(g->flash_r, fo, 0);
    go_apply();
    globe_paint();
}

/* the pulse line, M8 52H34L40 40L46 66L52 30L58 58L62 52H92 in a 100 box:
 * a base line #FFF3C4 .18 and a trace #EACB6B with round caps, dash 70
 * gap 80, its offset 150 to -150 in 1.4 s */
static const float s_pl[][2] = {
    { 8, 52 }, { 34, 52 }, { 40, 40 }, { 46, 66 }, { 52, 30 }, { 58, 58 }, { 62, 52 }, { 92, 52 },
};
#define PL_N        ((int)(sizeof(s_pl) / sizeof(s_pl[0])))

static void pl_seg(lv_layer_t *layer, lv_draw_line_dsc_t *d, const lv_area_t *a, float s0, float s1)
{
    float acc = 0;
    float k = (float)LINE_BOX / 100.0f;
    for (int i = 0; i + 1 < PL_N && acc < s1; i++) {
        float dx = s_pl[i + 1][0] - s_pl[i][0], dy = s_pl[i + 1][1] - s_pl[i][1];
        float len = sqrtf(dx * dx + dy * dy);
        float a0 = LV_MAX(s0, acc), a1 = LV_MIN(s1, acc + len);
        if (a1 > a0) {
            float t0 = (a0 - acc) / len, t1 = (a1 - acc) / len;
            d->p1.x = a->x1 + (s_pl[i][0] + dx * t0) * k;
            d->p1.y = a->y1 + (s_pl[i][1] + dy * t0) * k;
            d->p2.x = a->x1 + (s_pl[i][0] + dx * t1) * k;
            d->p2.y = a->y1 + (s_pl[i][1] + dy * t1) * k;
            lv_draw_line(layer, d);
        }
        acc += len;
    }
}

static void line_draw(lv_event_t *e)
{
    go_t *g = &s_go;
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t a;
    lv_obj_get_coords(lv_event_get_target_obj(e), &a);
    static float total;
    if (!total) {
        for (int i = 0; i + 1 < PL_N; i++) {
            float dx = s_pl[i + 1][0] - s_pl[i][0], dy = s_pl[i + 1][1] - s_pl[i][1];
            total += sqrtf(dx * dx + dy * dy);
        }
    }
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.round_start = 1;
    d.round_end = 1;
    d.color = lv_color_hex(0xFFF3C4);
    d.opa = 46;                             /* .18 */
    d.width = 2;
    pl_seg(layer, &d, &a, 0, total);
    if (g->st != UI_GO_ST_CONNECTING) return;      /* connected: the base fades alone */
    /* the dashes: visible where (s + offset) mod 150 < 70 */
    int64_t ms = (esp_timer_get_time() - g->pulse_t0) / 1000;
    float off = 150.0f - 300.0f * (float)(ms % TRACE_MS) / TRACE_MS;
    /* the trace alone, crisp: wide translucent strokes as its 4 px glow
     * read as a blur over the line (Sascha) */
    d.color = lv_color_hex(0xEACB6B);
    d.width = 2;                            /* stroke 3 of the 100 box at 60 px */
    d.opa = LV_OPA_COVER;
    for (int k = -3; k <= 3; k++) {
        float s0 = k * 150.0f - off, s1 = s0 + 70.0f;
        if (s1 <= 0 || s0 >= total) continue;
        pl_seg(layer, &d, &a, LV_MAX(0.0f, s0), LV_MIN(total, s1));
    }
}

static void pulse_cb(lv_timer_t *t)
{
    (void)t;
    if (s_go.conn_on) conn_paint();
    else pulse_paint();
}

/* the pulse runs while it shows: connecting, at rest, GO in a shown dock */
static void pulse_sync(void)
{
    go_t *g = &s_go;
    if (!g->pulse) return;
    bool run = (st_shows(UI_GO_ST_CONNECTING) || g->conn_on) && !lv_obj_is_hidden(g->dock)
               && s_go.mode != UI_GO_OFF;
    if (run == g->pulse_on) return;
    g->pulse_on = run;
    if (run) {
        lv_timer_resume(g->pulse);
        if (!g->conn_on) pulse_paint();
    } else {
        lv_timer_pause(g->pulse);
    }
}

void ui_go_set_status(ui_go_status_t st)
{
    go_t *g = &s_go;
    if (!g->dock || st == g->st) return;
    static const char *const name[] = { "connected", "connecting", "offline" };
    ESP_LOGI(TAG, "GO status %s", name[st]);  // log-ok: fixed state name, no user data
    ui_go_status_t was = g->st;
    g->st = st;
    /* Phone 19: connected after connecting, at rest in a shown dock: the
     * arrival; otherwise at once */
    g->conn_on = false;
    g->line_opa = 255;
    g->lab_scale = 256;
    g->lab_opa = 255;
    lv_obj_set_hidden(g->burst, true);
    lv_obj_set_hidden(g->flash_l, true);
    lv_obj_set_hidden(g->flash_r, true);
    if (st == UI_GO_ST_ONLINE && was == UI_GO_ST_CONNECTING && g->look == UI_GO_LOOK_REST
        && g->mode != UI_GO_OFF && !lv_obj_is_hidden(g->dock)) {
        g->conn_on = true;
        g->conn_t0 = esp_timer_get_time();
        g->lab_scale = 154;
        g->lab_opa = 0;
        ESP_LOGI(TAG, "GO connected: arrival");     // log-ok: no user data
    }
    if (st == UI_GO_ST_CONNECTING) {
        g->pulse_t0 = esp_timer_get_time();
        g->pulse_k = 0;
        lv_obj_set_style_image_opa(g->ring_l, 115, 0);
        lv_obj_set_style_image_opa(g->ring_r, 115, 0);
        lv_obj_set_style_image_opa(g->ring_mid, 115, 0);
    }
    body_paint();
    pill_geometry(g->ext, g->dir);
    glow_show(g->mode);
    glow_paint();
    go_apply();
    pulse_sync();
}

void ui_go_set_tor(bool on)
{
    go_t *g = &s_go;
    if (on == g->tor) return;
    g->tor = on;
    if (g->dock && g->st == UI_GO_ST_CONNECTING) go_apply();
}

ui_go_status_t ui_go_status(void)
{
    return s_go.st;
}

/* ---- template release 1, addendum 1: GO opens sideways ----
 * The first 6 u of travel decide the side and count as zero; the
 * extension is min(1.25 x travel, 104 u), with a rubber band past 70 u of
 * travel (70 + (travel - 70)^0.6); past 70 u GO is armed and a release
 * opens the scanner (right) or the one-time link (left). Only the side GO
 * opens into clears: its chevrons fade over the first 36 u of travel and
 * its handle slides out by up to 60 u. After the release the extension
 * springs back (stiffness 320, damping ratio 0.72), never past the circle.
 * One update per display frame: the finger's (PRESSING) or the spring's
 * (a timer at the frame period); nothing is laid out or measured then. */
#define OPEN_DEAD   6.0f
#define OPEN_ARM    70.0f
#define CHEV_CLEAR  36.0f
#define HANDLE_OUT  60.0f
#define GO_EXT_MAX    104.0f

static float open_len_of(float travel)
{
    float t = travel <= OPEN_ARM ? travel : OPEN_ARM + powf(travel - OPEN_ARM, 0.6f);
    float l = 1.25f * t;
    return l > GO_EXT_MAX ? GO_EXT_MAX : l;
}

static void open_draw(void)
{
    go_t *g = &s_go;
    if (!g->dock) return;
    ui_go_open_set(g->open_dir, g->open_len, g->armed, g->scale);
    bool open = ui_go_open_shown();
    /* the pill's own body and glow give way to the drawn shape (and the
     * pill's scaled picture follows) */
    if (lv_obj_is_hidden(g->lbox) != open) {
        lv_obj_set_hidden(g->lbox, open);
        lv_obj_set_hidden(g->rbox, open);
        press_mark();
    }
    float tr = g->dragging ? g->travel : g->open_len / 1.25f;
    int side = g->open_dir > 0 ? 1 : 0;
    g->chev_side[side] = open || g->dragging ? (int32_t)lroundf(255 * (1 - fminf(1, tr / CHEV_CLEAR))) : 255;
    g->chev_side[1 - side] = 255;
    chev_paint();
    ui_dockbar_go_push(g->open_dir, (int32_t)lroundf(HANDLE_OUT * g->open_len / GO_EXT_MAX));
}

static void open_every(bool on)
{
    go_t *g = &s_go;
    if (on == g->open_every) return;
    g->open_every = on;
    ui_nav_every_frame(on);
    if (on) {
        g->open_f0 = ui_fps_frames();
        g->open_t0 = esp_timer_get_time();
    } else {
        int64_t ms = (esp_timer_get_time() - g->open_t0) / 1000;
        uint32_t f = ui_fps_frames() - g->open_f0;
        ESP_LOGI(TAG, "GO open: %lu frames in %lld ms (%lld fps)", (unsigned long)f, (long long)ms,
                 ms > 0 ? (long long)f * 1000 / ms : 0);  // log-ok: frame counts
    }
}

static void open_spring_cb(lv_timer_t *t)
{
    go_t *g = &s_go;
    int64_t now = esp_timer_get_time();
    float dt = fminf(0.032f, (now - g->open_last) / 1e6f);
    g->open_last = now;
    const float k = 320, c = 2 * 0.72f * sqrtf(320);
    for (int i = 0; i < 4; i++) {
        float h = dt / 4;
        g->open_v += (-k * g->open_len - c * g->open_v) * h;
        g->open_len += g->open_v * h;
        if (g->open_len <= 0) {
            g->open_len = 0;
            g->open_v = 0;
            break;
        }
    }
    if (g->open_len <= 0.25f) {
        g->open_len = 0;
        g->open_v = 0;
        lv_timer_pause(t);
        open_draw();
        if (!g->dragging) open_every(false);
        return;
    }
    open_draw();
}

static void open_stop(void)
{
    go_t *g = &s_go;
    if (g->open_spring) lv_timer_pause(g->open_spring);
    g->open_v = 0;
}

/* ---- the gesture ---- */

static void fire(ui_go_gesture_t gesture, int x, int y)
{
    /* the Dock open: GO is faded out and does nothing */
    if (ui_dockbar_open()) return;
    static const char *const name[] = { "tap", "down", "left", "right", "double tap", "hold" };
    ESP_LOGI(TAG, "GO %s", name[gesture]);  // log-ok: fixed gesture name, no user data
    /* the double tap follows a tap whose transition still runs */
    if (s_go.cb && (gesture == UI_GO_DOUBLE || !ui_nav_busy())) s_go.cb(gesture, x, y);
}

/* how long a press is held until it is UI_GO_HOLD; 0: no hold here */
static uint32_t hold_ms(void)
{
    if (s_go.mode == UI_GO_CHAT) return HOLD_MS;
    ui_page_t *top = ui_nav_top();
    return s_go.mode == UI_GO_HOME && top && top->def->go_hold ? HOLD_PAGE_MS : 0;
}

static void btn_event(lv_event_t *e)
{
    go_t *g = &s_go;
    lv_event_code_t code = lv_event_get_code(e);
    lv_indev_t *indev = lv_indev_active();
    lv_point_t p = {0};
    if (indev) lv_indev_get_point(indev, &p);

    if (code == LV_EVENT_PRESSED) {
        lv_anim_delete(&g->ext, ext_exec);
        lv_anim_delete(&g->fx, fx_exec);
        g->start = p;
        g->pressed = true;
        g->dragging = false;
        g->axis = 0;
        g->ext = 0;
        g->dx = g->dy = 0;
        g->held = false;
        go_apply();
        scale_to(rest_scale() * 92 / 100);      /* 0.92 (template release 1) */
        uint32_t hold = hold_ms();
        if (hold) {
            lv_timer_set_period(g->hold_wait, ui_ms(hold));
            lv_timer_reset(g->hold_wait);
            lv_timer_resume(g->hold_wait);
        }
    } else if (code == LV_EVENT_PRESSING) {
        if (!g->pressed || g->held || (s_go.mode != UI_GO_HOME && s_go.mode != UI_GO_CHAT)) return;
        int32_t dx = p.x - g->start.x, dy = p.y - g->start.y;
        if (!g->axis) {
            if (LV_MAX(abs(dx), abs(dy)) < DRAG_MIN) return;
            g->axis = abs(dx) > abs(dy) ? 'x' : 'y';
            g->dragging = true;
            lv_timer_pause(g->hold_wait);
            if (g->axis == 'x') {
                /* template release 1: GO keeps its press scale (0.92) while it opens */
                open_stop();
                open_every(true);
            } else {
                scale_to(rest_scale());
                chev_fade(false);
            }
        }
        if (g->axis == 'y') {
            g->dy = LV_MAX(0, dy);
            g->dx = 0;
            g->ext = 0;
        } else {
            /* template release 1: GO opens; it never moves */
            g->dx = dx;
            g->dy = 0;
            g->dir = dx < 0 ? -1 : 1;
            g->ext = 0;
            g->travel = fmaxf(0, (float)abs(dx) - OPEN_DEAD);
            if (g->travel > 0) g->open_dir = g->dir;
            g->open_len = open_len_of(g->travel);
            g->armed = g->travel > OPEN_ARM;
            open_draw();
        }
        go_apply();
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        bool was_drag = g->dragging;
        char axis = g->axis;
        int32_t dx = g->dx, dy = g->dy;
        bool held = g->held;
        bool armed = g->armed;
        g->pressed = false;
        g->held = false;
        lv_timer_pause(g->hold_wait);
        if (was_drag && axis == 'x') ui_go_open_released();
        scale_to(rest_scale());
        if (was_drag) {
            snap_back();
            g->dragging = false;
            if (axis == 'x') {
                /* the rim back to rest; the extension springs back */
                g->armed = false;
                g->open_v = 0;
                g->open_last = esp_timer_get_time();
                if (g->open_len > 0) {
                    /* Phone 23: the spring's first frame period at once, so
                     * the next frame LVGL draws already shows it move (it
                     * waited for the spring's timer, over 20 ms) */
                    g->open_last -= 16667;
                    lv_timer_resume(g->open_spring);
                    open_spring_cb(g->open_spring);
                } else {
                    open_every(false);
                    open_draw();
                }
            } else if (chev_wanted()) {
                chev_fade(true);
            }
        }
        if (code == LV_EVENT_PRESS_LOST || held) return;
        if (was_drag) {
            if (axis == 'y' && dy > DOWN_FIRE) fire(UI_GO_DOWN, UI_GO_CX, UI_GO_CY);
            /* template release 1: the page opens as a circle from GO */
            else if (axis == 'x' && armed && dx > 0) fire(UI_GO_RIGHT, UI_GO_CX, UI_GO_CY);
            else if (axis == 'x' && armed && dx < 0) fire(UI_GO_LEFT, UI_GO_CX, UI_GO_CY);
            return;
        }
        /* a second tap within 280 ms is the double tap: it locks at once.
         * A tap waits those 280 ms first (Phone 15c, Sascha: the first tap
         * of a double tap opened the menu, which moved before the lock) */
        int64_t now = esp_timer_get_time();
        if (g->last_tap && now - g->last_tap < (int64_t)ui_ms(DOUBLE_MS) * 1000) {
            g->last_tap = 0;
            lv_timer_pause(g->tap_wait);
            fire(UI_GO_DOUBLE, UI_GO_CX, UI_GO_CY);
            return;
        }
        g->last_tap = now;
        lv_timer_set_period(g->tap_wait, ui_ms(DOUBLE_MS));
        lv_timer_reset(g->tap_wait);
        lv_timer_resume(g->tap_wait);
    }
}

static void hold_wait_cb(lv_timer_t *t)
{
    go_t *g = &s_go;
    lv_timer_pause(t);
    if (!g->pressed || g->dragging || !hold_ms()) return;
    g->held = true;
    /* a tap before this press is not the first of a double tap */
    g->last_tap = 0;
    lv_timer_pause(g->tap_wait);
    scale_to(rest_scale());
    fire(UI_GO_HOLD, UI_GO_CX, UI_GO_CY);
}

static void tap_wait_cb(lv_timer_t *t)
{
    lv_timer_pause(t);
    if (!s_go.last_tap) return;
    s_go.last_tap = 0;
    fire(UI_GO_TAP, UI_GO_CX, UI_GO_CY);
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
    press_mark();
}

static void sheen_done(lv_anim_t *a)
{
    lv_obj_t *s = a->var;
    lv_obj_set_hidden(s, true);
    press_mark();
}

static int32_t path_sheen(const lv_anim_t *a)
{
    /* cubic-bezier(.65,0,.35,1) */
    int32_t t = a->duration ? (int32_t)((int64_t)a->act_time * 1024 / a->duration) : 1024;
    int32_t p = ui_bezier(t, 0.65f, 0.0f, 0.35f, 1.0f);
    return a->start_value + (int32_t)(((int64_t)(a->end_value - a->start_value) * p) >> 10);
}

void ui_go_sheen(void)
{
    go_t *g = &s_go;
    if (!g->pill || g->sheen) return;
    lv_obj_t *s = lv_image_create(g->pill);
    lv_image_set_src(s, &ui_img_sheen);
    lv_image_set_pivot(s, ui_img_sheen.header.w / 2, ui_img_sheen.header.h / 2);
    lv_obj_set_style_image_opa(s, LV_OPA_TRANSP, 0);
    lv_obj_set_clickable(s, false);
    g->sheen = s;
    go_apply();
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, s);
    lv_anim_set_values(&a, 0, 1024);
    lv_anim_set_delay(&a, ui_ms(900));
    lv_anim_set_duration(&a, ui_ms(2400));
    lv_anim_set_exec_cb(&a, sheen_exec);
    lv_anim_set_path_cb(&a, path_sheen);
    lv_anim_set_completed_cb(&a, sheen_done);
    lv_anim_start(&a);
}

/* ---- setup ---- */

static lv_obj_t *img(lv_obj_t *parent, const lv_image_dsc_t *src)
{
    lv_obj_t *i = lv_image_create(parent);
    lv_image_set_src(i, src);
    lv_obj_set_clickable(i, false);
    return i;
}

/* an A8 glow, drawn gold */
static lv_obj_t *glow_img(lv_obj_t *parent, const lv_image_dsc_t *src)
{
    lv_obj_t *i = img(parent, src);
    lv_obj_set_style_image_recolor(i, UI_COL(UI_C_ACC), 0);
    lv_obj_set_style_image_recolor_opa(i, LV_OPA_COVER, 0);
    return i;
}

static lv_obj_t *clip_box(lv_obj_t *parent)
{
    lv_obj_t *b = ui_box(parent);
    lv_obj_set_clickable(b, false);
    return b;
}

void ui_go_init(lv_obj_t *screen, ui_go_cb_t cb)
{
    go_t *g = &s_go;
    if (g->dock) return;
    g->cb = cb;
    g->scale = 256;
    g->tap_wait = lv_timer_create(tap_wait_cb, DOUBLE_MS, NULL);
    lv_timer_pause(g->tap_wait);
    g->hold_wait = lv_timer_create(hold_wait_cb, HOLD_MS, NULL);
    lv_timer_pause(g->hold_wait);

    lv_obj_t *dock = ui_box(screen);
    lv_obj_set_clickable(dock, true);      /* touches on the dock stay there */
    ui_overflow(dock, 64);           /* the GO glow, also while dragged */
    lv_obj_set_size(dock, UI_W, UI_DOCK_H);
    lv_obj_set_pos(dock, 0, UI_H - UI_DOCK_H);
    /* Phone 33: its plain ground, also without a background (ui_bg_kinds.h) */
    lv_obj_set_style_bg_color(dock, UI_COL(UI_BG_DOCK_GROUND), 0);
    lv_obj_set_style_bg_opa(dock, LV_OPA_COVER, 0);
    lv_obj_set_style_border_side(dock, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_border_width(dock, 1, 0);
    lv_obj_set_style_border_color(dock, UI_COL(UI_C_LINE), 0);
    g->dock = dock;
    ui_statusbar_init(screen, dock);    /* Phone 19: behind the dock */
    /* Phone 19: GO and its chevrons in one layer, which the Dock's slide
     * moves with parallax and fades (ui_dockbar.c) */
    lv_obj_t *midl = ui_box(dock);
    lv_obj_set_size(midl, UI_W, UI_DOCK_H);
    ui_overflow(midl, 64);
    g->midl = midl;

    /* chevrons: 10 x 18, 2 px apart, 10 px from the button, bottom 41 px;
     * .2 .45 .8 with the brightest next to the button */
    for (int i = 0; i < 3; i++) {
        g->chev[i] = img(midl, &ui_img_go_chev_l);
        lv_obj_set_pos(g->chev[i], GO_HOME_X - 10 - 34 + i * 12 - CHEV_M, CHEV_Y - CHEV_M);
        g->chev[3 + i] = img(midl, &ui_img_go_chev_r);
        lv_obj_set_pos(g->chev[3 + i], GO_HOME_X + GO_D + 10 + i * 12 - CHEV_M, CHEV_Y - CHEV_M);
    }

    /* template release 1: GO open sideways, drawn under the pill */
    ui_go_open_init(midl, GO_HOME_X, GO_TOP);
    g->chev_side[0] = g->chev_side[1] = 255;
    g->open_dir = 1;
    g->open_spring = lv_timer_create(open_spring_cb, 16, NULL);
    lv_timer_pause(g->open_spring);

    /* the button: the pill with its parts; the glow spills over the dock */
    lv_obj_t *pill = ui_box(midl);
    g->pill = pill;
    lv_obj_set_clickable(pill, true);
    ui_overflow(pill, BODY_M + 8);
    lv_obj_set_press_lock(pill, true);
    lv_obj_set_gesture_bubble(pill, false);
    lv_obj_set_scroll_chain(pill, false);
    lv_obj_set_ext_click_area(pill, 10);
    /* the glow below the body */
    g->lbox = clip_box(pill);
    g->rbox = clip_box(pill);
    g->glow_l = glow_img(g->lbox, s_glow[0][0]);
    g->glow_r = glow_img(g->rbox, s_glow[0][2]);
    g->glow_mid = glow_img(pill, s_glow[0][1]);
    /* Phone 19: the flash of the rim glow when GO connects */
    g->flash_l = glow_img(g->lbox, &ui_img_go_flash_l);
    g->flash_r = glow_img(g->rbox, &ui_img_go_flash_r);
    lv_obj_set_hidden(g->flash_l, true);
    lv_obj_set_hidden(g->flash_r, true);
    lv_image_set_inner_align(g->glow_mid, LV_IMAGE_ALIGN_TILE);
    memcpy(g->glow_src, s_glow[0], sizeof(g->glow_src));
    g->cap_l = img(g->lbox, &ui_img_go_cap_l);
    g->cap_r = img(g->rbox, &ui_img_go_cap_r);
    g->mid = img(pill, &ui_img_go_mid);
    lv_image_set_inner_align(g->mid, LV_IMAGE_ALIGN_TILE);
    /* Phone 17b: the rim alone (A8, drawn in the accent), over the disc
     * while GO connects */
    g->ring_l = glow_img(g->lbox, &ui_img_go_ring_l);
    g->ring_r = glow_img(g->rbox, &ui_img_go_ring_r);
    g->ring_mid = glow_img(pill, &ui_img_go_ring_mid);
    lv_image_set_inner_align(g->ring_mid, LV_IMAGE_ALIGN_TILE);
    lv_obj_set_hidden(g->ring_l, true);
    lv_obj_set_hidden(g->ring_r, true);
    lv_obj_set_hidden(g->ring_mid, true);
    g->label = img(pill, &ui_img_go_label_0);
    lv_image_set_pivot(g->label, 40, 32);
    g->line = ui_box(pill);
    lv_obj_set_size(g->line, LINE_BOX, LINE_BOX);
    ui_overflow(g->line, 8);
    lv_obj_add_event_cb(g->line, line_draw, LV_EVENT_DRAW_MAIN, NULL);
    lv_obj_set_hidden(g->line, true);
    g->globe = ui_globe_create(pill);
    g->line_opa = 255;
    g->lab_scale = 256;
    g->lab_opa = 255;
    g->burst = ui_box(pill);
    lv_obj_set_style_radius(g->burst, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(g->burst, 3, 0);
    lv_obj_set_style_border_color(g->burst, lv_color_hex(0xFFF3C4), 0);
    lv_obj_set_style_border_opa(g->burst, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_opa(g->burst, LV_OPA_TRANSP, 0);
    lv_obj_set_size(g->burst, GO_D, GO_D);
    lv_obj_set_hidden(g->burst, true);
    g->pulse = lv_timer_create(pulse_cb, PULSE_FPS_MS, NULL);
    lv_timer_pause(g->pulse);
    bool de = ui_lang() == UI_LANG_DE;
    g->rclip = clip_box(pill);
    g->rimg = img(g->rclip, de ? &ui_img_go_act_scan_de : &ui_img_go_act_scan_en);
    g->lclip = clip_box(pill);
    g->limg = img(g->lclip, de ? &ui_img_go_act_link_de : &ui_img_go_act_link_en);
    g->search = img(pill, &ui_img_go_search);
    lv_image_set_pivot(g->search, ui_img_go_search.header.w / 2, ui_img_go_search.header.h / 2);
    /* the pill's picture while it is scaled, above it */
    g->press = lv_image_create(dock);
    lv_obj_set_clickable(g->press, false);
    lv_obj_set_hidden(g->press, true);
    lv_obj_add_event_cb(pill, btn_event, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(pill, btn_event, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(pill, btn_event, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(pill, btn_event, LV_EVENT_PRESS_LOST, NULL);

    g->mode = UI_GO_HOME;
    ui_dockbar_init(dock, midl);
    ui_go_set_mode(UI_GO_OFF);
    ui_go_rest();
}

void ui_go_set_mode(ui_go_mode_t m)
{
    go_t *g = &s_go;
    if (!g->dock) return;
    ui_bg_kick();                       /* a page shows: its background may move */
    /* the language may have changed: the action labels follow it */
    bool de = ui_lang() == UI_LANG_DE;
    lv_image_set_src(g->rimg, de ? &ui_img_go_act_scan_de : &ui_img_go_act_scan_en);
    lv_image_set_src(g->limg, de ? &ui_img_go_act_link_de : &ui_img_go_act_link_en);
    press_mark();
    glow_show(m);
    if (m == g->mode) {
        pulse_sync();
        return;
    }
    ui_go_mode_t was = g->mode;
    g->mode = m;
    lv_obj_set_hidden(g->dock, m == UI_GO_OFF);
    ui_dockbar_mode(m);
    if (m == UI_GO_OFF || was == UI_GO_OFF) {
        /* the dock appears or goes: no fade */
        lv_anim_delete(&g->chev_opa, chev_exec);
        g->chev_opa = chev_wanted() ? 255 : 0;
        chev_paint();
    } else {
        chev_fade(chev_wanted());
    }
    pulse_sync();
    ui_go_status_bar_sync();
}

ui_go_mode_t ui_go_mode(void)
{
    return s_go.mode;
}

lv_obj_t *ui_go_dock(void)
{
    return s_go.dock;
}

void ui_go_front(void)
{
    if (s_go.dock) ui_statusbar_front();
}

void ui_go_accent(void)
{
    go_t *g = &s_go;
    if (!g->dock) return;
    lv_obj_t *glows[] = { g->glow_l, g->glow_r, g->glow_mid, g->ring_l, g->ring_r, g->ring_mid };
    for (size_t i = 0; i < sizeof(glows) / sizeof(glows[0]); i++) {
        if (glows[i]) lv_obj_set_style_image_recolor(glows[i], UI_COL(UI_C_ACC), 0);
    }
    ui_go_handles_sync();           /* Phone 19: the handles' edges */
    lv_obj_invalidate(g->dock);
}
