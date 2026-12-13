/**
 * SimpleGo - ui_clip.c
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_clip.h"

#include <string.h>

#include "esp_heap_caps.h"

static char *s_text;

void ui_clip_wipe(void)
{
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
    return true;
}

const char *ui_clip_get(void)
{
    return s_text;
}
