/**
 * SimpleGo - ui_big.c
 * The large images of a page change in sg_mem's shared block (see
 * ui_big.h).
 *
 * The block, while the UI holds it, is a list of ranges in use, sorted by
 * their place; a new image goes into the first gap it fits. A freed image
 * stays in the list, marked, until the zeroing task has zeroed it (its
 * place cannot be taken before). The zeroing task also hands the block
 * back: when someone asked for it and no range is left.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "ui_big.h"

#include <string.h>
#include "esp_cache.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_lvgl_port.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "draw/lv_draw_buf_private.h"
#include "core/lv_obj_draw_private.h"   /* lv_obj_get_ext_draw_size */
#include "sg_mem.h"

static const char *TAG = "UI_BIG";

#define BIG_MIN     (16 * 1024)         /* smaller ones stay in the heap */
#define BIG_N       64                  /* ranges at once: a transition's
                                         * page, element and message images */
#define SLICE       (64 * 1024)         /* the zeroing task's step */
#define ZERO_STACK  2048

typedef struct {
    uint32_t off, len;
    bool freed;                         /* waits to be zeroed */
} range_t;

static SemaphoreHandle_t s_lock;        /* the list and the holding */
static range_t s_r[BIG_N];
static int s_n;
static uint8_t *s_base;                 /* the block, while the UI holds it */
static size_t s_size;
static volatile bool s_asked;           /* someone waits for the block */
static volatile bool s_now;             /* ... and needs it at once */
static TaskHandle_t s_zt;
static lv_draw_buf_handlers_t s_h;
static void (*s_release)(void);
static ui_big_stats_t s_st;

static size_t round128(size_t n)
{
    return (n + 127) & ~(size_t)127;
}

bool ui_big_owns(const void *p)
{
    uint8_t *b = s_base;
    return b && (const uint8_t *)p >= b && (const uint8_t *)p < b + s_size;
}

/* n bytes of the block (LVGL task), NULL: the heap's turn */
static void *range_get(size_t n)
{
    if (!s_lock || n < BIG_MIN || sg_mem_arena_wanted()) return NULL;
    n = round128(n);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (!s_base && s_asked) {
        s_asked = false;        /* an ask that came as it went back */
        s_now = false;
    }
    if (s_asked) {
        xSemaphoreGive(s_lock);
        return NULL;
    }
    if (!s_base) {
        uint8_t *b = sg_mem_arena_take(SG_ARENA_UI, 0);
        if (!b && sg_mem_arena_holder() == SG_ARENA_DECODE) {
            /* a picture decodes: it stops at once and runs again later; the
             * page change (the viewer opening over the chat) goes first
             * (Phone 18 addendum 3) */
            if (sg_mem_arena_reclaim(SG_ARENA_UI, 30)) b = sg_mem_arena_take(SG_ARENA_UI, 0);
        }
        if (b) {
            s_size = sg_mem_arena_size();
            s_base = b;
        }
    }
    void *p = NULL;
    if (s_base && s_n < BIG_N) {
        uint32_t at = 0;
        int i = 0;
        for (; i < s_n; i++) {
            if (s_r[i].off - at >= n) break;
            at = s_r[i].off + s_r[i].len;
        }
        if (i < s_n || s_size - at >= n) {
            memmove(&s_r[i + 1], &s_r[i], (size_t)(s_n - i) * sizeof(s_r[0]));
            s_r[i] = (range_t){ .off = at, .len = (uint32_t)n };
            s_n++;
            p = s_base + at;
            s_st.used += n;
            if (s_st.used > s_st.peak) s_st.peak = s_st.used;
            s_st.in_block++;
        }
    }
    xSemaphoreGive(s_lock);
    return p;
}

/* p's range to the zeroing task (any task) */
static void range_put(void *p)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    uint32_t off = (uint32_t)((uint8_t *)p - s_base);
    for (int i = 0; i < s_n; i++) {
        if (s_r[i].off == off && !s_r[i].freed) {
            s_r[i].freed = true;
            break;
        }
    }
    xSemaphoreGive(s_lock);
    xTaskNotifyGive(s_zt);
}

/* Zeroes the freed ranges, in slices (with a pause between them unless the
 * block is needed now), and hands the block back when asked and empty */
static void zero_task(void *arg)
{
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        for (;;) {
            xSemaphoreTake(s_lock, portMAX_DELAY);
            int i = 0;
            while (i < s_n && !s_r[i].freed) i++;
            if (i == s_n) {
                bool give = s_base && s_n == 0 && s_asked;
                if (give) {
                    s_base = NULL;
                    s_asked = false;
                    s_now = false;
                    s_st.handed_back++;
                    sg_mem_arena_give(SG_ARENA_UI, 0);   /* zero already */
                } else if (!s_base) {
                    s_asked = false;    /* it went back already */
                    s_now = false;
                }
                xSemaphoreGive(s_lock);
                break;
            }
            uint8_t *p = s_base + s_r[i].off;
            uint32_t len = s_r[i].len, off = s_r[i].off;
            xSemaphoreGive(s_lock);
            int64_t t = esp_timer_get_time();
            for (uint32_t done = 0; done < len; done += SLICE) {
                uint32_t k = len - done < SLICE ? len - done : SLICE;
                memset(p + done, 0, k);
                esp_cache_msync(p + done, k, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
                if (!s_now) vTaskDelay(1);
            }
            t = esp_timer_get_time() - t;
            xSemaphoreTake(s_lock, portMAX_DELAY);
            for (int j = 0; j < s_n; j++) {
                if (s_r[j].off == off) {
                    memmove(&s_r[j], &s_r[j + 1], (size_t)(s_n - j - 1) * sizeof(s_r[0]));
                    s_n--;
                    break;
                }
            }
            s_st.used -= len;
            s_st.zeroed_kb += len / 1024;
            s_st.zero_ms += (uint32_t)(t / 1000);
            xSemaphoreGive(s_lock);
        }
    }
}

static void release_async(void *arg)
{
    (void)arg;
    if (s_release) s_release();
}

/* asked for the block (another task) */
static void asked(bool now)
{
    s_asked = true;
    if (now) {
        s_now = true;
        if (lvgl_port_lock(1000)) {
            lv_async_call(release_async, NULL);
            lvgl_port_unlock();
        } else {
            ESP_LOGW(TAG, "asked for the block at once: the UI is busy");
        }
    }
    xTaskNotifyGive(s_zt);
}

static void *h_malloc(size_t n, lv_color_format_t cf)
{
    (void)cf;
    return range_get(n);
}

static void h_free(void *p)
{
    if (ui_big_owns(p)) range_put(p);
    else lv_free(p);
}

void ui_big_init(void (*release)(void))
{
    if (s_lock) return;
    s_release = release;
    s_h = *lv_draw_buf_get_handlers();
    s_h.buf_malloc_cb = h_malloc;
    s_h.buf_free_cb = h_free;
    s_lock = xSemaphoreCreateMutex();
    TaskHandle_t t = NULL;
    /* the other core than LVGL's (1), below the unlock task */
    if (s_lock) xTaskCreatePinnedToCore(zero_task, "ui_zero", ZERO_STACK, NULL, 2, &t, 0);
    s_zt = t;
    if (!s_zt) {
        ESP_LOGE(TAG, "no zeroing task: the page images stay in the heap");
        if (s_lock) vSemaphoreDelete(s_lock);
        s_lock = NULL;
        return;
    }
    sg_mem_arena_on_reclaim(SG_ARENA_UI, asked);
}

lv_draw_buf_t *ui_big_buf(uint32_t w, uint32_t h, lv_color_format_t cf)
{
    lv_draw_buf_t *b = s_lock ? lv_draw_buf_create_ex(&s_h, w, h, cf, LV_STRIDE_AUTO) : NULL;
    if (!b) {
        b = lv_draw_buf_create(w, h, cf, LV_STRIDE_AUTO);
        if (b && b->data_size >= BIG_MIN) s_st.from_heap++;
    }
    return b;
}

lv_draw_buf_t *ui_big_snap(lv_obj_t *obj, lv_color_format_t cf)
{
    lv_obj_update_layout(obj);
    int32_t ext = lv_obj_get_ext_draw_size(obj);
    int32_t w = lv_obj_get_width(obj) + 2 * ext, h = lv_obj_get_height(obj) + 2 * ext;
    if (w <= 0 || h <= 0) return NULL;
    lv_draw_buf_t *b = ui_big_buf((uint32_t)w, (uint32_t)h, cf);
    if (b && lv_snapshot_take_to_draw_buf(obj, cf, b) != LV_RESULT_OK) {
        lv_draw_buf_destroy(b);
        b = NULL;
    }
    return b;
}

void *ui_big_raw(size_t n)
{
    void *p = range_get(n);     /* zero: the block is zero where unused */
    if (!p) {
        p = heap_caps_aligned_calloc(128, 1, round128(n), MALLOC_CAP_SPIRAM);
        if (p && n >= BIG_MIN) s_st.from_heap++;
    }
    return p;
}

void ui_big_raw_free(void *p)
{
    if (!p) return;
    if (ui_big_owns(p)) range_put(p);
    else heap_caps_free(p);
}

void ui_big_stats(ui_big_stats_t *out)
{
    if (s_lock) xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_st;
    if (s_lock) xSemaphoreGive(s_lock);
}
