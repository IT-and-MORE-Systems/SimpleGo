/**
 * SimpleGo - sg_image.c
 * JPEG and PNG into a box of the screen (see sg_image.h).
 *
 * JPEG: libjpeg-turbo reads the header; sg_image refuses what it does not
 * take, picks the largest DCT scale (1/8, 1/4, 1/2) whose output still
 * covers the box and decodes at that size into one RGB buffer. PNG:
 * LodePNG after its header was checked; transparency is laid on the
 * background. Both then go through one resampler: area average when it
 * shrinks, bilinear when it grows, the EXIF orientation applied by
 * reading the source turned.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include <setjmp.h>
#include <stdio.h>
#include <string.h>

#define JPEG_INTERNALS
#include "jinclude.h"
#include "jpeglib.h"
#include "jerror.h"

#include "sg_lodepng.h"
#include "sg_image.h"
#include "sg_image_int.h"

#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#endif

#define MAX_SCANS 500 /* progressive scans, as TurboJPEG's scan limit */
#define MAX_WARNINGS 100

/* ---- cancel ---- */

static uint32_t s_cancel_gen;
static int s_busy;
static void (*s_pause)(void);

void sg_image_set_pause(void (*pause)(void))
{
    s_pause = pause;
}

void sg_image_cancel_all(void)
{
    __atomic_add_fetch(&s_cancel_gen, 1, __ATOMIC_SEQ_CST);
}

int sg_image_busy(void)
{
    return __atomic_load_n(&s_busy, __ATOMIC_SEQ_CST);
}

bool img_cancelled(const img_mem_t *m)
{
    return __atomic_load_n(&s_cancel_gen, __ATOMIC_SEQ_CST) != m->gen;
}

const char *sg_image_strerror(int err)
{
    switch (err) {
    case SG_IMAGE_OK: return "ok";
    case SG_IMAGE_ERR_ARG: return "bad argument";
    case SG_IMAGE_ERR_FORMAT: return "not a JPEG or PNG picture";
    case SG_IMAGE_ERR_CORRUPT: return "picture damaged or cut off";
    case SG_IMAGE_ERR_UNSUPPORTED: return "picture kind not supported";
    case SG_IMAGE_ERR_DIMENSIONS: return "picture size not allowed";
    case SG_IMAGE_ERR_NOMEM: return "picture needs more memory than allowed";
    case SG_IMAGE_ERR_CANCELLED: return "cancelled";
    default: return "unknown error";
    }
}

/* ---- the source every format ends in: RGB, 3 bytes, stored orientation ---- */

typedef struct {
    const uint8_t *rgb;
    uint32_t w, h; /* as stored */
    size_t stride;
} src_t;

typedef struct {
    const uint8_t *data;
    size_t len;
    const sg_image_reader_t *rd;   /* Phone 19u: a JPEG read in steps instead of data */
    uint16_t box_w, box_h;
    sg_image_fit_t fit;
    sg_image_pixfmt_t pixfmt;
    uint32_t max_pixels;
    uint32_t bg;
    img_mem_t mem;
    sg_image_t *out;
    /* held across a longjmp: only what lives in this struct */
    uint8_t *buf;
    size_t coef_bytes;
    unsigned min_denom, denom; /* JPEG: the smallest scale to try; the one used */
    const sg_image_out_alloc_t *oa; /* the caller's place for the result */
} ctx_t;

/* the result's pixels: the caller's place if it has one, else the heap */
static uint8_t *out_take(ctx_t *c, size_t n, const sg_image_out_alloc_t **from)
{
    *from = NULL;
    if (c->oa && c->oa->take) {
        uint8_t *p = c->oa->take(c->oa->ctx, n);
        if (p) {
            *from = c->oa;
            return p;
        }
    }
    return img_alloc_out(&c->mem, n);
}

static void out_give(ctx_t *c, uint8_t *p, size_t n, const sg_image_out_alloc_t *from)
{
    if (!p) return;
    if (from) from->give(from->ctx, p, n);
    else img_free_out(&c->mem, p);
}

/* sg_jdcoefct.c: the compact coefficient buffer of a multi-scan JPEG, or
 * libjpeg-turbo's full one (TRUE) for the next decode on this thread */
size_t sg_jcoef_compact_bytes(j_decompress_ptr cinfo);
void sg_jcoef_full_buffer(boolean on);

/* which buffer: 0 the full one when it fits, else the compact one; 1 the
 * full one; 2 the compact one (a test compares them) */
static __thread int t_coef_mode;
void sg_image_test_coef(int mode)
{
    t_coef_mode = mode;
}

static bool dims_ok(uint32_t w, uint32_t h, uint32_t max_pixels)
{
    if (w == 0 || h == 0 || w > 65535 || h > 65535) return false;
    if ((uint64_t)w * h > max_pixels) return false;
    uint32_t lo = w < h ? w : h, hi = w < h ? h : w;
    return (uint64_t)hi <= (uint64_t)lo * SG_IMAGE_MAX_ASPECT;
}

static bool transposed(uint8_t orientation)
{
    return orientation >= 5 && orientation <= 8;
}

/* ---- resampler ---- */

/* per output index on one axis: taps into the oriented source */
typedef struct {
    uint32_t *first; /* index into off/w */
    uint8_t *count;
    int32_t *pos;    /* oriented source index of each tap */
    uint16_t *w;     /* weights of one output index sum to 4096 */
} axis_t;

#define WSUM 4096

static int axis_build(img_mem_t *m, axis_t *a, uint32_t n_out, uint32_t n_src, double off, double step)
{
    uint32_t per = step >= 1.0 ? (uint32_t)step + 3 : 2;
    if (per > 255) return SG_IMAGE_ERR_DIMENSIONS;
    size_t total = (size_t)n_out * per;
    a->first = img_alloc(m, n_out * sizeof(uint32_t));
    a->count = img_alloc(m, n_out);
    a->pos = img_alloc(m, total * sizeof(int32_t));
    a->w = img_alloc(m, total * sizeof(uint16_t));
    if (!a->first || !a->count || !a->pos || !a->w) return SG_IMAGE_ERR_NOMEM;
    uint32_t k = 0;
    for (uint32_t i = 0; i < n_out; i++) {
        double lo = off + i * step, hi = lo + step;
        a->first[i] = k;
        uint32_t c = 0;
        uint32_t sum = 0;
        if (step >= 1.0) {
            /* area: every source pixel the span touches, by how much */
            int32_t p0 = (int32_t)lo, p1 = (int32_t)hi;
            if (p1 < hi) p1++;
            for (int32_t p = p0; p < p1 && c < per; p++) {
                double a0 = p > lo ? p : lo, a1 = p + 1 < hi ? p + 1 : hi;
                if (a1 <= a0) continue;
                uint32_t wt = (uint32_t)((a1 - a0) / step * WSUM + 0.5);
                if (wt == 0) continue;
                int32_t q = p < 0 ? 0 : p >= (int32_t)n_src ? (int32_t)n_src - 1 : p;
                a->pos[k + c] = q;
                a->w[k + c] = (uint16_t)wt;
                sum += wt;
                c++;
            }
        } else {
            /* bilinear between the two nearest source pixels */
            double cpos = lo + step / 2 - 0.5;
            if (cpos < 0) cpos = 0;
            if (cpos > n_src - 1) cpos = n_src - 1;
            int32_t p = (int32_t)cpos;
            double f = cpos - p;
            int32_t q = p + 1 < (int32_t)n_src ? p + 1 : p;
            uint32_t w1 = (uint32_t)(f * WSUM + 0.5);
            a->pos[k] = p;
            a->w[k] = (uint16_t)(WSUM - w1);
            a->pos[k + 1] = q;
            a->w[k + 1] = (uint16_t)w1;
            c = 2;
            sum = WSUM;
        }
        if (c == 0) {
            int32_t q = (int32_t)lo;
            a->pos[k] = q < 0 ? 0 : q >= (int32_t)n_src ? (int32_t)n_src - 1 : q;
            a->w[k] = WSUM;
            c = 1;
            sum = WSUM;
        }
        /* rounding: the largest tap takes the difference */
        uint32_t big = k;
        for (uint32_t t = k; t < k + c; t++)
            if (a->w[t] > a->w[big]) big = t;
        a->w[big] = (uint16_t)(a->w[big] + (int32_t)WSUM - (int32_t)sum);
        a->count[i] = (uint8_t)c;
        k += c;
    }
    return SG_IMAGE_OK;
}

static void axis_free(img_mem_t *m, axis_t *a)
{
    img_free(m, a->first);
    img_free(m, a->count);
    img_free(m, a->pos);
    img_free(m, a->w);
    memset(a, 0, sizeof(*a));
}

static void put_pixel(uint8_t *d, sg_image_pixfmt_t f, uint32_t r, uint32_t g, uint32_t b)
{
    switch (f) {
    case SG_IMAGE_RGB888: d[0] = (uint8_t)r; d[1] = (uint8_t)g; d[2] = (uint8_t)b; break;
    case SG_IMAGE_BGR888: d[0] = (uint8_t)b; d[1] = (uint8_t)g; d[2] = (uint8_t)r; break;
    case SG_IMAGE_RGB565: {
        uint16_t v = (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
        memcpy(d, &v, 2);
        break;
    }
    }
}

/* src (stored orientation) -> c->out, turned and scaled into the box */
static int resample(ctx_t *c, const src_t *s, uint8_t orientation)
{
    img_mem_t *m = &c->mem;
    bool tr = transposed(orientation);
    uint32_t ow = tr ? s->h : s->w, oh = tr ? s->w : s->h; /* oriented source */
    double sx = (double)c->box_w / ow, sy = (double)c->box_h / oh;
    uint32_t dw, dh;
    double offx = 0, offy = 0, stepx, stepy;
    if (c->fit == SG_IMAGE_COVER) {
        double sc = sx > sy ? sx : sy;
        dw = c->box_w;
        dh = c->box_h;
        stepx = stepy = 1.0 / sc;
        offx = (ow - dw * stepx) / 2;
        offy = (oh - dh * stepy) / 2;
    } else {
        double sc = sx < sy ? sx : sy;
        double fw = ow * sc + 0.5, fh = oh * sc + 0.5;
        dw = fw < 1 ? 1 : fw > c->box_w ? c->box_w : (uint32_t)fw;
        dh = fh < 1 ? 1 : fh > c->box_h ? c->box_h : (uint32_t)fh;
        stepx = (double)ow / dw;
        stepy = (double)oh / dh;
    }

    /* the source read turned: pixel (u, v) of the oriented picture */
    ptrdiff_t rs = (ptrdiff_t)s->stride, px = 3;
    ptrdiff_t W1 = (ptrdiff_t)s->w - 1, H1 = (ptrdiff_t)s->h - 1;
    ptrdiff_t base, du, dv;
    switch (orientation) {
    default:
    case 1: base = 0;                 du = px;  dv = rs;  break;
    case 2: base = W1 * px;           du = -px; dv = rs;  break;
    case 3: base = W1 * px + H1 * rs; du = -px; dv = -rs; break;
    case 4: base = H1 * rs;           du = px;  dv = -rs; break;
    case 5: base = 0;                 du = rs;  dv = px;  break;
    case 6: base = H1 * rs;           du = -rs; dv = px;  break;
    case 7: base = W1 * px + H1 * rs; du = -rs; dv = -px; break;
    case 8: base = W1 * px;           du = rs;  dv = -px; break;
    }

    axis_t ax = { 0 }, ay = { 0 };
    int rc = axis_build(m, &ax, dw, ow, offx, stepx);
    if (rc == SG_IMAGE_OK) rc = axis_build(m, &ay, dh, oh, offy, stepy);
    uint32_t bpp = c->pixfmt == SG_IMAGE_RGB565 ? 2 : 3;
    uint8_t *dst = NULL;
    const sg_image_out_alloc_t *from = NULL;
    if (rc == SG_IMAGE_OK) {
        dst = out_take(c, (size_t)dw * dh * bpp, &from);
        if (!dst) rc = SG_IMAGE_ERR_NOMEM;
    }
    for (uint32_t y = 0; rc == SG_IMAGE_OK && y < dh; y++) {
        if (s_pause) s_pause();
        if (img_cancelled(m)) {
            rc = SG_IMAGE_ERR_CANCELLED;
            break;
        }
        uint32_t fy = ay.first[y], ny = ay.count[y];
        uint8_t *drow = dst + (size_t)y * dw * bpp;
        for (uint32_t x = 0; x < dw; x++) {
            uint32_t fx = ax.first[x], nx = ax.count[x];
            uint32_t acc[3] = { 0, 0, 0 };
            for (uint32_t ty = 0; ty < ny; ty++) {
                const uint8_t *row = s->rgb + base + ay.pos[fy + ty] * dv;
                uint32_t rsum[3] = { 0, 0, 0 };
                for (uint32_t tx = 0; tx < nx; tx++) {
                    const uint8_t *p = row + ax.pos[fx + tx] * du;
                    uint32_t wt = ax.w[fx + tx];
                    rsum[0] += wt * p[0];
                    rsum[1] += wt * p[1];
                    rsum[2] += wt * p[2];
                }
                uint32_t wy = ay.w[fy + ty];
                acc[0] += (rsum[0] >> 4) * wy;
                acc[1] += (rsum[1] >> 4) * wy;
                acc[2] += (rsum[2] >> 4) * wy;
            }
            uint32_t r = (acc[0] + (1u << 19)) >> 20, g = (acc[1] + (1u << 19)) >> 20, b = (acc[2] + (1u << 19)) >> 20;
            put_pixel(drow + (size_t)x * bpp, c->pixfmt, r > 255 ? 255 : r, g > 255 ? 255 : g, b > 255 ? 255 : b);
        }
    }
    axis_free(m, &ax);
    axis_free(m, &ay);
    if (rc != SG_IMAGE_OK) {
        out_give(c, dst, (size_t)dw * dh * bpp, from);
        return rc;
    }
    sg_image_t *o = c->out;
    o->pixels = dst;
    o->out_alloc = from;
    o->len = (size_t)dw * dh * bpp;
    o->width = (uint16_t)dw;
    o->height = (uint16_t)dh;
    o->stride = dw * bpp;
    o->pixfmt = c->pixfmt;
    o->orientation = orientation;
    return SG_IMAGE_OK;
}

/* ---- EXIF orientation (APP1 "Exif\0\0", IFD0 tag 0x0112) ---- */

static uint32_t rd16(const uint8_t *p, bool le)
{
    return le ? (uint32_t)p[0] | (uint32_t)p[1] << 8 : (uint32_t)p[0] << 8 | p[1];
}

static uint32_t rd32(const uint8_t *p, bool le)
{
    return le ? rd16(p, true) | rd16(p + 2, true) << 16 : rd16(p, false) << 16 | rd16(p + 2, false);
}

static uint8_t exif_orientation(const uint8_t *d, size_t n)
{
    if (n < 6 + 8 || memcmp(d, "Exif\0\0", 6) != 0) return 1;
    const uint8_t *t = d + 6;
    size_t tn = n - 6;
    bool le;
    if (t[0] == 'I' && t[1] == 'I') le = true;
    else if (t[0] == 'M' && t[1] == 'M') le = false;
    else return 1;
    if (rd16(t + 2, le) != 42) return 1;
    uint32_t ifd = rd32(t + 4, le);
    if (ifd < 8 || ifd > tn - 2) return 1;
    uint32_t cnt = rd16(t + ifd, le);
    if ((uint64_t)cnt * 12 > tn - ifd - 2) return 1;
    for (uint32_t i = 0; i < cnt; i++) {
        const uint8_t *e = t + ifd + 2 + i * 12;
        if (rd16(e, le) != 0x0112) continue;
        if (rd16(e + 2, le) != 3 || rd32(e + 4, le) != 1) return 1; /* SHORT, count 1 */
        uint32_t v = rd16(e + 8, le);
        return v >= 1 && v <= 8 ? (uint8_t)v : 1;
    }
    return 1;
}

/* ---- JPEG ---- */

typedef struct {
    struct jpeg_error_mgr pub;
    jmp_buf jb;
    int fail; /* an sg_image_err_t when sg_image stopped it, else 0 */
} jerr_t;

typedef struct {
    struct jpeg_progress_mgr pub;
    ctx_t *c;
} jprog_t;

static void j_error_exit(j_common_ptr ci)
{
    longjmp(((jerr_t *)ci->err)->jb, 1);
}

static void j_output(j_common_ptr ci)
{
    (void)ci; /* nothing is printed */
}

/* a warning about damaged data refuses the picture */
static void j_emit(j_common_ptr ci, int level)
{
    jerr_t *e = (jerr_t *)ci->err;
    if (level >= 0) return;
    e->pub.num_warnings++;
    switch (e->pub.msg_code) {
    case JWRN_EXTRANEOUS_DATA: /* bytes before a marker: many cameras */
    case JWRN_JFIF_MAJOR:
    case JWRN_ADOBE_XFORM:
    case JWRN_BOGUS_ICC:
        if (e->pub.num_warnings <= MAX_WARNINGS) return;
        break;
    default:
        break;
    }
    e->fail = SG_IMAGE_ERR_CORRUPT;
    longjmp(e->jb, 1);
}

static void j_progress(j_common_ptr ci)
{
    jprog_t *p = (jprog_t *)ci->progress;
    jerr_t *e = (jerr_t *)ci->err;
    j_decompress_ptr d = (j_decompress_ptr)ci;
    if (s_pause) s_pause();
    if (img_cancelled(&p->c->mem)) {
        e->fail = SG_IMAGE_ERR_CANCELLED;
        longjmp(e->jb, 1);
    }
    if (d->input_scan_number > MAX_SCANS) {
        e->fail = SG_IMAGE_ERR_CORRUPT;
        longjmp(e->jb, 1);
    }
#ifdef ESP_PLATFORM
    /* a long decode (a large progressive picture takes seconds) gives way
     * for a tick every 100 ms: the idle task of its core (the task
     * watchdog) and the tasks below it run */
    static __thread TickType_t t_yield;
    TickType_t now = xTaskGetTickCount();
    if (now - t_yield >= pdMS_TO_TICKS(100)) {
        if (t_yield) vTaskDelay(1);
        t_yield = xTaskGetTickCount();
    }
#endif
}

static int j_map(const jerr_t *e)
{
    if (e->fail) return e->fail;
    switch (e->pub.msg_code) {
    case JERR_NOT_COMPILED:
    case JERR_ARITH_NOTIMPL:
    case JERR_CONVERSION_NOTIMPL:
        return SG_IMAGE_ERR_UNSUPPORTED;
    case JERR_OUT_OF_MEMORY:
    case JERR_NO_BACKING_STORE:
        return SG_IMAGE_ERR_NOMEM;
    case JERR_IMAGE_TOO_BIG:
    case JERR_WIDTH_OVERFLOW:
        return SG_IMAGE_ERR_DIMENSIONS;
    default:
        return SG_IMAGE_ERR_CORRUPT;
    }
}

/* the bytes libjpeg-turbo holds for the coefficients of a multi-scan JPEG */
static size_t jpeg_coef_bytes(j_decompress_ptr ci)
{
    size_t total = 0;
    for (int i = 0; i < ci->num_components; i++) {
        jpeg_component_info *cp = &ci->comp_info[i];
        size_t bw = (size_t)jround_up((long)cp->width_in_blocks, (long)cp->h_samp_factor);
        size_t bh = (size_t)jround_up((long)cp->height_in_blocks, (long)cp->v_samp_factor);
        total += bw * bh * sizeof(JBLOCK);
    }
    return total;
}

/* checks the header; out: the stored size, orientation, progressive */
static int jpeg_header_checks(j_decompress_ptr ci, uint32_t max_pixels)
{
    if (ci->data_precision != 8) return SG_IMAGE_ERR_UNSUPPORTED;
    if (ci->master->lossless || ci->arith_code) return SG_IMAGE_ERR_UNSUPPORTED;
    switch (ci->jpeg_color_space) {
    case JCS_GRAYSCALE:
        if (ci->num_components != 1) return SG_IMAGE_ERR_UNSUPPORTED;
        break;
    case JCS_YCbCr:
    case JCS_RGB:
        if (ci->num_components != 3) return SG_IMAGE_ERR_UNSUPPORTED;
        break;
    default: /* CMYK, YCCK, unknown */
        return SG_IMAGE_ERR_UNSUPPORTED;
    }
    if (!dims_ok(ci->image_width, ci->image_height, max_pixels)) return SG_IMAGE_ERR_DIMENSIONS;
    return SG_IMAGE_OK;
}

static uint8_t jpeg_orientation(j_decompress_ptr ci)
{
    for (jpeg_saved_marker_ptr mk = ci->marker_list; mk; mk = mk->next)
        if (mk->marker == JPEG_APP0 + 1) {
            uint8_t o = exif_orientation(mk->data, mk->data_length);
            if (o != 1) return o;
        }
    return 1;
}

static void jpeg_setup(ctx_t *c, struct jpeg_decompress_struct *ci, jerr_t *e, jprog_t *pg)
{
    memset(e, 0, sizeof(*e));
    ci->err = jpeg_std_error(&e->pub);
    e->pub.error_exit = j_error_exit;
    e->pub.output_message = j_output;
    e->pub.emit_message = j_emit;
    ci->client_data = &c->mem;
    pg->pub.progress_monitor = j_progress;
    pg->c = c;
}

/* ---- Phone 19u: a JPEG read in steps (sg_image_reader_t) ----
 * libjpeg-turbo's source manager over the caller's reader: a buffer of
 * READER_BUF from the decode's counted memory (libjpeg's permanent pool,
 * freed with the decompressor). The end of the data behaves as with a
 * buffer (a warning, which refuses the picture); a read error refuses it
 * as damaged. */
#define READER_BUF (32u * 1024u)

typedef struct {
    struct jpeg_source_mgr pub;
    const sg_image_reader_t *rd;
    JOCTET *buf;
} reader_src_t;

static void rs_init(j_decompress_ptr ci)
{
    (void)ci;
}

static boolean rs_fill(j_decompress_ptr ci)
{
    static const JOCTET eoi[2] = { 0xFF, JPEG_EOI };
    reader_src_t *s = (reader_src_t *)ci->src;
    size_t got = 0;
    if (s->rd->read(s->rd->ctx, s->buf, READER_BUF, &got) != 0) ERREXIT(ci, JERR_FILE_READ);
    if (got == 0) {
        /* as jpeg_mem_src at the end: a fake EOI after a warning */
        WARNMS(ci, JWRN_JPEG_EOF);
        s->pub.next_input_byte = eoi;
        s->pub.bytes_in_buffer = 2;
        return TRUE;
    }
    s->pub.next_input_byte = s->buf;
    s->pub.bytes_in_buffer = got;
    return TRUE;
}

static void rs_skip(j_decompress_ptr ci, long n)
{
    reader_src_t *s = (reader_src_t *)ci->src;
    if (n <= 0) return;
    while (n > (long)s->pub.bytes_in_buffer) {
        n -= (long)s->pub.bytes_in_buffer;
        (void)rs_fill(ci);
    }
    s->pub.next_input_byte += n;
    s->pub.bytes_in_buffer -= (size_t)n;
}

static void rs_term(j_decompress_ptr ci)
{
    (void)ci;
}

/* the reader from its start as the decompressor's source (after
 * jpeg_create_decompress) */
static void reader_src(j_decompress_ptr ci, const sg_image_reader_t *rd)
{
    if (!rd->rewind || rd->rewind(rd->ctx) != 0) ERREXIT(ci, JERR_FILE_READ);
    reader_src_t *s = (reader_src_t *)(*ci->mem->alloc_small)((j_common_ptr)ci, JPOOL_PERMANENT, sizeof(*s));
    memset(s, 0, sizeof(*s));
    s->buf = (JOCTET *)(*ci->mem->alloc_large)((j_common_ptr)ci, JPOOL_PERMANENT, READER_BUF);
    s->rd = rd;
    s->pub.init_source = rs_init;
    s->pub.fill_input_buffer = rs_fill;
    s->pub.skip_input_data = rs_skip;
    s->pub.resync_to_restart = jpeg_resync_to_restart;
    s->pub.term_source = rs_term;
    ci->src = &s->pub;
}

static int decode_jpeg(ctx_t *c)
{
    struct jpeg_decompress_struct ci;
    jerr_t e;
    jprog_t pg;
    memset(&ci, 0, sizeof(ci));
    jpeg_setup(c, &ci, &e, &pg);
    if (setjmp(e.jb)) {
        int rc = j_map(&e);
        jpeg_destroy_decompress(&ci);
        img_free(&c->mem, c->buf);
        c->buf = NULL;
        return rc;
    }
    jpeg_create_decompress(&ci);
    ci.progress = &pg.pub;
    if (c->rd) reader_src(&ci, c->rd);
    else jpeg_mem_src(&ci, c->data, (unsigned long)c->len);
    jpeg_save_markers(&ci, JPEG_APP0 + 1, 0xFFFF);
    if (jpeg_read_header(&ci, TRUE) != JPEG_HEADER_OK) {
        e.fail = SG_IMAGE_ERR_CORRUPT;
        longjmp(e.jb, 1);
    }
    int rc = jpeg_header_checks(&ci, c->max_pixels);
    if (rc != SG_IMAGE_OK) {
        e.fail = rc;
        longjmp(e.jb, 1);
    }
    uint8_t orient = jpeg_orientation(&ci);
    sg_image_t *o = c->out;
    o->format = SG_IMAGE_SRC_JPEG;
    o->src_width = (uint16_t)ci.image_width;
    o->src_height = (uint16_t)ci.image_height;
    o->progressive = ci.progressive_mode;

    /* the largest DCT scale whose output still covers what the box needs */
    bool tr = transposed(orient);
    double ow = tr ? ci.image_height : ci.image_width, oh = tr ? ci.image_width : ci.image_height;
    double sx = c->box_w / ow, sy = c->box_h / oh;
    double need = c->fit == SG_IMAGE_COVER ? (sx > sy ? sx : sy) : (sx < sy ? sx : sy);
    unsigned denom = 1;
    while (denom < 8 && need * (denom * 2) <= 1.0) denom *= 2;
    if (denom < c->min_denom) denom = c->min_denom;
    c->denom = denom;
    ci.scale_num = 1;
    ci.scale_denom = denom;
    ci.out_color_space = JCS_RGB;
    ci.dct_method = JDCT_ISLOW;
    ci.quantize_colors = FALSE;
    jpeg_calc_output_dimensions(&ci);
    if (ci.output_components != 3) {
        e.fail = SG_IMAGE_ERR_UNSUPPORTED;
        longjmp(e.jb, 1);
    }
    o->scale_denom = (uint8_t)denom;

    size_t stride = (size_t)ci.output_width * 3;
    /* the coefficients of every scan stay in memory: libjpeg-turbo's full
     * buffer when it fits the block (the pool, else the budget) with room
     * to spare, it is the faster one; else only those this scale's IDCT
     * reads (sg_jdcoefct.c). Refuse early what will not fit. */
    if (ci.progressive_mode || ci.inputctl->has_multiple_scans) {
        size_t whole = jpeg_coef_bytes(&ci), out = stride * ci.output_height;
        size_t room = c->mem.pool ? c->mem.pool_size : c->mem.budget;
        bool full = t_coef_mode == 1 ||
                    (t_coef_mode == 0 && whole + out + room / 8 <= room && whole + out <= c->mem.budget);
        sg_jcoef_full_buffer(full);
        c->coef_bytes = full ? whole : sg_jcoef_compact_bytes(&ci);
        if (c->coef_bytes + out > c->mem.budget) {
            e.fail = SG_IMAGE_ERR_NOMEM;
            longjmp(e.jb, 1);
        }
    }
    c->buf = img_alloc(&c->mem, stride * ci.output_height);
    if (!c->buf) {
        e.fail = SG_IMAGE_ERR_NOMEM;
        longjmp(e.jb, 1);
    }
    jpeg_start_decompress(&ci);
    while (ci.output_scanline < ci.output_height) {
        JSAMPROW row = c->buf + (size_t)ci.output_scanline * stride;
        if (jpeg_read_scanlines(&ci, &row, 1) != 1) {
            e.fail = SG_IMAGE_ERR_CORRUPT;
            longjmp(e.jb, 1);
        }
    }
    jpeg_finish_decompress(&ci);
    src_t s = { c->buf, ci.output_width, ci.output_height, stride };
    jpeg_destroy_decompress(&ci);

    rc = resample(c, &s, orient);
    img_free(&c->mem, c->buf);
    c->buf = NULL;
    return rc;
}

static int probe_jpeg(const uint8_t *data, size_t len, const sg_image_reader_t *rd, sg_image_info_t *info)
{
    ctx_t c;
    memset(&c, 0, sizeof(c));
    c.mem.budget = SG_IMAGE_MEM_BUDGET;
    c.mem.gen = __atomic_load_n(&s_cancel_gen, __ATOMIC_SEQ_CST);
    struct jpeg_decompress_struct ci;
    jerr_t e;
    jprog_t pg;
    memset(&ci, 0, sizeof(ci));
    jpeg_setup(&c, &ci, &e, &pg);
    if (setjmp(e.jb)) {
        int rc = j_map(&e);
        jpeg_destroy_decompress(&ci);
        return rc;
    }
    jpeg_create_decompress(&ci);
    if (rd) reader_src(&ci, rd);
    else jpeg_mem_src(&ci, data, (unsigned long)len);
    jpeg_save_markers(&ci, JPEG_APP0 + 1, 0xFFFF);
    if (jpeg_read_header(&ci, TRUE) != JPEG_HEADER_OK) {
        e.fail = SG_IMAGE_ERR_CORRUPT;
        longjmp(e.jb, 1);
    }
    int rc = jpeg_header_checks(&ci, SG_IMAGE_MAX_PIXELS);
    if (rc == SG_IMAGE_OK) {
        info->format = SG_IMAGE_SRC_JPEG;
        info->orientation = jpeg_orientation(&ci);
        info->progressive = ci.progressive_mode;
        bool tr = transposed(info->orientation);
        info->width = (uint16_t)(tr ? ci.image_height : ci.image_width);
        info->height = (uint16_t)(tr ? ci.image_width : ci.image_height);
        if (ci.progressive_mode || ci.inputctl->has_multiple_scans) info->coef_bytes = jpeg_coef_bytes(&ci);
    }
    jpeg_destroy_decompress(&ci);
    return rc;
}

/* ---- PNG ---- */

static int png_header(const uint8_t *data, size_t len, LodePNGState *st, unsigned *w, unsigned *h,
                      uint32_t max_pixels)
{
    unsigned err = lodepng_inspect(w, h, st, data, len);
    if (err) return SG_IMAGE_ERR_CORRUPT;
    if (!dims_ok(*w, *h, max_pixels)) return SG_IMAGE_ERR_DIMENSIONS;
    return SG_IMAGE_OK;
}

/* tRNS comes before the first IDAT; lodepng_inspect reads IHDR only */
static bool png_has_trns(const uint8_t *d, size_t n)
{
    size_t at = 8;
    while (at + 12 <= n) {
        uint32_t len = (uint32_t)d[at] << 24 | (uint32_t)d[at + 1] << 16 | (uint32_t)d[at + 2] << 8 | d[at + 3];
        const uint8_t *t = d + at + 4;
        if (memcmp(t, "tRNS", 4) == 0) return true;
        if (memcmp(t, "IDAT", 4) == 0 || len > n - at - 12) return false;
        at += 12 + (size_t)len;
    }
    return false;
}

static int decode_png(ctx_t *c)
{
    LodePNGState st;
    unsigned w = 0, h = 0;
    img_png_set_mem(&c->mem);
    lodepng_state_init(&st);
    int rc = png_header(c->data, c->len, &st, &w, &h, c->max_pixels);
    sg_image_t *o = c->out;
    o->format = SG_IMAGE_SRC_PNG;
    o->src_width = (uint16_t)w;
    o->src_height = (uint16_t)h;
    o->scale_denom = 1;

    LodePNGColorMode *in = &st.info_png.color;
    bool alpha = false;
    if (rc == SG_IMAGE_OK) {
        alpha = lodepng_is_alpha_type(in) || png_has_trns(c->data, c->len);
        /* 8-bit RGB or RGBA come out as stored, without a second buffer */
        st.info_raw.colortype = alpha ? LCT_RGBA : LCT_RGB;
        st.info_raw.bitdepth = 8;
        /* the inflated scanlines (filter byte per row), then the pixels */
        size_t bpp = lodepng_get_bpp(in);
        size_t raw = (size_t)h * (1 + ((size_t)w * bpp + 7) / 8);
        if (st.info_png.interlace_method) raw += raw / 4 + 7 * (size_t)h + 64;
        size_t outsz = (size_t)w * h * (alpha ? 4 : 3);
        size_t need = c->len + raw + outsz;
        if (raw > c->mem.budget || outsz > c->mem.budget || need > c->mem.budget) rc = SG_IMAGE_ERR_NOMEM;
        st.decoder.zlibsettings.max_output_size = raw;
    }
    unsigned char *pix = NULL;
    if (rc == SG_IMAGE_OK && img_cancelled(&c->mem)) rc = SG_IMAGE_ERR_CANCELLED;
    if (rc == SG_IMAGE_OK) {
        unsigned w2 = 0, h2 = 0;
        unsigned err = lodepng_decode(&pix, &w2, &h2, &st, c->data, c->len);
        if (err == 83) rc = SG_IMAGE_ERR_NOMEM; /* allocation failed: the budget */
        else if (err || w2 != w || h2 != h || !pix) rc = SG_IMAGE_ERR_CORRUPT;
    }
    lodepng_state_cleanup(&st);
    img_png_set_mem(NULL);
    if (rc != SG_IMAGE_OK) {
        img_free(&c->mem, pix);
        return rc;
    }
    if (alpha) {
        /* onto the background, in place: RGBA -> RGB */
        uint32_t br = (c->bg >> 16) & 0xFF, bgc = (c->bg >> 8) & 0xFF, bb = c->bg & 0xFF;
        size_t n = (size_t)w * h;
        for (size_t i = 0; i < n; i++) {
            const uint8_t *p = pix + i * 4;
            uint32_t a = p[3], na = 255 - a;
            uint8_t r = (uint8_t)((p[0] * a + br * na + 127) / 255);
            uint8_t g = (uint8_t)((p[1] * a + bgc * na + 127) / 255);
            uint8_t b = (uint8_t)((p[2] * a + bb * na + 127) / 255);
            pix[i * 3] = r;
            pix[i * 3 + 1] = g;
            pix[i * 3 + 2] = b;
        }
    }
    src_t s = { pix, w, h, (size_t)w * 3 };
    rc = resample(c, &s, 1);
    img_free(&c->mem, pix);
    return rc;
}

/* ---- the API ---- */

static sg_image_src_t sniff(const uint8_t *d, size_t n)
{
    static const uint8_t png[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
    if (n >= 3 && d[0] == 0xFF && d[1] == 0xD8 && d[2] == 0xFF) return SG_IMAGE_SRC_JPEG;
    if (n >= 8 && memcmp(d, png, 8) == 0) return SG_IMAGE_SRC_PNG;
    return 0;
}

/* the first bytes of a reader's data (from its start) */
static sg_image_src_t sniff_reader(const sg_image_reader_t *rd)
{
    uint8_t head[8];
    size_t n = 0, got = 0;
    if (!rd->read || !rd->rewind || rd->rewind(rd->ctx) != 0) return 0;
    while (n < sizeof(head)) {
        if (rd->read(rd->ctx, head + n, sizeof(head) - n, &got) != 0 || got == 0) break;
        n += got;
    }
    sg_image_src_t k = sniff(head, n);
    memset(head, 0, sizeof(head));
    return k;
}

static int decode_common(const uint8_t *data, size_t len, const sg_image_reader_t *rd, uint16_t box_w,
                         uint16_t box_h, sg_image_fit_t fit, sg_image_pixfmt_t pixfmt,
                         const sg_image_limits_t *limits, sg_image_t *out)
{
    if (!out) return SG_IMAGE_ERR_ARG;
    memset(out, 0, sizeof(*out));
    if ((rd ? !rd->read || !rd->rewind : !data || len == 0) || box_w == 0 || box_h == 0) return SG_IMAGE_ERR_ARG;
    if (fit != SG_IMAGE_COVER && fit != SG_IMAGE_FIT) return SG_IMAGE_ERR_ARG;
    if (pixfmt != SG_IMAGE_RGB888 && pixfmt != SG_IMAGE_BGR888 && pixfmt != SG_IMAGE_RGB565) return SG_IMAGE_ERR_ARG;
    sg_image_src_t kind = rd ? sniff_reader(rd) : sniff(data, len);
    if (!kind) return SG_IMAGE_ERR_FORMAT;
    if (rd && kind != SG_IMAGE_SRC_JPEG) return SG_IMAGE_ERR_FORMAT;     /* PNG: only from a buffer */

    ctx_t c;
    memset(&c, 0, sizeof(c));
    c.data = data;
    c.len = len;
    c.rd = rd;
    c.box_w = box_w;
    c.box_h = box_h;
    c.fit = fit;
    c.pixfmt = pixfmt;
    c.max_pixels = limits && limits->max_pixels ? limits->max_pixels : SG_IMAGE_MAX_PIXELS;
    c.mem.budget = limits && limits->mem_budget ? limits->mem_budget : SG_IMAGE_MEM_BUDGET;
    c.bg = limits ? limits->bg_rgb & 0xFFFFFF : 0xFFFFFF;
    c.out = out;
    if (limits && limits->pool_used) *limits->pool_used = 0;
    if (limits && limits->pool) {
        if (limits->pool_size < 4096) return SG_IMAGE_ERR_ARG;
        c.mem.pool = limits->pool;
        c.mem.pool_size = limits->pool_size;
        c.mem.heap_left = limits->heap_extra;
    }
    c.oa = limits ? limits->out_alloc : NULL;

    __atomic_add_fetch(&s_busy, 1, __ATOMIC_SEQ_CST);
    c.mem.gen = __atomic_load_n(&s_cancel_gen, __ATOMIC_SEQ_CST);
    c.min_denom = 1;
    int rc = kind == SG_IMAGE_SRC_JPEG ? decode_jpeg(&c) : decode_png(&c);
    /* not enough memory for this scale: the next smaller one, down to 1/8
     * (the whole decode again, from an empty pool) */
    bool reduced = false;
    while (kind == SG_IMAGE_SRC_JPEG && rc == SG_IMAGE_ERR_NOMEM && c.denom >= 1 && c.denom < 8 &&
           !img_cancelled(&c.mem)) {
        out_give(&c, out->pixels, out->len, out->out_alloc);
        memset(out, 0, sizeof(*out));
        if (c.mem.used != 0 || c.mem.heap_used != 0) break; /* not all of it came back */
        c.mem.pool_off = 0;
        c.mem.libjpeg_err = 0;
        c.buf = NULL;
        c.coef_bytes = 0;
        c.min_denom = c.denom * 2;
        reduced = true;
        rc = decode_jpeg(&c);
    }
    if (rc == SG_IMAGE_OK && img_cancelled(&c.mem)) rc = SG_IMAGE_ERR_CANCELLED;
    if (rc != SG_IMAGE_OK) {
        out_give(&c, out->pixels, out->len, out->out_alloc);
        memset(out, 0, sizeof(*out));
    } else {
        out->peak = c.mem.peak;
        out->coef_bytes = c.coef_bytes;
        out->heap_peak = c.mem.heap_peak;
        out->reduced = reduced;
    }
    if (limits && limits->pool_used) *limits->pool_used = c.mem.pool_hi;
    __atomic_sub_fetch(&s_busy, 1, __ATOMIC_SEQ_CST);
    return rc;
}

int sg_image_decode_ex(const uint8_t *data, size_t len, uint16_t box_w, uint16_t box_h, sg_image_fit_t fit,
                       sg_image_pixfmt_t pixfmt, const sg_image_limits_t *limits, sg_image_t *out)
{
    return decode_common(data, len, NULL, box_w, box_h, fit, pixfmt, limits, out);
}

int sg_image_decode_reader(const sg_image_reader_t *rd, uint16_t box_w, uint16_t box_h, sg_image_fit_t fit,
                           sg_image_pixfmt_t pixfmt, const sg_image_limits_t *limits, sg_image_t *out)
{
    if (!rd) {
        if (out) memset(out, 0, sizeof(*out));
        return SG_IMAGE_ERR_ARG;
    }
    return decode_common(NULL, 0, rd, box_w, box_h, fit, pixfmt, limits, out);
}

int sg_image_probe_reader(const sg_image_reader_t *rd, sg_image_info_t *info)
{
    if (!info) return SG_IMAGE_ERR_ARG;
    memset(info, 0, sizeof(*info));
    if (!rd || !rd->read || !rd->rewind) return SG_IMAGE_ERR_ARG;
    sg_image_src_t kind = sniff_reader(rd);
    if (!kind) return SG_IMAGE_ERR_FORMAT;
    if (kind != SG_IMAGE_SRC_JPEG) {
        info->format = kind;
        return SG_IMAGE_ERR_FORMAT;     /* PNG: probed from a buffer */
    }
    return probe_jpeg(NULL, 0, rd, info);
}

int sg_image_decode(const uint8_t *data, size_t len, uint16_t box_w, uint16_t box_h, sg_image_fit_t fit,
                    sg_image_pixfmt_t pixfmt, sg_image_t *out)
{
    return sg_image_decode_ex(data, len, box_w, box_h, fit, pixfmt, NULL, out);
}

void sg_image_free(sg_image_t *img)
{
    if (!img) return;
    if (img->out_alloc && img->pixels) img->out_alloc->give(img->out_alloc->ctx, img->pixels, img->len);
    else img_free(NULL, img->pixels);
    memset(img, 0, sizeof(*img));
}

int sg_image_probe(const uint8_t *data, size_t len, sg_image_info_t *info)
{
    if (!info) return SG_IMAGE_ERR_ARG;
    memset(info, 0, sizeof(*info));
    if (!data || len == 0) return SG_IMAGE_ERR_ARG;
    sg_image_src_t kind = sniff(data, len);
    if (!kind) return SG_IMAGE_ERR_FORMAT;
    if (kind == SG_IMAGE_SRC_JPEG) return probe_jpeg(data, len, NULL, info);

    img_mem_t m = { .budget = 64 * 1024 };
    LodePNGState st;
    unsigned w = 0, h = 0;
    img_png_set_mem(&m);
    lodepng_state_init(&st);
    int rc = png_header(data, len, &st, &w, &h, SG_IMAGE_MAX_PIXELS);
    lodepng_state_cleanup(&st);
    img_png_set_mem(NULL);
    if (rc != SG_IMAGE_OK) return rc;
    info->format = SG_IMAGE_SRC_PNG;
    info->width = (uint16_t)w;
    info->height = (uint16_t)h;
    info->orientation = 1;
    return SG_IMAGE_OK;
}
