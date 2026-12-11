/**
 * SimpleGo - sg_transport_test.c
 * A fault-injecting transport for tests (CONFIG_SIMPLEGO_TEST_TRANSPORT)
 *
 * Wraps the direct transport and is registered as the Tor transport
 * ("tor"), so TOR_STRICT runs through it: every stream is a direct TCP
 * stream whose behaviour the serial console bends within the contract of
 * sg_transport.h (sg_test_transport_line):
 *
 *   tt split N         reads and writes move 1..N bytes (N 1: one byte)
 *   tt delay MS        every read and write waits MS first (a wait past
 *                      the call's timeout returns SG_STREAM_TIMEOUT)
 *   tt timeout K       every K-th read and write returns SG_STREAM_TIMEOUT
 *                      without moving data (with split: after progress)
 *   tt notready MS     opens return SG_STREAM_NOT_READY and the status is
 *                      STARTING for MS
 *   tt ioerr N         every open stream fails with SG_STREAM_ERR_IO after
 *                      N more bytes read
 *   tt eof             every open stream returns what is buffered, then
 *                      SG_STREAM_CLOSED
 *   tt rxdrop          every open stream drops every byte it receives from
 *                      now on (reads find nothing, writes still pass): a
 *                      dead receive direction; streams opened later work
 *   tt shutdown        shutdown() of every open stream, from this task
 *   tt slowopen MS     opens wait MS before connecting (cancel_opens()
 *                      ends the wait)
 *   tt cancel          cancel_opens(), from this task
 *   tt status ready|starting
 *   tt off             no faults
 *   tt map ONION HOST  opens to ONION go to HOST (up to four names; the
 *                      direct transport below reaches no onion name)
 *   tt map clear       no mapped names
 *   tt count [reset]   opens the core tried, by transport (direct or this
 *                      one) and by name (onion or other); no names logged
 *   tt race N HOST PORT   N rounds: open a stream through the core, a
 *                      second task calls shutdown() at a random moment
 *                      while this one closes it; then a heap check
 *
 * The mode itself is switched with "transport direct|tor [MS]" (smp_tasks.c,
 * every test build with the console).
 *
 * Never in a release build: the Kconfig option is in the test menu, and
 * this file builds to nothing without it.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "sdkconfig.h"

#if CONFIG_SIMPLEGO_TEST_TRANSPORT

#include "sg_transport_test.h"
#include "sg_transport_direct.h"
#include "sg_transport_core.h"
#include "simplego_core.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"

static const char *TAG = "SG_TT";

#define SLICE_MS   20

struct sg_stream {
    sg_stream_t *in;                /* the direct transport's stream */
    atomic_bool shut;
    atomic_bool eof_mode;           /* tt eof: buffered data, then CLOSED */
    bool eof;
    atomic_bool io_failed;
    atomic_bool rx_drop;            /* tt rxdrop: received bytes vanish */
    atomic_llong ioerr_left;        /* bytes until ERR_IO, -1 none */
    struct sg_stream *next;
};

static struct {
    atomic_int split;
    atomic_int delay_ms;
    atomic_int timeout_every;
    atomic_llong notready_until;    /* esp_timer us */
    atomic_int open_delay_ms;
    atomic_bool starting;
    atomic_uint calls;
} F;

static atomic_uint s_cancel_gen;
static SemaphoreHandle_t s_mu;                 /* the list of open streams */
static StaticSemaphore_t s_mu_buf;
static portMUX_TYPE s_init_mux = portMUX_INITIALIZER_UNLOCKED;
static struct sg_stream *s_list;

static const sg_transport_t *D(void) { return sg_transport_direct(); }

/* tt map: the direct transport below cannot reach an onion name, which
 * TOR_STRICT prefers (smp_onion_allowed); a test maps it to the relay's
 * other host */
#define MAP_MAX   4
#define MAP_NAME  80
static struct { char onion[MAP_NAME]; char host[MAP_NAME]; } s_map[MAP_MAX];
static portMUX_TYPE s_map_mux = portMUX_INITIALIZER_UNLOCKED;

static bool map_host(const char *host, char *out)
{
    bool hit = false;
    portENTER_CRITICAL(&s_map_mux);
    for (int i = 0; i < MAP_MAX && s_map[i].onion[0]; i++) {
        if (strcasecmp(s_map[i].onion, host) == 0) {
            memcpy(out, s_map[i].host, MAP_NAME);
            hit = true;
            break;
        }
    }
    portEXIT_CRITICAL(&s_map_mux);
    return hit;
}

static void ensure_init(void)
{
    if (s_mu) return;
    taskENTER_CRITICAL(&s_init_mux);
    if (!s_mu) s_mu = xSemaphoreCreateMutexStatic(&s_mu_buf);
    taskEXIT_CRITICAL(&s_init_mux);
}

static bool not_ready_now(void)
{
    return esp_timer_get_time() < atomic_load(&F.notready_until);
}

/* ---- the table ---- */

static int tt_open(const char *host, uint16_t port, const sg_stream_opts_t *opts, sg_stream_t **out)
{
    if (!out) return SG_STREAM_ERR_ARG;
    *out = NULL;
    if (!host || !opts || opts->connect_timeout_ms > SG_STREAM_TIMEOUT_MAX_MS) return SG_STREAM_ERR_ARG;
    ensure_init();
    if (not_ready_now() || atomic_load(&F.starting)) return SG_STREAM_NOT_READY;

    const unsigned gen = atomic_load(&s_cancel_gen);
    const int64_t start = esp_timer_get_time();
    const int64_t deadline = start + (int64_t)opts->connect_timeout_ms * 1000;
    int wait = atomic_load(&F.open_delay_ms);
    while (wait > 0) {
        if (atomic_load(&s_cancel_gen) != gen) return SG_STREAM_CANCELLED;
        if (esp_timer_get_time() >= deadline) return SG_STREAM_TIMEOUT;
        int d = wait < SLICE_MS ? wait : SLICE_MS;
        vTaskDelay(pdMS_TO_TICKS(d) ? pdMS_TO_TICKS(d) : 1);
        wait -= d;
    }
    if (atomic_load(&s_cancel_gen) != gen) return SG_STREAM_CANCELLED;

    sg_stream_opts_t o = *opts;
    int64_t left = (deadline - esp_timer_get_time()) / 1000;
    if (left <= 0) return SG_STREAM_TIMEOUT;
    o.connect_timeout_ms = (uint32_t)left;
    sg_stream_t *in = NULL;
    char mapped[MAP_NAME];
    if (map_host(host, mapped)) host = mapped;
    int rc = D()->open(host, port, &o, &in);
    if (rc != SG_STREAM_OK) return rc;
    if (atomic_load(&s_cancel_gen) != gen) {
        D()->close(in);
        return SG_STREAM_CANCELLED;
    }

    struct sg_stream *s = calloc(1, sizeof(*s));
    if (!s) {
        D()->close(in);
        return SG_STREAM_ERR_NOMEM;
    }
    s->in = in;
    atomic_init(&s->ioerr_left, -1);
    xSemaphoreTake(s_mu, portMAX_DELAY);
    s->next = s_list;
    s_list = s;
    xSemaphoreGive(s_mu);
    *out = s;
    return SG_STREAM_OK;
}

/* Common faults before a read or write. Returns 0 to go on (*to_left set),
 * or the result to return. */
static int pre_io(struct sg_stream *s, uint32_t timeout_ms, uint32_t *to_left)
{
    *to_left = timeout_ms;
    if (atomic_load(&s->io_failed)) return SG_STREAM_ERR_IO;
    int delay = atomic_load(&F.delay_ms);
    if (delay > 0) {
        int d = (uint32_t)delay > timeout_ms ? (int)timeout_ms : delay;
        while (d > 0) {
            if (atomic_load(&s->shut)) return SG_STREAM_CLOSED;
            int step = d < SLICE_MS ? d : SLICE_MS;
            vTaskDelay(pdMS_TO_TICKS(step) ? pdMS_TO_TICKS(step) : 1);
            d -= step;
        }
        if ((uint32_t)delay > timeout_ms) return SG_STREAM_TIMEOUT;
        *to_left = timeout_ms - (uint32_t)delay;
    }
    int every = atomic_load(&F.timeout_every);
    if (every > 0 && (atomic_fetch_add(&F.calls, 1) + 1) % (unsigned)every == 0) {
        uint32_t w = timeout_ms < SLICE_MS ? timeout_ms : SLICE_MS;
        if (w) vTaskDelay(pdMS_TO_TICKS(w) ? pdMS_TO_TICKS(w) : 1);
        return SG_STREAM_TIMEOUT;
    }
    return 0;
}

static size_t split_len(size_t len)
{
    int sp = atomic_load(&F.split);
    if (sp <= 0) return len;
    size_t n = 1 + (size_t)(esp_random() % (uint32_t)sp);
    return n < len ? n : len;
}

static int tt_read(sg_stream_t *st, uint8_t *buf, size_t len, uint32_t timeout_ms)
{
    struct sg_stream *s = st;
    if (!s) return SG_STREAM_ERR_ARG;
    if (len == 0) return 0;
    if (!buf || timeout_ms > SG_STREAM_TIMEOUT_MAX_MS) return SG_STREAM_ERR_ARG;
    if (s->eof) return SG_STREAM_CLOSED;
    uint32_t to;
    int rc = pre_io(s, timeout_ms, &to);
    if (rc) return rc;
    size_t n = split_len(len);
    int r;
    if (atomic_load(&s->eof_mode)) {
        r = D()->read(s->in, buf, n, 0);                /* only what is there */
        if (r == SG_STREAM_TIMEOUT) {
            s->eof = true;
            return SG_STREAM_CLOSED;
        }
    } else if (atomic_load(&s->rx_drop)) {
        /* what arrives is read and dropped; the caller sees a timeout */
        const int64_t end = esp_timer_get_time() + (int64_t)to * 1000;
        do {
            int64_t left = (end - esp_timer_get_time()) / 1000;
            r = D()->read(s->in, buf, n, left > 0 ? (uint32_t)left : 0);
            if (r > 0) memset(buf, 0, (size_t)r);
        } while (r > 0 && esp_timer_get_time() < end && !atomic_load(&s->shut));
        if (r > 0 || r == SG_STREAM_TIMEOUT) r = SG_STREAM_TIMEOUT;
    } else {
        r = D()->read(s->in, buf, n, to);
    }
    if (r > 0) {
        long long left = atomic_load(&s->ioerr_left);
        if (left >= 0) {
            left -= r;
            atomic_store(&s->ioerr_left, left);
            if (left <= 0) atomic_store(&s->io_failed, true);   /* this data, then ERR_IO */
        }
    }
    return r;
}

static int tt_write(sg_stream_t *st, const uint8_t *buf, size_t len, uint32_t timeout_ms)
{
    struct sg_stream *s = st;
    if (!s) return SG_STREAM_ERR_ARG;
    if (len == 0) return 0;
    if (!buf || timeout_ms > SG_STREAM_TIMEOUT_MAX_MS) return SG_STREAM_ERR_ARG;
    if (s->eof) return SG_STREAM_CLOSED;
    uint32_t to;
    int rc = pre_io(s, timeout_ms, &to);
    if (rc) return rc;
    return D()->write(s->in, buf, split_len(len), to);
}

static void tt_shutdown(sg_stream_t *st)
{
    struct sg_stream *s = st;
    if (!s) return;
    ensure_init();
    xSemaphoreTake(s_mu, portMAX_DELAY);
    for (struct sg_stream *p = s_list; p; p = p->next) {
        if (p == s) {
            atomic_store(&s->shut, true);
            D()->shutdown(s->in);
            break;
        }
    }
    xSemaphoreGive(s_mu);
}

static void tt_close(sg_stream_t *st)
{
    struct sg_stream *s = st;
    if (!s) return;
    ensure_init();
    xSemaphoreTake(s_mu, portMAX_DELAY);
    for (struct sg_stream **pp = &s_list; *pp; pp = &(*pp)->next) {
        if (*pp == s) {
            *pp = s->next;
            break;
        }
    }
    xSemaphoreGive(s_mu);
    D()->close(s->in);
    memset(s, 0, sizeof(*s));
    free(s);
}

static void tt_cancel_opens(void)
{
    atomic_fetch_add(&s_cancel_gen, 1);
    D()->cancel_opens();
}

static void tt_status(sg_transport_status_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    if (not_ready_now() || atomic_load(&F.starting)) {
        out->state = SG_TRANSPORT_STATE_STARTING;
        strncpy(out->detail, "test transport: starting", sizeof(out->detail) - 1);
    } else {
        out->state = SG_TRANSPORT_STATE_READY;
        strncpy(out->detail, "test transport (direct TCP)", sizeof(out->detail) - 1);
    }
}

static const sg_transport_t s_tt = {
    .api_version = SG_TRANSPORT_API_VERSION,
    .name = "tor",
    .open = tt_open,
    .read = tt_read,
    .write = tt_write,
    .shutdown = tt_shutdown,
    .close = tt_close,
    .cancel_opens = tt_cancel_opens,
    .status = tt_status,
};

const sg_transport_t *sg_test_transport(void)
{
    return &s_tt;
}

/* ---- tt race: shutdown() against close(), through the core ---- */

typedef struct {
    const sg_transport_t *net;
    sg_stream_t *s;
    uint32_t delay_us;
    SemaphoreHandle_t done;
} race_t;

static void race_task(void *arg)
{
    race_t *r = arg;
    esp_rom_delay_us(r->delay_us);
    r->net->shutdown(r->s);
    xSemaphoreGive(r->done);
    vTaskDelete(NULL);
}

static void race(int rounds, const char *host, uint16_t port)
{
    const sg_transport_t *net = sg_core_net();
    static const uint8_t rid[SG_RELAY_ID_LEN] = { 0x7e };
    race_t r = { .net = net, .done = xSemaphoreCreateBinary() };
    int opened = 0, failed = 0;
    size_t heap0 = heap_caps_get_free_size(MALLOC_CAP_8BIT);
    int64_t t0 = esp_timer_get_time();
    for (int i = 0; i < rounds; i++) {
        sg_stream_opts_t o;
        sg_core_isolation(&o.isolation, rid, SG_PURPOSE_PROBE, -1);
        o.connect_timeout_ms = 5000;
        sg_stream_t *s = NULL;
        if (net->open(host, port, &o, &s) != SG_STREAM_OK) {
            failed++;
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        opened++;
        r.s = s;
        r.delay_us = esp_random() % 1500;
        if (xTaskCreate(race_task, "tt_race", 3072, &r, 6, NULL) != pdPASS) {
            net->close(s);
            break;
        }
        esp_rom_delay_us(esp_random() % 1500);
        net->close(s);
        xSemaphoreTake(r.done, portMAX_DELAY);
        if ((i + 1) % 500 == 0) ESP_LOGI(TAG, "race: %d rounds", i + 1);
    }
    vSemaphoreDelete(r.done);
    bool heap_ok = heap_caps_check_integrity_all(true);
    int streams = 0, opens = 0;
    sg_core_transport_counts(&streams, &opens);
    ESP_LOGW(TAG, "TEST race: %d opened, %d open failures, %lld ms, heap %s, free %d bytes vs start, "
             "registry %d stream(s) %d open(s) left",
             opened, failed, (esp_timer_get_time() - t0) / 1000, heap_ok ? "intact" : "CORRUPT",
             (int)heap_caps_get_free_size(MALLOC_CAP_8BIT) - (int)heap0, streams, opens);
}

/* ---- the console ---- */

static int arg_int(const char *p)
{
    return (int)strtol(p, NULL, 10);
}

bool sg_test_transport_line(const char *line)
{
    if (strncmp(line, "tt ", 3) != 0) return false;
    const char *c = line + 3;
    if (strncmp(c, "split ", 6) == 0) {
        atomic_store(&F.split, arg_int(c + 6));
    } else if (strncmp(c, "delay ", 6) == 0) {
        atomic_store(&F.delay_ms, arg_int(c + 6));
    } else if (strncmp(c, "timeout ", 8) == 0) {
        atomic_store(&F.timeout_every, arg_int(c + 8));
    } else if (strncmp(c, "notready ", 9) == 0) {
        atomic_store(&F.notready_until, esp_timer_get_time() + (int64_t)arg_int(c + 9) * 1000);
    } else if (strncmp(c, "ioerr ", 6) == 0 || strcmp(c, "eof") == 0 || strcmp(c, "shutdown") == 0 ||
               strcmp(c, "rxdrop") == 0) {
        ensure_init();
        int n = 0;
        long long bytes = strncmp(c, "ioerr ", 6) == 0 ? arg_int(c + 6) : -1;
        xSemaphoreTake(s_mu, portMAX_DELAY);
        for (struct sg_stream *p = s_list; p; p = p->next, n++) {
            if (bytes >= 0) atomic_store(&p->ioerr_left, bytes);
            else if (c[0] == 'e') atomic_store(&p->eof_mode, true);
            else if (c[0] == 'r') atomic_store(&p->rx_drop, true);
            else { atomic_store(&p->shut, true); D()->shutdown(p->in); }
        }
        xSemaphoreGive(s_mu);
        ESP_LOGW(TAG, "TEST: %s on %d stream(s)", c, n);
        return true;
    } else if (strncmp(c, "slowopen ", 9) == 0) {
        atomic_store(&F.open_delay_ms, arg_int(c + 9));
    } else if (strcmp(c, "cancel") == 0) {
        tt_cancel_opens();
    } else if (strcmp(c, "status ready") == 0) {
        atomic_store(&F.starting, false);
    } else if (strcmp(c, "status starting") == 0) {
        atomic_store(&F.starting, true);
    } else if (strcmp(c, "off") == 0) {
        atomic_store(&F.split, 0);
        atomic_store(&F.delay_ms, 0);
        atomic_store(&F.timeout_every, 0);
        atomic_store(&F.notready_until, 0);
        atomic_store(&F.open_delay_ms, 0);
        atomic_store(&F.starting, false);
    } else if (strcmp(c, "map clear") == 0) {
        portENTER_CRITICAL(&s_map_mux);
        memset(s_map, 0, sizeof(s_map));
        portEXIT_CRITICAL(&s_map_mux);
    } else if (strncmp(c, "map ", 4) == 0) {
        char onion[MAP_NAME], host[MAP_NAME];
        if (sscanf(c + 4, "%79s %79s", onion, host) != 2) return false;
        int i;
        portENTER_CRITICAL(&s_map_mux);
        for (i = 0; i < MAP_MAX && s_map[i].onion[0] && strcasecmp(s_map[i].onion, onion) != 0; i++) {}
        if (i < MAP_MAX) {
            memcpy(s_map[i].onion, onion, sizeof(onion));
            memcpy(s_map[i].host, host, sizeof(host));
        }
        portEXIT_CRITICAL(&s_map_mux);
        /* names are not logged */
        ESP_LOGW(TAG, "TEST: map: %s", i < MAP_MAX ? "one onion name to a host" : "table full");
        return true;
    } else if (strcmp(c, "count") == 0 || strcmp(c, "count reset") == 0) {
        unsigned n[4];
        sg_core_open_counts(n, c[5] == ' ');
        ESP_LOGW(TAG, "TEST count: direct %u (onion %u), tor %u (onion %u)%s",
                 n[0] + n[1], n[1], n[2] + n[3], n[3], c[5] == ' ' ? ", reset" : "");
        return true;
    } else if (strncmp(c, "race ", 5) == 0) {
        char host[64] = {0};
        int rounds = 0, port = 0;
        if (sscanf(c + 5, "%d %63s %d", &rounds, host, &port) != 3 || rounds <= 0 || port <= 0) return false;
        race(rounds, host, (uint16_t)port);
        return true;
    } else {
        return false;
    }
    ESP_LOGW(TAG, "TEST: %s", c);   /* fault settings: no user data */
    return true;
}

#endif /* CONFIG_SIMPLEGO_TEST_TRANSPORT */
