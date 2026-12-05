/**
 * SimpleGo - ui_spring.h
 * The springs of the approved motion prototypes as LVGL animation paths.
 *
 * A spring of mass 1 with stiffness k and damping ratio r, as mkSpring in
 * GoReference-approved-390x844.dc.html: w = sqrt(k); underdamped (r < 1):
 *   x(t) = 1 - e^(-r w t) (cos(wd t) + (r w / wd) sin(wd t)),
 *   wd = w sqrt(1 - r^2);
 * critically damped (r = 1): x(t) = 1 - e^(-w t) (1 + w t).
 * Its duration is the first time T (from 0.05 s in 0.01 s steps) after
 * which |1 - x| stays below 0.002 for 0.3 s. The overshoot of the
 * underdamped springs is part of the design: path values go past the
 * end value and come back.
 *
 * The test build can slow every motion down by a factor (the
 * prototypes' slowMotion): ui_ms() scales a duration or delay.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef UI_SPRING_H
#define UI_SPRING_H

#include <stdint.h>
#include "lvgl.h"

typedef enum {
    UI_SPRING_STAGE = 0,    /* 260, 1     menu slide in and out */
    UI_SPRING_GO,           /* 320, 0.72  GO pill snapping back */
    UI_SPRING_PRESS,        /* 700, 0.70  GO press scale */
    UI_SPRING_ITEM,         /* 150, 0.86  tiles and rows rising in */
    UI_SPRING_OPEN,         /* 300, 0.80  (reserve) */
    UI_SPRING_CLOSE,        /* 450, 1     (reserve) */
    UI_SPRING_MSG,          /* 220, 0.78  message bubbles */
    UI_SPRING_COUNT,
} ui_spring_t;

/** Compute the springs' durations and curves (once, before any use) */
void ui_spring_init(void);

/** Duration of a spring in ms (slow motion included) */
uint32_t ui_spring_ms(ui_spring_t s);

/** Use a spring on an animation: path and duration. Keep the anim's
 *  user_data free: the path reads the spring from it. */
void ui_spring_anim(lv_anim_t *a, ui_spring_t s);

/** A style transition along a spring (the duration as it is now: slow
 *  motion set later does not change it). props ends with 0. */
void ui_spring_transition(lv_style_transition_dsc_t *tr, const lv_style_prop_t props[], ui_spring_t s);

/** The spring's progress at t ms (slow motion included): 0 at t <= 0,
 *  1024 at the end, above 1024 while it overshoots */
int32_t ui_spring_at(ui_spring_t s, int32_t t_ms);

/** cubic-bezier(x1, y1, x2, y2) at t (0..1024) as 0..1024, for
 *  progress that is computed by hand (the CSS curves of the prototypes) */
int32_t ui_bezier(int32_t t, float x1, float y1, float x2, float y2);

/** Slow motion (test builds): every duration and delay times k (1..8) */
void ui_slow_set(int k);
int ui_slow(void);

/** A duration or delay of the design, slow motion included */
static inline uint32_t ui_ms(uint32_t ms)
{
    return ms * (uint32_t)ui_slow();
}

#endif /* UI_SPRING_H */
