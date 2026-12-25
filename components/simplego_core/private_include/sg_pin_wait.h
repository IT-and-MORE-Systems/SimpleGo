/**
 * SimpleGo - sg_pin_wait.h
 * How long the next PIN check waits after wrong ones (sg_profile.c)
 *
 * Four wrong entries cost nothing; from the fifth on 30 s, 1, 2, 4 and then
 * always 5 minutes. Nothing is ever erased. Pure, for the host tests.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SG_PIN_WAIT_H
#define SG_PIN_WAIT_H

#include <stdint.h>

#define SG_PIN_FREE     5       /* wrong entries before the first wait */
#define SG_PIN_WAIT_MAX 300     /* seconds */

static inline uint32_t sg_pin_wait_s(int wrong)
{
    if (wrong < SG_PIN_FREE) return 0;
    int k = wrong - SG_PIN_FREE;
    uint32_t s = k > 4 ? SG_PIN_WAIT_MAX : 30u << k;
    return s > SG_PIN_WAIT_MAX ? SG_PIN_WAIT_MAX : s;
}

#endif /* SG_PIN_WAIT_H */
