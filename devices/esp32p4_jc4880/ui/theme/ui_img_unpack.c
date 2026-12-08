/**
 * SimpleGo - ui_img_unpack.c
 * The packed UI images (raw deflate in the app image) inflated into PSRAM
 * once at start (ui_images.h, tools/gen_ui_images.py).
 *
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_images.h"

#include <string.h>
#include "esp_cache.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "miniz.h"                      /* the ROM's tinfl */

static const char *TAG = "UI_IMG";

/* what a descriptor shows without its pixels: nothing */
static const uint8_t s_none[4];

static size_t slot(size_t n)
{
    return (n + 63) & ~(size_t)63;
}

void ui_images_unpack(void)
{
    static bool done;
    if (done) return;
    done = true;
    int64_t t = esp_timer_get_time();
    size_t total = 0;
    for (int i = 0; i < UI_IMG_PACKED_N; i++) total += slot(ui_img_packed[i].dsc->data_size);
    uint8_t *blk = heap_caps_aligned_alloc(64, total, MALLOC_CAP_SPIRAM);
    size_t off = 0, z = 0;
    int bad = 0;
    for (int i = 0; i < UI_IMG_PACKED_N; i++) {
        const ui_img_packed_t *p = &ui_img_packed[i];
        lv_image_dsc_t *d = p->dsc;
        size_t n = d->data_size;
        size_t got = blk ? tinfl_decompress_mem_to_mem(blk + off, n, p->z, p->z_size, 0) : 0;
        if (got != n) {
            /* fail closed: an image without its pixels is not drawn */
            d->header.w = 0;
            d->header.h = 0;
            d->data_size = 0;
            d->data = s_none;
            bad++;
        } else {
            d->data = blk + off;
        }
        off += slot(n);
        z += p->z_size;
    }
    if (blk) esp_cache_msync(blk, total, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
    if (bad) ESP_LOGE(TAG, "%d of %d images not unpacked%s", bad, UI_IMG_PACKED_N, blk ? "" : " (no memory)");
    ESP_LOGI(TAG, "%d images unpacked: %u KB from %u KB in %lld ms", UI_IMG_PACKED_N - bad,
             (unsigned)(total / 1024), (unsigned)(z / 1024), (long long)((esp_timer_get_time() - t) / 1000));
}
