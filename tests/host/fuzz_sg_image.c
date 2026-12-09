/*
 * Coverage-guided fuzzer for sg_image (components/sg_image), one format per
 * run. Built with gcc on Linux (WSL): the decoder with
 * -fsanitize-coverage=trace-pc and AddressSanitizer + UBSan, this file
 * without coverage. No libFuzzer needed:
 *
 *   - __sanitizer_cov_trace_pc() hashes each basic-block transition into an
 *     edge map; an input that reaches a new edge (or a new hit-count bucket)
 *     joins the corpus
 *   - mutations as AFL's havoc: bit flips, random and boundary bytes and
 *     words, inserted, deleted and repeated runs, splices, cuts
 *   - every result is checked: a decoded picture lies inside its box and
 *     has exactly its bytes; a refused one hands out nothing; every heap
 *     block is given back; one input never runs longer than 10 s
 *
 * A crash or a hang leaves the input in OUTDIR/crash-* (ASan's death
 * callback, SIGALRM).
 *
 * usage: fuzz_sg_image jpeg|png SEED_DIR OUTDIR SECONDS [RNG_SEED]
 *
 * SPDX-License-Identifier: AGPL-3.0
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "sg_image.h"

/* ---- edge coverage ---- */
#define MAP (1u << 18)
static uint8_t g_map[MAP], g_virgin[MAP];
static __thread uintptr_t g_prev;

void __sanitizer_cov_trace_pc(void)
{
    uintptr_t pc = (uintptr_t)__builtin_return_address(0);
    g_map[(pc ^ g_prev) & (MAP - 1)]++;
    g_prev = pc >> 1;
}

static uint8_t bucket(uint8_t n)
{
    return n == 0 ? 0 : n == 1 ? 1 : n == 2 ? 2 : n == 3 ? 4 : n < 8 ? 8 : n < 16 ? 16 : n < 32 ? 32 : n < 128 ? 64 : 128;
}

/* new edges or new hit-count buckets: merged into g_virgin */
static int new_coverage(size_t *edges)
{
    int n = 0;
    size_t e = 0;
    for (size_t i = 0; i < MAP; i++) {
        if (!g_map[i] && !g_virgin[i]) continue;
        uint8_t b = bucket(g_map[i]);
        if (b & ~g_virgin[i]) {
            g_virgin[i] |= b;
            n = 1;
        }
        if (g_virgin[i]) e++;
    }
    *edges = e;
    return n;
}

/* ---- counted heap ---- */
static long g_blocks;
typedef struct { size_t n; size_t pad; } mhdr_t;
void *sg_image_host_alloc(size_t n)
{
    mhdr_t *h = malloc(sizeof(mhdr_t) + n);
    if (!h) return NULL;
    h->n = n;
    g_blocks++;
    return h + 1;
}
void sg_image_host_free(void *p)
{
    if (!p) return;
    g_blocks--;
    free((mhdr_t *)p - 1);
}

/* ---- corpus ---- */
#define MAX_IN (96 * 1024)
#define MAX_CORPUS 8192
typedef struct { uint8_t *d; size_t n; } in_t;
static in_t g_corpus[MAX_CORPUS];
static size_t g_ncorpus;
static const char *g_out;
static uint8_t g_cur[MAX_IN];
static size_t g_curn;

static void corpus_add(const uint8_t *d, size_t n)
{
    if (g_ncorpus >= MAX_CORPUS) return;
    g_corpus[g_ncorpus].d = malloc(n ? n : 1);
    memcpy(g_corpus[g_ncorpus].d, d, n);
    g_corpus[g_ncorpus].n = n;
    g_ncorpus++;
}

static void save_input(const char *why)
{
    char p[512];
    snprintf(p, sizeof(p), "%s/crash-%s-%d.bin", g_out, why, (int)getpid());
    FILE *f = fopen(p, "wb");
    if (f) {
        fwrite(g_cur, 1, g_curn, f);
        fclose(f);
    }
    fprintf(stderr, "input saved: %s\n", p);
}

static void on_death(void) { save_input("asan"); }
static void on_alarm(int s)
{
    (void)s;
    save_input("hang");
    abort();
}
extern void __sanitizer_set_death_callback(void (*cb)(void));

/* ---- mutations ---- */
static uint64_t g_rs;
static uint32_t rnd(void)
{
    g_rs ^= g_rs << 13;
    g_rs ^= g_rs >> 7;
    g_rs ^= g_rs << 17;
    return (uint32_t)(g_rs >> 16);
}
static uint32_t below(uint32_t n) { return n ? rnd() % n : 0; }

static void mutate(void)
{
    static const int8_t i8[] = { -128, -1, 0, 1, 16, 32, 64, 100, 127 };
    static const int16_t i16[] = { -32768, -129, 128, 255, 256, 512, 1000, 1024, 4096, 32767 };
    int ops = 1 << (1 + below(5));
    for (int k = 0; k < ops; k++) {
        size_t n = g_curn;
        if (n == 0) { g_cur[0] = (uint8_t)rnd(); g_curn = 1; continue; }
        size_t at = below((uint32_t)n);
        switch (below(12)) {
        case 0: g_cur[at] ^= (uint8_t)(1u << below(8)); break;
        case 1: g_cur[at] = (uint8_t)rnd(); break;
        case 2: g_cur[at] = (uint8_t)i8[below(sizeof(i8))]; break;
        case 3: if (at + 1 < n) { int16_t v = i16[below(sizeof(i16) / 2)]; if (rnd() & 1) v = (int16_t)__builtin_bswap16((uint16_t)v); memcpy(g_cur + at, &v, 2); } break;
        case 4: g_cur[at] += (uint8_t)(1 + below(35)); break;
        case 5: g_cur[at] -= (uint8_t)(1 + below(35)); break;
        case 6: { /* delete a run */
            size_t l = 1 + below((uint32_t)(n - at < 64 ? n - at : 64));
            memmove(g_cur + at, g_cur + at + l, n - at - l);
            g_curn = n - l;
            break;
        }
        case 7: { /* insert random or repeated bytes */
            size_t l = 1 + below(64);
            if (n + l > MAX_IN) break;
            memmove(g_cur + at + l, g_cur + at, n - at);
            uint8_t v = (uint8_t)rnd();
            for (size_t i = 0; i < l; i++) g_cur[at + i] = (rnd() & 1) ? v : (uint8_t)rnd();
            g_curn = n + l;
            break;
        }
        case 8: { /* copy a run over another place */
            size_t from = below((uint32_t)n), l = 1 + below(64);
            if (from + l > n || at + l > n) break;
            memmove(g_cur + at, g_cur + from, l);
            break;
        }
        case 9: { /* splice: the tail of another corpus entry */
            const in_t *o = &g_corpus[below((uint32_t)g_ncorpus)];
            if (!o->n) break;
            size_t from = below((uint32_t)o->n), l = o->n - from;
            if (at + l > MAX_IN) l = MAX_IN - at;
            memcpy(g_cur + at, o->d + from, l);
            g_curn = at + l;
            break;
        }
        case 10: g_curn = at; break; /* cut */
        case 11: { /* a marker or chunk-type byte pair */
            static const uint8_t mk[] = { 0xC0, 0xC1, 0xC2, 0xC4, 0xD0, 0xD7, 0xD8, 0xD9, 0xDA, 0xDB, 0xDD, 0xE1, 0xFE };
            if (at + 1 < n) { g_cur[at] = 0xFF; g_cur[at + 1] = mk[below(sizeof(mk))]; }
            break;
        }
        }
    }
}

/* PNG: most mutated chunks would only fail their CRC; mend the CRCs so
 * the mutations reach the chunk parsers, inflate and the filters */
static uint32_t crc32_png(const uint8_t *d, size_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) {
        c ^= d[i];
        for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1)));
    }
    return ~c;
}

static void png_fix_crcs(void)
{
    size_t at = 8;
    while (at + 12 <= g_curn) {
        uint32_t len = (uint32_t)g_cur[at] << 24 | (uint32_t)g_cur[at + 1] << 16 | (uint32_t)g_cur[at + 2] << 8 | g_cur[at + 3];
        if (len > g_curn - at - 12) return;
        uint32_t c = crc32_png(g_cur + at + 4, 4 + (size_t)len);
        uint8_t *q = g_cur + at + 8 + len;
        q[0] = (uint8_t)(c >> 24); q[1] = (uint8_t)(c >> 16); q[2] = (uint8_t)(c >> 8); q[3] = (uint8_t)c;
        at += 12 + (size_t)len;
    }
}

static int load_seeds(const char *dir, const char *ext)
{
    DIR *d = opendir(dir);
    if (!d) return 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        size_t l = strlen(e->d_name);
        if (l < 4 || strcmp(e->d_name + l - 4, ext)) continue;
        char p[1024];
        snprintf(p, sizeof(p), "%s/%s", dir, e->d_name);
        FILE *f = fopen(p, "rb");
        if (!f) continue;
        size_t n = fread(g_cur, 1, MAX_IN, f);
        fclose(f);
        corpus_add(g_cur, n);
    }
    closedir(d);
    return (int)g_ncorpus;
}

int main(int argc, char **argv)
{
    if (argc < 5) {
        fprintf(stderr, "usage: %s jpeg|png SEED_DIR OUTDIR SECONDS [RNG_SEED]\n", argv[0]);
        return 2;
    }
    const char *ext = strcmp(argv[1], "png") ? ".jpg" : ".png";
    g_out = argv[3];
    int secs = atoi(argv[4]);
    g_rs = argc > 5 ? strtoull(argv[5], NULL, 0) : 0x9E3779B97F4A7C15ull;
    if (!g_rs) g_rs = 1;
    if (!load_seeds(argv[2], ext)) {
        fprintf(stderr, "no seeds\n");
        return 2;
    }
    __sanitizer_set_death_callback(on_death);
    signal(SIGALRM, on_alarm);

    size_t edges = 0;
    /* the seeds' coverage first */
    for (size_t i = 0; i < g_ncorpus; i++) {
        sg_image_t im;
        memset(g_map, 0, sizeof(g_map));
        if (sg_image_decode(g_corpus[i].d, g_corpus[i].n, 200, 150, SG_IMAGE_COVER, SG_IMAGE_RGB888, &im) == 0)
            sg_image_free(&im);
        new_coverage(&edges);
    }
    fprintf(stderr, "%s: %zu seeds, %zu edges\n", argv[1], g_ncorpus, edges);

    time_t t0 = time(NULL), last = t0;
    unsigned long long execs = 0, ok = 0, refused = 0;
    unsigned long err_count[8] = { 0 };
    while (time(NULL) - t0 < secs) {
        const in_t *s = &g_corpus[below((uint32_t)g_ncorpus)];
        memcpy(g_cur, s->d, s->n);
        g_curn = s->n;
        mutate();
        if (ext[1] == 'p' && below(8)) png_fix_crcs();

        uint16_t bw = (uint16_t)(1 + below(240)), bh = (uint16_t)(1 + below(240));
        sg_image_fit_t fit = (sg_image_fit_t)below(2);
        sg_image_pixfmt_t pf = (sg_image_pixfmt_t)below(3);
        sg_image_limits_t lim = { 0 };
        if (below(4) == 0) lim.mem_budget = 256 * 1024 + below(4 * 1024 * 1024);
        lim.bg_rgb = rnd();

        sg_image_t im;
        memset(g_map, 0, sizeof(g_map));
        alarm(10);
        int rc = sg_image_decode_ex(g_cur, g_curn, bw, bh, fit, pf, &lim, &im);
        alarm(0);
        execs++;
        if (rc == SG_IMAGE_OK) {
            ok++;
            size_t bpp = pf == SG_IMAGE_RGB565 ? 2 : 3;
            if (!im.pixels || im.width == 0 || im.height == 0 || im.width > bw || im.height > bh ||
                (fit == SG_IMAGE_COVER && (im.width != bw || im.height != bh)) || im.stride != im.width * bpp ||
                im.len != (size_t)im.stride * im.height || im.peak > (lim.mem_budget ? lim.mem_budget : SG_IMAGE_MEM_BUDGET)) {
                save_input("insane");
                abort();
            }
            /* touch every byte: ASan sees a short buffer */
            volatile uint8_t x = 0;
            for (size_t i = 0; i < im.len; i++) x ^= im.pixels[i];
            (void)x;
            sg_image_free(&im);
        } else {
            refused++;
            if (rc < 0 && rc > -8) err_count[-rc]++;
            if (im.pixels || im.len) {
                save_input("refused-with-pixels");
                abort();
            }
        }
        if (g_blocks != 0) {
            save_input("leak");
            abort();
        }
        if (new_coverage(&edges) && g_curn <= MAX_IN) corpus_add(g_cur, g_curn);
        if (time(NULL) - last >= 60) {
            last = time(NULL);
            fprintf(stderr, "%s: %llds %llu execs, corpus %zu, edges %zu, ok %llu, refused %llu\n", argv[1],
                    (long long)(last - t0), execs, g_ncorpus, edges, ok, refused);
        }
    }
    printf("%s: %d s, %llu execs (%llu/s), corpus %zu, edges %zu, decoded %llu, refused %llu "
           "(corrupt %lu, unsupported %lu, dimensions %lu, nomem %lu, format %lu), no crash, no leak, no hang\n",
           argv[1], secs, execs, execs / (secs ? secs : 1), g_ncorpus, edges, ok, refused, err_count[3], err_count[4],
           err_count[5], err_count[6], err_count[2]);
    return 0;
}
