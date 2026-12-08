/**
 * SimpleGo - ui_accent.c
 * The accent colour: derived colours and the recoloured images (ui_accent.h).
 *
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_accent.h"

#include <string.h>
#include "esp_cache.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "lvgl.h"
#include "misc/cache/instance/lv_image_cache.h"    /* lv_image_cache_drop */
#include "ui_images.h"
#include "ui_tokens.h"
#include "screens/ui_screens.h"

static const char *TAG = "UI_ACCENT";

/* the bases (briefing Phone 17, section 5); 0 is gold */
static const uint32_t BASE[UI_ACCENT_COUNT] = {
    0xD4AF37, 0xF0953A, 0xF2645A, 0xEE6A95, 0xA97CF0, 0x4D9BFF, 0x35C2CF, 0x4CC377, 0xB9BEC8,
};

static const ui_accent_t GOLD = {
    .base = 0xD4AF37, .top = 0xEACB6B, .bottom = 0xB8952A, .light = 0xFFF3C4,
    .surface = 0x2A2416, .border = UI_C_ROUTE_LINE, .selected = UI_C_ROW_SELECTED,
};

ui_accent_t g_ui_acc = {
    .base = 0xD4AF37, .top = 0xEACB6B, .bottom = 0xB8952A, .light = 0xFFF3C4,
    .surface = 0x2A2416, .border = UI_C_ROUTE_LINE, .selected = UI_C_ROW_SELECTED,
};

static int s_accent;                    /* in use */
static const void *s_orig[UI_IMG_ACCENT_N];
static bool s_orig_saved;
static uint8_t *s_copy;                 /* one PSRAM block for all recoloured images */
static uint8_t *s_old;                  /* the block before the last change, freed later */

/* a * (1 - t) + b * t per channel, t in thousandths */
static uint32_t mix(uint32_t a, uint32_t b, int t)
{
    uint32_t out = 0;
    for (int s = 0; s <= 16; s += 8) {
        int ca = (a >> s) & 0xFF, cb = (b >> s) & 0xFF;
        int c = (ca * (1000 - t) + cb * t + 500) / 1000;
        out |= (uint32_t)c << s;
    }
    return out;
}

void ui_accent_colours(int i, ui_accent_t *out)
{
    if (i <= 0 || i >= UI_ACCENT_COUNT) {
        *out = GOLD;
        return;
    }
    uint32_t b = BASE[i];
    out->base = b;
    out->top = mix(b, 0xFFFFFF, 300);
    out->bottom = mix(b, 0x000000, 140);
    out->light = mix(b, 0xFFFFFF, 780);
    out->surface = mix(b, 0x0A0A0B, 830);
    out->border = mix(b, 0x0A0A0B, 740);
    out->selected = mix(b, 0x0A0A0B, 900);
}

int ui_accent(void)
{
    return s_accent;
}

/* ---- the image map ---- */

/* M (Q12, rows r g b) with M gold = base, M light = light, M white = white:
 * M = [base light white] * inverse([gold goldlight white]) */
static void solve(const ui_accent_t *a, int32_t m[3][3])
{
    const double src[3][3] = {          /* columns: gold, gold light, white */
        { 0xD4, 0xFF, 0xFF }, { 0xAF, 0xF3, 0xFF }, { 0x37, 0xC4, 0xFF },
    };
    double dst[3][3];
    uint32_t cols[3] = { a->base, a->light, 0xFFFFFF };
    for (int c = 0; c < 3; c++) {
        dst[0][c] = (cols[c] >> 16) & 0xFF;
        dst[1][c] = (cols[c] >> 8) & 0xFF;
        dst[2][c] = cols[c] & 0xFF;
    }
    /* inverse of src (3 x 3, adjugate) */
    const double (*s)[3] = src;
    double det = s[0][0] * (s[1][1] * s[2][2] - s[1][2] * s[2][1])
               - s[0][1] * (s[1][0] * s[2][2] - s[1][2] * s[2][0])
               + s[0][2] * (s[1][0] * s[2][1] - s[1][1] * s[2][0]);
    double inv[3][3] = {
        { (s[1][1] * s[2][2] - s[1][2] * s[2][1]) / det, (s[0][2] * s[2][1] - s[0][1] * s[2][2]) / det,
          (s[0][1] * s[1][2] - s[0][2] * s[1][1]) / det },
        { (s[1][2] * s[2][0] - s[1][0] * s[2][2]) / det, (s[0][0] * s[2][2] - s[0][2] * s[2][0]) / det,
          (s[0][2] * s[1][0] - s[0][0] * s[1][2]) / det },
        { (s[1][0] * s[2][1] - s[1][1] * s[2][0]) / det, (s[0][1] * s[2][0] - s[0][0] * s[2][1]) / det,
          (s[0][0] * s[1][1] - s[0][1] * s[1][0]) / det },
    };
    for (int r = 0; r < 3; r++) {
        for (int c = 0; c < 3; c++) {
            double v = 0;
            for (int k = 0; k < 3; k++) v += dst[r][k] * inv[k][c];
            m[r][c] = (int32_t)(v * 4096.0 + (v < 0 ? -0.5 : 0.5));
        }
    }
}

static inline uint8_t clamp8(int32_t v)
{
    v = (v + 2048) >> 12;
    return v < 0 ? 0 : v > 255 ? 255 : (uint8_t)v;
}

/* ARGB8888 in memory: B G R A */
static void recolour(uint8_t *dst, const uint8_t *src, size_t n, const int32_t m[3][3])
{
    for (size_t i = 0; i < n; i += 4) {
        uint8_t a = src[i + 3];
        if (!a) {
            memcpy(dst + i, src + i, 4);
            continue;
        }
        int32_t b = src[i], g = src[i + 1], r = src[i + 2];
        dst[i] = clamp8(m[2][0] * r + m[2][1] * g + m[2][2] * b);
        dst[i + 1] = clamp8(m[1][0] * r + m[1][1] * g + m[1][2] * b);
        dst[i + 2] = clamp8(m[0][0] * r + m[0][1] * g + m[0][2] * b);
        dst[i + 3] = a;
    }
}

static size_t total_size(void)
{
    size_t n = 0;
    for (int i = 0; i < UI_IMG_ACCENT_N; i++) n += (ui_img_accent[i]->data_size + 63) & ~(size_t)63;
    return n;
}

static void save_orig(void)
{
    if (s_orig_saved) return;
    for (int i = 0; i < UI_IMG_ACCENT_N; i++) s_orig[i] = ui_img_accent[i]->data;
    s_orig_saved = true;
}

/* the images of accent a into blk (any task: reads flash, writes blk) */
static void fill(uint8_t *blk, const ui_accent_t *a)
{
    int32_t m[3][3];
    solve(a, m);
    size_t off = 0;
    for (int i = 0; i < UI_IMG_ACCENT_N; i++) {
        size_t n = ui_img_accent[i]->data_size;
        recolour(blk + off, s_orig[i], n, m);
        off += (n + 63) & ~(size_t)63;
    }
    esp_cache_msync(blk, off, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
}

/* the descriptors to blk (NULL: the gold originals in flash) */
static void point(const uint8_t *blk)
{
    size_t off = 0;
    for (int i = 0; i < UI_IMG_ACCENT_N; i++) {
        ui_img_accent[i]->data = blk ? blk + off : s_orig[i];
        off += (ui_img_accent[i]->data_size + 63) & ~(size_t)63;
    }
}

static void use(int i, uint8_t *blk)
{
    ui_accent_colours(i, &g_ui_acc);
    point(blk);
    if (s_old) heap_caps_free(s_old);
    s_old = s_copy;
    s_copy = blk;
    s_accent = i;
    /* nothing drawn from the old pixels stays cached */
    lv_image_cache_drop(NULL);
}

/* counts the locks: a change prepared before one is dropped */
static uint32_t s_gen;

typedef struct {
    int i;
    uint32_t gen;
    uint8_t *blk;
    int64_t us;
    void (*done)(void *);
    void *user;
} job_t;

static void job_run(void *arg)
{
    job_t *j = arg;
    int64_t t = esp_timer_get_time();
    ui_accent_t a;
    ui_accent_colours(j->i, &a);
    fill(j->blk, &a);
    j->us = esp_timer_get_time() - t;
}

/* prepared, not in use yet */
static int s_pend_i = -1;
static uint8_t *s_pend_blk;

static void pend_drop(void)
{
    if (s_pend_blk) heap_caps_free(s_pend_blk);
    s_pend_blk = NULL;
    s_pend_i = -1;
}

static void job_done(void *arg)
{
    job_t *j = arg;
    if (j->gen != s_gen) {
        /* locked meanwhile: everything stays gold */
        heap_caps_free(j->blk);
        lv_free(j);
        return;
    }
    ESP_LOGI(TAG, "accent %d: %d images recoloured in %lld ms", j->i, UI_IMG_ACCENT_N, (long long)(j->us / 1000));
    pend_drop();
    s_pend_i = j->i;
    s_pend_blk = j->blk;
    if (j->done) j->done(j->user);
    else ui_accent_commit();
    lv_free(j);
}

void ui_accent_commit(void)
{
    if (s_pend_i < 0) return;
    use(s_pend_i, s_pend_blk);
    s_pend_i = -1;
    s_pend_blk = NULL;
}

bool ui_accent_prepare(int i, void (*done)(void *user), void *user)
{
    if (i < 0 || i >= UI_ACCENT_COUNT) i = UI_ACCENT_GOLD;
    save_orig();
    if (i == UI_ACCENT_GOLD) {
        pend_drop();
        s_pend_i = i;
        if (done) done(user);
        else ui_accent_commit();
        return true;
    }
    job_t *j = lv_malloc_zeroed(sizeof(*j));
    uint8_t *blk = heap_caps_aligned_alloc(64, total_size(), MALLOC_CAP_SPIRAM);
    if (!j || !blk) {
        if (j) lv_free(j);
        if (blk) heap_caps_free(blk);
        ESP_LOGE(TAG, "no memory for the recoloured images");
        return false;
    }
    *j = (job_t){ .i = i, .gen = s_gen, .blk = blk, .done = done, .user = user };
    if (!ui_work(job_run, job_done, j)) {
        lv_free(j);
        heap_caps_free(blk);
        return false;
    }
    return true;
}

void ui_accent_apply_now(int i)
{
    if (i < 0 || i >= UI_ACCENT_COUNT) i = UI_ACCENT_GOLD;
    save_orig();
    uint8_t *blk = NULL;
    if (i != UI_ACCENT_GOLD) {
        blk = heap_caps_aligned_alloc(64, total_size(), MALLOC_CAP_SPIRAM);
        if (!blk) {
            ESP_LOGE(TAG, "no memory for the recoloured images: gold");
            i = UI_ACCENT_GOLD;
        } else {
            int64_t t = esp_timer_get_time();
            ui_accent_t a;
            ui_accent_colours(i, &a);
            fill(blk, &a);
            ESP_LOGI(TAG, "accent %d: %d images recoloured in %lld ms", i, UI_IMG_ACCENT_N,
                     (long long)((esp_timer_get_time() - t) / 1000));
        }
    }
    use(i, blk);
}

void ui_accent_gold(void)
{
    s_gen++;
    pend_drop();
    save_orig();
    g_ui_acc = GOLD;
    point(NULL);
    s_accent = UI_ACCENT_GOLD;
}

void ui_accent_release(void)
{
    pend_drop();
    if (s_accent != UI_ACCENT_GOLD) ui_accent_gold();
    if (s_old) heap_caps_free(s_old);
    if (s_copy) heap_caps_free(s_copy);
    s_old = s_copy = NULL;
}
