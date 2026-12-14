/**
 * sg_transport_tor.c - the sg_transport_t table of the Tor transport
 *
 * Thin: argument checks of the C contract, then the Rust functions
 * (rust/transport.rs) that hold the stream semantics. Lifecycle calls go to
 * the Rust service (rust/board_smp.rs). Entropy and time hooks for the Tor
 * archive are here too.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "sdkconfig.h"
#include "esp_heap_caps.h"
#include "esp_pthread.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "simplego_tor.h"
#include <errno.h>
#include <stddef.h>
#include <string.h>
#include <sys/time.h>
#include "sg_entropy.h"
#include "sg_time.h"

/* rust/transport.rs */
extern int  sgtor_open(const char *host, uint16_t port, const uint8_t *relay_id, uint32_t purpose,
                       int16_t peer_slot, uint32_t slot_generation, uint32_t timeout_ms, sg_stream_t **out);
extern int  sgtor_read(sg_stream_t *s, uint8_t *buf, size_t len, uint32_t timeout_ms);
extern int  sgtor_write(sg_stream_t *s, const uint8_t *buf, size_t len, uint32_t timeout_ms);
extern void sgtor_shutdown(sg_stream_t *s);
extern void sgtor_close(sg_stream_t *s);
extern void sgtor_cancel_opens(void);
extern void sgtor_status(uint32_t *state, uint8_t *progress, char *detail, size_t cap);
/* rust/board_smp.rs */
extern void sgtor_service_init(void);
extern int  sgtor_service_start(void);
extern int  sgtor_service_start_cold(void);
extern int  sgtor_service_stop(uint32_t timeout_ms);
extern void sgtor_service_link(bool up);

static int tor_open(const char *host, uint16_t port, const sg_stream_opts_t *opts, sg_stream_t **out)
{
    if (!out) return SG_STREAM_ERR_ARG;
    *out = NULL;
    if (!host || !host[0] || !opts || port == 0) return SG_STREAM_ERR_ARG;
    if (opts->connect_timeout_ms > SG_STREAM_TIMEOUT_MAX_MS) return SG_STREAM_ERR_ARG;
    const sg_stream_isolation_t *iso = &opts->isolation;
    return sgtor_open(host, port, iso->relay_id, (uint32_t)iso->purpose, iso->peer_slot,
                      iso->slot_generation, opts->connect_timeout_ms, out);
}

static int tor_read(sg_stream_t *s, uint8_t *buf, size_t len, uint32_t timeout_ms)
{
    return sgtor_read(s, buf, len, timeout_ms);
}

static int tor_write(sg_stream_t *s, const uint8_t *buf, size_t len, uint32_t timeout_ms)
{
    return sgtor_write(s, buf, len, timeout_ms);
}

static void tor_status(sg_transport_status_t *out)
{
    if (!out) return;
    uint32_t state = SG_TRANSPORT_STATE_OFF;
    uint8_t progress = 0;
    memset(out, 0, sizeof(*out));
    sgtor_status(&state, &progress, out->detail, sizeof(out->detail));
    out->state = (sg_transport_state_t)state;
    out->progress = progress;
}

static const sg_transport_t s_tor = {
    .api_version = SG_TRANSPORT_API_VERSION,
    .name = "tor",
    .open = tor_open,
    .read = tor_read,
    .write = tor_write,
    .shutdown = sgtor_shutdown,
    .close = sgtor_close,
    .cancel_opens = sgtor_cancel_opens,
    .status = tor_status,
};

_Static_assert(SG_TRANSPORT_STATE_OFF == 0 && SG_TRANSPORT_STATE_WAITING_NETWORK == 1 &&
               SG_TRANSPORT_STATE_WAITING_TIME == 2 && SG_TRANSPORT_STATE_STARTING == 3 &&
               SG_TRANSPORT_STATE_READY == 4 && SG_TRANSPORT_STATE_FAILED == 5,
               "state numbers as in rust/transport.rs");
_Static_assert(SG_STREAM_TIMEOUT == -1 && SG_STREAM_CLOSED == -2 && SG_STREAM_ERR_IO == -3 &&
               SG_STREAM_ERR_RESOLVE == -4 && SG_STREAM_ERR_REFUSED == -5 &&
               SG_STREAM_ERR_UNREACHABLE == -6 && SG_STREAM_NOT_READY == -7 &&
               SG_STREAM_CANCELLED == -8 && SG_STREAM_ERR_NOMEM == -9 && SG_STREAM_ERR_ARG == -10 &&
               SG_STREAM_ERR_INTERNAL == -11, "result numbers as in rust/transport.rs");

const sg_transport_t *simplego_tor_transport(void) { return &s_tor; }

extern void sgtor_set_dir_store(uint8_t kind);
extern void sgtor_set_start_ceiling(uint32_t bytes);

int simplego_tor_init(void)
{
    sgtor_service_init();
    /* #105: the directory store and the start ceiling of the build (Kconfig);
     * a device may change both before the start (simplego_tor_start.h). */
#if CONFIG_SIMPLEGO_TOR_DIR_STORE_SDCARD
    sgtor_set_dir_store(1);
#elif CONFIG_SIMPLEGO_TOR_DIR_STORE_NONE
    sgtor_set_dir_store(2);
#else
    sgtor_set_dir_store(0);
#endif
#if CONFIG_SIMPLEGO_TOR_START_CEILING_KB > 0
    sgtor_set_start_ceiling((uint32_t)CONFIG_SIMPLEGO_TOR_START_CEILING_KB * 1024u);
#endif
    return 0;
}

/* Arti's threads (the service thread, Tokio workers, directory threads) need
 * more stack than internal RAM can spare (#080): every thread created from
 * here on takes its stack from PSRAM, and the threads they create inherit
 * that. The caller's own setting is restored afterwards. */
static int start_with(int (*fn)(void))
{
    esp_pthread_cfg_t saved;
    bool had = esp_pthread_get_cfg(&saved) == ESP_OK;
    esp_pthread_cfg_t cfg = esp_pthread_get_default_config();
    cfg.inherit_cfg = true;
    cfg.stack_alloc_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    /* #112: Tor's own name, priority and core (sg_tor_threads.c); the archive
     * names each thread it spawns. */
    cfg.thread_name = "tor";
    cfg.prio = CONFIG_SIMPLEGO_TOR_TASK_PRIORITY;
    cfg.pin_to_core = CONFIG_SIMPLEGO_TOR_TASK_CORE < 0 ? tskNO_AFFINITY : CONFIG_SIMPLEGO_TOR_TASK_CORE;
    if (esp_pthread_set_cfg(&cfg) != ESP_OK) return -1;
    int rc = fn();
    if (!had) saved = esp_pthread_get_default_config();
    esp_pthread_set_cfg(&saved);
    return rc;
}
extern int sgtor_service_preload(void);
/* #105: the load of the stored directory first (nothing if it already runs),
 * then the session, which joins the load. */
static int start_service(void)
{
    (void)sgtor_service_preload();
    return sgtor_service_start();
}
int simplego_tor_start(void) { return start_with(start_service); }
/* #092: an explicit cold start (provisions an empty Guard state): the
 * device's first start, never on its own. */
static int start_cold_service(void)
{
    (void)sgtor_service_stop(5000);
    return sgtor_service_start_cold();
}
int simplego_tor_start_cold(void) { return start_with(start_cold_service); }

int simplego_tor_stop(uint32_t timeout_ms) { return sgtor_service_stop(timeout_ms); }

/* #097 lab (not part of the transport API): load and parse the stored
 * directory ahead, at boot, on PSRAM-stack threads (rust/board_smp.rs). */
int sgtor_lab_preload(void) { return start_with(sgtor_service_preload); }

extern void sgtor_status_ip(bool up); /* sg_tor_status.c */
/* #105: the platform layer counts link changes (network_epoch); a device with
 * its own layer may leave this out. */
__attribute__((weak)) void sgtor_platform_net(bool up) { (void)up; }
void simplego_tor_network_changed(bool up)
{
    sgtor_platform_net(up);
    sgtor_status_ip(up);
    sgtor_service_link(up);
}

/* ---- for the Rust service ---------------------------------------------- */

/** #092: the clock Tor established (the median of at least three
 *  authenticated relays, never below the floor in flash; rust/board_smp.rs)
 *  for libc and the core. The core's policy rates SG_TIME_SRC_TOR_VERIFIED
 *  as PLAUSIBLE, which its SMP certificate date checks require. libc is set
 *  to the millisecond first, so sg_time_set finds it within a second and
 *  does not set it again. */
void simplego_tor_clock_set(int64_t ms)
{
    struct timeval tv = {.tv_sec = (time_t)(ms / 1000), .tv_usec = (suseconds_t)((ms % 1000) * 1000)};
    settimeofday(&tv, NULL);
    sg_time_set((time_t)(ms / 1000), SG_TIME_SRC_TOR_VERIFIED);
}

/** Wall-clock milliseconds if the core's policy gives at least PLAUSIBLE,
 *  else -1 (#086: Tor waited for it; #092 sets the clock itself instead). */
int64_t simplego_tor_utc_ms(void)
{
    sg_time_status_t st;
    sg_time_status(&st);
    if (st.validity < SG_TIME_PLAUSIBLE) return -1;
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (int64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

/* ---- entropy for the Tor archive (renamed symbols, see simplego_tor.h) --- */

/** esp_fill_random in the Tor archive (ring's getrandom on ESP-IDF). A
 *  failure cannot be returned here: stop, never hand out zeroes. */
void simplego_tor_fill_random(void *buf, size_t len)
{
    if (sg_entropy_fill(buf, len) != SG_ENTROPY_OK) sg_entropy_fatal("tor fill_random");
}

/** esp_random in the Tor archive. */
uint32_t simplego_tor_random(void)
{
    uint32_t v;
    simplego_tor_fill_random(&v, sizeof(v));
    return v;
}

/** getrandom in the Tor archive (Rust std's hash seeds). Fails with EIO
 *  in the fatal state. */
long simplego_tor_getrandom(void *buf, size_t len, unsigned flags)
{
    (void)flags;
    if (sg_entropy_fill(buf, len) != SG_ENTROPY_OK) {
        errno = EIO;
        return -1;
    }
    return (long)len;
}
