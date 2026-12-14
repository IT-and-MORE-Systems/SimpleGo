/*
 * Lab program for the XFTP client of the core (Windows, MinGW; see build.sh):
 * the firmware sources download, verify and decrypt files from a real XFTP
 * server through the direct transport, wolfSSL TLS 1.3 (ALPN xftp/1, no
 * SNI) and the core's HTTP/2.
 *
 *   xftp_lab chat BODIES OUTDIR [options]   chat bodies as the CLI database
 *                                           holds them (u32 BE length, body),
 *                                           through smp_chat and the table of
 *                                           received files, then every file
 *   xftp_lab get DESCR OUTFILE [options]    one description (YAML) file
 *   xftp_lab put SERVER INFILE DESCR [options]  Phone 18f: upload INFILE to
 *                                           the server address (the device's
 *                                           upload path), the recipient's
 *                                           description to DESCR (lab only:
 *                                           it holds the keys)
 *
 * options:
 *   --approve        approve the file's servers first (else an unknown
 *                    server is refused before any connection)
 *   --own ADDR       treat ADDR as one of the device's own servers
 *   --ram            RAM sink (SG_XFTP_AUTO_ACCEPT_MAX) instead of a file
 *   --expect N       the announced size (get)
 *   --cancel-ms N    cancel every download N ms after the start (the lock)
 *   --cancel-bytes N cancel once N plaintext bytes reached the sink
 *   --idle MS        idle timeout of a request
 *   --name NAME      put: the name in the file header (default "file.bin")
 *   --change-pass N  put: the source gives other bytes from pass N on
 *   --user-cancel-bytes N  put: the user's cancel once pass 2 read N bytes
 *   --decode         pictures and previews: decode to bubble (300x200
 *                    cover), viewer (480x800 fit) and preview (405x304 fit)
 *                    with sg_image (built with XFTP_LAB_IMAGE)
 *
 * Prints one RESULT line per file:
 *   RESULT: OK name=... bytes=N sha256=... chunks=C conns=K ms=T peak=P
 *   RESULT: REFUSED <error> passed_on=no
 * Never prints keys, ids, descriptions or server key hashes.
 *
 * SPDX-License-Identifier: AGPL-3.0
 */
#include <winsock2.h>
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>

#include "sodium.h"
#include "sg_transport_direct.h"
#include "sg_xftp.h"
#include "xftp_client.h"
#include "xftp_descr.h"
#include "xftp_policy.h"
#include "xftp_rx.h"
#include "smp_chat.h"
#ifdef XFTP_LAB_IMAGE
#include "sg_image.h"
#endif

/* ---- counted heap of the XFTP code (and sg_image's on the host) ---- */
static long s_blocks;
static size_t s_bytes, s_peak;
typedef struct { size_t n; size_t pad; } mhdr_t;
static pthread_mutex_t s_mem = PTHREAD_MUTEX_INITIALIZER;
void *xftp_host_alloc(size_t n)
{
    mhdr_t *h = calloc(1, sizeof(mhdr_t) + n);
    if (!h) return NULL;
    h->n = n;
    pthread_mutex_lock(&s_mem);
    s_blocks++;
    s_bytes += n;
    if (s_bytes > s_peak) s_peak = s_bytes;
    pthread_mutex_unlock(&s_mem);
    return h + 1;
}
void xftp_host_free(void *p)
{
    if (!p) return;
    mhdr_t *h = (mhdr_t *)p - 1;
    pthread_mutex_lock(&s_mem);
    s_blocks--;
    s_bytes -= h->n;
    pthread_mutex_unlock(&s_mem);
    free(h);
}

#ifdef XFTP_LAB_IMAGE
/* sg_image takes its blocks from the same counter: the peak is the
 * download and the decode together */
void *sg_image_host_alloc(size_t n) { return xftp_host_alloc(n); }
void sg_image_host_free(void *p) { xftp_host_free(p); }
#endif

/* ---- options ---- */
static bool o_approve, o_ram, o_decode;
static const char *o_own;
static uint64_t o_expect;
static long o_cancel_ms = -1, o_cancel_bytes = -1;
static uint32_t o_idle;
static const char *o_name = "file.bin";
static int o_change_pass = -1;
static long o_user_cancel_bytes = -1;
static volatile bool s_user_cancel;

/* ---- put: the file as the source, read again for every pass ---- */
typedef struct {
    const char *path;
    int pass;
} psrc_t;

static int put_produce(void *ctx, const sg_meta_out_t *out)
{
    psrc_t *p = ctx;
    p->pass++;
    FILE *f = fopen(p->path, "rb");
    if (!f) return -1;
    static uint8_t buf[50000];      /* not a multiple of anything */
    size_t n;
    int rc = 0;
    while (rc == 0 && (n = fread(buf, 1, sizeof(buf), f)) > 0) {
        if (o_change_pass >= 0 && p->pass >= o_change_pass) buf[0] ^= 1;
        rc = out->write(out->ctx, buf, n);
        if (o_cancel_bytes >= 0 && p->pass >= 2 && ftell(f) >= o_cancel_bytes) xftp_client_cancel_all();
        if (o_user_cancel_bytes >= 0 && p->pass >= 2 && ftell(f) >= o_user_cancel_bytes) s_user_cancel = true;
    }
    fclose(f);
    return rc;
}

static void put_progress(void *ctx, uint64_t done, uint64_t total)
{
    (void)ctx;
    printf("PROGRESS: %llu of %llu\n", (unsigned long long)done, (unsigned long long)total);
}

/* ---- the plaintext sink: a file, written to NAME.part, renamed on commit ---- */
typedef struct {
    char path[600], part[620];
    FILE *f;
    uint64_t size, got;
    bool committed, aborted;
    crypto_hash_sha256_state sha;
} fsink_t;

static int fs_begin(void *ctx, uint64_t size, const char *name)
{
    fsink_t *s = ctx;
    (void)name;
    s->size = size;
    s->got = 0;
    snprintf(s->part, sizeof(s->part), "%s.part", s->path);
    s->f = fopen(s->part, "wb");
    crypto_hash_sha256_init(&s->sha);
    return s->f ? 0 : -1;
}
static int fs_write(void *ctx, const uint8_t *d, size_t n)
{
    fsink_t *s = ctx;
    if (s->got + n > s->size) return -1;
    if (fwrite(d, 1, n, s->f) != n) return -1;
    crypto_hash_sha256_update(&s->sha, d, n);
    s->got += n;
    if (o_cancel_bytes >= 0 && s->got >= (uint64_t)o_cancel_bytes) xftp_client_cancel_all();
    return 0;
}
static int fs_commit(void *ctx)
{
    fsink_t *s = ctx;
    if (s->got != s->size) return -1;
    fclose(s->f);
    s->f = NULL;
    remove(s->path);
    if (rename(s->part, s->path) != 0) return -1;
    s->committed = true;
    return 0;
}
static void fs_abort(void *ctx)
{
    fsink_t *s = ctx;
    s->aborted = true;
    if (s->f) {
        /* the provisional plaintext is overwritten, then removed */
        fflush(s->f);
        long n = ftell(s->f);
        fseek(s->f, 0, SEEK_SET);
        static const uint8_t z[4096];
        for (long i = 0; i < n; i += (long)sizeof(z)) fwrite(z, 1, sizeof(z), s->f);
        fclose(s->f);
        s->f = NULL;
    }
    if (s->part[0]) remove(s->part);
}

/* RAM sink with the cancel-by-bytes hook */
static sg_xftp_ram_t s_ram;
static sg_xftp_sink_t s_ram_sink;
static int ram_write_hook(void *ctx, const uint8_t *d, size_t n)
{
    int r = s_ram_sink.write(ctx, d, n);
    if (o_cancel_bytes >= 0 && s_ram.len >= (size_t)o_cancel_bytes) xftp_client_cancel_all();
    return r;
}

/* ---- the lock from another task ---- */
static void *cancel_thread(void *arg)
{
    (void)arg;
    Sleep((DWORD)o_cancel_ms);
    xftp_client_cancel_all();
    return NULL;
}

/* ---- policy store for this run (a profile's sealed records on the device) ---- */
static uint8_t s_store[2048];
static size_t s_store_len;
static bool st_load(uint8_t *b, size_t cap, size_t *len)
{
    if (s_store_len > cap) return false;
    memcpy(b, s_store, s_store_len);
    *len = s_store_len;
    return true;
}
static bool st_save(const uint8_t *b, size_t len)
{
    memcpy(s_store, b, len);
    s_store_len = len;
    return true;
}
static const xftp_policy_store_t STORE = { st_load, st_save };

static void hex(const uint8_t *b, size_t n, char *out)
{
    for (size_t i = 0; i < n; i++) sprintf(out + 2 * i, "%02x", b[i]);
}

#ifdef XFTP_LAB_IMAGE
static void decode_pictures(const uint8_t *data, size_t len)
{
    static const struct { const char *name; uint16_t w, h; sg_image_fit_t fit; } T[] = {
        { "bubble", 300, 200, SG_IMAGE_COVER }, { "viewer", 480, 800, SG_IMAGE_FIT }, { "preview", 405, 304, SG_IMAGE_FIT },
    };
    for (size_t i = 0; i < sizeof(T) / sizeof(T[0]); i++) {
        sg_image_t img;
        size_t before = s_peak;
        (void)before;
        LARGE_INTEGER f, a, b;
        QueryPerformanceFrequency(&f);
        QueryPerformanceCounter(&a);
        int rc = sg_image_decode(data, len, T[i].w, T[i].h, T[i].fit, SG_IMAGE_RGB888, &img);
        QueryPerformanceCounter(&b);
        double ms = (double)(b.QuadPart - a.QuadPart) * 1000.0 / (double)f.QuadPart;
        if (rc == SG_IMAGE_OK) {
            printf("DECODE: %s %ux%u from %ux%u (%s%s, scale 1/%u, orientation %u, coefficients %zu) %.1f ms host, "
                   "decode peak %zu, process peak %zu\n",
                   T[i].name, img.width, img.height, img.src_width, img.src_height,
                   img.format == SG_IMAGE_SRC_PNG ? "png" : "jpeg", img.progressive ? " progressive" : "",
                   img.scale_denom, img.orientation, img.coef_bytes, ms, img.peak, s_peak);
            sg_image_free(&img);
        } else {
            printf("DECODE: %s refused: %s\n", T[i].name, sg_image_strerror(rc));
        }
    }
}
#endif

static int download(int handle, const xftp_descr_t *d, const char *out_path, uint64_t expect, bool picture)
{
    xftp_client_resume();
    xftp_get_opts_t o;
    memset(&o, 0, sizeof(o));
    o.tr = sg_transport_direct();
    o.peer_slot = -1;
    o.expect_size = expect;
    o.idle_ms = o_idle;
    sg_xftp_stats_t st;
    sg_xftp_sink_t sink;
    fsink_t fs;
    memset(&fs, 0, sizeof(fs));
    bool ram = o_ram || (picture && expect && expect <= SG_XFTP_AUTO_ACCEPT_MAX);
    if (ram) {
        sg_xftp_ram_init(&s_ram, SG_XFTP_AUTO_ACCEPT_MAX);
        sg_xftp_ram_sink(&s_ram, &s_ram_sink);
        sink = s_ram_sink;
        sink.write = ram_write_hook;
    } else {
        snprintf(fs.path, sizeof(fs.path), "%s", out_path);
        sink = (sg_xftp_sink_t){ fs_begin, fs_write, fs_commit, fs_abort, &fs };
    }
    s_peak = s_bytes;
    pthread_t th;
    bool thread = o_cancel_ms >= 0;
    if (thread) pthread_create(&th, NULL, cancel_thread, NULL);
    int rc = handle >= 0 ? xftp_rx_download_opts(handle, &o, &sink, &st) : xftp_download(d, &o, &sink, &st);
    if (thread) pthread_join(th, NULL);

    if (rc == SG_XFTP_OK) {
        uint8_t h[32];
        size_t n;
        if (ram) {
            const uint8_t *p = sg_xftp_ram_data(&s_ram, &n);
            crypto_hash_sha256(h, p, n);
            FILE *f = fopen(out_path, "wb");
            if (f) { fwrite(p, 1, n, f); fclose(f); }
        } else {
            crypto_hash_sha256_final(&fs.sha, h);
            n = (size_t)fs.got;
        }
        char hx[65];
        hex(h, 32, hx);
        printf("RESULT: OK bytes=%zu sha256=%s chunks=%u conns=%u version=%u ms=%u connect_ms=%u peak=%zu sink=%s\n", n, hx,
               st.chunks, st.connections, st.version, st.ms_total, st.ms_connect_max, s_peak, ram ? "ram" : "file");
#ifdef XFTP_LAB_IMAGE
        if (o_decode && ram) {
            const uint8_t *p = sg_xftp_ram_data(&s_ram, &n);
            decode_pictures(p, n);
        }
#endif
    } else {
        bool passed = ram ? (s_ram.committed || s_ram.buf != NULL) : (fs.committed || GetFileAttributesA(fs.part) != INVALID_FILE_ATTRIBUTES);
        printf("RESULT: REFUSED %s (%d) passed_on=%s chunks=%u tried=%u ms=%u\n", sg_xftp_strerror(rc), rc,
               passed ? "YES" : "no", st.chunks, st.replicas_tried, st.ms_total);
    }
    if (ram) sg_xftp_ram_free(&s_ram);
    return rc;
}

static char *read_file(const char *p, size_t *len)
{
    FILE *f = fopen(p, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *b = malloc((size_t)n + 1);
    if (b && fread(b, 1, (size_t)n, f) != (size_t)n) { free(b); b = NULL; }
    fclose(f);
    if (b) { b[n] = 0; *len = (size_t)n; }
    return b;
}

static void approve_all(const xftp_descr_t *d)
{
    for (unsigned i = 0; i < d->nservers; i++) xftp_policy_approve(&d->servers[i]);
}

static void on_event(const chat_event_t *ev, void *ctx)
{
    (void)ctx;
    xftp_rx_on_chat_event(0, ev);
}

int main(int argc, char **argv)
{
    if (argc < 4) {
        printf("usage: xftp_lab chat BODIES OUTDIR [options] | get DESCR OUTFILE [options]\n");
        return 2;
    }
    int first_opt = !strcmp(argv[1], "put") ? 5 : 4;
    if (argc < first_opt) { printf("usage: xftp_lab put SERVER INFILE DESCR [options]\n"); return 2; }
    for (int i = first_opt; i < argc; i++) {
        if (!strcmp(argv[i], "--approve")) o_approve = true;
        else if (!strcmp(argv[i], "--ram")) o_ram = true;
        else if (!strcmp(argv[i], "--decode")) o_decode = true;
        else if (!strcmp(argv[i], "--own") && i + 1 < argc) o_own = argv[++i];
        else if (!strcmp(argv[i], "--expect") && i + 1 < argc) o_expect = strtoull(argv[++i], NULL, 10);
        else if (!strcmp(argv[i], "--cancel-ms") && i + 1 < argc) o_cancel_ms = atol(argv[++i]);
        else if (!strcmp(argv[i], "--cancel-bytes") && i + 1 < argc) o_cancel_bytes = atol(argv[++i]);
        else if (!strcmp(argv[i], "--idle") && i + 1 < argc) o_idle = (uint32_t)atol(argv[++i]);
        else if (!strcmp(argv[i], "--name") && i + 1 < argc) o_name = argv[++i];
        else if (!strcmp(argv[i], "--change-pass") && i + 1 < argc) o_change_pass = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--user-cancel-bytes") && i + 1 < argc) o_user_cancel_bytes = atol(argv[++i]);
        else { printf("unknown option %s\n", argv[i]); return 2; }
    }
    WSADATA w;
    WSAStartup(MAKEWORD(2, 2), &w);
    if (sodium_init() < 0) return 2;
    xftp_policy_set_store(&STORE);
    xftp_policy_set_operators(0);
    xftp_policy_set_own(o_own ? o_own : "");

    int fails = 0;
    if (!strcmp(argv[1], "get")) {
        size_t len;
        char *t = read_file(argv[2], &len);
        if (!t) { printf("cannot read the description\n"); return 2; }
        xftp_descr_t d;
        int r = xftp_descr_parse(t, len, &d);
        sodium_memzero(t, len);
        free(t);
        if (r != XFTP_D_OK) {
            printf("RESULT: REFUSED %s passed_on=no\n", xftp_descr_strerror(r));
            printf("MEMORY: %ld XFTP block(s) left\n", s_blocks);
            return 1;
        }
        if (o_approve) approve_all(&d);
        printf("FILE: %u chunk(s), %u server(s), %u replica(s), %llu bytes encrypted\n", d.nchunks, d.nservers,
               (unsigned)d.nreplicas, (unsigned long long)d.size);
        fails += download(-1, &d, argv[3], o_expect, false) != SG_XFTP_OK;
        xftp_descr_free(&d);
    } else if (!strcmp(argv[1], "put")) {
        xftp_server_t srv;
        if (xftp_server_parse(argv[2], strlen(argv[2]), &srv) != XFTP_D_OK) { printf("bad server\n"); return 2; }
        FILE *f = fopen(argv[3], "rb");
        if (!f) { printf("cannot read the file\n"); return 2; }
        fseek(f, 0, SEEK_END);
        uint64_t size = (uint64_t)ftell(f);
        fclose(f);
        psrc_t ps = { .path = argv[3] };
        xftp_put_src_t src = { .produce = put_produce, .ctx = &ps, .size = size, .name = o_name };
        xftp_put_opts_t po;
        memset(&po, 0, sizeof(po));
        po.tr = sg_transport_direct();
        po.peer_slot = -1;
        po.servers = &srv;
        po.nservers = 1;
        po.progress = put_progress;
        po.idle_ms = o_idle;
        po.cancel = &s_user_cancel;
        xftp_client_resume();
        pthread_t th;
        bool thread = o_cancel_ms >= 0;
        if (thread) pthread_create(&th, NULL, cancel_thread, NULL);
        s_peak = s_bytes;
        xftp_put_result_t res;
        int rc = xftp_upload(&src, &po, &res);
        if (thread) pthread_join(th, NULL);
        if (rc == SG_XFTP_OK) {
            FILE *o = fopen(argv[4], "wb");
            if (o) { fwrite(res.descr, 1, res.descr_len, o); fclose(o); }
            printf("RESULT: UPLOADED bytes=%llu enc=%llu chunks=%u passes=%u conns=%u retries=%u version=%u "
                   "digest_ms=%u create_ms=%u upload_ms=%u ms=%u expires_set=%d descr_len=%zu peak=%zu\n",
                   (unsigned long long)size, (unsigned long long)res.enc_size, res.chunks, res.passes,
                   res.connections, res.retries, res.version, res.ms_digest, res.ms_create, res.ms_upload,
                   res.ms_total, res.expires != 0, res.descr_len, s_peak);
            /* the description must parse with the receiver's own parser */
            xftp_descr_t d;
            int pr = xftp_descr_parse(res.descr, res.descr_len, &d);
            printf("DESCR: %s, %u chunk(s), %llu bytes\n", pr == XFTP_D_OK ? "parses" : xftp_descr_strerror(pr),
                   pr == XFTP_D_OK ? d.nchunks : 0, pr == XFTP_D_OK ? (unsigned long long)d.size : 0ull);
            if (pr == XFTP_D_OK) xftp_descr_free(&d);
            fails += pr != XFTP_D_OK;
            xftp_put_free(&res);
        } else {
            printf("RESULT: NOT UPLOADED %s (%d) passes=%u retries=%u ms=%u\n", sg_xftp_strerror(rc), rc, res.passes,
                   res.retries, res.ms_total);
            fails++;
        }
    } else if (!strcmp(argv[1], "chat")) {
        size_t len;
        char *b = read_file(argv[2], &len);
        if (!b) { printf("cannot read the bodies\n"); return 2; }
        size_t pos = 0;
        int bodies = 0;
        while (pos + 4 <= len) {
            uint32_t n = ((uint32_t)(uint8_t)b[pos] << 24) | ((uint32_t)(uint8_t)b[pos + 1] << 16) |
                         ((uint32_t)(uint8_t)b[pos + 2] << 8) | (uint8_t)b[pos + 3];
            pos += 4;
            if (n > len - pos) break;
            smp_chat_decode((const uint8_t *)b + pos, n, on_event, NULL);
            pos += n;
            bodies++;
        }
        sodium_memzero(b, len);
        free(b);
        printf("BODIES: %d\n", bodies);
        for (int h = 0; h < SG_XFTP_RX_MAX; h++) {
            sg_xftp_rx_info_t info;
            if (sg_xftp_rx_info(h, &info) != 0) continue;
            size_t pl = 0;
            const uint8_t *pv = sg_xftp_rx_preview(h, &pl);
            printf("FILE %d: %s \"%s\" %llu bytes, state %d, preview %s %zu bytes, unapproved servers %d\n", h,
                   info.kind == SG_XFTP_KIND_IMAGE ? "picture" : info.kind == SG_XFTP_KIND_VOICE ? "voice" : "file",
                   info.name, (unsigned long long)info.size, info.state, info.has_preview ? (info.preview_png ? "png" : "jpg") : "none",
                   pl, sg_xftp_rx_unapproved(h, false));
            if (pv && o_decode) {
#ifdef XFTP_LAB_IMAGE
                printf("PREVIEW:\n");
                decode_pictures(pv, pl);
#endif
            }
            if (info.state != SG_XFTP_RX_READY) continue;
            char out[600];
            snprintf(out, sizeof(out), "%s/%s", argv[3], info.name);
            if (!o_approve && sg_xftp_rx_unapproved(h, false) > 0) {
                /* the device asks here; the lab shows the refusal, then approves */
                fails += download(h, NULL, out, info.size, info.kind == SG_XFTP_KIND_IMAGE) != SG_XFTP_ERR_NOT_APPROVED;
                sg_xftp_rx_approve(h);
                printf("APPROVED: unapproved servers now %d\n", sg_xftp_rx_unapproved(h, false));
            } else if (o_approve) {
                sg_xftp_rx_approve(h);
            }
            fails += download(h, NULL, out, info.size, info.kind == SG_XFTP_KIND_IMAGE) != SG_XFTP_OK;
        }
        xftp_rx_clear();
    } else {
        printf("unknown mode\n");
        return 2;
    }
    printf("MEMORY: %ld XFTP block(s) left\n", s_blocks);
    return fails || s_blocks ? 1 : 0;
}
