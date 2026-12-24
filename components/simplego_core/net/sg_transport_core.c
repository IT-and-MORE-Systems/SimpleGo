/**
 * SimpleGo - sg_transport_core.c
 * The core's side of sg_transport.h: mode, stream registry, epoch, slot
 * generations (see sg_transport_core.h)
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "sdkconfig.h"
#include "sg_transport_core.h"
#include "sg_transport_direct.h"

#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "simplego_core.h"
#include "core_platform.h"
#include "sg_netleaks.h"
#include "smp_types.h"          /* MAX_CONTACTS */
#include "smp_storage.h"
#include "smp_tasks.h"          /* network_task_handle */
#include "smp_cmd.h"            /* smp_set_onion_allowed */

static const char *TAG = "SG_TRANSPORT";

#define NVS_KEY_MODE     "tr_mode"
#define NVS_KEY_SLOTGEN  "slot_gen"

/* The managed transport's stream: the inner transport's stream and what
 * the core keeps about it. */
struct sg_stream {
    const sg_transport_t *tr;
    sg_stream_t *inner;          /* the inner transport's own stream */
    uint32_t epoch;
    bool closing;                /* close() started: no more shutdown() */
    sg_stream_isolation_t iso;
};

static portMUX_TYPE s_init_mux = portMUX_INITIALIZER_UNLOCKED;
static StaticSemaphore_t s_mu_buf, s_switch_buf, s_drained_buf;
static SemaphoreHandle_t s_mu;          /* registry, epoch, mode */
static SemaphoreHandle_t s_switch_mu;   /* one mode change at a time */
static SemaphoreHandle_t s_drained;     /* step 3 done */

static const sg_transport_t *s_tor;
static volatile sg_transport_mode_t s_mode = SG_TRANSPORT_DIRECT;
static sg_transport_mode_t s_target = SG_TRANSPORT_DIRECT;
static uint32_t s_epoch;
static volatile bool s_switching;
static bool s_finishing;                /* someone runs steps 4 and 5 */
static bool s_background;               /* the caller gave up waiting */
static int s_opens;                     /* opens in progress */
static bool s_stopped;                  /* the core stops: no open any more */
static sg_stream_t *s_reg[SG_CORE_MAX_STREAMS];

static uint32_t s_gen[MAX_CONTACTS];

#if CONFIG_SIMPLEGO_TEST_TRANSPORT
/* Test builds: opens tried, by transport (0 direct, 1 the Tor one) and by
 * the kind of name (0 other, 1 onion). Nothing about the name is kept. */
static volatile unsigned s_tried[2][2];

#endif

static void ensure_init(void)
{
    if (s_mu) return;
    taskENTER_CRITICAL(&s_init_mux);
    if (!s_mu) {
        s_switch_mu = xSemaphoreCreateMutexStatic(&s_switch_buf);
        s_drained = xSemaphoreCreateBinaryStatic(&s_drained_buf);
        s_mu = xSemaphoreCreateMutexStatic(&s_mu_buf);
    }
    taskEXIT_CRITICAL(&s_init_mux);
}

static void lock(void)   { xSemaphoreTake(s_mu, portMAX_DELAY); }
static void unlock(void) { xSemaphoreGive(s_mu); }

static const sg_transport_t *tr_for(sg_transport_mode_t m)
{
    return m == SG_TRANSPORT_DIRECT ? sg_transport_direct() : s_tor;
}

static const char *mode_name(sg_transport_mode_t m)
{
    return m == SG_TRANSPORT_DIRECT ? "DIRECT" : "TOR_STRICT";
}

/* Every old open returned and every old stream closed (caller holds s_mu).
 * While a change runs no new open starts, so every one counted is old. */
static bool drained_locked(void)
{
    if (s_opens) return false;
    for (int i = 0; i < SG_CORE_MAX_STREAMS; i++) {
        if (s_reg[i] && s_reg[i]->epoch != s_epoch) return false;
    }
    return true;
}

/* After an open returned or a stream was closed (caller holds s_mu):
 * wake the waiting mode change, or claim steps 4 and 5 if it gave up. */
static bool after_change_locked(void)
{
    if (!s_switching || s_finishing || !drained_locked()) return false;
    if (s_background) {
        s_finishing = true;
        return true;
    }
    xSemaphoreGive(s_drained);
    return false;
}

/* Steps 4 and 5. */
static void finish_switch(void)
{
    lock();
    sg_transport_mode_t m = s_target;
    const bool to_tor = s_mode == SG_TRANSPORT_DIRECT && m == SG_TRANSPORT_TOR_STRICT;
    s_mode = m;
    unlock();
    smp_set_onion_allowed(m == SG_TRANSPORT_TOR_STRICT);
    sg_platform_transport_mode_changed(m);              /* step 4 */
    /* every direct stream is closed and the platform's own direct traffic
     * (SNTP) is off: what goes beside Tor from here on is a leak, what went
     * before was DIRECT's */
    if (to_tor) sg_netleaks_reset();
    lock();
    s_switching = false;                                /* step 5 */
    s_finishing = false;
    s_background = false;
    uint32_t e = s_epoch;
    unlock();
    ESP_LOGI(TAG, "transport mode %s, epoch %lu: opens allowed", mode_name(m), (unsigned long)e);
}

/* ------------------------------------------------------------------ */
/* The managed table                                                   */
/* ------------------------------------------------------------------ */

static int core_open(const char *host, uint16_t port, const sg_stream_opts_t *opts,
                     sg_stream_t **out)
{
    if (!out) return SG_STREAM_ERR_ARG;
    *out = NULL;
    if (!host || !opts) return SG_STREAM_ERR_ARG;
    ensure_init();

    lock();
    if (s_stopped) {
        unlock();
        return SG_STREAM_CANCELLED;
    }
    if (s_switching) {
        unlock();
        return SG_STREAM_NOT_READY;
    }
    const sg_transport_t *tr = tr_for(s_mode);
    if (!tr) {
        unlock();
        return SG_STREAM_NOT_READY;                     /* TOR_STRICT, none registered */
    }
    const uint32_t e = s_epoch;
    s_opens++;
#if CONFIG_SIMPLEGO_TEST_TRANSPORT
    s_tried[tr == sg_transport_direct() ? 0 : 1][sg_host_is_onion(host) ? 1 : 0]++;
#endif
    unlock();

    int rc;
    sg_stream_t *in = NULL;
    sg_transport_status_t st;
    if (tr != sg_transport_direct() && (tr->status(&st), st.state != SG_TRANSPORT_STATE_READY)) {
        rc = SG_STREAM_NOT_READY;
    } else {
        rc = tr->open(host, port, opts, &in);
        if (rc == SG_STREAM_OK && !in) rc = SG_STREAM_ERR_INTERNAL;
        if (rc != SG_STREAM_OK && in) {                 /* a result never mixes */
            tr->close(in);
            in = NULL;
        }
    }

    sg_stream_t *w = NULL;
    if (rc == SG_STREAM_OK) {
        w = calloc(1, sizeof(*w));
        if (w) {
            w->tr = tr;
            w->inner = in;
            w->epoch = e;
            w->iso = opts->isolation;
        } else {
            rc = SG_STREAM_ERR_NOMEM;
        }
    }

    lock();
    if (w) {
        if (e != s_epoch) {
            rc = SG_STREAM_CANCELLED;                   /* stale: a mode change ran */
        } else {
            int i = 0;
            while (i < SG_CORE_MAX_STREAMS && s_reg[i]) i++;
            if (i < SG_CORE_MAX_STREAMS) s_reg[i] = w;
            else rc = SG_STREAM_ERR_NOMEM;
        }
        if (rc != SG_STREAM_OK) {
            /* closed before the open counts as returned */
            unlock();
            ESP_LOGW(TAG, "open: stream %s, closed at once",
                     rc == SG_STREAM_CANCELLED ? "of an old epoch" : "beyond the registry");
            tr->close(in);
            free(w);
            w = NULL;
            in = NULL;
            lock();
        }
    } else if (in) {
        unlock();
        tr->close(in);
        lock();
    }
    s_opens--;
    bool claim = after_change_locked();
    unlock();
    if (claim) finish_switch();

    *out = w;
    return rc;
}

static int core_read(sg_stream_t *s, uint8_t *buf, size_t len, uint32_t timeout_ms)
{
    if (!s) return SG_STREAM_ERR_ARG;
    return s->tr->read(s->inner, buf, len, timeout_ms);
}

static int core_write(sg_stream_t *s, const uint8_t *buf, size_t len, uint32_t timeout_ms)
{
    if (!s) return SG_STREAM_ERR_ARG;
    return s->tr->write(s->inner, buf, len, timeout_ms);
}

/* Only a registered stream that is not being closed, under the mutex. */
static void core_shutdown(sg_stream_t *s)
{
    if (!s) return;
    ensure_init();
    lock();
    for (int i = 0; i < SG_CORE_MAX_STREAMS; i++) {
        if (s_reg[i] == s && !s->closing) {
            s->tr->shutdown(s->inner);
            break;
        }
    }
    unlock();
}

static void core_close(sg_stream_t *s)
{
    if (!s) return;
    ensure_init();
    lock();
    s->closing = true;                                  /* unregistered for shutdown() */
    unlock();
    s->tr->close(s->inner);
    lock();
    for (int i = 0; i < SG_CORE_MAX_STREAMS; i++) {
        if (s_reg[i] == s) s_reg[i] = NULL;
    }
    bool claim = after_change_locked();
    unlock();
    memset(s, 0, sizeof(*s));
    free(s);
    if (claim) finish_switch();
}

static void core_cancel_opens(void)
{
    sg_transport_direct()->cancel_opens();
    if (s_tor) s_tor->cancel_opens();
}

static void core_status(sg_transport_status_t *out)
{
    if (out) sg_core_transport_ready(out);
}

static const sg_transport_t s_core = {
    .api_version = SG_TRANSPORT_API_VERSION,
    .name = "core",
    .open = core_open,
    .read = core_read,
    .write = core_write,
    .shutdown = core_shutdown,
    .close = core_close,
    .cancel_opens = core_cancel_opens,
    .status = core_status,
};

const sg_transport_t *sg_core_net(void)
{
    return &s_core;
}

/* ------------------------------------------------------------------ */
/* sg_transport.h: implemented by the core                             */
/* ------------------------------------------------------------------ */

int simplego_core_register_tor_transport(const sg_transport_t *tor)
{
    if (!tor || tor->api_version != SG_TRANSPORT_API_VERSION || !tor->open || !tor->read ||
        !tor->write || !tor->shutdown || !tor->close || !tor->cancel_opens || !tor->status) {
        ESP_LOGE(TAG, "Tor transport refused: not a complete API version %d table",
                 SG_TRANSPORT_API_VERSION);
        return SG_STREAM_ERR_ARG;
    }
    ensure_init();
    lock();
    bool busy = s_switching || s_opens;
    if (!busy) s_tor = tor;
    unlock();
    if (busy) return SG_STREAM_ERR_ARG;
    // log-ok: the transport's own fixed name ("tor"), not a contact name
    ESP_LOGI(TAG, "transport \"%s\" registered for TOR_STRICT", tor->name ? tor->name : "?");
    return 0;
}

int simplego_core_set_transport_mode(sg_transport_mode_t mode, uint32_t timeout_ms)
{
    if (mode != SG_TRANSPORT_DIRECT && mode != SG_TRANSPORT_TOR_STRICT) return SG_STREAM_ERR_ARG;
    if (timeout_ms > SG_STREAM_TIMEOUT_MAX_MS) return SG_STREAM_ERR_ARG;
    if (network_task_handle && xTaskGetCurrentTaskHandle() == network_task_handle) {
        ESP_LOGE(TAG, "mode change refused on the network task");
        return SG_STREAM_ERR_ARG;
    }
    ensure_init();
    const int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    if (xSemaphoreTake(s_switch_mu, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) return SG_STREAM_TIMEOUT;

    /* a change that timed out may still be finishing */
    while (s_switching) {
        if (esp_timer_get_time() >= deadline) {
            xSemaphoreGive(s_switch_mu);
            return SG_STREAM_TIMEOUT;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (mode == s_mode) {
        xSemaphoreGive(s_switch_mu);
        return 0;
    }

    uint8_t v = (uint8_t)mode;
    if (smp_storage_save_blob_sync(NVS_KEY_MODE, &v, 1) != ESP_OK) {
        ESP_LOGE(TAG, "transport mode not stored: in effect until restart only");
    }

    /* step 1: new epoch, no new opens */
    lock();
    sg_transport_mode_t from = s_mode;
    s_epoch++;
    s_switching = true;
    s_target = mode;
    s_finishing = false;
    s_background = false;
    xSemaphoreTake(s_drained, 0);
    const sg_transport_t *old = tr_for(from);
    uint32_t e = s_epoch;
    unlock();
    ESP_LOGI(TAG, "transport mode %s -> %s, epoch %lu", mode_name(from), mode_name(mode),
             (unsigned long)e);

    /* step 2: cancel old opens, end old streams */
    if (old) old->cancel_opens();
    int n = 0;
    lock();
    for (int i = 0; i < SG_CORE_MAX_STREAMS; i++) {
        sg_stream_t *s = s_reg[i];
        if (s && !s->closing) {
            s->tr->shutdown(s->inner);
            n++;
        }
    }
    int opens = s_opens;
    unlock();
    ESP_LOGI(TAG, "mode change: %d stream(s) shut down, %d open(s) cancelled", n, opens);

    /* step 3: wait for their owners */
    bool claim = false;
    for (;;) {
        lock();
        if (!s_finishing && drained_locked()) {
            s_finishing = true;
            claim = true;
        }
        unlock();
        if (claim) break;
        int64_t left = (deadline - esp_timer_get_time()) / 1000;
        if (left <= 0) break;
        xSemaphoreTake(s_drained, pdMS_TO_TICKS(left < 100 ? left : 100));
    }
    if (!claim) {
        lock();
        if (!s_finishing && drained_locked()) {
            s_finishing = true;
            claim = true;
        } else {
            s_background = true;
        }
        unlock();
    }
    if (claim) finish_switch();                         /* steps 4 and 5 */
    else ESP_LOGW(TAG, "mode change: old streams still open, finishing in the background");
    xSemaphoreGive(s_switch_mu);
    return claim ? 0 : SG_STREAM_TIMEOUT;
}

sg_transport_mode_t simplego_core_transport_mode(void)
{
    return s_mode;
}

const sg_transport_t *simplego_core_transport(void)
{
    return tr_for(s_mode);
}

/* ------------------------------------------------------------------ */
/* Core helpers                                                        */
/* ------------------------------------------------------------------ */

bool simplego_core_stored_tor_strict(void)
{
    if (smp_storage_init() != ESP_OK) return false;
    uint8_t v = 0;
    size_t got = 0;
    return smp_storage_load_blob(NVS_KEY_MODE, &v, 1, &got) == ESP_OK && got == 1 &&
           v == SG_TRANSPORT_TOR_STRICT;
}

void sg_core_transport_load(void)
{
    ensure_init();
    uint8_t v = 0;
    size_t got = 0;
    sg_transport_mode_t m = SG_TRANSPORT_DIRECT;
    if (smp_storage_load_blob(NVS_KEY_MODE, &v, 1, &got) == ESP_OK && got == 1 &&
        v == SG_TRANSPORT_TOR_STRICT) {
        m = SG_TRANSPORT_TOR_STRICT;
    }
    got = 0;
    if (smp_storage_load_blob(NVS_KEY_SLOTGEN, s_gen, sizeof(s_gen), &got) != ESP_OK ||
        got != sizeof(s_gen)) {
        memset(s_gen, 0, sizeof(s_gen));
    }
    lock();
    s_mode = m;
    s_target = m;
    unlock();
    smp_set_onion_allowed(m == SG_TRANSPORT_TOR_STRICT);
    ESP_LOGI(TAG, "transport mode %s (stored)%s", mode_name(m),
             (m == SG_TRANSPORT_TOR_STRICT && !s_tor) ? ", no Tor transport: relays not reachable" : "");
    sg_platform_transport_mode_changed(m);
}

bool sg_core_transport_ready(sg_transport_status_t *st)
{
    sg_transport_status_t tmp;
    if (!st) st = &tmp;
    memset(st, 0, sizeof(*st));
    if (s_switching) {
        st->state = SG_TRANSPORT_STATE_STARTING;
        strncpy(st->detail, "mode change", sizeof(st->detail) - 1);
        return false;
    }
    const sg_transport_t *tr = tr_for(s_mode);
    if (!tr) {
        st->state = SG_TRANSPORT_STATE_OFF;
        strncpy(st->detail, "no Tor transport", sizeof(st->detail) - 1);
        return false;
    }
    tr->status(st);
    st->detail[sizeof(st->detail) - 1] = '\0';
    return st->state == SG_TRANSPORT_STATE_READY;
}

bool sg_core_switch_waiting(void)
{
    return s_switching;
}

bool sg_core_onion_allowed(void)
{
    return s_mode == SG_TRANSPORT_TOR_STRICT;
}

bool sg_core_isolation_matters(void)
{
    return s_mode != SG_TRANSPORT_DIRECT;
}

uint32_t sg_core_slot_generation(int slot)
{
    return (slot >= 0 && slot < MAX_CONTACTS) ? s_gen[slot] : 0;
}

void sg_core_isolation(sg_stream_isolation_t *iso, const uint8_t relay_id[SG_RELAY_ID_LEN],
                       sg_stream_purpose_t purpose, int slot)
{
    static const uint8_t zero[SG_RELAY_ID_LEN] = {0};
    sg_stream_isolation_init(iso, relay_id ? relay_id : zero, purpose,
                             (int16_t)(slot >= 0 && slot < MAX_CONTACTS ? slot : -1),
                             sg_core_slot_generation(slot));
}

int sg_core_shutdown_streams(sg_stream_purpose_t purpose, int slot)
{
    ensure_init();
    int n = 0;
    lock();
    for (int i = 0; i < SG_CORE_MAX_STREAMS; i++) {
        sg_stream_t *s = s_reg[i];
        if (!s || s->closing || s->iso.purpose != purpose) continue;
        if (purpose == SG_PURPOSE_PEER && slot >= 0 && s->iso.peer_slot != slot) continue;
        s->tr->shutdown(s->inner);
        n++;
    }
    unlock();
    return n;
}

void sg_core_transport_stop(void)
{
    ensure_init();
    lock();
    s_stopped = true;
    s_epoch++;                                          /* an open in progress ends stale */
    unlock();
    core_cancel_opens();
    lock();
    int n = 0;
    for (int i = 0; i < SG_CORE_MAX_STREAMS; i++) {
        sg_stream_t *s = s_reg[i];
        if (!s || s->closing) continue;
        s->tr->shutdown(s->inner);
        n++;
    }
    unlock();
    ESP_LOGI(TAG, "stopped: %d stream(s) shut down, no new opens", n);
}

bool sg_core_transport_idle(uint32_t timeout_ms)
{
    ensure_init();
    int64_t end = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    for (;;) {
        int streams = 0, opens = 0;
        sg_core_transport_counts(&streams, &opens);
        if (streams == 0 && opens == 0) return true;
        if (esp_timer_get_time() >= end) return false;
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

void sg_core_slot_freed(int slot)
{
    if (slot < 0 || slot >= MAX_CONTACTS) return;
    s_gen[slot]++;
    if (smp_storage_save_blob_sync(NVS_KEY_SLOTGEN, s_gen, sizeof(s_gen)) != ESP_OK) {
        ESP_LOGE(TAG, "slot generations not stored");
    }
    int n = sg_core_shutdown_streams(SG_PURPOSE_PEER, slot);
    ESP_LOGI(TAG, "slot [%d] freed: generation %lu, %d stream(s) shut down", slot,
             (unsigned long)s_gen[slot], n);
}

void sg_core_transport_counts(int *streams, int *opens)
{
    ensure_init();
    int n = 0;
    lock();
    for (int i = 0; i < SG_CORE_MAX_STREAMS; i++) {
        if (s_reg[i]) n++;
    }
    if (opens) *opens = s_opens;
    unlock();
    if (streams) *streams = n;
}

#if CONFIG_SIMPLEGO_TEST_TRANSPORT
void sg_core_open_counts(unsigned out[4], bool reset)
{
    ensure_init();
    lock();
    for (int i = 0; i < 4; i++) {
        out[i] = s_tried[i / 2][i % 2];
        if (reset) s_tried[i / 2][i % 2] = 0;
    }
    unlock();
}
#endif
