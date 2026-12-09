/**
 * SimpleGo - sg_image_int.h
 * Inside sg_image: the counted memory of one decode, shared by the JPEG
 * and PNG paths and libjpeg-turbo's memory back end (sg_jmem.c).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#ifndef SG_IMAGE_INT_H
#define SG_IMAGE_INT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    size_t used, peak, budget;
    uint32_t gen;   /* sg_image_cancel_all() generation at the start */
    int libjpeg_err; /* the msg_code libjpeg-turbo failed with */
} img_mem_t;

/* A block of n bytes in PSRAM, counted against m->budget (NULL when over
 * it or out of memory). m may be NULL for a block that outlives the
 * decode accounting. */
void *img_alloc(img_mem_t *m, size_t n);
void *img_realloc(img_mem_t *m, void *p, size_t n);
/* Zeroes and frees. */
void img_free(img_mem_t *m, void *p);
size_t img_size(const void *p);

bool img_cancelled(const img_mem_t *m);

/* The memory the PNG decoder allocates from (LodePNG's allocator has no
 * context; this is per thread). */
void img_png_set_mem(img_mem_t *m);

#endif /* SG_IMAGE_INT_H */
