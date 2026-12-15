/*
 * Host test for sg_image (components/sg_image): JPEG baseline and
 * progressive at every DCT scale, grey, 4:4:4 / 4:2:2 / 4:2:0, the eight
 * EXIF orientations (little and big endian), PNG in every colour type,
 * depth and Adam7, transparency on the background, the three pixel
 * formats, cover and fit, and the refusals: CMYK, 12-bit, lossless,
 * arithmetic, 1x65535, huge headers, the memory budget, a zlib bomb,
 * every cut of a file, random damage, cancel.
 *
 * The pictures are made by gen_image_vectors.py (tests/host/vectors/image):
 * red top left, green top right, blue bottom left, light grey bottom right.
 * Every heap block of sg_image is counted (sg_image_host_alloc): each case
 * must give back what it took.
 *
 * usage: test_sg_image VECTOR_DIR
 *
 * SPDX-License-Identifier: AGPL-3.0
 */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sg_image.h"

static int g_fail, g_ok;
#define CHECK(cond, name) do { \
    if (cond) { g_ok++; if (g_verbose) printf("ok   %s\n", name); } \
    else { printf("FAIL %s (line %d)\n", name, __LINE__); g_fail++; } \
} while (0)
static int g_verbose = 1;

/* ---- counted heap ---- */
static long s_blocks;
static size_t s_bytes, s_peak;
static pthread_mutex_t s_mx = PTHREAD_MUTEX_INITIALIZER;
typedef struct { size_t n; size_t pad; } mhdr_t;
void *sg_image_host_alloc(size_t n)
{
    mhdr_t *h = malloc(sizeof(mhdr_t) + n);
    if (!h) return NULL;
    h->n = n;
    pthread_mutex_lock(&s_mx);
    s_blocks++;
    s_bytes += n;
    if (s_bytes > s_peak) s_peak = s_bytes;
    pthread_mutex_unlock(&s_mx);
    return h + 1;
}
void sg_image_host_free(void *p)
{
    if (!p) return;
    mhdr_t *h = (mhdr_t *)p - 1;
    /* sg_image zeroes every block before it frees it */
    const uint8_t *b = (const uint8_t *)(h + 1);
    for (size_t i = 0; i < h->n; i++)
        if (b[i]) { printf("FAIL a block was freed without being zeroed\n"); g_fail++; break; }
    pthread_mutex_lock(&s_mx);
    s_blocks--;
    s_bytes -= h->n;
    pthread_mutex_unlock(&s_mx);
    free(h);
}

/* ---- vectors ---- */
static const char *g_dir;
typedef struct { uint8_t *d; size_t n; } buf_t;
static buf_t load(const char *name)
{
    char p[512];
    snprintf(p, sizeof(p), "%s/%s", g_dir, name);
    buf_t b = { 0 };
    FILE *f = fopen(p, "rb");
    if (!f) { printf("FAIL cannot read %s\n", p); g_fail++; exit(2); }
    fseek(f, 0, SEEK_END);
    b.n = (size_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    b.d = malloc(b.n ? b.n : 1);
    if (fread(b.d, 1, b.n, f) != b.n) { printf("FAIL short read %s\n", p); exit(2); }
    fclose(f);
    return b;
}

/* ---- pixels ---- */
typedef struct { int r, g, b; } rgb_t;
static rgb_t px(const sg_image_t *im, int x, int y)
{
    const uint8_t *p = im->pixels + (size_t)y * im->stride;
    rgb_t c = { 0, 0, 0 };
    switch (im->pixfmt) {
    case SG_IMAGE_RGB888: p += x * 3; c.r = p[0]; c.g = p[1]; c.b = p[2]; break;
    case SG_IMAGE_BGR888: p += x * 3; c.b = p[0]; c.g = p[1]; c.r = p[2]; break;
    case SG_IMAGE_RGB565: {
        uint16_t v;
        memcpy(&v, p + x * 2, 2);
        c.r = (v >> 11) << 3; c.g = ((v >> 5) & 63) << 2; c.b = (v & 31) << 3;
        break;
    }
    }
    return c;
}
static int near(rgb_t c, int r, int g, int b, int tol)
{
    return abs(c.r - r) <= tol && abs(c.g - g) <= tol && abs(c.b - b) <= tol;
}
/* the four quadrants of the pattern, sampled at their centres */
static int quads(const sg_image_t *im, int tol)
{
    int w = im->width, h = im->height;
    return near(px(im, w / 4, h / 4), 220, 30, 30, tol) && near(px(im, 3 * w / 4, h / 4), 30, 200, 40, tol) &&
           near(px(im, w / 4, 3 * h / 4), 30, 40, 210, tol) && near(px(im, 3 * w / 4, 3 * h / 4), 230, 230, 230, tol);
}

static int decode(const buf_t *b, int bw, int bh, sg_image_fit_t fit, sg_image_pixfmt_t f, sg_image_t *im)
{
    return sg_image_decode(b->d, b->n, (uint16_t)bw, (uint16_t)bh, fit, f, im);
}

static void leak_check(const char *what)
{
    char n[200];
    snprintf(n, sizeof(n), "%s: every block given back", what);
    CHECK(s_blocks == 0 && s_bytes == 0, n);
    s_blocks = 0;
    s_bytes = 0;
}

/* ---- JPEG ---- */
static void t_jpeg_sizes(void)
{
    buf_t b = load("base_640.jpg"), p = load("prog_640.jpg");
    sg_image_t im;
    static const struct { int w, h; sg_image_fit_t fit; int ew, eh, denom; const char *n; } T[] = {
        { 300, 200, SG_IMAGE_COVER, 300, 200, 2, "bubble 300x200 cover" },
        { 480, 800, SG_IMAGE_FIT, 480, 360, 1, "viewer 480x800 fit" },
        { 405, 304, SG_IMAGE_FIT, 405, 304, 1, "preview 405x304 fit" },
        { 160, 120, SG_IMAGE_FIT, 160, 120, 4, "160x120 fit (1/4)" },
        { 40, 30, SG_IMAGE_FIT, 40, 30, 8, "40x30 fit (1/8)" },
        { 1000, 1000, SG_IMAGE_COVER, 1000, 1000, 1, "1000x1000 cover (grows)" },
        { 1, 1, SG_IMAGE_COVER, 1, 1, 8, "1x1 cover" },
    };
    for (int k = 0; k < 2; k++) {
        const buf_t *src = k ? &p : &b;
        for (size_t i = 0; i < sizeof(T) / sizeof(T[0]); i++) {
            char n[160];
            int rc = decode(src, T[i].w, T[i].h, T[i].fit, SG_IMAGE_RGB888, &im);
            snprintf(n, sizeof(n), "%s %s: %dx%d at 1/%d, the four colours", k ? "progressive" : "baseline", T[i].n,
                     T[i].ew, T[i].eh, T[i].denom);
            CHECK(rc == SG_IMAGE_OK && im.width == T[i].ew && im.height == T[i].eh && im.scale_denom == T[i].denom &&
                      im.stride == (uint32_t)T[i].ew * 3 && im.len == (size_t)T[i].ew * T[i].eh * 3 &&
                      im.src_width == 640 && im.src_height == 480 && im.format == SG_IMAGE_SRC_JPEG &&
                      im.progressive == (k == 1) && im.orientation == 1 && (T[i].w < 4 || quads(&im, 14)),
                  n);
            if (k == 1 && i == 0) {
                /* 640x480 4:2:0: Y 80x60 blocks, Cb and Cr 40x30, 128 bytes a
                 * block: the full buffer, it fits */
                CHECK(im.coef_bytes == (80 * 60 + 2 * 40 * 30) * 128,
                      "progressive: the full coefficient buffer, 921600 bytes (it fits)");
                printf("     progressive 640x480 into the bubble: peak %zu bytes\n", im.peak);
            }
            if (k == 0 && i == 0) {
                CHECK(im.coef_bytes == 0, "baseline: no coefficient buffer");
                printf("     baseline 640x480 into the bubble: peak %zu bytes\n", im.peak);
            }
            sg_image_free(&im);
            CHECK(im.pixels == NULL && im.len == 0, "sg_image_free empties the picture");
        }
    }
    free(b.d);
    free(p.d);
    leak_check("JPEG sizes");
}

static void t_jpeg_pixfmt(void)
{
    buf_t b = load("s444.jpg");
    sg_image_t a, c, d;
    int r1 = decode(&b, 300, 200, SG_IMAGE_COVER, SG_IMAGE_RGB888, &a);
    int r2 = decode(&b, 300, 200, SG_IMAGE_COVER, SG_IMAGE_BGR888, &c);
    int r3 = decode(&b, 300, 200, SG_IMAGE_COVER, SG_IMAGE_RGB565, &d);
    CHECK(r1 == 0 && r2 == 0 && r3 == 0, "64x48 into 300x200 cover in three pixel formats");
    int same = 1, same565 = 1;
    for (int i = 0; i < 300 * 200 && same && same565; i++) {
        const uint8_t *x = a.pixels + i * 3, *y = c.pixels + i * 3;
        same = x[0] == y[2] && x[1] == y[1] && x[2] == y[0];
        uint16_t v;
        memcpy(&v, d.pixels + i * 2, 2);
        same565 = v == (uint16_t)(((x[0] & 0xF8) << 8) | ((x[1] & 0xFC) << 3) | (x[2] >> 3));
    }
    CHECK(same, "BGR888 is RGB888 with R and B swapped (LVGL's RGB888)");
    CHECK(same565 && d.stride == 600 && d.len == 120000, "RGB565: 2 bytes a pixel, the same colours");
    CHECK(quads(&a, 12) && quads(&d, 14) && a.scale_denom == 1, "grown 4.7 times: the four colours");
    sg_image_free(&a);
    sg_image_free(&c);
    sg_image_free(&d);
    free(b.d);

    static const char *V[] = { "s422.jpg", "gray.jpg" };
    for (int i = 0; i < 2; i++) {
        buf_t g = load(V[i]);
        sg_image_t im;
        int rc = decode(&g, 64, 48, SG_IMAGE_FIT, SG_IMAGE_RGB888, &im);
        if (i == 0) {
            CHECK(rc == 0 && im.width == 64 && im.height == 48 && quads(&im, 16), "4:2:2 decodes");
        } else {
            rgb_t c0 = rc == 0 ? px(&im, 16, 12) : (rgb_t){ 0, 0, 0 };
            CHECK(rc == 0 && c0.r == c0.g && c0.g == c0.b && c0.r > 60 && c0.r < 120, "grey JPEG: R = G = B");
        }
        sg_image_free(&im);
        free(g.d);
    }
    leak_check("pixel formats");
}

static void t_orientation(void)
{
    for (int k = 1; k <= 9; k++) {
        char name[32], n[120];
        snprintf(name, sizeof(name), k == 9 ? "orient6_mm.jpg" : "orient%d.jpg", k);
        buf_t b = load(name);
        sg_image_t im;
        int rc = decode(&b, 64, 64, SG_IMAGE_FIT, SG_IMAGE_RGB888, &im);
        snprintf(n, sizeof(n), "EXIF orientation %d%s: shown 64x48 with the colours in place", k == 9 ? 6 : k,
                 k == 9 ? " (big endian)" : "");
        CHECK(rc == 0 && im.width == 64 && im.height == 48 && im.orientation == (k == 9 ? 6 : k) && quads(&im, 14), n);
        sg_image_free(&im);
        rc = decode(&b, 300, 200, SG_IMAGE_COVER, SG_IMAGE_RGB565, &im);
        snprintf(n, sizeof(n), "EXIF orientation %d, bubble in RGB565", k == 9 ? 6 : k);
        CHECK(rc == 0 && im.width == 300 && im.height == 200 && quads(&im, 16), n);
        sg_image_free(&im);
        sg_image_info_t info;
        rc = sg_image_probe(b.d, b.n, &info);
        snprintf(n, sizeof(n), "probe, orientation %d: 64x48 as shown", k == 9 ? 6 : k);
        CHECK(rc == 0 && info.width == 64 && info.height == 48 && info.format == SG_IMAGE_SRC_JPEG, n);
        free(b.d);
    }
    leak_check("orientation");
}

/* the SOF segment of a JPEG: offset of the marker's second byte */
static size_t sof_at(const buf_t *b)
{
    for (size_t i = 2; i + 9 < b->n;) {
        if (b->d[i] != 0xFF) return 0;
        uint8_t m = b->d[i + 1];
        if (m >= 0xC0 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC) return i + 1;
        i += 2 + ((size_t)b->d[i + 2] << 8 | b->d[i + 3]);
    }
    return 0;
}

static void t_jpeg_refused(void)
{
    sg_image_t im;
    int rc;
    buf_t c = load("cmyk.jpg");
    rc = decode(&c, 300, 200, SG_IMAGE_COVER, SG_IMAGE_RGB888, &im);
    CHECK(rc == SG_IMAGE_ERR_UNSUPPORTED && im.pixels == NULL, "CMYK JPEG refused: unsupported");
    free(c.d);

    buf_t b = load("base_640.jpg");
    size_t s = sof_at(&b);
    CHECK(s > 0 && b.d[s] == 0xC0, "the baseline vector has SOF0");
    static const struct { int off; uint8_t v; int want; const char *n; } P[] = {
        { 0, 0xC3, SG_IMAGE_ERR_UNSUPPORTED, "lossless (SOF3) refused" },
        { 0, 0xC9, SG_IMAGE_ERR_UNSUPPORTED, "arithmetic coding (SOF9) refused" },
        { 0, 0xCA, SG_IMAGE_ERR_UNSUPPORTED, "progressive arithmetic (SOF10) refused" },
        { 0, 0xC1, SG_IMAGE_OK, "extended sequential 8-bit (SOF1) decodes" },
        { 3, 12, SG_IMAGE_ERR_UNSUPPORTED, "12-bit samples refused" },
        { 3, 16, SG_IMAGE_ERR_CORRUPT, "16-bit DCT samples (exist only lossless): damaged" },
        { 3, 9, SG_IMAGE_ERR_CORRUPT, "9-bit samples: damaged" },
    };
    for (size_t i = 0; i < sizeof(P) / sizeof(P[0]); i++) {
        uint8_t old = b.d[s + P[i].off];
        b.d[s + P[i].off] = P[i].v;
        rc = decode(&b, 300, 200, SG_IMAGE_COVER, SG_IMAGE_RGB888, &im);
        CHECK(rc == P[i].want && (rc != 0 || im.pixels != NULL), P[i].n);
        sg_image_free(&im);
        b.d[s + P[i].off] = old;
    }
    /* SOF: marker, length(2), precision, height(2), width(2) */
    static const struct { unsigned w, h; int want; const char *n; } D[] = {
        { 1, 65535, SG_IMAGE_ERR_DIMENSIONS, "1x65535 refused (narrower than 1:64)" },
        { 65535, 1, SG_IMAGE_ERR_DIMENSIONS, "65535x1 refused" },
        { 65535, 65535, SG_IMAGE_ERR_DIMENSIONS, "65535x65535 refused (over 64 M pixels)" },
        { 640, 0, SG_IMAGE_ERR_CORRUPT, "height 0 refused" },
        { 8000, 6000, SG_IMAGE_ERR_CORRUPT, "8000x6000 baseline header on 640x480 data: runs out, refused" },
    };
    for (size_t i = 0; i < sizeof(D) / sizeof(D[0]); i++) {
        uint8_t save[4];
        memcpy(save, b.d + s + 4, 4);
        b.d[s + 4] = (uint8_t)(D[i].h >> 8); b.d[s + 5] = (uint8_t)D[i].h;
        b.d[s + 6] = (uint8_t)(D[i].w >> 8); b.d[s + 7] = (uint8_t)D[i].w;
        s_peak = 0;
        rc = decode(&b, 300, 200, SG_IMAGE_COVER, SG_IMAGE_RGB888, &im);
        CHECK(rc == D[i].want && im.pixels == NULL, D[i].n);
        if (i == 4) printf("     (the 8000x6000 attempt held at most %zu bytes)\n", s_peak);
        memcpy(b.d + s + 4, save, 4);
    }
    sg_image_limits_t lim = { .max_pixels = 1000 };
    rc = sg_image_decode_ex(b.d, b.n, 300, 200, SG_IMAGE_COVER, SG_IMAGE_RGB888, &lim, &im);
    CHECK(rc == SG_IMAGE_ERR_DIMENSIONS, "max_pixels 1000: 640x480 refused");
    lim = (sg_image_limits_t){ .mem_budget = 64 * 1024 };
    rc = sg_image_decode_ex(b.d, b.n, 480, 800, SG_IMAGE_FIT, SG_IMAGE_RGB888, &lim, &im);
    CHECK(rc == SG_IMAGE_ERR_NOMEM && im.pixels == NULL, "a 64 KB budget: the viewer size is refused");
    free(b.d);

    buf_t p = load("prog_640.jpg");
    s = sof_at(&p);
    CHECK(s > 0 && p.d[s] == 0xC2, "the progressive vector has SOF2");
    p.d[s + 4] = 8000 >> 8; p.d[s + 5] = 8000 & 0xFF; p.d[s + 6] = 8000 >> 8; p.d[s + 7] = 8000 & 0xFF;
    s_peak = 0;
    rc = decode(&p, 300, 200, SG_IMAGE_COVER, SG_IMAGE_RGB888, &im);
    CHECK(rc == SG_IMAGE_ERR_NOMEM, "8000x8000 progressive (coefficients 192 MB) refused before decoding");
    printf("     (held at most %zu bytes)\n", s_peak);
    free(p.d);

    buf_t big = load("prog_2048.jpg");
    s_peak = 0;
    rc = decode(&big, 480, 800, SG_IMAGE_FIT, SG_IMAGE_RGB888, &im);
    CHECK(rc == 0 && im.width == 480 && im.height == 360 && im.scale_denom == 4 && im.progressive &&
              !im.reduced && im.coef_bytes == (256 * 192 + 2 * 128 * 96) * 128,
          "2048x1536 progressive into the viewer: 480x360 at 1/4, the full buffer, 9.4 MB (it fits 16 MB)");
    printf("     2048x1536 progressive into the viewer: peak %zu bytes (coefficients %zu)\n", im.peak, im.coef_bytes);
    sg_image_free(&im);
    lim = (sg_image_limits_t){ .mem_budget = 8 * 1024 * 1024 };
    rc = sg_image_decode_ex(big.d, big.n, 480, 800, SG_IMAGE_FIT, SG_IMAGE_RGB888, &lim, &im);
    CHECK(rc == 0 && im.scale_denom == 4 && !im.reduced && im.coef_bytes == 256 * 192 * 58 + 2 * 128 * 96 * 106,
          "the same with an 8 MB budget: the compact buffer, 5.5 MB, at 1/4");
    sg_image_free(&im);
    lim = (sg_image_limits_t){ .mem_budget = 3 * 1024 * 1024 };
    rc = sg_image_decode_ex(big.d, big.n, 480, 800, SG_IMAGE_FIT, SG_IMAGE_RGB888, &lim, &im);
    CHECK(rc == 0 && im.scale_denom == 8 && im.reduced && im.width == 480 && im.height == 360,
          "a 3 MB budget: the best that fits, 1/8, still shown 480x360 (reduced)");
    printf("     2048x1536 with a 3 MB budget: 1/%d, peak %zu bytes\n", im.scale_denom, im.peak);
    sg_image_free(&im);
    lim = (sg_image_limits_t){ .mem_budget = 1024 * 1024 };
    rc = sg_image_decode_ex(big.d, big.n, 480, 800, SG_IMAGE_FIT, SG_IMAGE_RGB888, &lim, &im);
    CHECK(rc == SG_IMAGE_ERR_NOMEM && im.pixels == NULL, "a 1 MB budget: not even 1/8 fits, refused");
    free(big.d);

    static const uint8_t gif[] = "GIF89a\x01\x00\x01\x00";
    rc = sg_image_decode(gif, sizeof(gif), 300, 200, SG_IMAGE_COVER, SG_IMAGE_RGB888, &im);
    CHECK(rc == SG_IMAGE_ERR_FORMAT, "GIF: not a JPEG or PNG");
    static const uint8_t soi[] = { 0xFF, 0xD8, 0xFF };
    rc = sg_image_decode(soi, 3, 300, 200, SG_IMAGE_COVER, SG_IMAGE_RGB888, &im);
    CHECK(rc == SG_IMAGE_ERR_CORRUPT, "three bytes of a JPEG: damaged");
    rc = sg_image_decode(soi, 3, 0, 200, SG_IMAGE_COVER, SG_IMAGE_RGB888, &im);
    CHECK(rc == SG_IMAGE_ERR_ARG, "an empty box: bad argument");
    rc = sg_image_decode(NULL, 3, 10, 10, SG_IMAGE_COVER, SG_IMAGE_RGB888, &im);
    CHECK(rc == SG_IMAGE_ERR_ARG, "no data: bad argument");
    rc = sg_image_decode(soi, 3, 10, 10, (sg_image_fit_t)7, SG_IMAGE_RGB888, &im);
    CHECK(rc == SG_IMAGE_ERR_ARG, "an unknown fit: bad argument");
    rc = sg_image_decode(soi, 3, 10, 10, SG_IMAGE_FIT, (sg_image_pixfmt_t)9, &im);
    CHECK(rc == SG_IMAGE_ERR_ARG, "an unknown pixel format: bad argument");
    CHECK(sg_image_decode(soi, 3, 10, 10, SG_IMAGE_FIT, SG_IMAGE_RGB888, NULL) == SG_IMAGE_ERR_ARG, "no output: bad argument");
    leak_check("JPEG refusals");
}

/* ---- PNG ---- */
static void t_png(void)
{
    sg_image_t im;
    int rc;
    static const char *Q[] = { "rgb.png", "rgb_adam7.png", "rgba16.png" };
    for (int i = 0; i < 3; i++) {
        buf_t b = load(Q[i]);
        char n[120];
        rc = decode(&b, 300, 200, SG_IMAGE_COVER, SG_IMAGE_RGB888, &im);
        snprintf(n, sizeof(n), "%s: bubble 300x200, the four colours", Q[i]);
        CHECK(rc == 0 && im.width == 300 && im.height == 200 && im.format == SG_IMAGE_SRC_PNG && im.src_width == 64 &&
                  im.src_height == 48 && quads(&im, 2),
              n);
        sg_image_free(&im);
        rc = decode(&b, 32, 32, SG_IMAGE_FIT, SG_IMAGE_BGR888, &im);
        snprintf(n, sizeof(n), "%s: shrunk to 32x24, BGR888", Q[i]);
        CHECK(rc == 0 && im.width == 32 && im.height == 24 && quads(&im, 2), n);
        sg_image_free(&im);
        free(b.d);
    }
    buf_t a = load("rgba.png");
    rc = decode(&a, 64, 48, SG_IMAGE_FIT, SG_IMAGE_RGB888, &im);
    CHECK(rc == 0 && near(px(&im, 16, 12), 220, 30, 30, 1) && near(px(&im, 48, 12), 255, 255, 255, 1) &&
              near(px(&im, 16, 36), 30, 40, 210, 1),
          "RGBA: opaque half as is, transparent half on white");
    sg_image_free(&im);
    sg_image_limits_t lim = { .bg_rgb = 0x102030 };
    rc = sg_image_decode_ex(a.d, a.n, 64, 48, SG_IMAGE_FIT, SG_IMAGE_RGB888, &lim, &im);
    CHECK(rc == 0 && near(px(&im, 48, 36), 0x10, 0x20, 0x30, 1), "RGBA: the transparent half on the given background");
    sg_image_free(&im);
    free(a.d);

    buf_t pl = load("pal2_trns.png");
    rc = decode(&pl, 64, 48, SG_IMAGE_FIT, SG_IMAGE_RGB888, &im);
    CHECK(rc == 0 && near(px(&im, 16, 12), 220, 30, 30, 0) && near(px(&im, 48, 36), 255, 255, 255, 0),
          "2-bit palette with tRNS: the transparent entry on white");
    sg_image_free(&im);
    free(pl.d);
    buf_t g1 = load("gray1.png");
    rc = decode(&g1, 64, 48, SG_IMAGE_FIT, SG_IMAGE_RGB565, &im);
    CHECK(rc == 0 && near(px(&im, 10, 10), 0, 0, 0, 0) && near(px(&im, 50, 10), 248, 252, 248, 0),
          "1-bit grey: black and white, RGB565");
    sg_image_free(&im);
    free(g1.d);
    buf_t g16 = load("gray16_adam7.png");
    rc = decode(&g16, 64, 48, SG_IMAGE_FIT, SG_IMAGE_RGB888, &im);
    int mono = rc == 0;
    for (int x = 1; mono && x < 64; x++) mono = px(&im, x, 20).r >= px(&im, x - 1, 20).r;
    CHECK(mono && px(&im, 63, 20).r > 230, "16-bit grey, Adam7: a rising ramp");
    sg_image_free(&im);
    free(g16.d);
    buf_t ga = load("graya8.png");
    rc = decode(&ga, 10, 10, SG_IMAGE_COVER, SG_IMAGE_RGB888, &im);
    CHECK(rc == 0 && near(px(&im, 5, 5), 128, 128, 128, 0), "grey with alpha");
    sg_image_free(&im);
    free(ga.d);

    static const struct { const char *f; int want; const char *n; } R[] = {
        { "tall_1x65535.png", SG_IMAGE_ERR_DIMENSIONS, "1x65535 PNG refused before decoding" },
        { "huge_hdr.png", SG_IMAGE_ERR_DIMENSIONS, "30000x30000 header refused before decoding" },
        { "budget_hdr.png", SG_IMAGE_ERR_NOMEM, "4096x4096 RGBA (64 MB) refused before decoding" },
        { "bomb_8x8.png", SG_IMAGE_ERR_CORRUPT, "8x8 header, 10 MB of zlib data: refused" },
    };
    for (size_t i = 0; i < sizeof(R) / sizeof(R[0]); i++) {
        buf_t b = load(R[i].f);
        s_peak = 0;
        rc = decode(&b, 300, 200, SG_IMAGE_COVER, SG_IMAGE_RGB888, &im);
        char n[160];
        snprintf(n, sizeof(n), "%s (held at most %zu bytes)", R[i].n, s_peak);
        CHECK(rc == R[i].want && im.pixels == NULL && s_peak < 64 * 1024, n);
        free(b.d);
    }
    buf_t c = load("rgb.png");
    c.d[c.n - 20] ^= 0x40; /* inside IDAT: the CRC no longer matches */
    rc = decode(&c, 300, 200, SG_IMAGE_COVER, SG_IMAGE_RGB888, &im);
    CHECK(rc == SG_IMAGE_ERR_CORRUPT, "PNG with a bad CRC refused");
    free(c.d);
    buf_t t = load("tall_1x65535.png");
    sg_image_info_t info;
    CHECK(sg_image_probe(t.d, t.n, &info) == SG_IMAGE_ERR_DIMENSIONS, "probe refuses 1x65535");
    free(t.d);
    buf_t r = load("rgb.png");
    CHECK(sg_image_probe(r.d, r.n, &info) == 0 && info.width == 64 && info.height == 48 && info.format == SG_IMAGE_SRC_PNG,
          "probe: PNG 64x48");
    free(r.d);
    leak_check("PNG");
}

/* ---- every cut, random damage ---- */
static uint32_t g_rng = 0x12345678;
static uint32_t rnd(void)
{
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 17;
    g_rng ^= g_rng << 5;
    return g_rng;
}

static void t_cuts_and_damage(void)
{
    static const char *V[] = { "base_640.jpg", "prog_640.jpg", "s422.jpg", "orient6.jpg", "rgb.png", "rgb_adam7.png",
                               "rgba16.png", "pal2_trns.png" };
    g_verbose = 0;
    for (size_t v = 0; v < sizeof(V) / sizeof(V[0]); v++) {
        buf_t b = load(V[v]);
        int ok_cut = 0;
        for (size_t n = 0; n < b.n; n++) {
            sg_image_t im;
            int rc = sg_image_decode(b.d, n, 120, 80, SG_IMAGE_COVER, SG_IMAGE_RGB888, &im);
            if (rc == SG_IMAGE_OK) {
                /* a PNG may end after IEND's data... nothing before IEND decodes */
                ok_cut++;
                sg_image_free(&im);
            }
        }
        char nm[160];
        snprintf(nm, sizeof(nm), "%s: no cut of %zu decodes", V[v], b.n);
        g_verbose = 1;
        CHECK(ok_cut == 0, nm);
        g_verbose = 0;
        int ok = 0, bad = 0, sane = 1;
        uint8_t *m = malloc(b.n + 64);
        for (int i = 0; i < 3000; i++) {
            size_t n = b.n;
            memcpy(m, b.d, n);
            int k = 1 + (int)(rnd() % 8);
            for (int j = 0; j < k; j++) {
                size_t at = rnd() % n;
                switch (rnd() % 4) {
                case 0: m[at] ^= (uint8_t)(1u << (rnd() % 8)); break;
                case 1: m[at] = (uint8_t)rnd(); break;
                case 2: m[at] = (rnd() & 1) ? 0xFF : 0x00; break;
                case 3: if (n > 4) { size_t l = 1 + rnd() % 4; if (at + l < n) { memmove(m + at, m + at + l, n - at - l); n -= l; } } break;
                }
            }
            sg_image_t im;
            int rc = sg_image_decode(m, n, 120, 80, (i & 1) ? SG_IMAGE_FIT : SG_IMAGE_COVER,
                                     (sg_image_pixfmt_t)(i % 3), &im);
            if (rc == SG_IMAGE_OK) {
                ok++;
                if (im.width == 0 || im.height == 0 || im.width > 120 || im.height > 80 || !im.pixels ||
                    im.len != (size_t)im.stride * im.height)
                    sane = 0;
                sg_image_free(&im);
            } else {
                bad++;
                if (im.pixels || im.len) sane = 0;
            }
        }
        free(m);
        snprintf(nm, sizeof(nm), "%s: 3000 damaged copies (%d refused, %d still decoded), all sane", V[v], bad, ok);
        g_verbose = 1;
        CHECK(sane, nm);
        g_verbose = 0;
        free(b.d);
    }
    g_verbose = 1;
    leak_check("cuts and damage");
}

/* ---- cancel ---- */
static volatile int g_stop;
static void *canceller(void *arg)
{
    (void)arg;
    while (!g_stop) {
        if (sg_image_busy() > 0) {
            sg_image_cancel_all();
            return NULL;
        }
    }
    return NULL;
}

static void t_cancel(void)
{
    buf_t b = load("prog_2048.jpg");
    int cancelled = 0, others = 0;
    for (int i = 0; i < 20 && !cancelled; i++) {
        pthread_t th;
        g_stop = 0;
        pthread_create(&th, NULL, canceller, NULL);
        sg_image_t im;
        int rc = decode(&b, 480, 800, SG_IMAGE_FIT, SG_IMAGE_RGB888, &im);
        g_stop = 1;
        pthread_join(th, NULL);
        if (rc == SG_IMAGE_ERR_CANCELLED) cancelled++;
        else if (rc == SG_IMAGE_OK) sg_image_free(&im);
        else others++;
        if (rc == SG_IMAGE_ERR_CANCELLED) CHECK(im.pixels == NULL, "a cancelled decode hands out nothing");
    }
    CHECK(cancelled > 0 && others == 0, "sg_image_cancel_all stops a running decode");
    CHECK(sg_image_busy() == 0, "no decode is left running");
    sg_image_t im;
    CHECK(decode(&b, 300, 200, SG_IMAGE_COVER, SG_IMAGE_RGB888, &im) == 0, "the next decode runs normally");
    sg_image_free(&im);
    free(b.d);
    leak_check("cancel");
}

/* sg_image.c: 1 libjpeg-turbo's full coefficient buffer, 2 the compact
 * one, 0 the full one when it fits */
void sg_image_test_coef(int mode);

/* the compact coefficient buffer of a progressive JPEG gives exactly the
 * pixels of the full one, at every DCT scale */
static void t_compact(void)
{
    static const char *const files[] = { "prog_640.jpg", "prog_444.jpg", "prog_gray.jpg", "prog_noise.jpg",
                                         "prog_2048.jpg" };
    sg_image_limits_t lim = { .bg_rgb = 0xFFFFFF, .mem_budget = 64u * 1024 * 1024 };
    for (size_t f = 0; f < sizeof(files) / sizeof(files[0]); f++) {
        buf_t b = load(files[f]);
        sg_image_info_t info;
        CHECK(b.d && sg_image_probe(b.d, b.n, &info) == 0 && info.progressive, files[f]);
        for (int d = 1; d <= 8; d *= 2) {
            sg_image_t ref, im;
            uint16_t bw = (uint16_t)((info.width + d - 1) / d), bh = (uint16_t)((info.height + d - 1) / d);
            sg_image_test_coef(1);
            int rc = sg_image_decode_ex(b.d, b.n, bw, bh, SG_IMAGE_FIT, SG_IMAGE_RGB888, &lim, &ref);
            sg_image_test_coef(2);
            int rc2 = sg_image_decode_ex(b.d, b.n, bw, bh, SG_IMAGE_FIT, SG_IMAGE_RGB888, &lim, &im);
            char name[128];
            snprintf(name, sizeof(name), "compact buffer: %s at 1/%d, the same pixels as the full one (%zu bytes)",
                     files[f], d, im.coef_bytes);
            CHECK(rc == 0 && rc2 == 0 && ref.scale_denom == d && im.scale_denom == d && im.len == ref.len &&
                      memcmp(im.pixels, ref.pixels, ref.len) == 0 && im.coef_bytes > 0 &&
                      im.coef_bytes <= info.coef_bytes,
                  name);
            sg_image_free(&ref);
            sg_image_free(&im);
        }
        free(b.d);
    }
    sg_image_test_coef(0);
    leak_check("compact buffer");

    /* the size of a camera picture, 4000x3000 progressive: whole, its
     * coefficients take 36 MB; into the viewer and the bubble at 1/8 in
     * the P4's 9 MB block */
    static uint8_t pool[9216 * 1024];
    buf_t b = load("prog_4000.jpg");
    sg_image_info_t info;
    CHECK(b.d && sg_image_probe(b.d, b.n, &info) == 0 && info.coef_bytes > 30u * 1024 * 1024,
          "4000x3000 progressive: 36 MB of coefficients whole");
    static const struct { int w, h; sg_image_fit_t fit; int ew, eh; const char *n; } T[] = {
        { 480, 800, SG_IMAGE_FIT, 480, 360, "viewer" },
        { 300, 200, SG_IMAGE_COVER, 300, 200, "bubble" },
    };
    for (size_t i = 0; i < 2; i++) {
        sg_image_t im;
        size_t used = 0;
        sg_image_limits_t pl = { .bg_rgb = 0xFFFFFF, .pool = pool, .pool_size = sizeof(pool), .pool_used = &used,
                                 .mem_budget = sizeof(pool) + 4u * 1024 * 1024 };
        int rc = sg_image_decode_ex(b.d, b.n, (uint16_t)T[i].w, (uint16_t)T[i].h, T[i].fit, SG_IMAGE_BGR888, &pl, &im);
        char name[128];
        snprintf(name, sizeof(name), "4000x3000 progressive into the %s in a 9 MB block: %dx%d at 1/8, %zu KB",
                 T[i].n, T[i].ew, T[i].eh, im.coef_bytes / 1024);
        CHECK(rc == 0 && im.width == T[i].ew && im.height == T[i].eh && im.scale_denom == 8 && !im.reduced &&
                  im.heap_peak == 0 && used <= sizeof(pool),
              name);
        printf("     4000x3000 into the %s: %zu KB of the block written\n", T[i].n, used / 1024);
        sg_image_free(&im);
    }
    free(b.d);

    /* past a full block: the heap, as far as allowed, all of it given back */
    b = load("prog_2048.jpg");
    sg_image_t ref, im;
    CHECK(decode(&b, 480, 800, SG_IMAGE_FIT, SG_IMAGE_BGR888, &ref) == 0, "2048x1536: the reference");
    size_t used = 0;
    sg_image_limits_t pl = { .bg_rgb = 0xFFFFFF, .pool = pool, .pool_size = 4u * 1024 * 1024, .pool_used = &used,
                             .mem_budget = 16u * 1024 * 1024, .heap_extra = 4u * 1024 * 1024 };
    long blocks = s_blocks;
    int rc = sg_image_decode_ex(b.d, b.n, 480, 800, SG_IMAGE_FIT, SG_IMAGE_BGR888, &pl, &im);
    CHECK(rc == 0 && !im.reduced && im.scale_denom == 4 && im.heap_peak > 0 && im.heap_peak <= pl.heap_extra &&
              im.len == ref.len && memcmp(im.pixels, ref.pixels, ref.len) == 0 && s_blocks == blocks + 1,
          "a 4 MB block and 4 MB of heap: 1/4, the same pixels, only the result left on the heap");
    printf("     2048x1536 in a 4 MB block: %zu KB from the heap past it\n", im.heap_peak / 1024);
    sg_image_free(&im);
    pl.heap_extra = 0;
    rc = sg_image_decode_ex(b.d, b.n, 480, 800, SG_IMAGE_FIT, SG_IMAGE_BGR888, &pl, &im);
    CHECK(rc == 0 && im.reduced && im.scale_denom == 8 && im.width == 480 && im.heap_peak == 0,
          "the same without heap: the best that fits the block, 1/8 (reduced)");
    sg_image_free(&im);
    sg_image_free(&ref);
    free(b.d);
    leak_check("past the block");
}

/* the caller's place for the result: taken when it fits, given back by
 * sg_image_free (zeroed), the heap when it has no room */
static uint8_t s_place[640 * 480 * 3];
static int s_takes, s_gives;
static size_t s_place_n;
static void *place_take(void *ctx, size_t n)
{
    (void)ctx;
    if (n > sizeof(s_place) || s_place_n) return NULL;
    s_takes++;
    s_place_n = n;
    return s_place;
}
static void place_give(void *ctx, void *p, size_t n)
{
    (void)ctx;
    memset(p, 0, n);
    s_gives++;
    s_place_n = 0;
}

static void t_out_alloc(void)
{
    static const sg_image_out_alloc_t oa = { .take = place_take, .give = place_give };
    buf_t b = load("base_640.jpg");
    sg_image_t ref, im, im2;
    CHECK(decode(&b, 300, 200, SG_IMAGE_COVER, SG_IMAGE_BGR888, &ref) == 0, "out place: the reference");
    sg_image_limits_t lim = { .bg_rgb = 0xFFFFFF, .out_alloc = &oa };
    long blocks = s_blocks;
    int rc = sg_image_decode_ex(b.d, b.n, 300, 200, SG_IMAGE_COVER, SG_IMAGE_BGR888, &lim, &im);
    CHECK(rc == 0 && im.pixels == s_place && im.out_alloc == &oa && s_takes == 1 && s_blocks == blocks &&
              im.len == ref.len && memcmp(im.pixels, ref.pixels, ref.len) == 0,
          "out place: the result in the caller's place, the same pixels, nothing left on the heap");
    /* the place is taken: the next result comes from the heap */
    rc = sg_image_decode_ex(b.d, b.n, 300, 200, SG_IMAGE_COVER, SG_IMAGE_BGR888, &lim, &im2);
    CHECK(rc == 0 && im2.pixels != s_place && im2.out_alloc == NULL && s_blocks == blocks + 1,
          "out place: no room there, the heap");
    sg_image_free(&im2);
    sg_image_free(&im);
    bool zero = true;
    for (size_t i = 0; i < ref.len; i++) zero &= s_place[i] == 0;
    CHECK(s_gives == 1 && zero && im.pixels == NULL, "out place: given back zeroed by sg_image_free");
    /* a failed decode gives it back too */
    lim.max_pixels = 1000;
    rc = sg_image_decode_ex(b.d, b.n, 300, 200, SG_IMAGE_COVER, SG_IMAGE_BGR888, &lim, &im);
    CHECK(rc != 0 && s_place_n == 0 && im.pixels == NULL, "out place: nothing kept by a refused picture");
    sg_image_free(&ref);
    free(b.d);
    leak_check("out place");
}

/* the P4 decodes in its shared block: the same pixels, nothing from the
 * heap but the result, what was written reported */
static void t_pool(void)
{
    static const char *const files[] = { "prog_2048.jpg", "rgb_adam7.png", "rgba.png" };
    static uint8_t pool[12 * 1024 * 1024];
    for (size_t f = 0; f < sizeof(files) / sizeof(files[0]); f++) {
        buf_t b = load(files[f]);
        if (!b.d) continue;
        sg_image_t ref, im;
        int rc = sg_image_decode(b.d, b.n, 480, 800, SG_IMAGE_FIT, SG_IMAGE_BGR888, &ref);
        memset(pool, 0, sizeof(pool));
        size_t used = 0;
        sg_image_limits_t lim = { .bg_rgb = 0xFFFFFF, .pool = pool, .pool_size = sizeof(pool), .pool_used = &used };
        long blocks = s_blocks;
        size_t bytes = s_bytes;
        s_peak = s_bytes;
        int rc2 = sg_image_decode_ex(b.d, b.n, 480, 800, SG_IMAGE_FIT, SG_IMAGE_BGR888, &lim, &im);
        bool out_heap = !(im.pixels >= pool && im.pixels < pool + sizeof(pool));
        bool rest_zero = true;
        for (size_t i = used; i < sizeof(pool); i += 4096) rest_zero &= pool[i] == 0;
        char name[96];
        snprintf(name, sizeof(name), "pool: %s decoded in the block, the same pixels", files[f]);
        CHECK(rc == 0 && rc2 == 0 && im.len == ref.len && memcmp(im.pixels, ref.pixels, ref.len) == 0 &&
                  out_heap && s_blocks == blocks + 1 && s_peak - bytes <= im.len + 64 && used > 0 &&
                  used <= sizeof(pool) && rest_zero,
              name);
        printf("     %s into the viewer: %zu bytes of the block written\n", files[f], used);
        sg_image_free(&im);
        /* a block too small: refused, the heap untouched */
        lim.pool_size = 64 * 1024;
        blocks = s_blocks;
        rc2 = sg_image_decode_ex(b.d, b.n, 480, 800, SG_IMAGE_FIT, SG_IMAGE_BGR888, &lim, &im);
        snprintf(name, sizeof(name), "pool: %s in a 64 KB block refused (the big one)", files[f]);
        CHECK(f > 0 || (rc2 == SG_IMAGE_ERR_NOMEM && im.pixels == NULL && s_blocks == blocks && used <= 64 * 1024),
              name);
        sg_image_free(&im);
        sg_image_free(&ref);
        free(b.d);
    }
    leak_check("pool");
}

/* ---- Phone 19u: a JPEG read in steps (sg_image_reader_t) ---- */
typedef struct {
    const buf_t *b;
    size_t at, step, stop_at;   /* stop_at: the data ends there (a cut-off file); 0: the whole */
    int reads, fail_at;         /* fail_at: that read fails (0: none) */
    int rewinds;
} mrd_t;

static int mrd_read(void *ctx, uint8_t *buf, size_t cap, size_t *got)
{
    mrd_t *m = ctx;
    *got = 0;
    if (++m->reads == m->fail_at) return -1;
    size_t end = m->stop_at ? m->stop_at : m->b->n;
    size_t n = end - m->at;
    if (n > cap) n = cap;
    if (n > m->step) n = m->step;
    memcpy(buf, m->b->d + m->at, n);
    m->at += n;
    *got = n;
    return 0;
}

static int mrd_rewind(void *ctx)
{
    mrd_t *m = ctx;
    m->at = 0;
    m->rewinds++;
    return 0;
}

static int same_pixels(const sg_image_t *a, const sg_image_t *b)
{
    return a->pixels && b->pixels && a->width == b->width && a->height == b->height && a->len == b->len &&
           memcmp(a->pixels, b->pixels, a->len) == 0;
}

static void t_reader(void)
{
    sg_image_t a, b;
    int rc;
    /* the 2.2 MB photo of the P4's viewer test: 4000x3000 progressive */
    buf_t ph = load("prog_4000.jpg");
    size_t arena = 9216u * 1024;
    uint8_t *pool = calloc(1, arena);
    size_t used_buf = 0, used_rd = 0;
    sg_image_limits_t lim = { .bg_rgb = 0xFFFFFF, .pool = pool, .pool_size = arena, .pool_used = &used_buf,
                              .mem_budget = arena + 2u * 1024 * 1024 };
    rc = sg_image_decode_ex(ph.d, ph.n, 480, 800, SG_IMAGE_FIT, SG_IMAGE_BGR888, &lim, &a);
    CHECK(rc == 0 && a.width == 480 && a.height == 360 && !a.reduced, "reader: the photo from a buffer, 480x360");
    memset(pool, 0, arena);
    mrd_t m = { .b = &ph, .step = 4096 * 8 + 777 };
    sg_image_reader_t rd = { mrd_read, mrd_rewind, &m };
    lim.pool_used = &used_rd;
    rc = sg_image_decode_reader(&rd, 480, 800, SG_IMAGE_FIT, SG_IMAGE_BGR888, &lim, &b);
    CHECK(rc == 0 && same_pixels(&a, &b) && b.scale_denom == a.scale_denom && !b.reduced && b.progressive,
          "reader: the same picture, pixel for pixel, read in uneven steps");
    CHECK(used_rd <= used_buf + 64 * 1024 && b.heap_peak == 0,
          "reader: the block holds the decode only (its read buffer beside it), no heap");
    printf("     4000x3000 progressive: block %zu KB from a buffer (file outside), %zu KB read in steps\n",
           used_buf / 1024, used_rd / 1024);
    sg_image_free(&a);
    sg_image_free(&b);
    /* the file and its decode in the block together: no room (Phone 19u).
     * The vector is small; the P4's photo of these dimensions is 2,155,827
     * bytes, so the decode gets the block less that */
    memset(pool, 0, arena);
    size_t off = (2155827u + 127) & ~(size_t)127;
    memcpy(pool, ph.d, ph.n);
    lim.pool = pool + off;
    lim.pool_size = arena - off;
    lim.pool_used = &used_buf;
    rc = sg_image_decode_ex(pool, ph.n, 480, 800, SG_IMAGE_FIT, SG_IMAGE_BGR888, &lim, &a);
    CHECK(rc == SG_IMAGE_ERR_NOMEM, "reader: a 2.1 MB file in the block beside its decode leaves too little");
    sg_image_free(&a);
    free(pool);
    sg_image_info_t i1, i2;
    m = (mrd_t){ .b = &ph, .step = 1000 };
    CHECK(sg_image_probe(ph.d, ph.n, &i1) == 0 && sg_image_probe_reader(&rd, &i2) == 0 &&
              memcmp(&i1, &i2, sizeof(i1)) == 0,
          "reader: probed the same as from a buffer");
    free(ph.d);

    /* turned, and a smaller scale (the decode again from the start) */
    buf_t o6 = load("orient6.jpg");
    m = (mrd_t){ .b = &o6, .step = 100 };
    rc = sg_image_decode(o6.d, o6.n, 300, 200, SG_IMAGE_COVER, SG_IMAGE_RGB888, &a);
    int rc2 = sg_image_decode_reader(&rd, 300, 200, SG_IMAGE_COVER, SG_IMAGE_RGB888, NULL, &b);
    CHECK(rc == 0 && rc2 == 0 && b.orientation == 6 && same_pixels(&a, &b), "reader: EXIF orientation 6 as from a buffer");
    sg_image_free(&a);
    sg_image_free(&b);
    free(o6.d);
    buf_t big = load("prog_2048.jpg");
    m = (mrd_t){ .b = &big, .step = 65536 };
    sg_image_limits_t l3 = { .mem_budget = 3 * 1024 * 1024 };
    rc = sg_image_decode_ex(big.d, big.n, 480, 800, SG_IMAGE_FIT, SG_IMAGE_RGB888, &l3, &a);
    rc2 = sg_image_decode_reader(&rd, 480, 800, SG_IMAGE_FIT, SG_IMAGE_RGB888, &l3, &b);
    CHECK(rc == 0 && rc2 == 0 && b.reduced && b.scale_denom == 8 && same_pixels(&a, &b) && m.rewinds >= 3,
          "reader: a 3 MB budget, 1/8 after a second decode from the start, as from a buffer");
    sg_image_free(&a);
    sg_image_free(&b);

    /* cut off, a read error, PNG, no reader */
    m = (mrd_t){ .b = &big, .step = 4096, .stop_at = big.n / 2 };
    rc = sg_image_decode_reader(&rd, 480, 800, SG_IMAGE_FIT, SG_IMAGE_RGB888, NULL, &b);
    CHECK(rc == SG_IMAGE_ERR_CORRUPT && b.pixels == NULL, "reader: a file cut off in the middle refused");
    m = (mrd_t){ .b = &big, .step = 4096, .stop_at = big.n - 2 };
    rc = sg_image_decode_reader(&rd, 480, 800, SG_IMAGE_FIT, SG_IMAGE_RGB888, NULL, &b);
    CHECK(rc == SG_IMAGE_ERR_CORRUPT && b.pixels == NULL, "reader: its EOI missing refused");
    m = (mrd_t){ .b = &big, .step = 4096, .fail_at = 6 };
    rc = sg_image_decode_reader(&rd, 480, 800, SG_IMAGE_FIT, SG_IMAGE_RGB888, NULL, &b);
    CHECK(rc == SG_IMAGE_ERR_CORRUPT && b.pixels == NULL, "reader: a read error refuses it as damaged");
    free(big.d);
    buf_t png = load("rgb.png");
    m = (mrd_t){ .b = &png, .step = 4096 };
    rc = sg_image_decode_reader(&rd, 300, 200, SG_IMAGE_COVER, SG_IMAGE_RGB888, NULL, &b);
    CHECK(rc == SG_IMAGE_ERR_FORMAT && sg_image_probe_reader(&rd, &i2) == SG_IMAGE_ERR_FORMAT &&
              i2.format == SG_IMAGE_SRC_PNG,
          "reader: PNG only from a buffer (format error, probe says PNG)");
    free(png.d);
    CHECK(sg_image_decode_reader(NULL, 300, 200, SG_IMAGE_COVER, SG_IMAGE_RGB888, NULL, &b) == SG_IMAGE_ERR_ARG,
          "reader: none, bad argument");
    leak_check("reader");
}

int main(int argc, char **argv)
{
    g_dir = argc > 1 ? argv[1] : "vectors/image";
    t_jpeg_sizes();
    t_jpeg_pixfmt();
    t_orientation();
    t_jpeg_refused();
    t_png();
    t_cuts_and_damage();
    t_cancel();
    t_pool();
    t_compact();
    t_out_alloc();
    t_reader();
    printf("\n%d ok, %d failed\n", g_ok, g_fail);
    printf(g_fail ? "FAIL\n" : "PASS\n");
    return g_fail ? 1 : 0;
}
