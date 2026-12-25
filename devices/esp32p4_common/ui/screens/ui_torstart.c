/**
 * SimpleGo - ui_torstart.c
 * Phone 19d: the locked Tor start screen (Tor-Overture-01.html, Sascha's
 * Overture v1). While the transport is Tor and Tor is not ready, this one
 * page shows instead of the chats and nothing else opens: no chat list,
 * no conversation, no settings. GO keeps its double tap (the lock) and the
 * Dock its handles (Standby, Deactivated, Mute); every other gesture and
 * every push to another page is refused (ui_torstart_locked).
 *
 * The look, 480 x 800 with the Dock below (the SVG's 480 x 696 is the
 * screen from the top):
 *   - "Tor only · 0 leaks", Inter 500 14, #EACB6B, baseline 56; only while
 *     Tor reports TOR_STRICT and all three leak counters at zero;
 *   - "Estimated remaining", Inter 400 16, #9C9CA3, baseline 218, then the
 *     countdown, Space Grotesk 400 100, tabular figures (one cell per
 *     digit), baseline 314; without an estimate (the status interface v1
 *     has none) "Elapsed" and the elapsed time instead, and no bottom line;
 *     once the phase's estimate is used up (Tor holds it at a floor or at
 *     zero) "Taking a little longer" alone, until the next estimate;
 *   - the light plane: a violet (#7D4698) glow from below in x 22..458,
 *     y 78..380 under a horizontal mask (0, .52, 1, .52, 0), a thin edge
 *     at y 378 that opens from the centre (scale .07 to 1), a gold
 *     (#D4AF37) glow, edge and reflection that take over as the network
 *     phase advances, fully gold when Tor is ready;
 *   - the phase heading (Inter 500 29, baseline 467) and one line (Inter
 *     400 17, #9C9CA3, baseline 504), cross-fading per step; the heading
 *     turns #EACB6B at the end;
 *   - "mm:ss elapsed", Inter 400 14, #9C9CA3, baseline 642.
 * The timing of the first seconds is the Overture's (smootherstep): the
 * light from 0.12 to 1.35 s, its edge opens until 2.1 s, the policy line
 * 0.65 to 1.65 s, the readout 1.15 to 2.35 s, the first step from 1.7 s.
 * Every step of the status interface (PUBLIC class) is shown in the order
 * it arrives, at least STEP_MIN_MS once it is in; "Time confirmed" comes
 * after the clock. When the READY step is in, the plane turns gold, GO
 * plays its connected arrival, and after FINAL_MS the chats come in with
 * the normal push (ui_torstart_done). Reduced motion: no fades, every
 * state switches at once.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_screens.h"
#include "ui_nav.h"
#include "widgets/ui_emoji.h"
#include "widgets/ui_bcache.h"
#include "p4_tor.h"
#include "simplego_core.h"
#include "p4_files.h"
#include "p4_memwatch.h"
#include "widgets/ui_statusbar.h"
#include "ui_dock.h"
#include "misc/cache/instance/lv_image_cache.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_cache.h"
#include "driver/ppa.h"

static const char *TAG = "UI_TOR";

#define C_BG        0x0A0A0B
#define C_TEXT      0xF2F2F2
#define C_DIM       0x9C9CA3
#define C_POLICY    0xEACB6B
#define C_VIOLET    0x7D4698
#define C_GOLD      0xD4AF37

/* the light plane */
#define GLOW_X      22
#define GLOW_Y      78
#define GLOW_W      436
#define GLOW_H      302
#define EDGE_X      30
#define EDGE_Y      378
#define EDGE_W      420
#define EDGE_H      3           /* 2.5 px: the third row at half */
#define REF_CX      240
#define REF_CY      385
#define REF_RX      172
#define REF_RY      15

/* baselines */
#define Y_POLICY    56
#define Y_REMAIN    218
#define Y_DIGITS    314
#define Y_HEAD      467
#define Y_EXPLAIN   504
#define Y_ELAPSED   642

/* addendum 1: Cancel below the line, above "elapsed" (a text button, 48
 * px high); after STUCK_US without a new step two plates above it (58 px,
 * 8 apart), Cancel below them and "elapsed" hidden meanwhile. All of it ends
 * where the status line begins (it lies over the 36 px above the Dock), so
 * the step's two lines move up by STUCK_UP */
#define CANCEL_W    220
#define CANCEL_H    48
#define CANCEL_Y    548
#define PLATE_Y     500
#define PLATE_H     58
#define PLATE_GAP   8
#define STUCK_UP    20
#define CANCEL_Y_STUCK (PLATE_Y + 2 * PLATE_H + PLATE_GAP)
#define STUCK_US    (180LL * 1000 * 1000)
/* Phone 19z2: Tor's estimate falls by one every second until it reaches the
 * phase's floor; unchanged for this long, it is used up */
#define LONGER_US   (2500LL * 1000)

#define STEP_MIN_MS 600         /* a step stays at least this long once in */
#define STEP_IN_MS  620         /* the Overture: 1.7 to 2.3 s, 3.65 to 4.28 s */
#define STEP_OUT_MS 400         /* 3.15 to 3.65 s, 5.65 to 6 s */
#define NET_MS      950         /* the network's colour change: 3.0 to 3.95 s */
#define CLOCK_MS    700         /* the clock's glow: 4.0 to 4.7 s */
#define TRUST_MS    850         /* gold: 6.0 to 6.85 s */
#define FINAL_MS    2200        /* the gold end, GO's arrival after it, then the chats */
#define QMAX        16
#define TICK_MS     16

typedef struct {
    lv_obj_t *glow[2], *ref, *vedge, *gedge;
    lv_obj_t *policy, *remain, *digits, *dig[5], *head, *expl, *elapsed;
    lv_obj_t *cancel, *keep, *netset;   /* addendum 1 */
    lv_timer_t *timer;
} tor_ctx_t;

/* a step: the strings it shows */
typedef struct {
    ui_str_t h, e;
    uint8_t phase;              /* sg_tor_phase_t, 0xFE: "time confirmed" */
    float net;                  /* how far the network phase is (0..1) */
} step_t;

#define PH_CLOCK_OK 0xFE

/* the screen's state outlives a rebuild (a language change) */
static struct {
    bool on;                    /* the start screen is the UI */
    bool locked;
    int64_t t0;                 /* the screen came (the elapsed time) */
    int64_t ov0;                /* the page is shown (after the unlock's push): the
                                 * Overture's timeline starts (0: not yet) */
    bool go_on;                 /* GO's arrival played */
    uint8_t last_phase;
    step_t q[QMAX];
    int qn;
    step_t cur;
    bool have_cur;
    int64_t cur_in;             /* the current step started to come in */
    int64_t cur_out;            /* it started to go (0: not going) */
    float net_from, net_to;
    int64_t net_t0;
    int64_t clock_t0, clock_end;
    int64_t trust_t0;           /* READY came in (0: not yet) */
    bool done;
    bool finishing;             /* the chats are asked for */
    bool cancelled;             /* addendum 1: Cancel: the chats, offline */
    bool chats_asked;           /* Phone 19i: the core loads the chat state */
    int64_t chats_t0;
    int64_t last_step;          /* the last new phase came (the 3 minutes) */
    bool stuck;                 /* the two buttons show */
    bool reduced;
    /* frame counts for the log (test builds) */
    uint32_t f0;
    int64_t ft0;
    int fwin;                   /* 0 none, 1 the opening, 2 the gold */
    int last_sec;
    int32_t last_rem;
    uint8_t eta_phase;          /* the estimate's phase and value ... */
    int32_t eta_val;
    int64_t eta_t0;             /* ... and since when they are these */
    bool longer;                /* "Taking a little longer" instead of the countdown */
    bool every;                 /* ui_nav_every_frame taken: frames at the vsync */
} s_t = { .last_sec = -1 };

/* the images of the plane (PSRAM, made once per build) */
/* One glow image for both colours: drawing the violet and the gold glow
 * as two layers held a frame at 31 ms on the gold end (32 fps). The gold
 * glow's profile is the violet one's at about .54 (.39 against .72 at the
 * bottom), so one mask in the mixed colour draws both: opacity av + ag,
 * colour (av V + ag G) / (av + ag). */
#define GOLD_K      .54f
static uint8_t *s_px_v, *s_px_ref, *s_px_ev, *s_px_eg;
static lv_image_dsc_t s_im_v, s_im_ref, s_im_ev, s_im_eg;
/* the glow as two halves (left, right) of the same pixels: LVGL's two
 * draw threads blend one each (one image is one draw task, one thread) */
static lv_image_dsc_t s_im_half[2];

/* The glow composed by the P4's PPA (blend engine): a solid RGB888 copy
 * of the glow over the background (s_px_c), made again only when its
 * colour or opacity changes (a fill, then the A8 mask blended in the
 * mixed colour at the opacity), which LVGL then copies like any opaque
 * image, in two halves. The software blend of the A8 mask held a frame
 * at 15 to 19 ms (52 fps opening, 46 fps on the gold end). Without the
 * PPA the A8 halves are drawn by LVGL as before. */
#define C_STRIDE    (GLOW_W * 3)
#define C_SIZE      (((size_t)C_STRIDE * GLOW_H + 127) & ~(size_t)127)
static uint8_t *s_px_c;
static lv_image_dsc_t s_im_chalf[2];
static ppa_client_handle_t s_ppa_fill, s_ppa_blend;
static uint32_t s_c_rgb = 0xFFFFFFFF;  /* what s_px_c shows now */
static uint8_t s_c_a = 0xFF;

/* ======================================================================
 * curves
 * ====================================================================*/

static float clamp01(float x)
{
    return x < 0 ? 0 : x > 1 ? 1 : x;
}

/* the Overture's ease: smootherstep */
static float ease(float x)
{
    x = clamp01(x);
    return x * x * x * (x * (x * 6 - 15) + 10);
}

static float ramp_ms(int64_t now, int64_t from, int ms)
{
    if (!from) return 0;
    if (s_t.reduced) return now >= from ? 1 : 0;
    return ease((float)(now - from) / (1000.0f * ms));
}

/* t in s since the screen came */
static float ramp_s(float t, float a, float b)
{
    if (s_t.reduced) return t >= a ? 1 : 0;
    return ease((t - a) / (b - a));
}

static float mixf(float a, float b, float q)
{
    return a + (b - a) * q;
}

/* ======================================================================
 * the plane's images
 * ====================================================================*/

typedef struct {
    float at, v;
} stop_t;

static float stops(const stop_t *s, int n, float x)
{
    if (x <= s[0].at) return s[0].v;
    for (int i = 1; i < n; i++) {
        if (x <= s[i].at) return mixf(s[i - 1].v, s[i].v, (x - s[i - 1].at) / (s[i].at - s[i - 1].at));
    }
    return s[n - 1].v;
}

static void dsc_init(lv_image_dsc_t *d, uint8_t *px, int w, int h, lv_color_format_t cf, int bpp)
{
    memset(d, 0, sizeof(*d));
    d->header.magic = LV_IMAGE_HEADER_MAGIC;
    d->header.cf = cf;
    d->header.w = w;
    d->header.h = h;
    d->header.stride = w * bpp;
    d->data_size = (uint32_t)(w * h * bpp);
    d->data = px;
}

/* the glow: the vertical gradient times the horizontal mask, as alpha */
static uint8_t *glow_make(const stop_t *v, int nv, lv_image_dsc_t *d)
{
    static const stop_t mask[] = { { 0, 0 }, { .2f, .52f }, { .5f, 1 }, { .8f, .52f }, { 1, 0 } };
    /* GLOW_W / 2 more: the right half's view (stride GLOW_W) ends there */
    uint8_t *px = heap_caps_calloc(1, GLOW_W * GLOW_H + GLOW_W / 2, MALLOC_CAP_SPIRAM);
    if (!px) return NULL;
    float hx[GLOW_W];
    for (int x = 0; x < GLOW_W; x++) hx[x] = stops(mask, 5, (x + .5f) / GLOW_W);
    for (int y = 0; y < GLOW_H; y++) {
        float a = stops(v, nv, (y + .5f) / GLOW_H) * 255.0f;
        uint8_t *row = px + y * GLOW_W;
        for (int x = 0; x < GLOW_W; x++) row[x] = (uint8_t)lrintf(a * hx[x]);
    }
    dsc_init(d, px, GLOW_W, GLOW_H, LV_COLOR_FORMAT_A8, 1);
    return px;
}

/* the edge: a horizontal colour and alpha gradient, ARGB8888 */
static uint8_t *edge_make(uint32_t c_end, uint32_t c_mid18, uint32_t c_mid, lv_image_dsc_t *d)
{
    uint8_t *px = heap_caps_malloc(EDGE_W * EDGE_H * 4, MALLOC_CAP_SPIRAM);
    if (!px) return NULL;
    static const stop_t a[] = { { 0, 0 }, { .18f, .6f }, { .5f, 1 }, { .82f, .6f }, { 1, 0 } };
    for (int x = 0; x < EDGE_W; x++) {
        float f = (x + .5f) / EDGE_W;
        float g = f > .5f ? 1 - f : f;          /* symmetric */
        uint32_t c0 = g < .18f ? c_end : c_mid18, c1 = g < .18f ? c_mid18 : c_mid;
        float q = g < .18f ? g / .18f : (g - .18f) / .32f;
        uint8_t r = (uint8_t)lrintf(mixf((c0 >> 16) & 0xFF, (c1 >> 16) & 0xFF, q));
        uint8_t gg = (uint8_t)lrintf(mixf((c0 >> 8) & 0xFF, (c1 >> 8) & 0xFF, q));
        uint8_t b = (uint8_t)lrintf(mixf(c0 & 0xFF, c1 & 0xFF, q));
        float al = stops(a, 5, f) * 255.0f;
        for (int y = 0; y < EDGE_H; y++) {
            uint8_t *p = px + (y * EDGE_W + x) * 4;
            p[0] = b;
            p[1] = gg;
            p[2] = r;
            p[3] = (uint8_t)lrintf(y == EDGE_H - 1 ? al * .5f : al);
        }
    }
    dsc_init(d, px, EDGE_W, EDGE_H, LV_COLOR_FORMAT_ARGB8888, 4);
    return px;
}

/* the reflection: a radial gradient in the ellipse, .09 at the centre */
static uint8_t *ref_make(lv_image_dsc_t *d)
{
    int w = 2 * REF_RX, h = 2 * REF_RY;
    uint8_t *px = heap_caps_malloc(w * h, MALLOC_CAP_SPIRAM);
    if (!px) return NULL;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            float dx = (x + .5f - REF_RX) / REF_RX, dy = (y + .5f - REF_RY) / REF_RY;
            float r = sqrtf(dx * dx + dy * dy);
            px[y * w + x] = (uint8_t)lrintf(clamp01(1 - r) * .09f * 255.0f);
        }
    }
    dsc_init(d, px, w, h, LV_COLOR_FORMAT_A8, 1);
    return px;
}

static void images_free(void)
{
    uint8_t **all[] = { &s_px_v, &s_px_ref, &s_px_ev, &s_px_eg, &s_px_c };
    lv_image_dsc_t *dsc[] = { &s_im_v, &s_im_ref, &s_im_ev, &s_im_eg, &s_im_chalf[0] };
    if (s_px_v) {
        lv_image_cache_drop(&s_im_half[0]);
        lv_image_cache_drop(&s_im_half[1]);
    }
    if (s_px_c) lv_image_cache_drop(&s_im_chalf[1]);
    s_c_rgb = 0xFFFFFFFF;
    s_c_a = 0xFF;
    for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); i++) {
        if (*all[i]) lv_image_cache_drop(dsc[i]);
        heap_caps_free(*all[i]);
        *all[i] = NULL;
    }
}

static bool images_make(void)
{
    if (s_px_v) return true;
    static const stop_t vv[] = { { 0, 0 }, { .52f, .085f }, { .88f, .27f }, { 1, .72f } };
    int64_t t = esp_timer_get_time();
    s_px_v = glow_make(vv, 4, &s_im_v);
    s_px_ref = ref_make(&s_im_ref);
    s_px_ev = edge_make(0x7D4698, 0x7D4698, 0xC9A5DF, &s_im_ev);
    s_px_eg = edge_make(0xD4AF37, 0xB8952A, 0xFFF3C4, &s_im_eg);
    if (!s_px_v || !s_px_ref || !s_px_ev || !s_px_eg) {
        ESP_LOGE(TAG, "no memory for the light plane");
        images_free();
        return false;
    }
    for (int i = 0; i < 2; i++) {
        s_im_half[i] = s_im_v;
        s_im_half[i].header.w = GLOW_W / 2;
        s_im_half[i].header.stride = GLOW_W;
        s_im_half[i].data = s_px_v + i * (GLOW_W / 2);
        /* LVGL wants stride x h bytes behind data */
        s_im_half[i].data_size = (uint32_t)(GLOW_W * GLOW_H);
    }
    esp_cache_msync(s_px_v, ((size_t)GLOW_W * GLOW_H + 127) & ~(size_t)127,
                    ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
    if (!s_ppa_fill) {
        ppa_client_config_t f = { .oper_type = PPA_OPERATION_FILL, .max_pending_trans_num = 1 };
        if (ppa_register_client(&f, &s_ppa_fill) != ESP_OK) s_ppa_fill = NULL;
    }
    if (!s_ppa_blend) {
        ppa_client_config_t b = { .oper_type = PPA_OPERATION_BLEND, .max_pending_trans_num = 1 };
        if (ppa_register_client(&b, &s_ppa_blend) != ESP_OK) s_ppa_blend = NULL;
    }
    if (s_ppa_fill && s_ppa_blend) s_px_c = heap_caps_aligned_calloc(128, 1, C_SIZE, MALLOC_CAP_SPIRAM);
    if (s_px_c) {
        for (int i = 0; i < 2; i++) {
            dsc_init(&s_im_chalf[i], s_px_c + i * (GLOW_W / 2) * 3, GLOW_W / 2, GLOW_H, LV_COLOR_FORMAT_RGB888, 3);
            s_im_chalf[i].header.stride = C_STRIDE;
            s_im_chalf[i].data_size = (uint32_t)(C_STRIDE * GLOW_H);
        }
    } else {
        ESP_LOGW(TAG, "no PPA for the glow: drawn by LVGL");
    }
    ESP_LOGI(TAG, "light plane made in %lld ms (%u KB)", (long long)((esp_timer_get_time() - t) / 1000),
             (unsigned)((GLOW_W * GLOW_H + 4 * REF_RX * REF_RY + 2 * EDGE_W * EDGE_H * 4) / 1024));
    return true;
}

/* ======================================================================
 * the steps
 * ====================================================================*/

/* how far the network phase is when a step comes in (the plane's gold) */
static float phase_net(uint8_t ph)
{
    switch (ph) {
    case SG_TOR_PHASE_CLOCK: return .30f;
    case PH_CLOCK_OK: return .40f;
    case SG_TOR_PHASE_GUARDS_CONNECT: return .45f;
    case SG_TOR_PHASE_DIR_STORED:
    case SG_TOR_PHASE_DIR_CONSENSUS: return .55f;
    case SG_TOR_PHASE_DIR_CERTS: return .65f;
    case SG_TOR_PHASE_DIR_MICRODESCS: return .75f;
    case SG_TOR_PHASE_FIRST_CIRCUIT: return .85f;
    case SG_TOR_PHASE_RELAY_CONNECT: return .95f;
    case SG_TOR_PHASE_READY: return 1;
    default: return 0;
    }
}

static step_t step_of(uint8_t ph, uint8_t blocked)
{
    step_t s = { S_TOR_H_START, S_TOR_E_START, ph, phase_net(ph) };
    switch (ph) {
    case SG_TOR_PHASE_NET_LINK: s.h = S_TOR_H_LINK; s.e = S_TOR_E_LINK; break;
    case SG_TOR_PHASE_NET_DHCP: s.h = S_TOR_H_DHCP; s.e = S_TOR_E_DHCP; break;
    case SG_TOR_PHASE_GUARDS_LOAD: s.h = S_TOR_H_LOAD; s.e = S_TOR_E_LOAD; break;
    case SG_TOR_PHASE_CLOCK: s.h = S_TOR_H_CLOCK; s.e = S_TOR_E_CLOCK; break;
    case PH_CLOCK_OK: s.h = S_TOR_H_CLOCK_OK; s.e = S_TOR_E_CLOCK_OK; break;
    case SG_TOR_PHASE_GUARDS_CONNECT: s.h = S_TOR_H_GUARDS; s.e = S_TOR_E_GUARDS; break;
    case SG_TOR_PHASE_DIR_STORED: s.h = S_TOR_H_DIR_STORED; s.e = S_TOR_E_DIR_STORED; break;
    case SG_TOR_PHASE_DIR_CONSENSUS: s.h = S_TOR_H_DIR_FETCH; s.e = S_TOR_E_DIR_FETCH; break;
    case SG_TOR_PHASE_DIR_CERTS: s.h = S_TOR_H_CERTS; s.e = S_TOR_E_CERTS; break;
    case SG_TOR_PHASE_DIR_MICRODESCS: s.h = S_TOR_H_MICRO; s.e = S_TOR_E_MICRO; break;
    case SG_TOR_PHASE_FIRST_CIRCUIT: s.h = S_TOR_H_CIRCUIT; s.e = S_TOR_E_CIRCUIT; break;
    case SG_TOR_PHASE_RELAY_CONNECT:
    case SG_TOR_PHASE_RECONNECTING: s.h = S_TOR_H_RELAY; s.e = S_TOR_E_RELAY; break;
    case SG_TOR_PHASE_READY:
    case SG_TOR_PHASE_DIR_UPDATE: s.h = S_TOR_H_READY; s.e = S_TOR_E_READY; s.phase = SG_TOR_PHASE_READY; break;
    case SG_TOR_PHASE_LINK_LOST: s.h = S_TOR_H_LOST; s.e = S_TOR_E_LOST; break;
    case SG_TOR_PHASE_BLOCKED:
        s.h = S_TOR_H_BLOCKED;
        s.e = blocked == SG_TOR_BLOCKED_CLOCK_UNTRUSTED ? S_TOR_E_BLK_CLOCK
            : blocked == SG_TOR_BLOCKED_DIR_EXPIRED ? S_TOR_E_BLK_DIR
            : blocked == SG_TOR_BLOCKED_GUARD_UNREACHABLE ? S_TOR_E_BLK_GUARD
            : blocked == SG_TOR_BLOCKED_NO_NETWORK ? S_TOR_E_BLK_NONET
            : blocked == SG_TOR_BLOCKED_MEMORY ? S_TOR_E_BLK_MEMORY : S_TOR_E_BLK_FAILED;
        break;
    default: break;                     /* OFF: Tor starting */
    }
    return s;
}

static void enqueue(step_t s)
{
    if (s_t.qn == QMAX) {
        /* a backlog: the oldest waiting step goes, the order stays */
        memmove(&s_t.q[0], &s_t.q[1], (QMAX - 1) * sizeof(step_t));
        s_t.qn--;
    }
    s_t.q[s_t.qn++] = s;
}

/* a new phase from Tor */
static void phase_seen(uint8_t ph, uint8_t blocked)
{
    if (ph == s_t.last_phase) return;
    uint8_t was = s_t.last_phase;
    s_t.last_phase = ph;
    s_t.last_step = esp_timer_get_time();
    ESP_LOGI(TAG, "step: %s", p4_tor_phase_name(ph));  // log-ok: a phase name, PUBLIC class
    if (was == SG_TOR_PHASE_CLOCK && ph != SG_TOR_PHASE_BLOCKED && ph != SG_TOR_PHASE_LINK_LOST)
        enqueue(step_of(PH_CLOCK_OK, 0));
    enqueue(step_of(ph, blocked));
}

/* ======================================================================
 * the frame
 * ====================================================================*/

static void opa(lv_obj_t *o, float v)
{
    if (!o) return;
    lv_opa_t a = (lv_opa_t)lrintf(clamp01(v) * 255.0f);
    if (lv_obj_get_style_opa(o, 0) != a) lv_obj_set_style_opa(o, a, 0);
}

static void img_opa(lv_obj_t *o, float v)
{
    if (!o) return;
    lv_opa_t a = (lv_opa_t)lrintf(clamp01(v) * 255.0f);
    if (lv_obj_get_style_image_opa(o, 0) != a) lv_obj_set_style_image_opa(o, a, 0);
    bool hide = a == 0;
    if (lv_obj_is_hidden(o) != hide) lv_obj_set_hidden(o, hide);
}

/* the PPA's glow: the background, then the mask in rgb at alpha a */
static void glow_compose(uint32_t rgb, uint8_t a)
{
    if (rgb == s_c_rgb && a == s_c_a) return;
    s_c_rgb = rgb;
    s_c_a = a;
    ppa_out_pic_blk_config_t out = {
        .buffer = s_px_c, .buffer_size = C_SIZE, .pic_w = GLOW_W, .pic_h = GLOW_H,
    };
    out.fill_cm = PPA_FILL_COLOR_MODE_RGB888;
    ppa_fill_oper_config_t f = {
        .out = out, .fill_block_w = GLOW_W, .fill_block_h = GLOW_H,
        .fill_argb_color = { .val = 0xFF000000u | C_BG },
    };
    ppa_do_fill(s_ppa_fill, &f);
    if (a) {
        out.blend_cm = PPA_BLEND_COLOR_MODE_RGB888;
        ppa_blend_oper_config_t b = {
            .in_bg = { .buffer = s_px_c, .pic_w = GLOW_W, .pic_h = GLOW_H, .block_w = GLOW_W, .block_h = GLOW_H,
                       .blend_cm = PPA_BLEND_COLOR_MODE_RGB888 },
            .bg_alpha_update_mode = PPA_ALPHA_FIX_VALUE,
            .bg_alpha_fix_val = 255,
            .in_fg = { .buffer = s_px_v, .pic_w = GLOW_W, .pic_h = GLOW_H, .block_w = GLOW_W, .block_h = GLOW_H,
                       .blend_cm = PPA_BLEND_COLOR_MODE_A8 },
            .fg_fix_rgb_val = { .r = (rgb >> 16) & 0xFF, .g = (rgb >> 8) & 0xFF, .b = rgb & 0xFF },
            .fg_alpha_update_mode = a >= 255 ? PPA_ALPHA_NO_CHANGE : PPA_ALPHA_SCALE,
            .fg_alpha_scale_ratio = (float)a / 256.0f,
            .out = out,
        };
        ppa_do_blend(s_ppa_blend, &b);
    }
    lv_image_cache_drop(&s_im_chalf[0]);
    lv_image_cache_drop(&s_im_chalf[1]);
}

/* the one glow: violet at av, gold at ag (both against the violet mask) */
static void glow_set(lv_obj_t *o, float av, float ag)
{
    if (!o) return;
    float a = av + ag;
    if (a > 1e-4f) {
        float q = ag / a;
        uint32_t c = 0;
        for (int sh = 0; sh <= 16; sh += 8) {
            float v = mixf((C_VIOLET >> sh) & 0xFF, (C_GOLD >> sh) & 0xFF, q);
            c |= (uint32_t)lrintf(v) << sh;
        }
        lv_color_t col = lv_color_hex(c);
        if (!lv_color_eq(lv_obj_get_style_image_recolor(o, 0), col)) lv_obj_set_style_image_recolor(o, col, 0);
    }
    img_opa(o, a);
}

static void mmss(int s, char *out, size_t cap)
{
    if (s < 0) s = 0;
    if (s > 99 * 60 + 59) s = 99 * 60 + 59;
    snprintf(out, cap, "%02d:%02d", s / 60, s % 60);
}

static void digits_set(tor_ctx_t *c, int s)
{
    char t[8];
    mmss(s, t, sizeof(t));
    for (int i = 0; i < 5; i++) {
        char one[2] = { t[i], 0 };
        const char *now = lv_label_get_text(c->dig[i]);
        if (strcmp(now, one) != 0) lv_label_set_text(c->dig[i], one);
    }
}

static void fps_window(int which, int64_t now)
{
    if (s_t.fwin == which) return;
    if (s_t.fwin) {
        uint32_t n = ui_fps_frames() - s_t.f0;
        int64_t ms = (now - s_t.ft0) / 1000;
        if (ms > 0) ESP_LOGI(TAG, "%s: %lu frames in %lld ms (%lld fps)", s_t.fwin == 1 ? "opening" : "gold end",
                             (unsigned long)n, (long long)ms, (long long)(n * 1000LL / ms));
        ui_fps_stop();                  /* the frame times (logged as "scroll") */
    }
    if (which) ui_fps_start();
    s_t.fwin = which;
    s_t.f0 = ui_fps_frames();
    s_t.ft0 = now;
}

/* the phase's estimate is used up: it stands at zero, or it has not changed
 * for LONGER_US. A new phase or a new value brings the countdown back. */
static bool eta_used_up(const p4_tor_view_t *v, bool est, int64_t now)
{
    if (!est || v->pub.phase == SG_TOR_PHASE_READY || v->pub.phase == SG_TOR_PHASE_DIR_UPDATE) {
        s_t.eta_t0 = 0;
        return false;
    }
    if (!s_t.eta_t0 || v->pub.phase != s_t.eta_phase || v->remaining_s != s_t.eta_val) {
        s_t.eta_phase = v->pub.phase;
        s_t.eta_val = v->remaining_s;
        s_t.eta_t0 = now;
    }
    /* Phone 19z5: only when Tor itself calls the estimate uncertain */
    return v->uncertain && (v->remaining_s == 0 || now - s_t.eta_t0 >= LONGER_US);
}

static void finish_async(void *arg);
static void tor_shown(ui_page_t *p);
static void stuck_check(tor_ctx_t *c, int64_t now);

static void frame(tor_ctx_t *c, int64_t now)
{
    if (!s_t.ov0 && now - s_t.t0 > 2000000) tor_shown(NULL);   /* never left without its start */
    float t = s_t.ov0 ? (float)(now - s_t.ov0) / 1e6f : 0;
    p4_tor_view_t v;
    bool have = p4_tor_view(&v);
    if (have) phase_seen(v.pub.phase, v.pub.blocked);

    /* the steps: in, at least STEP_MIN_MS, out, the next in */
    float first_in = 1.7f;
    if (!s_t.have_cur && s_t.qn && (s_t.reduced || t >= first_in)) {
        s_t.cur = s_t.q[0];
        memmove(&s_t.q[0], &s_t.q[1], (QMAX - 1) * sizeof(step_t));
        s_t.qn--;
        s_t.have_cur = true;
        s_t.cur_in = now;
        s_t.cur_out = 0;
        lv_label_set_text(c->head, ui_str(s_t.cur.h));
        lv_label_set_text(c->expl, ui_str(s_t.cur.e));
        if (s_t.cur.net != s_t.net_to && s_t.cur.phase != SG_TOR_PHASE_READY) {
            s_t.net_from = mixf(s_t.net_from, s_t.net_to, ramp_ms(now, s_t.net_t0, NET_MS));
            s_t.net_to = s_t.cur.net;
            s_t.net_t0 = now;
        }
        if (s_t.cur.phase == SG_TOR_PHASE_CLOCK) s_t.clock_t0 = now;
        if (s_t.clock_t0 && !s_t.clock_end && s_t.cur.phase != SG_TOR_PHASE_CLOCK) s_t.clock_end = now;
        if (s_t.cur.phase == SG_TOR_PHASE_READY && !s_t.trust_t0) {
            s_t.trust_t0 = now;
            fps_window(2, now);
        }
        lv_obj_set_style_text_color(c->head, UI_COL(s_t.cur.phase == SG_TOR_PHASE_READY ? C_POLICY : C_TEXT), 0);
    }
    int in_ms = s_t.reduced ? 0 : STEP_IN_MS, out_ms = s_t.reduced ? 0 : STEP_OUT_MS;
    float step_a = 0;
    if (s_t.have_cur) {
        int64_t shown_ms = (now - s_t.cur_in) / 1000;
        step_a = ramp_ms(now, s_t.cur_in, in_ms ? in_ms : 1);
        bool last = s_t.cur.phase == SG_TOR_PHASE_READY;
        if (!s_t.cur_out && s_t.qn && !last && shown_ms >= in_ms + STEP_MIN_MS) s_t.cur_out = now;
        if (s_t.cur_out) {
            step_a *= 1 - ramp_ms(now, s_t.cur_out, out_ms ? out_ms : 1);
            if ((now - s_t.cur_out) / 1000 >= out_ms) s_t.have_cur = false;   /* the next comes in */
        }
        if (last && shown_ms >= FINAL_MS && !s_t.done && !s_t.finishing) {
            /* after this frame: the reset deletes this page and its timer */
            s_t.finishing = true;
            lv_async_call(finish_async, NULL);
        }
    }
    opa(c->head, step_a);
    opa(c->expl, step_a);

    /* the plane */
    float reveal = ramp_s(t, .12f, 1.35f), wide = ramp_s(t, .12f, 2.1f);
    float net = mixf(s_t.net_from, s_t.net_to, ramp_ms(now, s_t.net_t0, NET_MS));
    float trust = ramp_ms(now, s_t.trust_t0, TRUST_MS);
    float clock = ramp_ms(now, s_t.clock_t0, CLOCK_MS) * (1 - ramp_ms(now, s_t.clock_end, CLOCK_MS));
    float netc = clamp01(net / .30f);         /* the Overture's "network": full at the clock */
    float later = clamp01((net - .30f) / .70f);  /* then on to gold */
    float L = reveal;
    float av = L * (mixf(1, .70f, netc) * (1 - .45f * later) + clock * .25f) * (1 - trust);
    float ag = L * fmaxf(netc * .12f + later * .45f, trust) * GOLD_K;
    if (s_px_c) {
        float a = clamp01(av + ag);
        uint32_t rgb = C_VIOLET;
        if (a > 1e-4f) {
            float q = ag / (av + ag);
            rgb = 0;
            for (int sh = 0; sh <= 16; sh += 8)
                rgb |= (uint32_t)lrintf(mixf((C_VIOLET >> sh) & 0xFF, (C_GOLD >> sh) & 0xFF, q)) << sh;
        }
        uint8_t a8 = (uint8_t)lrintf(a * 255.0f);
        bool change = rgb != s_c_rgb || a8 != s_c_a;
        glow_compose(rgb, a8);
        for (int i = 0; i < 2; i++) {
            bool hide = a8 == 0;
            if (lv_obj_is_hidden(c->glow[i]) != hide) lv_obj_set_hidden(c->glow[i], hide);
            if (change && !hide) lv_obj_invalidate(c->glow[i]);
        }
    } else {
        glow_set(c->glow[0], av, ag);
        glow_set(c->glow[1], av, ag);
    }
    img_opa(c->ref, L * fmaxf(netc * .65f, trust));
    img_opa(c->vedge, L * (1 - netc) * (1 - trust));
    img_opa(c->gedge, L * fmaxf(netc * .92f, trust));
    int32_t sx = (int32_t)lrintf(mixf(.07f, 1, wide) * LV_SCALE_NONE);
    if (lv_image_get_scale_x(c->vedge) != sx) {
        lv_image_set_scale_x(c->vedge, sx);
        lv_image_set_scale_x(c->gedge, sx);
    }

    /* the words around it */
    bool clean = have && v.pub.tor_only && !v.pub.leak_direct_tcp && !v.pub.leak_dns && !v.pub.leak_udp;
    opa(c->policy, clean ? ramp_s(t, .65f, 1.65f) : 0);
    float ro = ramp_s(t, 1.15f, 2.35f);
    bool est = have && v.remaining_s >= 0;
    bool longer = eta_used_up(&v, est, now);
    if (longer != s_t.longer) {
        s_t.longer = longer;
        s_t.last_sec = -1;      /* the words are set again below */
        ESP_LOGI(TAG, "readout: %s", longer ? "taking a little longer" : "time");
    }
    opa(c->remain, ro);
    opa(c->digits, longer ? 0 : ro);
    opa(c->elapsed, est && !s_t.stuck ? ro : 0);
    opa(c->cancel, ramp_s(t, .2f, 1.0f));
    stuck_check(c, now);
    if (s_t.cancelled && !s_t.done && !s_t.finishing) {
        s_t.finishing = true;
        lv_async_call(finish_async, NULL);
    }
    int el = (int)((now - s_t.t0) / 1000000);
    int32_t rem = est ? v.remaining_s : -1;
    if (el != s_t.last_sec || rem != s_t.last_rem || (est != (s_t.last_rem >= 0))) {
        s_t.last_sec = el;
        s_t.last_rem = rem;
        char e[8], line[40];
        mmss(el, e, sizeof(e));
        snprintf(line, sizeof(line), ui_str(S_TOR_ELAPSED_FMT), e);
        lv_label_set_text(c->elapsed, line);
        lv_label_set_text(c->remain, ui_str(longer ? S_TOR_LONGER : est ? S_TOR_REMAINING : S_TOR_ELAPSED));
        digits_set(c, est ? rem : el);
    }
    if (s_t.fwin == 1 && t >= 2.4f) fps_window(0, now);
    if (s_t.fwin == 2 && trust >= 1) fps_window(0, now);
    /* GO's arrival once the plane is gold (both at once drew 42 fps) */
    if (s_t.trust_t0 && trust >= 1 && !s_t.go_on) {
        s_t.go_on = true;
        ui_go_set_status(UI_GO_ST_ONLINE);
    }
}

/* While something moves, frames follow the vsync (ui_nav_every_frame) and
 * the values are computed for every frame; at rest LVGL's own pace. On
 * LVGL's 15 ms timer against the panel's 16.5 ms refresh the opening drew
 * 53 fps and the gold end 39 fps. */
static void pace(lv_timer_t *tm, bool moving)
{
    if (moving == s_t.every) return;
    s_t.every = moving;
    ui_nav_every_frame(moving);
    if (tm) lv_timer_set_period(tm, moving ? 1 : TICK_MS);
}

static bool moving(int64_t now)
{
    if (!s_t.ov0) return false;         /* the push runs on snapshots */
    float t = (float)(now - s_t.ov0) / 1e6f;
    if (s_t.reduced) return false;
    if (t < 2.4f) return true;
    if (s_t.have_cur && ((now - s_t.cur_in) / 1000 < STEP_IN_MS || s_t.cur_out)) return true;
    if (s_t.net_t0 && (now - s_t.net_t0) / 1000 < NET_MS) return true;
    if (s_t.clock_t0 && (now - s_t.clock_t0) / 1000 < CLOCK_MS) return true;
    if (s_t.clock_end && (now - s_t.clock_end) / 1000 < CLOCK_MS) return true;
    if (s_t.trust_t0 && (now - s_t.trust_t0) / 1000 < TRUST_MS) return true;
    return false;
}

static void tick_cb(lv_timer_t *tm)
{
    ui_page_t *p = lv_timer_get_user_data(tm);
    int64_t now = esp_timer_get_time();
    frame(p->ctx, now);
    if (!s_t.done && !s_t.finishing) pace(tm, moving(now));
}

/* ======================================================================
 * the end: the chats
 * ====================================================================*/

static void finish_async(void *arg)
{
    (void)arg;
    s_t.finishing = false;
    if (!s_t.on || s_t.done) return;
    pace(NULL, false);
    /* on standby the pages are held, a transition may run: the next frame
     * asks again */
    if (ui_lock_standby_on() || ui_nav_busy()) return;
    /* Phone 19i: the chat state was not loaded during the start; the core
     * loads it now, the chats wait for it (the next frame asks again) */
    if (!simplego_core_chats_loaded()) {
        if (!s_t.chats_asked) {
            s_t.chats_asked = true;
            s_t.chats_t0 = esp_timer_get_time();
            simplego_core_chats_request();
        }
        return;
    }
    if (s_t.chats_asked)
        ESP_LOGI(TAG, "the chat state came %lld ms after it was asked for",
                 (long long)((esp_timer_get_time() - s_t.chats_t0) / 1000));
    s_t.done = true;
    s_t.locked = false;
    s_t.on = false;
    p4_mem_psram_window(false, s_t.cancelled ? "torstart cancel" : "torstart ready");
    ESP_LOGI(TAG, "%s: the UI is built, %lld ms after the screen came",
             s_t.cancelled ? "Cancelled, offline" : "Tor ready", (long long)((esp_timer_get_time() - s_t.t0) / 1000));
    ui_emoji_profile_open();            /* deferred from ui_start */
    ui_nav_reset(&ui_pg_chats, 0, UI_TR_PUSH);
    /* offline: the bar says it and stays; a tap on it starts Tor again */
    if (s_t.cancelled) ui_statusbar_sticky("Tor stopped: offline", ui_torstart_restart);
}

/* ======================================================================
 * addendum 1: Cancel, the way out after 3 minutes, Tor again
 * ====================================================================*/

static void wifi_off_work(void *arg)
{
    (void)arg;
    p4_wifi_stop();
}

static void wifi_on_work(void *arg)
{
    (void)arg;
    p4_wifi_start();
}

static void cancel_cb(lv_event_t *e)
{
    (void)e;
    if (!s_t.on || s_t.done || s_t.cancelled) return;
    ESP_LOGI(TAG, "Cancel: Tor's start stops, offline");
    s_t.cancelled = true;
    pace(NULL, false);
    p4_tor_cancel();
    /* offline, never a direct connection: no Wi-Fi until Tor again */
    if (!ui_work(wifi_off_work, NULL, NULL)) ESP_LOGE(TAG, "Cancel: no worker for the Wi-Fi");
    /* the chats come with the next frame (frame() asks for them) */
}

static void keep_cb(lv_event_t *e)
{
    (void)e;
    ESP_LOGI(TAG, "keep trying");
    s_t.stuck = false;
    s_t.last_step = esp_timer_get_time();
    ui_page_t *p = ui_nav_find(&ui_pg_torstart);
    if (p) stuck_check(p->ctx, s_t.last_step);
}

static void netset_cb(lv_event_t *e)
{
    (void)e;
    ESP_LOGI(TAG, "network settings");
    /* the Wi-Fi list as from Settings: back returns here (no Tor bridges
     * page yet: nothing behind it) */
    ui_nav_push(&ui_pg_wifi, 1, UI_TR_PUSH);
}

static void stuck_lay(tor_ctx_t *c, bool stuck)
{
    lv_obj_set_hidden(c->keep, !stuck);
    lv_obj_set_hidden(c->netset, !stuck);
    lv_obj_set_y(c->cancel, stuck ? CANCEL_Y_STUCK : CANCEL_Y);
    lv_obj_set_style_translate_y(c->head, stuck ? -STUCK_UP : 0, 0);
    lv_obj_set_style_translate_y(c->expl, stuck ? -STUCK_UP : 0, 0);
}

/* the two plates after 3 minutes without a new step, Cancel below them */
static void stuck_check(tor_ctx_t *c, int64_t now)
{
    if (!c->keep) return;
    bool want = s_t.stuck || (!s_t.trust_t0 && !s_t.cancelled && s_t.last_step && now - s_t.last_step >= STUCK_US);
    if (want && !s_t.stuck) ESP_LOGI(TAG, "3 minutes without a new step: Keep trying, Network settings");
    s_t.stuck = want;
    if (lv_obj_is_hidden(c->keep) == !want) return;
    stuck_lay(c, want);
}

void ui_torstart_restart(void)
{
    if (!p4_tor_offline()) return;
    ESP_LOGI(TAG, "Tor again");
    ui_statusbar_sticky(NULL, NULL);
    p4_tor_restart();
    if (!ui_dock_muted() && !ui_work(wifi_on_work, NULL, NULL)) ESP_LOGE(TAG, "no worker for the Wi-Fi");
    if (ui_torstart_begin()) ui_nav_reset(&ui_pg_torstart, 0, UI_TR_PUSH);
}

void ui_torstart_open(void)
{
    if (!s_t.on && ui_torstart_begin()) ui_nav_reset(&ui_pg_torstart, 0, UI_TR_PUSH);
}

/* ======================================================================
 * the page
 * ====================================================================*/

/* a label with its baseline at y, centred */
static lv_obj_t *line_at(lv_obj_t *root, const lv_font_t *f, uint32_t col, int y, const char *text)
{
    lv_obj_t *l = ui_label(root, f, col, 0, text);
    lv_obj_set_width(l, UI_W - 40);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_CLIP);
    lv_obj_set_pos(l, 20, y - (f->line_height - f->base_line));
    lv_obj_set_style_opa(l, 0, 0);
    return l;
}

static lv_obj_t *image_at(lv_obj_t *root, const lv_image_dsc_t *d, int x, int y, uint32_t recolor)
{
    lv_obj_t *im = lv_image_create(root);
    lv_image_set_src(im, d);
    lv_obj_set_pos(im, x, y);
    if (recolor) {
        /* an A8 image is drawn in the recolour, which LVGL reads only with
         * a recolour opacity (else black) */
        lv_obj_set_style_image_recolor(im, UI_COL(recolor), 0);
        lv_obj_set_style_image_recolor_opa(im, LV_OPA_COVER, 0);
    }
    lv_obj_set_style_image_opa(im, 0, 0);
    lv_obj_set_hidden(im, true);
    return im;
}

static void tor_build(ui_page_t *p)
{
    p4_mem_psram_window(true, "torstart");  /* test builds: addendum 1 of Phone 18f */
    tor_ctx_t *c = p->ctx;
    lv_obj_t *root = p->root;
    lv_obj_set_style_bg_color(root, UI_COL(C_BG), 0);
    lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
    if (images_make()) {
        if (s_px_c) {
            for (int i = 0; i < 2; i++) {
                c->glow[i] = image_at(root, &s_im_chalf[i], GLOW_X + i * (GLOW_W / 2), GLOW_Y, 0);
                lv_obj_set_style_image_opa(c->glow[i], LV_OPA_COVER, 0);
            }
        } else {
            c->glow[0] = image_at(root, &s_im_half[0], GLOW_X, GLOW_Y, C_VIOLET);
            c->glow[1] = image_at(root, &s_im_half[1], GLOW_X + GLOW_W / 2, GLOW_Y, C_VIOLET);
        }
        c->ref = image_at(root, &s_im_ref, REF_CX - REF_RX, REF_CY - REF_RY, C_GOLD);
        c->vedge = image_at(root, &s_im_ev, EDGE_X, EDGE_Y, 0);
        c->gedge = image_at(root, &s_im_eg, EDGE_X, EDGE_Y, 0);
    }
    c->policy = line_at(root, &ui_font_inter_500_14, C_POLICY, Y_POLICY, ui_str(S_TOR_POLICY));
    lv_obj_set_style_text_letter_space(c->policy, 0, 0);
    c->remain = line_at(root, &ui_font_inter_400_16, C_DIM, Y_REMAIN, ui_str(S_TOR_REMAINING));
    c->head = line_at(root, &ui_font_inter_500_29, C_TEXT, Y_HEAD, "");
    lv_obj_set_style_text_letter_space(c->head, -1, 0);
    c->expl = line_at(root, &ui_font_inter_400_17, C_DIM, Y_EXPLAIN, "");
    c->elapsed = line_at(root, &ui_font_inter_400_14, C_DIM, Y_ELAPSED, "");

    /* addendum 1: Cancel, a text button without a surface */
    c->cancel = ui_box(root);
    lv_obj_set_size(c->cancel, CANCEL_W, CANCEL_H);
    lv_obj_set_pos(c->cancel, (UI_W - CANCEL_W) / 2, CANCEL_Y);
    lv_obj_add_flag(c->cancel, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_opa(c->cancel, 0, 0);
    lv_obj_t *cl = ui_label(c->cancel, &ui_font_inter_500_16, C_DIM, 0, ui_str(S_TOR_CANCEL));
    lv_obj_center(cl);
    lv_obj_add_event_cb(c->cancel, cancel_cb, LV_EVENT_CLICKED, NULL);
    /* the two plates of the 3 minutes (the send warning's: gold, outlined) */
    c->keep = ui_plate(root, ui_str(S_TOR_KEEP), keep_cb, NULL);
    lv_obj_set_width(c->keep, UI_W - 48);
    lv_obj_align(c->keep, LV_ALIGN_TOP_MID, 0, PLATE_Y);
    c->netset = ui_plate_outline(root, ui_str(S_TOR_NETSET), netset_cb, NULL);
    lv_obj_set_width(c->netset, UI_W - 48);
    lv_obj_align(c->netset, LV_ALIGN_TOP_MID, 0, PLATE_Y + PLATE_H + PLATE_GAP);
    stuck_lay(c, s_t.stuck);

    /* the countdown: one cell per figure (tabular), 3.5 px closer */
    const lv_font_t *f = &ui_font_sg_400_100;
    int cw = 0;
    for (char ch = '0'; ch <= '9'; ch++) {
        int w = lv_font_get_glyph_width(f, (uint32_t)ch, 0);
        if (w > cw) cw = w;
    }
    int colon = lv_font_get_glyph_width(f, ':', 0);
    int gap = -3;
    int total = 4 * cw + colon + 4 * gap;
    c->digits = ui_box(root);
    lv_obj_set_size(c->digits, total, f->line_height);
    lv_obj_set_pos(c->digits, (UI_W - total) / 2, Y_DIGITS - (f->line_height - f->base_line));
    lv_obj_set_style_opa(c->digits, 0, 0);
    int x = 0;
    for (int i = 0; i < 5; i++) {
        int w = i == 2 ? colon : cw;
        c->dig[i] = ui_label(c->digits, f, C_TEXT, 0, i == 2 ? ":" : "0");
        lv_obj_set_width(c->dig[i], w);
        lv_obj_set_style_text_align(c->dig[i], LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_pos(c->dig[i], x, 0);
        x += w + gap;
    }
    if (s_t.have_cur) {
        lv_label_set_text(c->head, ui_str(s_t.cur.h));
        lv_label_set_text(c->expl, ui_str(s_t.cur.e));
        lv_obj_set_style_text_color(c->head, UI_COL(s_t.cur.phase == SG_TOR_PHASE_READY ? C_POLICY : C_TEXT), 0);
    }
    s_t.last_sec = -1;
    frame(c, esp_timer_get_time());
    c->timer = lv_timer_create(tick_cb, TICK_MS, p);
}

static void tor_destroy(ui_page_t *p)
{
    tor_ctx_t *c = p->ctx;
    pace(NULL, false);
    if (c->timer) lv_timer_delete(c->timer);
    c->timer = NULL;
    /* the images are made again by a rebuild; drawn from nowhere else */
    lv_obj_clean(p->root);
    images_free();
    if (!s_t.on) s_t.locked = false;
}

/* after the unlock's push (or at once without one): the Overture begins */
static void tor_shown(ui_page_t *p)
{
    (void)p;
    if (s_t.ov0) return;
    s_t.ov0 = esp_timer_get_time();
    fps_window(1, s_t.ov0);
}

static bool tor_back(ui_page_t *p)
{
    (void)p;
    return true;                        /* locked: back goes nowhere */
}

const ui_page_def_t ui_pg_torstart = {
    .name = "torstart",
    .build = tor_build,
    .destroy = tor_destroy,
    .shown = tor_shown,
    .back = tor_back,
    .ctx_size = sizeof(tor_ctx_t),
    .go = UI_GO_HOME,
};

/* ======================================================================
 * the rest of the UI
 * ====================================================================*/

bool ui_torstart_begin(void)
{
    if (!p4_tor_start_pending()) return false;
    ui_bcache_view(NULL);           /* Phone 19i: no bubble picture lives during the Tor start */
    p4_files_slots_drop();          /* Phone 19u: nor their places */
    bool reduced = s_t.reduced;
    memset(&s_t, 0, sizeof(s_t));
    s_t.reduced = reduced;
    s_t.on = true;
    s_t.locked = true;
    s_t.t0 = esp_timer_get_time();
    s_t.last_phase = 0xFF;
    s_t.last_sec = -1;
    s_t.last_rem = -2;
    s_t.last_step = s_t.t0;
    ESP_LOGI(TAG, "Tor is not ready: the start screen, everything else locked");
    return true;
}

bool ui_torstart_locked(void)
{
    return s_t.locked;
}

bool ui_torstart_on(void)
{
    return s_t.on;
}

bool ui_torstart_go_status(ui_go_status_t *st)
{
    if (!s_t.on) return false;
    *st = s_t.go_on ? UI_GO_ST_ONLINE : UI_GO_ST_CONNECTING;
    return true;
}

void ui_torstart_reduced(bool on)
{
    s_t.reduced = on;
    ESP_LOGI(TAG, "reduced motion %s", on ? "on" : "off");
}

void ui_torstart_wipe(void)
{
    pace(NULL, false);
    s_t.on = false;
    s_t.locked = false;
    images_free();
}
