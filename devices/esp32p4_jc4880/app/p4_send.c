/**
 * SimpleGo - p4_send.c
 * Phone 18f: sending files from the vault on the P4, see p4_send.h
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "p4_send.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "sodium.h"

#include "p4_files.h"
#include "sg_files.h"
#include "sg_image.h"
#include "sg_outfile.h"
#include "ui_main.h"
#include "ui_img_cache.h"
#include "sg_xftp.h"

static const char *TAG = "P4_SEND";

#define UP_STACK      (16 * 1024)
#define STOP_WAIT_MS  12000
#define PREVIEW_WAIT_MS 8000

static TaskHandle_t s_task;
static SemaphoreHandle_t s_gone;
static StaticSemaphore_t s_gone_buf;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static volatile bool s_run;

/* the one prepare request */
static struct {
    bool asked, done;
    int slot;
    int n;
    uint32_t items[P4_SEND_PICK_MAX];
} s_prep;

/* Phone 24d: the request's results in PSRAM (10 with names of
 * SG_FILES_NAME_MAX were 2 KB of internal RAM); made once, zeroed when the
 * task stops */
static p4_prep_t *s_out;
#define OUT_BYTES (sizeof(p4_prep_t) * P4_SEND_PICK_MAX)

/* ---------------------------------------------------------------------
 * The PNG of a preview (stored deflate blocks: nothing but the pixels)
 * ------------------------------------------------------------------- */

static uint32_t s_crc[256];

static uint32_t crc32_of(const uint8_t *p, size_t n, uint32_t c)
{
    if (!s_crc[1]) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t v = i;
            for (int k = 0; k < 8; k++) v = v & 1 ? 0xEDB88320u ^ (v >> 1) : v >> 1;
            s_crc[i] = v;
        }
    }
    c = ~c;
    for (size_t i = 0; i < n; i++) c = s_crc[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return ~c;
}

static void be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

/* a chunk at o: length, type, data, CRC over type and data */
static size_t chunk(uint8_t *o, const char *type, const uint8_t *d, size_t n)
{
    be32(o, (uint32_t)n);
    memcpy(o + 4, type, 4);
    if (n) memcpy(o + 8, d, n);
    be32(o + 8 + n, crc32_of(o + 4, n + 4, 0));
    return 12 + n;
}

bool p4_send_png(const uint8_t *bgr, int w, int h, int stride, uint8_t **out, size_t *len)
{
    if (!bgr || w <= 0 || h <= 0 || !out || !len) return false;
    *out = NULL;
    *len = 0;
    size_t raw = (size_t)h * (1 + (size_t)w * 3);              /* filter byte + RGB per row */
    size_t blocks = (raw + 65534) / 65535;
    size_t z = 2 + raw + blocks * 5 + 4;                        /* zlib: header, stored blocks, Adler-32 */
    size_t total = 8 + (12 + 13) + (12 + z) + 12;
    uint8_t *png = malloc(total);
    uint8_t *zb = malloc(z);
    uint8_t *rb = malloc(raw);
    if (!png || !zb || !rb) {
        free(png);
        free(zb);
        free(rb);
        return false;
    }
    /* the rows, filter 0, RGB */
    size_t k = 0;
    for (int y = 0; y < h; y++) {
        const uint8_t *s = bgr + (size_t)y * (size_t)stride;
        rb[k++] = 0;
        for (int x = 0; x < w; x++) {
            rb[k++] = s[3 * x + 2];
            rb[k++] = s[3 * x + 1];
            rb[k++] = s[3 * x];
        }
    }
    /* zlib: 0x78 0x01, stored blocks, Adler-32 */
    size_t q = 0;
    zb[q++] = 0x78;
    zb[q++] = 0x01;
    uint32_t a = 1, b = 0;
    for (size_t off = 0; off < raw;) {
        size_t n = raw - off < 65535 ? raw - off : 65535;
        zb[q++] = off + n == raw ? 1 : 0;
        zb[q++] = (uint8_t)n;
        zb[q++] = (uint8_t)(n >> 8);
        zb[q++] = (uint8_t)~n;
        zb[q++] = (uint8_t)(~n >> 8);
        memcpy(zb + q, rb + off, n);
        for (size_t i = 0; i < n; i++) {
            a = (a + rb[off + i]) % 65521;
            b = (b + a) % 65521;
        }
        q += n;
        off += n;
    }
    be32(zb + q, (b << 16) | a);
    q += 4;
    static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
    uint8_t ihdr[13];
    be32(ihdr, (uint32_t)w);
    be32(ihdr + 4, (uint32_t)h);
    ihdr[8] = 8;        /* bits */
    ihdr[9] = 2;        /* RGB */
    ihdr[10] = ihdr[11] = ihdr[12] = 0;
    size_t n = 0;
    memcpy(png, sig, 8);
    n = 8;
    n += chunk(png + n, "IHDR", ihdr, sizeof(ihdr));
    n += chunk(png + n, "IDAT", zb, q);
    n += chunk(png + n, "IEND", NULL, 0);
    sodium_memzero(rb, raw);
    sodium_memzero(zb, z);
    free(rb);
    free(zb);
    *out = png;
    *len = n;
    return true;
}

/* the core's hook: the vault's picture at 48 px (a video: its message's
 * preview), on this task */
static bool preview(uint32_t item, sg_xftp_kind_t kind, bool strip, uint8_t **out, size_t *len, bool *png)
{
    (void)kind;
    (void)strip;        /* decoded pixels carry nothing but the picture */
    *png = true;
    /* the preview its message carried, if any: small, decoded here */
    uint8_t *pv = NULL;
    size_t pl = 0;
    if (sg_files_item_preview(item, &pv, &pl) == SG_FILES_OK && pv && pl) {
        sg_image_t img;
        int rc = sg_image_decode(pv, pl, 48, 48, SG_IMAGE_FIT, SG_IMAGE_BGR888, &img);
        sg_files_free(pv, pl);
        if (rc == SG_IMAGE_OK) {
            bool ok = p4_send_png(img.pixels, img.width, img.height, (int)img.stride, out, len);
            ESP_LOGI(TAG, "preview (from its message's): %ux%u, %u bytes", img.width, img.height,
                     (unsigned)(ok ? *len : 0));
            sg_image_free(&img);
            if (ok) return true;
        }
    }
    int h = p4_files_pic_item(item, P4_PIC_SEND);
    if (!h) return false;
    const lv_image_dsc_t *img = NULL;
    p4_pic_state_t st = P4_PIC_WAIT;
    for (int t = 0; t < PREVIEW_WAIT_MS && s_run; t += 50) {
        st = p4_files_pic_state(h, &img);
        if (st != P4_PIC_WAIT) break;
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    bool ok = false;
    if (st == P4_PIC_READY && img && img->data) {
        ok = p4_send_png(img->data, (int)img->header.w, (int)img->header.h, (int)img->header.stride, out, len);
        ESP_LOGI(TAG, "preview: %ux%u, %u bytes", (unsigned)img->header.w, (unsigned)img->header.h,
                 (unsigned)(ok ? *len : 0));
    } else {
        ESP_LOGW(TAG, "preview: none (%d)", (int)st);
    }
    p4_files_pic_release(h);
    return ok;
}

/* ---------------------------------------------------------------------
 * The task
 * ------------------------------------------------------------------- */

static void prepare_run(void)
{
    portENTER_CRITICAL(&s_mux);
    bool asked = s_prep.asked;
    int n = s_prep.n, slot = s_prep.slot;
    portEXIT_CRITICAL(&s_mux);
    if (!asked) return;
    bool strip = sg_send_strip_for(slot);
    int64_t utc = (int64_t)time(NULL);
    int64_t t0 = esp_timer_get_time();
    for (int i = 0; i < n && s_run && s_out; i++) {
        p4_prep_t *r = &s_out[i];
        memset(r, 0, sizeof(*r));
        r->item = s_prep.items[i];
        r->rc = sg_files_send_prepare(r->item, strip, utc, &r->info);
    }
    ESP_LOGI(TAG, "prepared %d file(s) for contact [%d] in %lld ms", n, slot,
             (long long)((esp_timer_get_time() - t0) / 1000));
    portENTER_CRITICAL(&s_mux);
    s_prep.asked = false;
    s_prep.done = true;
    portEXIT_CRITICAL(&s_mux);
}

static void up_task(void *arg)
{
    (void)arg;
    while (s_run) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));
        if (!s_run) break;
        prepare_run();
        while (s_run && sg_outfile_ready()) {
            ui_images_trim_from_task(50);       /* room for the upload's buffers (Phone 19f) */
            if (!sg_outfile_work()) break;
            prepare_run();                      /* a sheet waits less */
        }
    }
    ui_stack_wipe();
    xSemaphoreGive(s_gone);
    vTaskDeleteWithCaps(NULL);
}

void p4_send_start(void)
{
    if (s_task) return;
    if (!s_gone) s_gone = xSemaphoreCreateBinaryStatic(&s_gone_buf);
    memset(&s_prep, 0, sizeof(s_prep));
    if (!s_out) s_out = heap_caps_calloc(1, OUT_BYTES, MALLOC_CAP_SPIRAM);
    s_run = true;
    sg_outfile_set_preview(preview);
    if (xTaskCreatePinnedToCoreWithCaps(up_task, "p4_up", UP_STACK, NULL, 4, &s_task, 0, MALLOC_CAP_SPIRAM) !=
        pdPASS) {
        s_task = NULL;
        s_run = false;
        ESP_LOGE(TAG, "upload task not started");
        return;
    }
    ESP_LOGI(TAG, "sending: the upload task runs");
}

bool p4_send_stop(void)
{
    if (!s_task) return true;
    s_run = false;
    sg_xftp_cancel_all();               /* an upload in progress ends */
    xTaskNotifyGive(s_task);
    if (xSemaphoreTake(s_gone, pdMS_TO_TICKS(STOP_WAIT_MS)) != pdTRUE) {
        ESP_LOGE(TAG, "the upload task did not stop");
        return false;
    }
    s_task = NULL;
    sodium_memzero(&s_prep, sizeof(s_prep));
    if (s_out) sodium_memzero(s_out, OUT_BYTES);
    return true;
}

void p4_send_wake(void)
{
    if (s_task) xTaskNotifyGive(s_task);
}

bool p4_send_prepare(int slot, const uint32_t *items, int n)
{
    if (!s_task || !s_out || !items || n <= 0 || n > P4_SEND_PICK_MAX) return false;
    portENTER_CRITICAL(&s_mux);
    bool busy = s_prep.asked;
    if (!busy) {
        s_prep.slot = slot;
        s_prep.n = n;
        memcpy(s_prep.items, items, sizeof(uint32_t) * (size_t)n);
        s_prep.done = false;
        s_prep.asked = true;
    }
    portEXIT_CRITICAL(&s_mux);
    if (busy) return false;
    p4_send_wake();
    return true;
}

bool p4_send_prepared(p4_prep_t *out, int *n)
{
    portENTER_CRITICAL(&s_mux);
    bool done = s_prep.done;
    portEXIT_CRITICAL(&s_mux);
    if (!done) return false;
    if (n) *n = s_prep.n;
    if (out && s_out) memcpy(out, s_out, sizeof(p4_prep_t) * (size_t)s_prep.n);
    return true;
}
