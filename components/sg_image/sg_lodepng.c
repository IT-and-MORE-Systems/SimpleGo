/**
 * SimpleGo - sg_lodepng.c
 * LodePNG compiled as C (lodepng.cpp is C as well), with its memory taken
 * from the counted memory of the decode that runs on this thread.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include <stddef.h>
#include "sg_lodepng.h"
#include "sg_image_int.h"

static __thread img_mem_t *t_mem;

void img_png_set_mem(img_mem_t *m)
{
    t_mem = m;
}

void *lodepng_malloc(size_t size)
{
    return t_mem ? img_alloc(t_mem, size) : NULL;
}

void *lodepng_realloc(void *ptr, size_t new_size)
{
    return t_mem ? img_realloc(t_mem, ptr, new_size) : NULL;
}

void lodepng_free(void *ptr)
{
    img_free(t_mem, ptr);
}

#include "lodepng.cpp"
