/**
 * SimpleGo - sg_jmem.c
 * libjpeg-turbo's memory back end (in place of jmemnobs.c): every block
 * comes from the decode's counted memory (cinfo->client_data), so a JPEG
 * never takes more than the budget. There is no backing store: a
 * progressive picture whose coefficients do not fit is refused.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#define JPEG_INTERNALS
#include "jinclude.h"
#include "jpeglib.h"
#include "jmemsys.h"
#include "sg_image_int.h"

static img_mem_t *mem_of(j_common_ptr cinfo)
{
    return (img_mem_t *)cinfo->client_data;
}

GLOBAL(void *)
jpeg_get_small(j_common_ptr cinfo, size_t sizeofobject)
{
    return img_alloc(mem_of(cinfo), sizeofobject);
}

GLOBAL(void)
jpeg_free_small(j_common_ptr cinfo, void *object, size_t sizeofobject)
{
    (void)sizeofobject;
    img_free(mem_of(cinfo), object);
}

GLOBAL(void *)
jpeg_get_large(j_common_ptr cinfo, size_t sizeofobject)
{
    return img_alloc(mem_of(cinfo), sizeofobject);
}

GLOBAL(void)
jpeg_free_large(j_common_ptr cinfo, void *object, size_t sizeofobject)
{
    (void)sizeofobject;
    img_free(mem_of(cinfo), object);
}

GLOBAL(size_t)
jpeg_mem_available(j_common_ptr cinfo, size_t min_bytes_needed, size_t max_bytes_needed,
                   size_t already_allocated)
{
    (void)min_bytes_needed;
    (void)already_allocated;
    img_mem_t *m = mem_of(cinfo);
    if (!m || m->used >= m->budget) return 0;
    size_t left = m->budget - m->used;
    return left < max_bytes_needed ? left : max_bytes_needed;
}

GLOBAL(void)
jpeg_open_backing_store(j_common_ptr cinfo, backing_store_ptr info, long total_bytes_needed)
{
    (void)info;
    (void)total_bytes_needed;
    ERREXIT(cinfo, JERR_NO_BACKING_STORE);
}

GLOBAL(long)
jpeg_mem_init(j_common_ptr cinfo)
{
    img_mem_t *m = mem_of(cinfo);
    return m ? (long)m->budget : 0;
}

GLOBAL(void)
jpeg_mem_term(j_common_ptr cinfo)
{
    (void)cinfo;
}
