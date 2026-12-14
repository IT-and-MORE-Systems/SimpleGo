/**
 * SimpleGo - ui_clip.c
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_clip.h"

#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "lvgl.h"

static const char *TAG = "UI_CLIP";

static char *s_text;
static lv_timer_t *s_timer;

static void expire_cb(lv_timer_t *t)
{
    (void)t;
    s_timer = NULL;             /* a one-shot timer deletes itself */
    if (s_text) ESP_LOGI(TAG, "clipboard cleared after %u s", (unsigned)(UI_CLIP_KEEP_MS / 1000));
    ui_clip_wipe();
}

void ui_clip_wipe(void)
{
    if (s_timer) {
        lv_timer_delete(s_timer);
        s_timer = NULL;
    }
    if (!s_text) return;
    memset(s_text, 0, strlen(s_text));
    heap_caps_free(s_text);
    s_text = NULL;
}

bool ui_clip_set(const char *text)
{
    ui_clip_wipe();
    size_t n = text ? strlen(text) : 0;
    if (!n) return false;
    s_text = heap_caps_malloc(n + 1, MALLOC_CAP_SPIRAM);
    if (!s_text) return false;
    memcpy(s_text, text, n + 1);
    /* Phone 18f: gone after two minutes */
    s_timer = lv_timer_create(expire_cb, UI_CLIP_KEEP_MS, NULL);
    if (s_timer) lv_timer_set_repeat_count(s_timer, 1);
    return true;
}

const char *ui_clip_get(void)
{
    return s_text;
}
