/**
 * SimpleGo - sg_transport_direct.c
 * The built-in direct transport: plain TCP through lwIP (see
 * sg_transport_direct.h and the semantics in sg_transport.h)
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "sg_transport_direct.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "lwip/dns.h"
#include "sdkconfig.h"
#include "esp_heap_caps.h"
#include "sg_mem.h"
#include "lwip/tcpip.h"
#include "lwip/ip_addr.h"
static const char *TAG = "SG_DIRECT";
#define D_LOGI(...) ESP_LOGI(TAG, __VA_ARGS__)
#define D_LOGW(...) ESP_LOGW(TAG, __VA_ARGS__)
typedef int sock_t;
#define SOCK_INVALID (-1)
#define sock_close(s) close(s)
#define sock_errno() errno
static int64_t now_us(void) { return esp_timer_get_time(); }
static void sleep_ms(uint32_t ms)
{
    TickType_t t = pdMS_TO_TICKS(ms);
    vTaskDelay(t ? t : 1);
}
#else  /* host tests */
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
typedef SOCKET sock_t;
#define SOCK_INVALID INVALID_SOCKET
#define sock_close(s) closesocket(s)
#define sock_errno() WSAGetLastError()
#define SHUT_RDWR SD_BOTH
static int64_t now_us(void)
{
    static LARGE_INTEGER f;
    LARGE_INTEGER c;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (int64_t)(c.QuadPart * 1000000.0 / (double)f.QuadPart);
}
static void sleep_ms(uint32_t ms) { Sleep(ms ? ms : 1); }
#else
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <time.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
typedef int sock_t;
#define SOCK_INVALID (-1)
#define sock_close(s) close(s)
#define sock_errno() errno
static int64_t now_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}
static void sleep_ms(uint32_t ms)
{
    struct timespec t = { (time_t)(ms / 1000), (long)(ms % 1000) * 1000000L };
    nanosleep(&t, NULL);
}
#endif
#ifdef SG_DIRECT_HOST_LOG
#define D_LOGI(...) do { printf("I SG_DIRECT: " __VA_ARGS__); printf("\n"); } while (0)
#define D_LOGW(...) do { printf("W SG_DIRECT: " __VA_ARGS__); printf("\n"); } while (0)
#else
#define D_LOGI(...) do { } while (0)
#define D_LOGW(...) do { } while (0)
#endif
#endif

/* TCP keep-alive; the defaults as the Haskell client: keepIdle=30,
 * keepIntvl=15, keepCnt=4 (Kconfig, simplego_core_set_keepalive) */
#ifdef CONFIG_SIMPLEGO_TCP_KEEPIDLE_SEC
#define KEEPALIVE_IDLE_S   CONFIG_SIMPLEGO_TCP_KEEPIDLE_SEC
#define KEEPALIVE_INTVL_S  CONFIG_SIMPLEGO_TCP_KEEPINTVL_SEC
#define KEEPALIVE_CNT      CONFIG_SIMPLEGO_TCP_KEEPCNT
#else
#define KEEPALIVE_IDLE_S   30
#define KEEPALIVE_INTVL_S  15
#define KEEPALIVE_CNT      4
#endif

/* The three values in one word, so a stream never applies half of a
 * change: idle 16 bits, interval 10 bits, count 6 bits. */
#define KA_PACK(idle, intvl, cnt) \
    (((uint32_t)(idle) & 0xffffu) | (((uint32_t)(intvl) & 0x3ffu) << 16) | (((uint32_t)(cnt) & 0x3fu) << 26))
#define KA_IDLE(w)   ((int)((w) & 0xffffu))
#define KA_INTVL(w)  ((int)(((w) >> 16) & 0x3ffu))
#define KA_CNT(w)    ((int)(((w) >> 26) & 0x3fu))
static atomic_uint s_ka = KA_PACK(KEEPALIVE_IDLE_S, KEEPALIVE_INTVL_S, KEEPALIVE_CNT);

struct sg_stream {
    sock_t fd;
    atomic_bool shut;     /* shutdown() was called: every later call is CLOSED */
    int rd_end;           /* 0, or the latched end of the read side */
    int wr_end;           /* 0, or the latched end of the write side */
    uint32_t ka;          /* the keep-alive word set on the socket */
};

/* Set the keep-alive word on a socket (SO_KEEPALIVE on, the three values) */
static void ka_apply(sock_t fd, uint32_t w)
{
    int on = 1, v = 0;
    (void)w;            /* a host without TCP_KEEPIDLE & co. (MinGW) sets SO_KEEPALIVE only */
    setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, (const char *)&on, sizeof(on));
#ifdef TCP_KEEPIDLE
    v = KA_IDLE(w);
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, (const char *)&v, sizeof(v));
#endif
#ifdef TCP_KEEPINTVL
    v = KA_INTVL(w);
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, (const char *)&v, sizeof(v));
#endif
#ifdef TCP_KEEPCNT
    v = KA_CNT(w);
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, (const char *)&v, sizeof(v));
#endif
    (void)v;
}

/* An open stream takes a changed keep-alive at its next read or write */
static void ka_follow(sg_stream_t *s)
{
    uint32_t w = atomic_load(&s_ka);
    if (w != s->ka) {
        ka_apply(s->fd, w);
        s->ka = w;
    }
}

void sg_transport_direct_set_keepalive(uint32_t idle_s, uint32_t intvl_s, uint32_t cnt)
{
    atomic_store(&s_ka, KA_PACK(idle_s, intvl_s, cnt));
}

void sg_transport_direct_get_keepalive(uint32_t *idle_s, uint32_t *intvl_s, uint32_t *cnt)
{
    uint32_t w = atomic_load(&s_ka);
    if (idle_s) *idle_s = (uint32_t)KA_IDLE(w);
    if (intvl_s) *intvl_s = (uint32_t)KA_INTVL(w);
    if (cnt) *cnt = (uint32_t)KA_CNT(w);
}

/* Bumped by cancel_opens(); an open compares it with the value it started
 * with, so only opens that started before the request are cancelled. */
static atomic_uint s_cancel_gen;

/* shutdown() and close() of the same stream: close() takes this lock
 * before it frees, so a shutdown() in progress has returned. Held only for
 * a shutdown(2) call and a flag. */
static atomic_flag s_sd_lock = ATOMIC_FLAG_INIT;

static void sd_lock(void)
{
    while (atomic_flag_test_and_set_explicit(&s_sd_lock, memory_order_acquire)) sleep_ms(1);
}

static void sd_unlock(void)
{
    atomic_flag_clear_explicit(&s_sd_lock, memory_order_release);
}

bool sg_host_is_onion(const char *host)
{
    if (!host) return false;
    size_t n = strlen(host);
    if (n > 0 && host[n - 1] == '.') n--;      /* a trailing root dot */
    static const char suf[] = ".onion";
    if (n < sizeof(suf) - 1) return false;
    const char *p = host + n - (sizeof(suf) - 1);
    for (size_t i = 0; i < sizeof(suf) - 1; i++) {
        char c = p[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        if (c != suf[i]) return false;
    }
    return true;
}

static bool would_block(int e)
{
#ifdef _WIN32
    return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS;
#else
    return e == EAGAIN || e == EWOULDBLOCK || e == EINPROGRESS;
#endif
}

static int set_nonblocking(sock_t fd)
{
#ifdef _WIN32
    u_long on = 1;
    return ioctlsocket(fd, FIONBIO, &on) == 0 ? 0 : -1;
#else
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl < 0) return -1;
    return fcntl(fd, F_SETFL, fl | O_NONBLOCK) == 0 ? 0 : -1;
#endif
}

/* Milliseconds left until deadline (>= 0) */
static uint32_t ms_left(int64_t deadline_us)
{
    int64_t d = deadline_us - now_us();
    if (d <= 0) return 0;
    return (uint32_t)((d + 999) / 1000);
}

/* One select() slice on fd. Returns 1 ready, 0 nothing yet, -1 error. */
static int wait_slice(sock_t fd, bool for_write, uint32_t ms)
{
    if (ms > SG_DIRECT_SLICE_MS) ms = SG_DIRECT_SLICE_MS;
    fd_set fs, es;
    FD_ZERO(&fs);
    FD_ZERO(&es);
    FD_SET(fd, &fs);
    FD_SET(fd, &es);
    struct timeval tv = { .tv_sec = (long)(ms / 1000), .tv_usec = (long)(ms % 1000) * 1000 };
    int r = select((int)fd + 1, for_write ? NULL : &fs, for_write ? &fs : NULL, &es, &tv);
    if (r < 0) {
#ifndef _WIN32
        if (errno == EINTR) return 0;
#endif
        return -1;
    }
    return r > 0 ? 1 : 0;
}

/* ------------------------------------------------------------------ */
/* Name resolution                                                     */
/* ------------------------------------------------------------------ */

#define RESOLVE_OK        0
#define RESOLVE_FAIL     -1
#define RESOLVE_TIMEOUT  -2
#define RESOLVE_CANCEL   -3

#ifdef ESP_PLATFORM
/* lwIP's resolver (the one getaddrinfo() uses), started on the tcpip
 * thread and waited for in slices, so a cancel_opens() or the deadline
 * ends the wait in time. The context outlives an abandoned wait: whoever
 * drops the last reference frees it. */
typedef struct {
    SemaphoreHandle_t done;
    atomic_int refs;
    ip_addr_t addr;
    volatile int result;
    char host[256];
} dns_ctx_t;

#if CONFIG_SG_MEM_TRACK
/* The tcpip thread may drop the last reference after a lock released every
 * tracked block: the context is not on sg_mem's list; it is zeroed when
 * it is freed (it holds the relay's host name) */
#define dns_ctx_alloc()  ((dns_ctx_t *)sg_mem_untracked_calloc(1, sizeof(dns_ctx_t), MALLOC_CAP_DEFAULT))
#define dns_ctx_free(c)  sg_mem_untracked_free((c), sizeof(dns_ctx_t))
#else
#define dns_ctx_alloc()  ((dns_ctx_t *)calloc(1, sizeof(dns_ctx_t)))
#define dns_ctx_free(c)  free(c)
#endif

static void dns_unref(dns_ctx_t *c)
{
    if (atomic_fetch_sub(&c->refs, 1) == 1) {
        vSemaphoreDelete(c->done);
        dns_ctx_free(c);
    }
}

static void dns_found(const char *name, const ip_addr_t *ip, void *arg)
{
    (void)name;
    dns_ctx_t *c = arg;
    if (ip && IP_IS_V4(ip)) {
        c->addr = *ip;
        c->result = RESOLVE_OK;
    } else {
        c->result = RESOLVE_FAIL;
    }
    xSemaphoreGive(c->done);
    dns_unref(c);
}

static void dns_start(void *arg)
{
    dns_ctx_t *c = arg;
    err_t e = dns_gethostbyname_addrtype(c->host, &c->addr, dns_found, c, LWIP_DNS_ADDRTYPE_IPV4);
    if (e == ERR_INPROGRESS) return;           /* dns_found follows */
    c->result = (e == ERR_OK && IP_IS_V4(&c->addr)) ? RESOLVE_OK : RESOLVE_FAIL;
    xSemaphoreGive(c->done);
    dns_unref(c);
}

static int resolve_v4(const char *host, uint16_t port, struct sockaddr_in *sa,
                      int64_t deadline_us, unsigned gen)
{
    size_t hl = strlen(host);
    dns_ctx_t *c = dns_ctx_alloc();
    if (!c || hl >= sizeof(c->host)) {
        if (c) dns_ctx_free(c);
        return RESOLVE_FAIL;
    }
    c->done = xSemaphoreCreateBinary();
    if (!c->done) {
        dns_ctx_free(c);
        return RESOLVE_FAIL;
    }
    memcpy(c->host, host, hl + 1);
    c->result = RESOLVE_FAIL;
    atomic_store(&c->refs, 2);                 /* this wait and the tcpip side */
    if (tcpip_callback(dns_start, c) != ERR_OK) {
        atomic_store(&c->refs, 1);
        dns_unref(c);
        return RESOLVE_FAIL;
    }
    int rc;
    for (;;) {
        if (atomic_load(&s_cancel_gen) != gen) { rc = RESOLVE_CANCEL; break; }
        uint32_t left = ms_left(deadline_us);
        uint32_t slice = left < SG_DIRECT_SLICE_MS ? left : SG_DIRECT_SLICE_MS;
        if (xSemaphoreTake(c->done, pdMS_TO_TICKS(slice)) == pdTRUE) {
            rc = c->result;
            if (rc == RESOLVE_OK) {
                memset(sa, 0, sizeof(*sa));
                sa->sin_family = AF_INET;
                sa->sin_port = htons(port);
                sa->sin_addr.s_addr = ip4_addr_get_u32(ip_2_ip4(&c->addr));
            }
            break;
        }
        if (left == 0) { rc = RESOLVE_TIMEOUT; break; }
    }
    dns_unref(c);
    return rc;
}
#else
/* Host tests: getaddrinfo() blocks; a cancel is seen after it returns. */
static int resolve_v4(const char *host, uint16_t port, struct sockaddr_in *sa,
                      int64_t deadline_us, unsigned gen)
{
    (void)deadline_us;
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    char ps[8];
    snprintf(ps, sizeof(ps), "%u", (unsigned)port);
    int e = getaddrinfo(host, ps, &hints, &res);
    if (atomic_load(&s_cancel_gen) != gen) {
        if (res) freeaddrinfo(res);
        return RESOLVE_CANCEL;
    }
    if (e != 0 || !res) return RESOLVE_FAIL;
    memcpy(sa, res->ai_addr, sizeof(*sa));
    freeaddrinfo(res);
    return RESOLVE_OK;
}
#endif

/* ------------------------------------------------------------------ */
/* The table                                                           */
/* ------------------------------------------------------------------ */

static int direct_open(const char *host, uint16_t port, const sg_stream_opts_t *opts,
                       sg_stream_t **out)
{
    if (!out) return SG_STREAM_ERR_ARG;
    *out = NULL;
    if (!host || !host[0] || !opts || port == 0) return SG_STREAM_ERR_ARG;
    if (opts->connect_timeout_ms > SG_STREAM_TIMEOUT_MAX_MS) return SG_STREAM_ERR_ARG;
    if (sg_host_is_onion(host)) return SG_STREAM_ERR_UNREACHABLE;

    const unsigned gen = atomic_load(&s_cancel_gen);
    const int64_t deadline = now_us() + (int64_t)opts->connect_timeout_ms * 1000;

    struct sockaddr_in sa;
    int r = resolve_v4(host, port, &sa, deadline, gen);
    if (r == RESOLVE_CANCEL) return SG_STREAM_CANCELLED;
    if (r == RESOLVE_TIMEOUT) return SG_STREAM_TIMEOUT;
    if (r != RESOLVE_OK) {
        D_LOGW("DNS failed (port %u)", (unsigned)port);     /* Phone 18: no host in the log */
        return SG_STREAM_ERR_RESOLVE;
    }

    sock_t fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd == SOCK_INVALID) {
        D_LOGW("socket failed");
        return SG_STREAM_ERR_IO;
    }

    const uint32_t ka = atomic_load(&s_ka);
    ka_apply(fd, ka);

#ifdef SG_DIRECT_HOST_SNDBUF
    /* host tests only: Windows buffers loopback sends without limit; a
     * small buffer lets a writer meet a peer that does not read */
    int v = SG_DIRECT_HOST_SNDBUF;
    setsockopt(fd, SOL_SOCKET, SO_SNDBUF, (const char *)&v, sizeof(v));
#endif

    int rc = SG_STREAM_ERR_IO;
    if (set_nonblocking(fd) != 0) goto fail;

    if (connect(fd, (const struct sockaddr *)&sa, sizeof(sa)) != 0) {
        int e = sock_errno();
        if (!would_block(e)) {
#ifdef _WIN32
            rc = e == WSAECONNREFUSED ? SG_STREAM_ERR_REFUSED : SG_STREAM_ERR_IO;
#else
            rc = e == ECONNREFUSED ? SG_STREAM_ERR_REFUSED : SG_STREAM_ERR_IO;
#endif
            goto fail;
        }
        for (;;) {
            if (atomic_load(&s_cancel_gen) != gen) { rc = SG_STREAM_CANCELLED; goto fail; }
            uint32_t left = ms_left(deadline);
            int w = wait_slice(fd, true, left);
            if (w < 0) goto fail;
            if (w > 0) break;
            if (left == 0) { rc = SG_STREAM_TIMEOUT; goto fail; }
        }
        int err = 0;
        socklen_t el = sizeof(err);
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, (char *)&err, &el) != 0) goto fail;
        if (err != 0) {
#ifdef _WIN32
            rc = err == WSAECONNREFUSED ? SG_STREAM_ERR_REFUSED : SG_STREAM_ERR_IO;
#else
            rc = err == ECONNREFUSED ? SG_STREAM_ERR_REFUSED : SG_STREAM_ERR_IO;
#endif
            goto fail;
        }
    }

    /* An open that completes after cancel_opens() was called leaves
     * nothing open. */
    if (atomic_load(&s_cancel_gen) != gen) { rc = SG_STREAM_CANCELLED; goto fail; }

    struct sg_stream *s = calloc(1, sizeof(*s));
    if (!s) { rc = SG_STREAM_ERR_NOMEM; goto fail; }
    s->fd = fd;
    s->ka = ka;
    atomic_store(&s->shut, false);
    /* Phone 18: a server's address is not logged (an XFTP server can be
     * anyone's) */
    D_LOGI("TCP connected (port %u, keep-alive %d/%d/%d)", (unsigned)port,
           KA_IDLE(ka), KA_INTVL(ka), KA_CNT(ka));
    *out = s;
    return SG_STREAM_OK;

fail:
    sock_close(fd);
    return rc;
}

static int direct_read(sg_stream_t *s, uint8_t *buf, size_t len, uint32_t timeout_ms)
{
    if (!s) return SG_STREAM_ERR_ARG;
    if (len == 0) return 0;
    if (!buf || timeout_ms > SG_STREAM_TIMEOUT_MAX_MS) return SG_STREAM_ERR_ARG;
    if (len > 0x7fffffff) len = 0x7fffffff;

    ka_follow(s);
    const int64_t deadline = now_us() + (int64_t)timeout_ms * 1000;
    for (;;) {
        if (atomic_load(&s->shut)) return SG_STREAM_CLOSED;
        if (s->rd_end) return s->rd_end;

        int n = (int)recv(s->fd, (char *)buf, (int)len, 0);
        if (n > 0) return n;
        if (n == 0) {
            /* orderly end: the bytes before it were delivered by earlier
             * calls (TCP hands them out first) */
            s->rd_end = SG_STREAM_CLOSED;
            continue;
        }
        int e = sock_errno();
        if (!would_block(e)) {
            if (atomic_load(&s->shut)) return SG_STREAM_CLOSED;
            s->rd_end = SG_STREAM_ERR_IO;
            continue;
        }
        uint32_t left = ms_left(deadline);
        if (left == 0) return SG_STREAM_TIMEOUT;
        if (wait_slice(s->fd, false, left) < 0) {
            if (atomic_load(&s->shut)) return SG_STREAM_CLOSED;
            s->rd_end = SG_STREAM_ERR_IO;
        }
    }
}

static int direct_write(sg_stream_t *s, const uint8_t *buf, size_t len, uint32_t timeout_ms)
{
    if (!s) return SG_STREAM_ERR_ARG;
    if (len == 0) return 0;
    if (!buf || timeout_ms > SG_STREAM_TIMEOUT_MAX_MS) return SG_STREAM_ERR_ARG;
    if (len > 0x7fffffff) len = 0x7fffffff;

    ka_follow(s);
    const int64_t deadline = now_us() + (int64_t)timeout_ms * 1000;
    for (;;) {
        if (atomic_load(&s->shut)) return SG_STREAM_CLOSED;
        if (s->wr_end) return s->wr_end;

        int n = (int)send(s->fd, (const char *)buf, (int)len, 0);
        if (n > 0) return n;
        int e = n < 0 ? sock_errno() : 0;
        if (n == 0 || !would_block(e)) {
            if (atomic_load(&s->shut)) return SG_STREAM_CLOSED;
            s->wr_end = SG_STREAM_ERR_IO;
            continue;
        }
        uint32_t left = ms_left(deadline);
        if (left == 0) return SG_STREAM_TIMEOUT;
        if (wait_slice(s->fd, true, left) < 0) {
            if (atomic_load(&s->shut)) return SG_STREAM_CLOSED;
            s->wr_end = SG_STREAM_ERR_IO;
        }
    }
}

static void direct_shutdown(sg_stream_t *s)
{
    if (!s) return;
    sd_lock();
    if (!atomic_exchange(&s->shut, true)) {
        shutdown(s->fd, SHUT_RDWR);            /* wakes a select() where the stack does */
    }
    sd_unlock();
}

static void direct_close(sg_stream_t *s)
{
    if (!s) return;
    sd_lock();                                 /* a shutdown() in progress has returned */
    sock_close(s->fd);
    s->fd = SOCK_INVALID;
    free(s);
    sd_unlock();
}

static void direct_cancel_opens(void)
{
    atomic_fetch_add(&s_cancel_gen, 1);
}

static void direct_status(sg_transport_status_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->state = SG_TRANSPORT_STATE_READY;
    out->progress = 100;
    snprintf(out->detail, sizeof(out->detail), "direct TCP");
}

static const sg_transport_t s_direct = {
    .api_version = SG_TRANSPORT_API_VERSION,
    .name = "direct",
    .open = direct_open,
    .read = direct_read,
    .write = direct_write,
    .shutdown = direct_shutdown,
    .close = direct_close,
    .cancel_opens = direct_cancel_opens,
    .status = direct_status,
};

const sg_transport_t *sg_transport_direct(void)
{
    return &s_direct;
}
