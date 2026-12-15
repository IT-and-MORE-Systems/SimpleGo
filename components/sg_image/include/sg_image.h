/**
 * SimpleGo - sg_image.h
 * Decodes a received picture (JPEG or PNG) into a box of the screen.
 *
 * One call takes the file as it came (an XFTP download or the preview of
 * a chat message) and gives the pixels the screen shows: scaled into the
 * box, turned as the EXIF orientation says, in the screen's pixel format.
 *
 *   SG_IMAGE_COVER  the box is filled; what sticks out is cut off evenly
 *                   (a chat bubble, 300x200)
 *   SG_IMAGE_FIT    the whole picture inside the box, its sides in
 *                   proportion; one side equals the box (the viewer,
 *                   480x800; the preview, 405x304)
 *
 * JPEG (libjpeg-turbo): baseline and progressive, 8 bits, grey or colour.
 * Big pictures are decoded at 1/2, 1/4 or 1/8 straight from the DCT, then
 * area-averaged into the box. A progressive picture keeps, per DCT block,
 * only the coefficients that scale reads (sg_jdcoefct.c). When the memory
 * is not enough, the next smaller DCT scale is tried (reduced), down to
 * 1/8, before the picture is refused. Refused: 12 and 16 bits, lossless, arithmetic
 * coding, CMYK and YCCK, damaged and cut-off files.
 * PNG (LodePNG): every colour type and depth; transparency is laid on the
 * background colour. Sizes are checked before anything is decoded.
 *
 * Fail closed: anything not understood is refused, and nothing of a
 * refused picture is handed out. All memory comes from PSRAM (through the
 * tracked allocator sg_mem on the P4, so a profile lock frees and zeroes
 * it) and is zeroed when freed; a decode stays inside a memory budget.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#ifndef SG_IMAGE_H
#define SG_IMAGE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    SG_IMAGE_OK = 0,
    SG_IMAGE_ERR_ARG = -1,         /* a NULL pointer, an empty box */
    SG_IMAGE_ERR_FORMAT = -2,      /* neither JPEG nor PNG */
    SG_IMAGE_ERR_CORRUPT = -3,     /* damaged or cut off */
    SG_IMAGE_ERR_UNSUPPORTED = -4, /* 12/16-bit, lossless, arithmetic, CMYK */
    SG_IMAGE_ERR_DIMENSIONS = -5,  /* too many pixels or too narrow */
    SG_IMAGE_ERR_NOMEM = -6,       /* over the memory budget or out of memory */
    SG_IMAGE_ERR_CANCELLED = -7,   /* sg_image_cancel_all() */
} sg_image_err_t;

typedef enum {
    SG_IMAGE_COVER = 0,
    SG_IMAGE_FIT = 1,
} sg_image_fit_t;

typedef enum {
    SG_IMAGE_RGB888 = 0, /* bytes R, G, B */
    SG_IMAGE_BGR888 = 1, /* bytes B, G, R: LVGL 9's LV_COLOR_FORMAT_RGB888 (the P4) */
    SG_IMAGE_RGB565 = 2, /* uint16_t in the CPU's byte order: LV_COLOR_FORMAT_RGB565 */
} sg_image_pixfmt_t;

typedef enum {
    SG_IMAGE_SRC_JPEG = 1,
    SG_IMAGE_SRC_PNG = 2,
} sg_image_src_t;

/* Where a decode's result may go instead of the heap (a caller's own
 * store of fixed places, to keep the heap in large pieces): take returns
 * n bytes or NULL (then the heap, as without it); give zeroes them and
 * takes them back. */
typedef struct {
    void *(*take)(void *ctx, size_t n);
    void (*give)(void *ctx, void *p, size_t n);
    void *ctx;
} sg_image_out_alloc_t;

typedef struct {
    uint8_t *pixels;     /* width x height, rows `stride` bytes apart */
    size_t len;          /* bytes at pixels */
    uint16_t width, height;
    uint32_t stride;
    sg_image_pixfmt_t pixfmt;
    /* what was decoded */
    uint16_t src_width, src_height; /* as stored, before the orientation */
    sg_image_src_t format;
    bool progressive;     /* JPEG */
    uint8_t scale_denom;  /* JPEG decoded at 1/1, 1/2, 1/4 or 1/8 */
    uint8_t orientation;  /* EXIF 1..8 (1: as stored) */
    size_t peak;          /* most bytes the decode held at once */
    size_t coef_bytes;    /* JPEG with several scans: its coefficient buffer */
    size_t heap_peak;     /* most bytes taken from the heap past the pool */
    bool reduced;         /* a smaller DCT scale than the box asked for:
                           * the memory was not enough for the right one */
    const sg_image_out_alloc_t *out_alloc;  /* where pixels came from (NULL: the heap) */
} sg_image_t;

typedef struct {
    uint32_t max_pixels; /* stored width x height; 0: SG_IMAGE_MAX_PIXELS */
    size_t mem_budget;   /* bytes one decode may hold; 0: SG_IMAGE_MEM_BUDGET */
    uint32_t bg_rgb;     /* 0xRRGGBB under transparent PNG pixels */
    /* A block the decode works in (the P4's shared block, sg_mem.h): every
     * block of the decode is cut from it, only the result's pixels come
     * from the heap. Not zeroed here: *pool_used gets how many of its
     * first bytes were written, success or not, for the owner to zero.
     * NULL: the heap. */
    void *pool;
    size_t pool_size;
    size_t *pool_used;
    /* With a pool: bytes the decode may take from the heap once the pool
     * is full, all of it freed before the call returns (0: none). The
     * budget (mem_budget) still counts everything. */
    size_t heap_extra;
    /* The result's pixels from here first (NULL: the heap) */
    const sg_image_out_alloc_t *out_alloc;
} sg_image_limits_t;

#define SG_IMAGE_MAX_PIXELS (64u * 1024u * 1024u)
#define SG_IMAGE_MEM_BUDGET (16u * 1024u * 1024u)
#define SG_IMAGE_MAX_ASPECT 64 /* the long side at most 64 times the short one */

/* Decode into a box_w x box_h box with the default limits (white
 * background). On success *out holds the pixels: free them with
 * sg_image_free(). On failure *out is empty. */
int sg_image_decode(const uint8_t *data, size_t len, uint16_t box_w, uint16_t box_h, sg_image_fit_t fit,
                    sg_image_pixfmt_t pixfmt, sg_image_t *out);
int sg_image_decode_ex(const uint8_t *data, size_t len, uint16_t box_w, uint16_t box_h, sg_image_fit_t fit,
                       sg_image_pixfmt_t pixfmt, const sg_image_limits_t *limits, sg_image_t *out);

/* Phone 19u: a JPEG read in steps from the caller (a stored file read
 * from the card), so the whole file is never in memory: the decode holds
 * only its coefficients, its output and a 32 KB read buffer.
 *   read    up to cap bytes into buf, *got 0 at the end; non-zero: the
 *           data failed (a read error, damaged): the picture is refused
 *   rewind  back to the start (a decode at a smaller scale reads again)
 * The data must end as a JPEG file does: cut off, it is refused. PNG is
 * decoded only from a buffer: SG_IMAGE_ERR_FORMAT here (probe: with
 * info->format set). */
typedef struct {
    int (*read)(void *ctx, uint8_t *buf, size_t cap, size_t *got);
    int (*rewind)(void *ctx);
    void *ctx;
} sg_image_reader_t;
int sg_image_decode_reader(const sg_image_reader_t *rd, uint16_t box_w, uint16_t box_h, sg_image_fit_t fit,
                           sg_image_pixfmt_t pixfmt, const sg_image_limits_t *limits, sg_image_t *out);

/* Zeroes and frees the pixels; *img is empty afterwards. */
void sg_image_free(sg_image_t *img);

/* The header only: format, stored size, progressive, orientation. Checks
 * the same limits as a decode (default ones), decodes no pixel. */
typedef struct {
    sg_image_src_t format;
    uint16_t width, height; /* as shown: after the orientation */
    bool progressive;
    uint8_t orientation;
    size_t coef_bytes;      /* JPEG with several scans: the coefficient buffer a
                             * decode needs at any size (0: one scan) */
} sg_image_info_t;
int sg_image_probe(const uint8_t *data, size_t len, sg_image_info_t *info);
/* The same from a reader (Phone 19u; JPEG only, see sg_image_decode_reader) */
int sg_image_probe_reader(const sg_image_reader_t *rd, sg_image_info_t *info);

/* Every decode that is running stops with SG_IMAGE_ERR_CANCELLED and frees
 * what it held (a profile lock). sg_image_busy() counts the decodes still
 * running: the lock waits for 0 before it releases the tracked memory. */
void sg_image_cancel_all(void);

/* Called between the steps of every decode (the platform may wait a
 * moment there, while its UI moves: a scroll keeps the memory's
 * bandwidth); NULL: none */
void sg_image_set_pause(void (*pause)(void));
int sg_image_busy(void);

const char *sg_image_strerror(int err);

#ifdef __cplusplus
}
#endif

#endif /* SG_IMAGE_H */
