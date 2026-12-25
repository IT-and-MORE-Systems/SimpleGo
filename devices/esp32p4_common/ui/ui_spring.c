/**
 * SimpleGo - ui_spring.c
 * Spring curves as LVGL animation paths (see ui_spring.h).
 *
 * Each spring is sampled once into a table of 128 steps over its
 * duration; the path interpolates linearly between them (the prototypes
 * hand the browser 61 points of the same curve).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_spring.h"

#include <math.h>
#include "esp_log.h"

static const char *TAG = "UI_SPRING";

#define STEPS   128

typedef struct {
    float k, ratio;
    uint32_t ms;                /* duration at normal speed */
    int16_t lut[STEPS + 1];     /* x(t) * 1024 */
} spring_t;

static spring_t s_spring[UI_SPRING_COUNT] = {
    [UI_SPRING_STAGE] = { 260, 1.0f },
    [UI_SPRING_GO]    = { 320, 0.72f },
    [UI_SPRING_PRESS] = { 700, 0.70f },
    [UI_SPRING_ITEM]  = { 150, 0.86f },
    [UI_SPRING_OPEN]  = { 300, 0.80f },
    [UI_SPRING_CLOSE] = { 450, 1.0f },
    [UI_SPRING_MSG]   = { 220, 0.78f },
};
static int s_slow = 1;
static bool s_ready;

static float spring_x(const spring_t *s, float t)
{
    float w = sqrtf(s->k);
    if (s->ratio < 1.0f) {
        float wd = w * sqrtf(1.0f - s->ratio * s->ratio);
        return 1.0f - expf(-s->ratio * w * t) * (cosf(wd * t) + (s->ratio * w / wd) * sinf(wd * t));
    }
    return 1.0f - expf(-w * t) * (1.0f + w * t);
}

void ui_spring_init(void)
{
    if (s_ready) return;
    for (int i = 0; i < UI_SPRING_COUNT; i++) {
        spring_t *s = &s_spring[i];
        /* mkSpring: the first T after which |1 - x| < 0.002 for 0.3 s */
        float T = 0.05f;
        while (T < 3.0f) {
            bool ok = true;
            for (float t = T; t < T + 0.3f; t += 0.01f) {
                if (fabsf(1.0f - spring_x(s, t)) > 0.002f) {
                    ok = false;
                    break;
                }
            }
            if (ok) break;
            T += 0.01f;
        }
        s->ms = (uint32_t)lroundf(T * 1000.0f);
        for (int n = 0; n <= STEPS; n++) {
            float v = n == STEPS ? 1.0f : spring_x(s, T * n / STEPS);
            s->lut[n] = (int16_t)lroundf(v * 1024.0f);
        }
        int16_t peak = 0;
        for (int n = 0; n <= STEPS; n++) {
            if (s->lut[n] > peak) peak = s->lut[n];
        }
        ESP_LOGI(TAG, "spring %d (%.0f, %.2f): %lu ms, peak %d.%03d", i, (double)s->k, (double)s->ratio,
                 (unsigned long)s->ms, peak / 1024, (peak % 1024) * 1000 / 1024);
    }
    s_ready = true;
}

static int32_t lut_at(const spring_t *s, int32_t t, int32_t dur)
{
    if (t <= 0) return 0;
    if (t >= dur) return 1024;
    int32_t pos = (int32_t)((int64_t)t * STEPS * 256 / dur);
    int32_t i = pos >> 8, f = pos & 0xFF;
    return s->lut[i] + (((s->lut[i + 1] - s->lut[i]) * f) >> 8);
}

uint32_t ui_spring_ms(ui_spring_t s)
{
    return ui_ms(s_spring[s].ms);
}

static int32_t spring_path(const lv_anim_t *a)
{
    const spring_t *s = a->user_data;
    if (!s) return a->end_value;
    int32_t v = lut_at(s, a->act_time, a->duration);
    return a->start_value + (int32_t)(((int64_t)(a->end_value - a->start_value) * v) >> 10);
}

void ui_spring_anim(lv_anim_t *a, ui_spring_t s)
{
    lv_anim_set_user_data(a, &s_spring[s]);
    lv_anim_set_path_cb(a, spring_path);
    lv_anim_set_duration(a, ui_spring_ms(s));
}

void ui_spring_transition(lv_style_transition_dsc_t *tr, const lv_style_prop_t props[], ui_spring_t s)
{
    lv_style_transition_dsc_init(tr, props, spring_path, ui_spring_ms(s), 0, &s_spring[s]);
}

int32_t ui_spring_at(ui_spring_t s, int32_t t_ms)
{
    return lut_at(&s_spring[s], t_ms, (int32_t)ui_spring_ms(s));
}

int32_t ui_bezier(int32_t t, float x1, float y1, float x2, float y2)
{
    if (t <= 0) return 0;
    if (t >= 1024) return 1024;
    float x = t / 1024.0f;
    /* solve bx(u) = x by bisection: monotonic for 0 <= x1, x2 <= 1 */
    float lo = 0.0f, hi = 1.0f, u = x;
    for (int i = 0; i < 18; i++) {
        float iu = 1.0f - u;
        float bx = 3 * iu * iu * u * x1 + 3 * iu * u * u * x2 + u * u * u;
        if (bx < x) lo = u;
        else hi = u;
        u = (lo + hi) * 0.5f;
    }
    float iu = 1.0f - u;
    float by = 3 * iu * iu * u * y1 + 3 * iu * u * u * y2 + u * u * u;
    return (int32_t)lroundf(by * 1024.0f);
}

void ui_slow_set(int k)
{
    s_slow = k < 1 ? 1 : k > 8 ? 8 : k;
    ESP_LOGI(TAG, "slow motion x%d", s_slow);
}

int ui_slow(void)
{
    return s_slow;
}
