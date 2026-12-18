/**
 * SimpleGo - ui_img_unpack.c
 * The UI images on demand (Phone 19f).
 *
 * The packed images (raw deflate in the app image, ui_images.h) and the
 * accent images are not kept in PSRAM: each descriptor's data is a handle
 * into the table here, and an LVGL image decoder of ours unpacks the
 * pixels (and recolours them for the accent) when the image is drawn.
 * A timer frees the ones that were not drawn lately and that no visible
 * object shows; the next draw unpacks them again. Only the calculator's
 * image stays, so that a lock never unpacks anything.
 *
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_images.h"
#include "ui_img_cache.h"

#include <string.h>
#include "esp_cache.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "miniz.h"                      /* the ROM's tinfl */
#include "image/lv_image_decoder_private.h"
#include "ui_nav.h"

static const char *TAG = "UI_IMG";

/* how often the images no longer shown are freed */
#define SWEEP_MS 1000

typedef struct {
    lv_image_dsc_t *dsc;
    const uint8_t *z;                   /* the packed stream, or NULL */
    const uint8_t *raw;                 /* not packed: the pixels in flash */
    uint8_t *px;                        /* the pixels drawn from (NULL: not made; raw: not ours) */
    lv_draw_buf_t buf;                  /* what LVGL draws */
    uint32_t z_size;
    uint32_t stamp;                     /* the sweep round it was last drawn in */
    uint32_t seen;                      /* the sweep walk that found it on the screen */
    uint32_t epoch;                     /* the accent the pixels were made for */
    uint16_t refs;                      /* being drawn */
    bool accent, pinned;
} img_t;

static img_t *s_img;
static int s_n;
static SemaphoreHandle_t s_lock;
static int32_t s_map[3][3];
static bool s_recolour;                 /* false: gold, as drawn */
static uint32_t s_epoch = 1;
static uint32_t s_round = 1, s_walk;
static unsigned s_made, s_failed, s_failed_seen;

static size_t slot(size_t n)
{
    return (n + 63) & ~(size_t)63;
}

/* the entry a descriptor's handle points to, NULL: not one of ours */
static img_t *ours(const void *src)
{
    const lv_image_dsc_t *d = src;
    const img_t *e = (const img_t *)d->data;
    return s_img && e >= s_img && e < s_img + s_n ? (img_t *)e : NULL;
}

static bool owned(const img_t *e)
{
    return e->px && e->px != e->raw;
}

/* free an image's pixels (s_lock taken, not being drawn) */
static void drop(img_t *e)
{
    if (owned(e)) heap_caps_free(e->px);
    e->px = NULL;
}

/* every image that is not drawn now and not pinned (s_lock taken) */
static void drop_idle(void)
{
    for (int i = 0; i < s_n; i++) {
        if (!s_img[i].refs && !s_img[i].pinned) drop(&s_img[i]);
    }
}

static inline uint8_t clamp8(int32_t v)
{
    v = (v + 2048) >> 12;
    return v < 0 ? 0 : v > 255 ? 255 : (uint8_t)v;
}

/* ARGB8888 in memory: B G R A */
static void recolour(uint8_t *px, size_t n)
{
    const int32_t (*m)[3] = (const int32_t (*)[3])s_map;
    for (size_t i = 0; i < n; i += 4) {
        if (!px[i + 3]) continue;
        int32_t b = px[i], g = px[i + 1], r = px[i + 2];
        px[i] = clamp8(m[2][0] * r + m[2][1] * g + m[2][2] * b);
        px[i + 1] = clamp8(m[1][0] * r + m[1][1] * g + m[1][2] * b);
        px[i + 2] = clamp8(m[0][0] * r + m[0][1] * g + m[0][2] * b);
    }
}

/* the decompressor state (about 11 KB, tinfl_init clears it before each use):
 * one, in PSRAM, kept; every caller holds s_lock, so one is enough and no
 * draw thread's 4 KB stack or the internal RAM carries it */
static tinfl_decompressor *s_inf;

static bool inflate(const img_t *e, uint8_t *out, size_t n)
{
    if (!s_inf) s_inf = heap_caps_malloc(sizeof(*s_inf), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_inf) return false;
    tinfl_init(s_inf);
    size_t in = e->z_size, got = n;
    tinfl_status st = tinfl_decompress(s_inf, e->z, &in, out, out, &got, TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
    return st == TINFL_STATUS_DONE && got == n;
}

/* the pixels of an image (s_lock taken); false: it is not drawn */
static bool make(img_t *e)
{
    size_t n = e->dsc->data_size;
    bool map = e->accent && s_recolour;
    e->epoch = s_epoch;
    if (e->raw && !map) {
        e->px = (uint8_t *)e->raw;
        return true;
    }
    uint8_t *px = heap_caps_aligned_alloc(64, slot(n), MALLOC_CAP_SPIRAM);
    if (!px) {
        drop_idle();                    /* the ones shown are made again at their next draw */
        px = heap_caps_aligned_alloc(64, slot(n), MALLOC_CAP_SPIRAM);
    }
    if (!px) return false;
    if (e->z) {
        if (!inflate(e, px, n)) {
            heap_caps_free(px);
            return false;
        }
    } else {
        memcpy(px, e->raw, n);
    }
    if (map) recolour(px, n);
    esp_cache_msync(px, slot(n), ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
    e->px = px;
    s_made++;
    return true;
}

/* ---- the decoder ---- */

static lv_result_t dec_info(lv_image_decoder_t *decoder, lv_image_decoder_dsc_t *dsc, lv_image_header_t *header)
{
    (void)decoder;
    if (dsc->src_type != LV_IMAGE_SRC_VARIABLE || !ours(dsc->src)) return LV_RESULT_INVALID;
    *header = ((const lv_image_dsc_t *)dsc->src)->header;
    return LV_RESULT_OK;
}

static lv_result_t dec_open(lv_image_decoder_t *decoder, lv_image_decoder_dsc_t *dsc)
{
    (void)decoder;
    img_t *e = ours(dsc->src);
    if (!e) return LV_RESULT_INVALID;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    /* made for another accent: again (not while another thread draws it) */
    if (e->px && e->accent && e->epoch != s_epoch && !e->refs) drop(e);
    bool ok = e->px || make(e);
    if (ok) {
        lv_image_dsc_t tmp = *e->dsc;
        tmp.data = e->px;
        if (!tmp.header.stride) tmp.header.stride = (tmp.header.w * lv_color_format_get_bpp(tmp.header.cf) + 7) >> 3;
        ok = lv_draw_buf_from_image(&e->buf, &tmp) == LV_RESULT_OK;
    }
    if (ok) {
        e->refs++;
        e->stamp = s_round;
    } else {
        s_failed++;                     /* logged by the timer (a draw thread's stack is small) */
    }
    xSemaphoreGive(s_lock);
    if (!ok) return LV_RESULT_INVALID;
    dsc->decoded = &e->buf;
    lv_draw_buf_t *adj = lv_image_decoder_post_process(dsc, &e->buf);
    if (!adj) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        e->refs--;
        xSemaphoreGive(s_lock);
        dsc->decoded = NULL;
        return LV_RESULT_INVALID;
    }
    dsc->decoded = adj;
    dsc->user_data = adj != &e->buf ? adj : NULL;
    return LV_RESULT_OK;
}

static void dec_close(lv_image_decoder_t *decoder, lv_image_decoder_dsc_t *dsc)
{
    (void)decoder;
    img_t *e = ours(dsc->src);
    if (dsc->user_data) lv_draw_buf_destroy(dsc->user_data);
    dsc->user_data = NULL;
    if (!e) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (e->refs) e->refs--;
    xSemaphoreGive(s_lock);
}

/* ---- what is on the screen ---- */

static void see(const void *src)
{
    if (!src || lv_image_src_get_type(src) != LV_IMAGE_SRC_VARIABLE) return;
    img_t *e = ours(src);
    if (e) e->seen = s_walk;
}

static void walk(lv_obj_t *o)
{
    if (!o || lv_obj_is_hidden(o)) return;
    if (lv_obj_check_type(o, &lv_image_class)) see(lv_image_get_src(o));
    see(lv_obj_get_style_bg_image_src(o, LV_PART_MAIN));
    uint32_t n = lv_obj_get_child_count(o);
    for (uint32_t i = 0; i < n; i++) walk(lv_obj_get_child(o, (int32_t)i));
}

static void mark_shown(void)
{
    s_walk++;
    walk(lv_screen_active());
    walk(lv_layer_top());
    walk(lv_layer_sys());
}

void ui_images_trim(void)
{
    if (!s_img) return;
    mark_shown();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < s_n; i++) {
        img_t *e = &s_img[i];
        if (!e->refs && !e->pinned && e->seen != s_walk) drop(e);
    }
    xSemaphoreGive(s_lock);
}

void ui_images_trim_from_task(uint32_t timeout_ms)
{
    if (!s_img || !lvgl_port_lock(timeout_ms ? timeout_ms : 1)) return;
    ui_images_trim();
    lvgl_port_unlock();
}

void ui_images_drop_all(void)
{
    if (!s_img) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    drop_idle();
    xSemaphoreGive(s_lock);
}

/* the images neither drawn since the last round nor on the screen */
static void sweep(lv_timer_t *t)
{
    (void)t;
    if (s_failed != s_failed_seen) {
        ESP_LOGE(TAG, "%u image draws without their pixels", s_failed);
        s_failed_seen = s_failed;
    }
    if (!ui_nav_calm()) return;         /* a motion may still need them */
    mark_shown();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < s_n; i++) {
        img_t *e = &s_img[i];
        if (!e->refs && !e->pinned && e->stamp != s_round && e->seen != s_walk) drop(e);
    }
    s_round++;
    xSemaphoreGive(s_lock);
}

void ui_images_recolour(const int32_t (*m)[3])
{
    if (!s_img) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool on = m != NULL;
    if (on != s_recolour || (on && memcmp(s_map, m, sizeof(s_map)))) {
        if (on) memcpy(s_map, m, sizeof(s_map));
        s_recolour = on;
        s_epoch++;
    }
    xSemaphoreGive(s_lock);
}

void ui_images_stats(unsigned *count, unsigned *kb, unsigned *made)
{
    unsigned n = 0;
    size_t bytes = 0;
    if (s_img) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        for (int i = 0; i < s_n; i++) {
            if (!owned(&s_img[i])) continue;
            n++;
            bytes += slot(s_img[i].dsc->data_size);
        }
        xSemaphoreGive(s_lock);
    }
    *count = n;
    *kb = (unsigned)(bytes / 1024);
    *made = s_made;
}

/* ---- the start ---- */

static bool in_packed(const lv_image_dsc_t *d)
{
    for (int i = 0; i < UI_IMG_PACKED_N; i++) {
        if (ui_img_packed[i].dsc == d) return true;
    }
    return false;
}

static void add(lv_image_dsc_t *d, const uint8_t *z, uint32_t z_size, const uint8_t *raw)
{
    img_t *e = &s_img[s_n++];
    *e = (img_t){ .dsc = d, .z = z, .z_size = z_size, .raw = raw };
    d->data = (const uint8_t *)e;       /* the handle */
}

void ui_images_unpack(void)
{
    static bool done;
    if (done) return;
    done = true;
    int extra = 0;                      /* accent images that are not packed */
    for (int i = 0; i < UI_IMG_ACCENT_N; i++) extra += !in_packed(ui_img_accent[i]);
    s_img = heap_caps_calloc(UI_IMG_PACKED_N + extra, sizeof(img_t), MALLOC_CAP_SPIRAM);
    s_lock = xSemaphoreCreateMutex();
    if (!s_img || !s_lock) {
        ESP_LOGE(TAG, "no memory for the image table");
        abort();                        /* a descriptor without pixels must not be drawn */
    }
    for (int i = 0; i < UI_IMG_PACKED_N; i++) add(ui_img_packed[i].dsc, ui_img_packed[i].z, ui_img_packed[i].z_size, NULL);
    for (int i = 0; i < UI_IMG_ACCENT_N; i++) {
        if (!ours(ui_img_accent[i])) add(ui_img_accent[i], NULL, 0, ui_img_accent[i]->data);
    }
    for (int i = 0; i < UI_IMG_ACCENT_N; i++) ours(ui_img_accent[i])->accent = true;
    /* the calculator's key: a lock shows it without unpacking anything */
    img_t *calc = ours(&ui_img_calc_del);
    calc->pinned = true;
    if (!make(calc)) ESP_LOGE(TAG, "the calculator's image is not unpacked");
    ESP_LOGI(TAG, "%d images unpacked on demand", s_n);
}

void ui_images_start(void)
{
    static bool done;
    if (done || !s_img) return;
    done = true;
    lv_image_decoder_t *dec = lv_image_decoder_create();
    if (!dec) {
        ESP_LOGE(TAG, "no image decoder");
        abort();
    }
    lv_image_decoder_set_info_cb(dec, dec_info);
    lv_image_decoder_set_open_cb(dec, dec_open);
    lv_image_decoder_set_close_cb(dec, dec_close);
    dec->name = "sg-images";
    lv_timer_create(sweep, SWEEP_MS, NULL);
}
