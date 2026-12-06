/* Host test of components/simplego_core/net/sg_transport_direct.c against
 * the semantics of sg_transport.h (API version 1): a local TCP server
 * thread plays each case. Also the shutdown/close race through a small
 * stream registry as the core keeps it (#004 C2), under a poisoning
 * allocator that keeps every freed block and checks it was never written
 * after free. Prints one line per case and PASS or FAIL.
 *
 * Built by build.sh (MinGW, winsock, winpthreads). */
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sg_transport_direct.h"

/* ---- poisoning allocator (sg_transport_direct.c is built with
 *      -Dcalloc=hx_calloc -Dfree=hx_free) ---- */
#define HX_MAX 70000
typedef struct { unsigned char *p; size_t n; } hx_t;
static hx_t s_hx[HX_MAX];
static int s_hx_n;
static pthread_mutex_t s_hx_mu = PTHREAD_MUTEX_INITIALIZER;
static atomic_int s_live;

void *hx_calloc(size_t a, size_t b)
{
    size_t n = a * b;
    unsigned char *p = malloc(n + sizeof(size_t));
    if (!p) return NULL;
    memcpy(p, &n, sizeof(n));
    memset(p + sizeof(size_t), 0, n);
    atomic_fetch_add(&s_live, 1);
    return p + sizeof(size_t);
}

void hx_free(void *q)
{
    if (!q) return;
    unsigned char *p = (unsigned char *)q - sizeof(size_t);
    size_t n;
    memcpy(&n, p, sizeof(n));
    memset(q, 0xEE, n);                         /* poison, never reused */
    pthread_mutex_lock(&s_hx_mu);
    if (s_hx_n < HX_MAX) s_hx[s_hx_n++] = (hx_t){ q, n };
    pthread_mutex_unlock(&s_hx_mu);
    atomic_fetch_sub(&s_live, 1);
}

static int hx_check(void)
{
    int bad = 0;
    for (int i = 0; i < s_hx_n; i++)
        for (size_t k = 0; k < s_hx[i].n; k++)
            if (s_hx[i].p[k] != 0xEE) { bad++; break; }
    return bad;
}

/* ---- helpers ---- */
static int s_fail;
static void check(int ok, const char *what)
{
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) s_fail++;
}

static int64_t ms_now(void)
{
    static LARGE_INTEGER f;
    LARGE_INTEGER c;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (int64_t)(c.QuadPart * 1000 / f.QuadPart);
}

static const sg_transport_t *T;
static sg_stream_opts_t s_opts;

typedef void (*play_fn)(SOCKET c, void *arg);
typedef struct {
    SOCKET ls;
    uint16_t port;
    play_fn play;
    void *arg;
    pthread_t th;
} server_t;

static void *server_main(void *a)
{
    server_t *s = a;
    SOCKET c = accept(s->ls, NULL, NULL);
    if (c != INVALID_SOCKET) {
        s->play(c, s->arg);
        closesocket(c);
    }
    return NULL;
}

static void server_start(server_t *s, play_fn play, void *arg)
{
    memset(s, 0, sizeof(*s));
    s->play = play;
    s->arg = arg;
    s->ls = socket(AF_INET, SOCK_STREAM, 0);
    int rb = 8192;                              /* a small window: a writer fills it */
    setsockopt(s->ls, SOL_SOCKET, SO_RCVBUF, (const char *)&rb, sizeof(rb));
    struct sockaddr_in a = { .sin_family = AF_INET };
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    bind(s->ls, (struct sockaddr *)&a, sizeof(a));
    int al = sizeof(a);
    getsockname(s->ls, (struct sockaddr *)&a, &al);
    s->port = ntohs(a.sin_port);
    listen(s->ls, 4);
    pthread_create(&s->th, NULL, server_main, s);
}

static void server_join(server_t *s)
{
    pthread_join(s->th, NULL);
    closesocket(s->ls);
}

static sg_stream_t *connect_to(server_t *s)
{
    sg_stream_t *st = NULL;
    int rc = T->open("127.0.0.1", s->port, &s_opts, &st);
    if (rc != SG_STREAM_OK) printf("     open: %d\n", rc);
    return st;
}

static int read_all(sg_stream_t *st, uint8_t *buf, int want, uint32_t to)
{
    int got = 0;
    while (got < want) {
        int n = T->read(st, buf + got, (size_t)(want - got), to);
        if (n <= 0) return got ? got : n;
        got += n;
    }
    return got;
}

/* ---- server scripts ---- */
static void play_echo_pieces(SOCKET c, void *arg)
{
    (void)arg;
    const char *m = "0123456789";
    for (int i = 0; i < 10; i++) {
        send(c, m + i, 1, 0);
        Sleep(2);
    }
    char b[8];
    recv(c, b, 1, 0);                          /* wait for the client */
}

static void play_pause(SOCKET c, void *arg)
{
    (void)arg;
    send(c, "ABCDE", 5, 0);
    Sleep(400);
    send(c, "FGHIJ", 5, 0);
    char b[8];
    recv(c, b, 1, 0);
}

static void play_buffered_close(SOCKET c, void *arg)
{
    (void)arg;
    static char big[1000];
    for (int i = 0; i < 1000; i++) big[i] = (char)i;
    send(c, big, sizeof(big), 0);
    shutdown(c, SD_SEND);
    Sleep(300);
}

static void play_silent(SOCKET c, void *arg)
{
    (void)arg;
    char b[8];
    recv(c, b, 1, 0);                          /* until the client goes away */
}

typedef struct { atomic_bool go; size_t got; unsigned sum; } sink_t;
static void play_sink(SOCKET c, void *arg)
{
    sink_t *k = arg;
    while (!atomic_load(&k->go)) Sleep(5);     /* not reading until told */
    char b[4096];
    int n;
    while ((n = recv(c, b, sizeof(b), 0)) > 0) {
        for (int i = 0; i < n; i++) k->sum = k->sum * 31u + (unsigned char)b[i];
        k->got += (size_t)n;
    }
}

/* ---- cases ---- */
static void t_args(void)
{
    sg_stream_t *st = (sg_stream_t *)1;
    check(T->open("x", 1, &s_opts, NULL) == SG_STREAM_ERR_ARG, "open: out NULL");
    check(T->open(NULL, 1, &s_opts, &st) == SG_STREAM_ERR_ARG && st == NULL, "open: host NULL, *out NULL");
    check(T->open("", 1, &s_opts, &st) == SG_STREAM_ERR_ARG, "open: host empty");
    check(T->open("127.0.0.1", 1, NULL, &st) == SG_STREAM_ERR_ARG, "open: opts NULL");
    check(T->open("127.0.0.1", 0, &s_opts, &st) == SG_STREAM_ERR_ARG, "open: port 0");
    sg_stream_opts_t o = s_opts;
    o.connect_timeout_ms = SG_STREAM_TIMEOUT_MAX_MS + 1;
    check(T->open("127.0.0.1", 1, &o, &st) == SG_STREAM_ERR_ARG, "open: timeout above the maximum");
    static const char onion[] = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa.onion";
    check(T->open(onion, 5223, &s_opts, &st) == SG_STREAM_ERR_UNREACHABLE && st == NULL, "open: onion name refused");
    check(T->open("EXAMPLE.ONION.", 5223, &s_opts, &st) == SG_STREAM_ERR_UNREACHABLE, "open: ONION upper case, root dot");
    check(T->read(NULL, (uint8_t *)"", 1, 0) == SG_STREAM_ERR_ARG, "read: stream NULL");
    check(T->write(NULL, (const uint8_t *)"", 1, 0) == SG_STREAM_ERR_ARG, "write: stream NULL");
    T->close(NULL);
    T->shutdown(NULL);
    check(1, "close(NULL), shutdown(NULL): no-op");
}

static void t_partial_zero_poll(void)
{
    server_t s;
    server_start(&s, play_echo_pieces, NULL);
    sg_stream_t *st = connect_to(&s);
    uint8_t b[64];
    check(st != NULL, "partial: connected");
    if (!st) { server_join(&s); return; }
    check(T->read(st, NULL, 0, 0) == 0, "read len 0: 0 at once (buf NULL)");
    check(T->write(st, NULL, 0, 0) == 0, "write len 0: 0 at once");
    check(T->read(st, b, 1, SG_STREAM_TIMEOUT_MAX_MS + 1) == SG_STREAM_ERR_ARG, "read: timeout above the maximum");
    check(T->write(st, b, 1, SG_STREAM_TIMEOUT_MAX_MS + 1) == SG_STREAM_ERR_ARG, "write: timeout above the maximum");
    check(T->read(st, NULL, 4, 10) == SG_STREAM_ERR_ARG, "read: buf NULL");
    int n = T->read(st, b, sizeof(b), SG_STREAM_TIMEOUT_MAX_MS);   /* data comes at once */
    check(n >= 1 && n <= 10 && b[0] == '0', "read: returns as soon as one byte is there (maximum timeout)");
    int got = n;
    while (got < 10) {
        int k = T->read(st, b + got, sizeof(b) - (size_t)got, 1000);
        if (k <= 0) break;
        got += k;
    }
    check(got == 10 && memcmp(b, "0123456789", 10) == 0, "read: ten bytes in order across partial reads");
    check(T->read(st, b, sizeof(b), 0) == SG_STREAM_TIMEOUT, "read timeout 0: poll, nothing there");
    check(T->write(st, (const uint8_t *)"x", 1, 0) == 1, "write timeout 0: accepted at once");
    T->close(st);
    server_join(&s);
}

static void t_timeout_partial_read(void)
{
    server_t s;
    server_start(&s, play_pause, NULL);
    sg_stream_t *st = connect_to(&s);
    if (!st) { check(0, "read timeout: connected"); server_join(&s); return; }
    uint8_t b[16];
    Sleep(50);
    int n = T->read(st, b, 10, 100);
    check(n == 5 && memcmp(b, "ABCDE", 5) == 0, "read timeout after progress: the 5 bytes there");
    int64_t t0 = ms_now();
    int r = T->read(st, b + 5, 5, 100);
    int64_t dt = ms_now() - t0;
    check(r == SG_STREAM_TIMEOUT && dt >= 90 && dt < 300, "read: SG_STREAM_TIMEOUT after about 100 ms");
    int m = read_all(st, b + 5, 5, 2000);
    check(m == 5 && memcmp(b, "ABCDEFGHIJ", 10) == 0, "read after a timeout: continues, nothing lost or reordered");
    T->write(st, (const uint8_t *)"x", 1, 100);
    T->close(st);
    server_join(&s);
}

static uint8_t pat(uint64_t i) { return (uint8_t)(i * 7 + (i >> 9)); }

static void t_timeout_partial_write(void)
{
    static sink_t k;
    server_t s;
    server_start(&s, play_sink, &k);
    sg_stream_t *st = connect_to(&s);
    if (!st) { check(0, "write timeout: connected"); server_join(&s); return; }
    enum { CHUNK = 65536 };
    static uint8_t buf[CHUNK];
    uint64_t off = 0, at_timeout = 0, limit = 1ull << 31;
    unsigned sum = 0;
    int timeouts = 0, partial_before_timeout = 0, err = 0;
    size_t fill = 0, pos = 0;                  /* buf holds bytes [off - pos .. off - pos + fill) */
    while (off < limit) {
        if (pos == fill) {
            for (size_t i = 0; i < CHUNK; i++) buf[i] = pat(off + i);
            fill = CHUNK;
            pos = 0;
        }
        int n = T->write(st, buf + pos, fill - pos, 50);
        if (n > 0) {
            for (int i = 0; i < n; i++) sum = sum * 31u + buf[pos + (size_t)i];
            pos += (size_t)n;
            off += (uint64_t)n;
            if (timeouts && off >= at_timeout + 4 * CHUNK) break;   /* went on after the timeout */
        } else if (n == SG_STREAM_TIMEOUT) {
            if (!timeouts) {
                partial_before_timeout = off > 0;
                at_timeout = off;
                atomic_store(&k.go, true);     /* now the peer reads */
            }
            timeouts++;
        } else {
            err = n;
            break;
        }
    }
    atomic_store(&k.go, true);
    T->close(st);
    server_join(&s);
    printf("     %llu bytes, first timeout after %llu, %d timeouts, error %d, peer got %llu\n",
           (unsigned long long)off, (unsigned long long)at_timeout, timeouts, err,
           (unsigned long long)k.got);
    check(partial_before_timeout, "write: partial progress, then SG_STREAM_TIMEOUT while the peer does not read");
    check(!err && timeouts > 0 && k.got == off && k.sum == sum,
          "write after the timeout: continues, every byte arrives in order");
}

static void t_buffered_close(void)
{
    server_t s;
    server_start(&s, play_buffered_close, NULL);
    sg_stream_t *st = connect_to(&s);
    if (!st) { check(0, "buffered: connected"); server_join(&s); return; }
    Sleep(150);                                 /* data and FIN have arrived */
    uint8_t b[1500];
    int got = 0, n, end = 0;
    while ((n = T->read(st, b + got, 7, 1000)) > 0) got += n;
    end = n;
    int ok = got == 1000;
    for (int i = 0; ok && i < 1000; i++) ok = b[i] == (uint8_t)i;
    check(ok, "buffered data then closure: all 1000 bytes delivered first");
    check(end == SG_STREAM_CLOSED, "then SG_STREAM_CLOSED");
    check(T->read(st, b, 1, 0) == SG_STREAM_CLOSED, "and SG_STREAM_CLOSED again");
    T->close(st);
    server_join(&s);
}

typedef struct { sg_stream_t *st; int delay; } sd_arg_t;
static void *shutdown_later(void *a)
{
    sd_arg_t *x = a;
    Sleep(x->delay);
    T->shutdown(x->st);
    return NULL;
}

static void t_shutdown_unblocks(void)
{
    server_t s;
    server_start(&s, play_silent, NULL);
    sg_stream_t *st = connect_to(&s);
    if (!st) { check(0, "shutdown: connected"); server_join(&s); return; }
    sd_arg_t a = { st, 200 };
    pthread_t th;
    pthread_create(&th, NULL, shutdown_later, &a);
    uint8_t b[4];
    int64_t t0 = ms_now();
    int r = T->read(st, b, sizeof(b), 10000);
    int64_t dt = ms_now() - t0 - 200;
    pthread_join(th, NULL);
    check(r == SG_STREAM_CLOSED && dt < (int64_t)SG_STREAM_CANCEL_MAX_MS,
          "shutdown from another thread: a pending read returns SG_STREAM_CLOSED within 500 ms");
    printf("     (%lld ms after shutdown)\n", (long long)dt);
    check(T->read(st, b, 1, 0) == SG_STREAM_CLOSED && T->write(st, b, 1, 0) == SG_STREAM_CLOSED,
          "after shutdown: read and write SG_STREAM_CLOSED");
    T->shutdown(st);
    T->shutdown(st);
    check(T->read(st, b, 1, 0) == SG_STREAM_CLOSED, "shutdown idempotent");
    T->close(st);
    server_join(&s);
}

/* ---- registry as in the core: shutdown only on registered streams,
 *      under the mutex; the owner unregisters under it before close ---- */
static pthread_mutex_t s_reg_mu = PTHREAD_MUTEX_INITIALIZER;
static sg_stream_t *s_reg;
static atomic_bool s_race_stop;
static atomic_int s_race_shutdowns;

static void *race_shutdowner(void *a)
{
    (void)a;
    while (!atomic_load(&s_race_stop)) {
        pthread_mutex_lock(&s_reg_mu);
        if (s_reg) {
            T->shutdown(s_reg);
            atomic_fetch_add(&s_race_shutdowns, 1);
        }
        pthread_mutex_unlock(&s_reg_mu);
        if (rand() & 1) Sleep(0);
    }
    return NULL;
}

static void *accept_loop(void *a)
{
    SOCKET ls = *(SOCKET *)a;
    for (;;) {
        SOCKET c = accept(ls, NULL, NULL);
        if (c == INVALID_SOCKET) break;
        closesocket(c);
    }
    return NULL;
}

static void t_race(int rounds)
{
    SOCKET ls = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = { .sin_family = AF_INET };
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    bind(ls, (struct sockaddr *)&a, sizeof(a));
    int al = sizeof(a);
    getsockname(ls, (struct sockaddr *)&a, &al);
    listen(ls, 64);
    pthread_t acc, sh;
    pthread_create(&acc, NULL, accept_loop, &ls);
    pthread_create(&sh, NULL, race_shutdowner, NULL);
    int live0 = atomic_load(&s_live);
    int opened = 0;
    for (int i = 0; i < rounds; i++) {
        sg_stream_t *st = NULL;
        if (T->open("127.0.0.1", ntohs(a.sin_port), &s_opts, &st) != SG_STREAM_OK) continue;
        opened++;
        pthread_mutex_lock(&s_reg_mu);
        s_reg = st;
        pthread_mutex_unlock(&s_reg_mu);
        uint8_t b[4];
        T->read(st, b, sizeof(b), (uint32_t)(rand() % 3));
        if (rand() & 1) Sleep(0);
        pthread_mutex_lock(&s_reg_mu);           /* unregister, then close */
        s_reg = NULL;
        pthread_mutex_unlock(&s_reg_mu);
        T->close(st);
    }
    atomic_store(&s_race_stop, true);
    pthread_join(sh, NULL);
    closesocket(ls);
    pthread_join(acc, NULL);
    int bad = hx_check();
    printf("     %d streams, %d shutdowns raced with the owner, %d freed blocks checked\n",
           opened, atomic_load(&s_race_shutdowns), s_hx_n);
    check(opened >= rounds * 9 / 10, "race: streams opened");
    check(bad == 0, "race: no freed stream was written after close (poisoned blocks intact)");
    check(atomic_load(&s_live) == live0, "race: no stream leaked");
}

typedef struct { int rc; int64_t ms; } open_res_t;
static void *open_blackhole(void *a)
{
    open_res_t *r = a;
    sg_stream_opts_t o = s_opts;
    o.connect_timeout_ms = 10000;
    sg_stream_t *st = NULL;
    int64_t t0 = ms_now();
    r->rc = T->open("10.255.255.1", 5223, &o, &st);
    r->ms = ms_now() - t0;
    if (st) T->close(st);
    return NULL;
}

static void t_open_timeouts_cancel(void)
{
    sg_stream_opts_t o = s_opts;
    sg_stream_t *st = NULL;
    o.connect_timeout_ms = 300;
    int64_t t0 = ms_now();
    int rc = T->open("10.255.255.1", 5223, &o, &st);
    int64_t dt = ms_now() - t0;
    check(rc == SG_STREAM_TIMEOUT && st == NULL && dt >= 250 && dt < 800,
          "open: connect timeout 300 ms to an unrouted address");
    o.connect_timeout_ms = 0;
    t0 = ms_now();
    rc = T->open("10.255.255.1", 5223, &o, &st);
    check(rc == SG_STREAM_TIMEOUT && ms_now() - t0 < 200, "open: connect timeout 0");

    /* a closed port: refused */
    SOCKET ls = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = { .sin_family = AF_INET };
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    bind(ls, (struct sockaddr *)&a, sizeof(a));
    int al = sizeof(a);
    getsockname(ls, (struct sockaddr *)&a, &al);
    closesocket(ls);
    o.connect_timeout_ms = 5000;
    rc = T->open("127.0.0.1", ntohs(a.sin_port), &o, &st);
    check(rc == SG_STREAM_ERR_REFUSED, "open: closed port refused");

    open_res_t r;
    pthread_t th;
    pthread_create(&th, NULL, open_blackhole, &r);
    Sleep(200);
    int64_t tc = ms_now();
    T->cancel_opens();
    int64_t ret_ms = ms_now() - tc;
    pthread_join(th, NULL);
    check(ret_ms < 20, "cancel_opens: returns at once");
    check(r.rc == SG_STREAM_CANCELLED && r.ms - 200 < (int64_t)SG_STREAM_CANCEL_MAX_MS,
          "cancel_opens: the open in progress returns SG_STREAM_CANCELLED within 500 ms");
    printf("     (open returned %lld ms after the request)\n", (long long)(r.ms - 200));

    server_t s;
    server_start(&s, play_silent, NULL);
    sg_stream_t *later = connect_to(&s);
    check(later != NULL, "cancel_opens: an open started later is normal");
    T->close(later);
    server_join(&s);
}

int main(int argc, char **argv)
{
    WSADATA w;
    WSAStartup(MAKEWORD(2, 2), &w);
    setvbuf(stdout, NULL, _IONBF, 0);
    T = sg_transport_direct();
    static const uint8_t rid[SG_RELAY_ID_LEN] = { 1 };
    sg_stream_isolation_init(&s_opts.isolation, rid, SG_PURPOSE_PROBE, 3, 9);
    s_opts.connect_timeout_ms = 5000;
    int rounds = argc > 1 ? atoi(argv[1]) : 3000;

    check(T->api_version == SG_TRANSPORT_API_VERSION && strcmp(T->name, "direct") == 0, "table: version and name");
    check(s_opts.isolation.peer_slot == -1 && s_opts.isolation.slot_generation == 0,
          "isolation_init: peer_slot -1 and generation 0 unless PEER");
    sg_transport_status_t stt;
    T->status(&stt);
    check(stt.state == SG_TRANSPORT_STATE_READY, "status: READY");
    t_args();
    t_partial_zero_poll();
    t_timeout_partial_read();
    t_timeout_partial_write();
    t_buffered_close();
    t_shutdown_unblocks();
    t_open_timeouts_cancel();
    t_race(rounds);
    printf("%s\n", s_fail ? "FAIL" : "PASS");
    return s_fail ? 1 : 0;
}
