/**
 * SimpleGo - ui_app_preview.c
 * Phone 37, addendum 1: an App's pictures (ui_app_preview.h)
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_app_preview.h"
#include "ui_nav.h"
#include "ui_strings.h"
#include "theme/ui_theme.h"
#include "sg_image.h"
#include "misc/cache/instance/lv_image_cache.h"
#include "misc/cache/instance/lv_image_header_cache.h"

#include <string.h>
#include "sdkconfig.h"
#include "esp_heap_caps.h"
#include "esp_log.h"

static const char *TAG = "UI_PREVIEW";

#define LARGE_W     360
#define LARGE_H     600

typedef struct {
    const uint8_t *start, *end;
} jpg_t;

/* the files of ui/previews, embedded by p4.cmake: only of the Apps that are
 * in the image */
#define FILE_OF(n)      extern const uint8_t _binary_pv_##n##_jpg_start[], _binary_pv_##n##_jpg_end[];
#define FILES(n)        FILE_OF(n##_en) FILE_OF(n##_de) FILE_OF(n##_en_s) FILE_OF(n##_de_s)
#define JPG(n)          { _binary_pv_##n##_jpg_start, _binary_pv_##n##_jpg_end }
#define BOTH(n)         { { JPG(n##_en_s), JPG(n##_en) }, { JPG(n##_de_s), JPG(n##_de) } }

FILES(vault_1) FILES(vault_2) FILES(vault_3)
FILES(incognito_1) FILES(incognito_2)
#if CONFIG_SIMPLEGO_TOR_PLATFORM
FILES(tor_1) FILES(tor_2)
#endif

#define PER_APP 3
static const struct {
    int n;
    jpg_t p[PER_APP][2][2];             /* English, German; the page's size, large */
} SET[UI_APP_COUNT] = {
    [UI_APP_VAULT] = { 3, { BOTH(vault_1), BOTH(vault_2), BOTH(vault_3) } },
    [UI_APP_INCOGNITO] = { 2, { BOTH(incognito_1), BOTH(incognito_2) } },
#if CONFIG_SIMPLEGO_TOR_PLATFORM
    [UI_APP_TOR] = { 2, { BOTH(tor_1), BOTH(tor_2) } },
#endif
};

int ui_app_preview_count(ui_app_t a)
{
    return a < UI_APP_COUNT ? SET[a].n : 0;
}

/* an image and its pixels */
typedef struct {
    lv_image_dsc_t d;
    uint8_t px[];
} pic_t;

static pic_t *pic_decode(int a, int i, bool large)
{
    const jpg_t *j = &SET[a].p[i][ui_lang() == UI_LANG_DE][large];
    sg_image_t img;
    int rc = sg_image_decode(j->start, (size_t)(j->end - j->start), large ? LARGE_W : UI_PREVIEW_W,
                             large ? LARGE_H : UI_PREVIEW_H, SG_IMAGE_COVER, SG_IMAGE_BGR888, &img);
    if (rc != SG_IMAGE_OK) {
        ESP_LOGW(TAG, "picture %d of App %d: rc %d", i, a, rc);
        return NULL;
    }
    /* a copy: the decoder's memory belongs to the profile and goes at a lock */
    pic_t *p = heap_caps_malloc(sizeof(pic_t) + img.len, MALLOC_CAP_SPIRAM);
    if (p) {
        memset(&p->d, 0, sizeof(p->d));
        memcpy(p->px, img.pixels, img.len);
        p->d.header.magic = LV_IMAGE_HEADER_MAGIC;
        p->d.header.cf = LV_COLOR_FORMAT_RGB888;
        p->d.header.w = img.width;
        p->d.header.h = img.height;
        p->d.header.stride = img.stride;
        p->d.data = p->px;
        p->d.data_size = (uint32_t)img.len;
    }
    sg_image_free(&img);
    return p;
}

static void pic_free(pic_t *p)
{
    if (!p) return;
    lv_image_cache_drop(&p->d);
    lv_image_header_cache_drop(&p->d);
    heap_caps_free(p);
}

/* ---- the page's pictures, kept for KEEP_MS after the last use ---- */

#define KEEP_MS     3000

static struct {
    pic_t *p;
    int key;                            /* App, picture, language */
    int users;
} s_small[2 * PER_APP];                 /* the page that goes and the one that comes */
static lv_timer_t *s_keep;

static void keep_over(lv_timer_t *t)
{
    (void)t;
    s_keep = NULL;                      /* a timer of one run */
    for (size_t i = 0; i < sizeof(s_small) / sizeof(s_small[0]); i++) {
        if (s_small[i].users) continue;
        pic_free(s_small[i].p);
        s_small[i].p = NULL;
    }
}

static int small_take(int a, int i)
{
    int key = (a * PER_APP + i) * 2 + (ui_lang() == UI_LANG_DE), at = -1;
    for (int k = 0; k < (int)(sizeof(s_small) / sizeof(s_small[0])); k++) {
        if (s_small[k].p && s_small[k].key == key) {
            s_small[k].users++;
            return k;
        }
        if (!s_small[k].users && (at < 0 || !s_small[k].p)) at = k;
    }
    if (at < 0) return -1;
    pic_free(s_small[at].p);
    s_small[at].p = pic_decode(a, i, false);
    if (!s_small[at].p) return -1;
    s_small[at].key = key;
    s_small[at].users = 1;
    return at;
}

/* ---- the large one ---- */

static lv_obj_t *s_large;

static void large_deleted(lv_event_t *e)
{
    (void)e;
    s_large = NULL;
}

static void large_close(lv_event_t *e)
{
    (void)e;
    if (s_large) lv_obj_delete_async(s_large);
}

static void large_free(lv_event_t *e)
{
    pic_free(lv_event_get_user_data(e));
}

/* the page's picture is gone (another page, a lock): the large one too */
static void small_deleted(lv_event_t *e)
{
    s_small[(int)(intptr_t)lv_event_get_user_data(e)].users--;
    if (s_large) lv_obj_delete(s_large);
    if (s_keep) lv_timer_reset(s_keep);
    else if ((s_keep = lv_timer_create(keep_over, KEEP_MS, NULL)) != NULL) lv_timer_set_repeat_count(s_keep, 1);
}

static void small_clicked(lv_event_t *e)
{
    int k = (int)(intptr_t)lv_event_get_user_data(e);
    ui_page_t *top = ui_nav_top();
    if (!top || s_large || ui_nav_busy()) return;
    s_large = ui_box(top->root);
    lv_obj_set_ignore_layout(s_large, true);
    lv_obj_set_size(s_large, UI_W, UI_H - UI_DOCK_H);
    lv_obj_set_pos(s_large, 0, 0);
    lv_obj_set_style_bg_color(s_large, UI_COL(UI_C_BACKGROUND), 0);
    lv_obj_set_style_bg_opa(s_large, LV_OPA_COVER, 0);
    lv_obj_set_clickable(s_large, true);
    lv_obj_add_event_cb(s_large, large_close, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(s_large, large_deleted, LV_EVENT_DELETE, NULL);
    pic_t *p = pic_decode(k / PER_APP, k % PER_APP, true);
    if (!p) {
        lv_obj_delete(s_large);
        return;
    }
    lv_obj_t *o = lv_image_create(s_large);
    lv_image_set_src(o, &p->d);
    lv_obj_center(o);
    lv_obj_add_event_cb(o, large_free, LV_EVENT_DELETE, p);
}

lv_obj_t *ui_app_preview(lv_obj_t *parent, ui_app_t a, int i, const char *name)
{
    if (i < 0 || i >= ui_app_preview_count(a)) return NULL;
    int k = small_take((int)a, i);
    if (k < 0) return NULL;
    lv_obj_t *o = lv_image_create(parent);
    lv_image_set_src(o, &s_small[k].p->d);
    lv_obj_set_clickable(o, true);
    lv_obj_add_event_cb(o, small_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)((int)a * PER_APP + i));
    lv_obj_add_event_cb(o, small_deleted, LV_EVENT_DELETE, (void *)(intptr_t)k);
    ui_a11y_name(o, name);
    return o;
}
