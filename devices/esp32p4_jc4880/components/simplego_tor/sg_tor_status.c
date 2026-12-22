/**
 * sg_tor_status.c - simplego_tor_status.h (#096): phases, snapshots, callback
 *
 * The Rust session records where it is and what Arti's bootstrap status says
 * (rust/status.rs); sgtor_status_raw() returns one copy with the live
 * counters. This file adds what only the device knows (link, address, the
 * messenger relay's link), derives the phase every 100 ms on a small task,
 * calls the callback and prints one line per change (SG96, the lab's phase
 * timing), and rounds the UNLOCKED fields. No identity, address, name, key or
 * time of activity passes through here: the raw copy has none.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "sdkconfig.h"
#include <stdatomic.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "simplego_core.h"
#include "sg_transport.h"
#include "simplego_tor_status.h"
#include "sg_tor_eta.h"

/* rust/status.rs, Raw: same fields, same order (both sides check the size). */
typedef struct {
    uint8_t  svc, stage, conn_ok, pct, next_stage, next_pct, dir_stored, exit;
    uint8_t  arti_blocked, clock_blocked, arti_ready, vanguards;
    uint16_t clock_heard, clock_agree;
    uint32_t stage_done, stage_total;
    int32_t  clock_spread_ms;
    uint32_t dir_relays, guards_usable, circ_open, circ_built, onion_streams, guards_primary, pad2;
    int64_t  dir_age_s;
    uint64_t heap;
} sgtor_raw_t;
_Static_assert(sizeof(sgtor_raw_t) == 72, "layout as rust/status.rs Raw (RAW_SIZE)");
_Static_assert(offsetof(sgtor_raw_t, clock_heard) == 12 && offsetof(sgtor_raw_t, stage_done) == 16 &&
               offsetof(sgtor_raw_t, dir_age_s) == 56 && offsetof(sgtor_raw_t, heap) == 64,
               "offsets as rust/status.rs Raw");

/* The public structs (test/test_status_header.py checks the same). */
_Static_assert(sizeof(sg_tor_status_public_t) == 20, "PUBLIC: no field without the allow list");
_Static_assert(offsetof(sg_tor_status_public_t, leak_direct_tcp) == 8, "PUBLIC layout");
_Static_assert(sizeof(sg_tor_status_public_v2_t) == 24 && offsetof(sg_tor_status_public_v2_t, eta_s) == 20,
               "PUBLIC v2: v1 in place, then the estimate");
_Static_assert(offsetof(sg_tor_status_public_v2_t, leak_udp) == offsetof(sg_tor_status_public_t, leak_udp),
               "PUBLIC v2 starts with v1");
_Static_assert(sizeof(sg_tor_status_unlocked_v2_t) == 32 && offsetof(sg_tor_status_unlocked_v2_t, vanguards_mode) == 28,
               "UNLOCKED v2: v1 in place, then the vanguard mode and the primary Guards");
_Static_assert(sizeof(sg_tor_status_unlocked_t) == 28, "UNLOCKED: no field without the allow list");
_Static_assert(offsetof(sg_tor_status_unlocked_t, reconnects) == 20 &&
               offsetof(sg_tor_status_unlocked_t, uptime_min) == 24, "UNLOCKED layout");
_Static_assert(SG_TOR_BLOCKED_CLOCK_UNTRUSTED == 1 && SG_TOR_BLOCKED_DIR_EXPIRED == 2 &&
               SG_TOR_BLOCKED_GUARD_UNREACHABLE == 3 && SG_TOR_BLOCKED_NO_NETWORK == 4 &&
               SG_TOR_BLOCKED_FAILED == 5 && SG_TOR_BLOCKED_MEMORY == 6, "reason numbers as in rust/status.rs");
_Static_assert(SG_TOR_EXIT_OFF_BUILD == 1 && SG_TOR_EXIT_OFF_STALL == 2 && SG_TOR_EXIT_OFF_ASKED == 3,
               "exit numbers as in rust/arti.rs exit_path_state");
_Static_assert(SG_TOR_PHASE_COUNT == 17, "a name per phase");

enum { SVC_OFF = 0, SVC_LOADING, SVC_CLOCK, SVC_ARTI, SVC_READY, SVC_FAILED, SVC_DIR_WAIT };
enum { STAGE_NONE = 0, STAGE_CONSENSUS, STAGE_CERTS, STAGE_MICRODESCS, STAGE_USABLE };

extern bool sgtor_status_raw(sgtor_raw_t *out, size_t size);
extern void sgtor_status(uint32_t *state, uint8_t *progress, char *detail, size_t cap);

static atomic_bool s_link_up, s_ip_up;
static atomic_uint s_link_type;
static atomic_uint s_phase = SG_TOR_PHASE_OFF;
static atomic_uint s_blocked = SG_TOR_BLOCKED_NONE;
static atomic_uint s_reconnects;
static bool s_ready_once;                     /* phase task only */
static sg_tor_phase_cb_t s_cb;
static void *s_cb_ctx;
static sg_tor_net_counts_fn s_net;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static TaskHandle_t s_task;
/* Lab (#096): the first phase changes since boot, for the timing table. A
 * capture that missed the first seconds (COM8 re-enumerates on a reset) gets
 * them again with sgtor_status_history_print(). Boot phases only: not part
 * of the API. */
#define HISTORY 48
static struct { uint8_t phase, pct, blocked; uint32_t ms; } s_hist[HISTORY];
static unsigned s_hist_n;
/* #105: when the current phase began (ms since boot), for the estimate. */
static atomic_uint s_phase_since_ms;
/* #133: Tor's channel kilobytes received when the phase began (the consensus's progress). */
static atomic_uint s_rx_kib_at_phase;
/* #139: the last phase before BLOCKED (the estimate while Arti retries). */
static atomic_uint s_phase_before_block = SG_TOR_PHASE_OFF;
static atomic_bool s_dir_stored;
/* #105: the user asked for new circuits at this time (ms since boot, 0: no):
 * the RECONNECTING that follows is not counted in reconnects. */
static atomic_uint s_renew_ms;
#define RENEW_WINDOW_MS 120000u

static const char *const s_names[SG_TOR_PHASE_COUNT] = {
    "off", "net_link", "net_dhcp", "guards_load", "clock", "guards_connect", "dir_stored",
    "dir_consensus", "dir_certs", "dir_microdescs", "first_circuit", "relay_connect", "ready",
    "dir_update", "link_lost", "reconnecting", "blocked",
};

const char *simplego_tor_phase_name(sg_tor_phase_t p)
{
    return (unsigned)p < SG_TOR_PHASE_COUNT ? s_names[p] : "?";
}

static void raw_now(sgtor_raw_t *r)
{
    if (!sgtor_status_raw(r, sizeof(*r))) memset(r, 0, sizeof(*r));
}

static bool fetching(uint8_t stage)
{
    return stage == STAGE_CONSENSUS || stage == STAGE_CERTS || stage == STAGE_MICRODESCS;
}

/* The phase from the raw copy and the device's own state. */
static sg_tor_phase_t derive(const sgtor_raw_t *r, uint8_t *blocked)
{
    *blocked = SG_TOR_BLOCKED_NONE;
    if (r->svc == SVC_FAILED) {
        /* #103: a start stopped by its memory ceiling says so. */
        *blocked = r->arti_blocked == SG_TOR_BLOCKED_MEMORY ? SG_TOR_BLOCKED_MEMORY : SG_TOR_BLOCKED_FAILED;
        return SG_TOR_PHASE_BLOCKED;
    }
    /* The network first: a device without it shows that, whatever Tor does. */
    bool ip = atomic_load(&s_ip_up);
    bool link = atomic_load(&s_link_up) || ip;
    if (!link) return s_ready_once ? SG_TOR_PHASE_LINK_LOST : SG_TOR_PHASE_NET_LINK;
    if (!ip) return s_ready_once ? SG_TOR_PHASE_LINK_LOST : SG_TOR_PHASE_NET_DHCP;
    if (r->svc == SVC_OFF) return SG_TOR_PHASE_OFF;
    if (r->svc == SVC_LOADING) return SG_TOR_PHASE_GUARDS_LOAD;
    if (r->clock_blocked) { *blocked = r->clock_blocked; return SG_TOR_PHASE_BLOCKED; }
    if (r->svc == SVC_CLOCK) return SG_TOR_PHASE_CLOCK;
    /* #098: the clock is set; the stored directory loaded at boot is awaited. */
    /* #100: without a stored directory (a cold start) the wait ends in a
     * consensus download, so it shows as DIR_CONSENSUS. */
    if (r->svc == SVC_DIR_WAIT) return r->dir_stored ? SG_TOR_PHASE_DIR_STORED : SG_TOR_PHASE_DIR_CONSENSUS;
    bool online = smp_relay_link() == SG_RELAY_LINK_ONLINE;
    if (r->svc == SVC_READY) {
        if (online) {
            s_ready_once = true;
            return fetching(r->next_stage) ? SG_TOR_PHASE_DIR_UPDATE : SG_TOR_PHASE_READY;
        }
        if (r->arti_blocked) { *blocked = r->arti_blocked; return SG_TOR_PHASE_BLOCKED; }
        if (r->circ_built == 0) return SG_TOR_PHASE_FIRST_CIRCUIT;
        return s_ready_once ? SG_TOR_PHASE_RECONNECTING : SG_TOR_PHASE_RELAY_CONNECT;
    }
    /* SVC_ARTI: Arti bootstraps. */
    if (r->arti_blocked) { *blocked = r->arti_blocked; return SG_TOR_PHASE_BLOCKED; }
    switch (r->stage) {
    case STAGE_CONSENSUS: return SG_TOR_PHASE_DIR_CONSENSUS;
    case STAGE_CERTS: return SG_TOR_PHASE_DIR_CERTS;
    case STAGE_MICRODESCS: return SG_TOR_PHASE_DIR_MICRODESCS;
    case STAGE_USABLE: return r->conn_ok ? SG_TOR_PHASE_FIRST_CIRCUIT : SG_TOR_PHASE_GUARDS_CONNECT;
    default:
        if (r->dir_stored) return SG_TOR_PHASE_DIR_STORED;
        return r->conn_ok ? SG_TOR_PHASE_DIR_CONSENSUS : SG_TOR_PHASE_GUARDS_CONNECT;
    }
}

/* #137: the cold table by the consensus body's measured rate (sticky for the
 * start, -1 until known: under load, #135's). */
static atomic_int s_cold_quiet = -1;

static void phase_task(void *arg)
{
    (void)arg;
    for (;;) {
        sgtor_raw_t r;
        raw_now(&r);
        uint8_t blocked;
        sg_tor_phase_t prev = (sg_tor_phase_t)atomic_load(&s_phase);
        sg_tor_phase_t p = derive(&r, &blocked);
        atomic_store(&s_dir_stored, r.dir_stored != 0);
        if (p == SG_TOR_PHASE_OFF) s_ready_once = false;
        unsigned prev_blocked = atomic_exchange(&s_blocked, blocked);
        if (p != prev || blocked != prev_blocked) {
            uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
            uint32_t renew = atomic_load(&s_renew_ms);
            bool user_renew = renew && now_ms - renew < RENEW_WINDOW_MS;
            if ((prev == SG_TOR_PHASE_READY || prev == SG_TOR_PHASE_DIR_UPDATE) &&
                (p == SG_TOR_PHASE_LINK_LOST || (p == SG_TOR_PHASE_RECONNECTING && !user_renew)))
                atomic_fetch_add(&s_reconnects, 1);
            /* The renewal is over when READY comes back (or its window ends). */
            if (p == SG_TOR_PHASE_READY || !user_renew) atomic_store(&s_renew_ms, 0);
            atomic_store(&s_phase, p);
            uint32_t ms = (uint32_t)(esp_timer_get_time() / 1000);
            if (p != prev) { atomic_store(&s_phase_since_ms, ms); atomic_store(&s_rx_kib_at_phase, r.pad2); }
            if (p != prev && p == SG_TOR_PHASE_BLOCKED && prev != SG_TOR_PHASE_BLOCKED) atomic_store(&s_phase_before_block, prev);
            /* #137: a new start measures its download again. */
            if (p != prev && (p == SG_TOR_PHASE_GUARDS_LOAD || p == SG_TOR_PHASE_CLOCK || p == SG_TOR_PHASE_OFF)) atomic_store(&s_cold_quiet, -1);
            /* #153: the device's own phase times (sg_tor_eta.c): a start begins
             * when OFF is left, each phase entered is noted, READY measures it. */
            if (p != prev) {
                if (prev == SG_TOR_PHASE_OFF && p != SG_TOR_PHASE_OFF) sgtor_eta_learn_begin();
                if (p == SG_TOR_PHASE_READY) (void)sgtor_eta_learn_ready(r.dir_stored != 0, ms);
                else sgtor_eta_learn_phase((uint8_t)p, ms);
            }
            portENTER_CRITICAL(&s_mux);
            if (s_hist_n < HISTORY) {
                s_hist[s_hist_n].phase = (uint8_t)p;
                s_hist[s_hist_n].pct = r.pct;
                s_hist[s_hist_n].blocked = blocked;
                s_hist[s_hist_n].ms = ms;
                s_hist_n++;
            }
            portEXIT_CRITICAL(&s_mux);
            /* Lab timing (#096): time since boot, Arti's progress, counts only. */
#if CONFIG_SIMPLEGO_TOR_PHASE_ROWS
            printf("SG96 {\"event\":\"phase\",\"phase\":\"%s\",\"ms\":%lld,\"pct\":%u,\"blocked\":%u,"
                   "\"done\":%lu,\"total\":%lu,\"stored\":%u}\n",
                   simplego_tor_phase_name(p), (long long)(esp_timer_get_time() / 1000), (unsigned)r.pct,
                   (unsigned)blocked, (unsigned long)r.stage_done, (unsigned long)r.stage_total,
                   (unsigned)r.dir_stored);
#endif
            sg_tor_phase_cb_t cb;
            void *ctx;
            portENTER_CRITICAL(&s_mux);
            cb = s_cb;
            ctx = s_cb_ctx;
            portEXIT_CRITICAL(&s_mux);
            if (cb && p != prev) cb(p, ctx);
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

/* Lab (#096): the recorded phase changes as one row (console "torphases"). */
void sgtor_status_history_print(void)
{
    unsigned n;
    portENTER_CRITICAL(&s_mux);
    n = s_hist_n;
    portEXIT_CRITICAL(&s_mux);
    printf("SG96 {\"event\":\"phases\",\"ms\":%lld,\"rows\":[", (long long)(esp_timer_get_time() / 1000));
    for (unsigned i = 0; i < n; i++)
        printf("%s[\"%s\",%lu,%u,%u]", i ? "," : "", simplego_tor_phase_name((sg_tor_phase_t)s_hist[i].phase),
               (unsigned long)s_hist[i].ms, (unsigned)s_hist[i].pct, (unsigned)s_hist[i].blocked);
    printf("],\"full\":%s}\n", n >= HISTORY ? "true" : "false");
}

int simplego_tor_status_init(void)
{
    if (s_task) return 0;
#if CONFIG_SIMPLEGO_TOR_STATUS_STACK_PSRAM
    /* 0.118.0: the stack in PSRAM; the callback then must not write flash or NVS. */
    return xTaskCreateWithCaps(phase_task, "torstat", 6144, NULL, 2, &s_task,
                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS ? 0 : -1;
#else
    return xTaskCreate(phase_task, "torstat", 6144, NULL, 2, &s_task) == pdPASS ? 0 : -1;
#endif
}

void simplego_tor_status_set_callback(sg_tor_phase_cb_t cb, void *ctx)
{
    portENTER_CRITICAL(&s_mux);
    s_cb = cb;
    s_cb_ctx = ctx;
    portEXIT_CRITICAL(&s_mux);
}

void simplego_tor_status_link(bool up, sg_tor_link_t type)
{
    atomic_store(&s_link_up, up);
    if (up) atomic_store(&s_link_type, (unsigned)type);
}

/* From simplego_tor_network_changed() (sg_transport_tor.c). */
void sgtor_status_ip(bool up)
{
    atomic_store(&s_ip_up, up);
}

void simplego_tor_status_set_net_counts(sg_tor_net_counts_fn fn)
{
    s_net = fn;
}

void simplego_tor_status_public(sg_tor_status_public_t *out)
{
    if (!out) return;
    sgtor_raw_t r;
    raw_now(&r);
    uint32_t state = SG_TRANSPORT_STATE_OFF;
    uint8_t progress = 0;
    sgtor_status(&state, &progress, NULL, 0);
    memset(out, 0, sizeof(*out));
    out->version = SG_TOR_STATUS_VERSION;
    out->phase = (uint8_t)atomic_load(&s_phase);
    out->blocked = out->phase == SG_TOR_PHASE_BLOCKED ? (uint8_t)atomic_load(&s_blocked) : SG_TOR_BLOCKED_NONE;
    out->tor_ready = state == SG_TRANSPORT_STATE_READY;
    /* Arti's own bootstrap status; 100 only once streams can open. */
    out->progress = out->tor_ready ? 100 : (r.svc == SVC_ARTI || r.svc == SVC_READY) ? (r.pct > 99 ? 99 : r.pct) : 0;
    out->exit_path = r.exit;
    out->tor_only = simplego_core_transport_mode() == SG_TRANSPORT_TOR_STRICT;
    if (s_net) s_net(&out->leak_direct_tcp, &out->leak_dns, &out->leak_udp);
}

static uint16_t sat16(uint32_t v) { return v > 0xFFFE ? 0xFFFE : (uint16_t)v; }

/* #105/#135: the measured phase times (sg_tor_eta.c; cold since #135: cold
 * starts under load, #134 B and E). */
#define s_eta_warm_ds (sgtor_eta_table(true))
#define s_eta_cold_ds (sgtor_eta_table_cold(atomic_load(&s_cold_quiet) == 1))

/* Seconds to READY for `phase`, entered `in_ms` ago; a warm start (stored
 * directory) uses the warm table, and the cold one for a phase it has no
 * value for (a warm start that has to download a consensus). */
static uint16_t eta(uint8_t phase, bool warm, uint32_t in_ms, uint8_t *basis)
{
    if (phase == SG_TOR_PHASE_READY || phase == SG_TOR_PHASE_DIR_UPDATE) {
        *basis = warm ? SG_TOR_ETA_WARM : SG_TOR_ETA_COLD;
        return 0;
    }
    if (phase >= SG_TOR_PHASE_COUNT) { *basis = SG_TOR_ETA_NONE; return SG_TOR_ETA_UNKNOWN; }
    const uint16_t *t = warm ? s_eta_warm_ds : s_eta_cold_ds;
    *basis = warm ? SG_TOR_ETA_WARM : SG_TOR_ETA_COLD;
    if (!t[phase] && warm) { t = s_eta_cold_ds; *basis = SG_TOR_ETA_COLD; }
    uint16_t ds = t[phase];
    if (!ds) { *basis = SG_TOR_ETA_NONE; return SG_TOR_ETA_UNKNOWN; }
    /* Never below what the next measured boot phase still takes. */
    uint16_t next = 0;
    for (unsigned p = phase + 1u; p <= SG_TOR_PHASE_RELAY_CONNECT; p++)
        if (t[p] && t[p] < ds) { next = t[p]; break; }
    int32_t left = (int32_t)ds - (int32_t)(in_ms / 100u);
    if (left < (int32_t)next) left = next;
    return (uint16_t)((left + 9) / 10);
}

/* #133: the expected compressed consensus, in KiB (#110: 758,951 B on the desk board); #137: the response body's own bytes. */
#define SGTOR_ETA_CONSENSUS_KIB 742

/* #133: the estimate revised from the phase's progress (sg_tor_eta.c). */
static uint16_t eta_progress(uint8_t phase, bool warm, uint32_t in_ms, const sgtor_raw_t *r, sg_tor_eta_t *e)
{
    /* #139: blocked while Arti retries by itself: the phase it blocked in, begun again at the block. */
    unsigned why = atomic_load(&s_blocked);
    if (phase == SG_TOR_PHASE_BLOCKED && (why == SG_TOR_BLOCKED_DIR_EXPIRED || why == SG_TOR_BLOCKED_FAILED)) {
        uint8_t rp = sgtor_eta_retry_phase((uint8_t)atomic_load(&s_phase_before_block));
        if (rp < SG_TOR_PHASE_COUNT) {
            uint16_t s = eta_progress(rp, warm, in_ms, r, e);
            if (s != SG_TOR_ETA_UNKNOWN) e->uncertain = 1;
            return s;
        }
    }
    uint8_t basis;
    uint16_t old = eta(phase, warm, in_ms, &basis);
    e->eta_basis = basis;
    e->uncertain = 0;
    e->phase_permille = 0xFFFF;
    if (old == SG_TOR_ETA_UNKNOWN || phase == SG_TOR_PHASE_READY || phase == SG_TOR_PHASE_DIR_UPDATE) return old;
    const uint16_t *t = basis == SG_TOR_ETA_WARM ? s_eta_warm_ds : s_eta_cold_ds;
    uint16_t ds = t[phase], next = 0;
    for (unsigned p = phase + 1u; p <= SG_TOR_PHASE_RELAY_CONNECT; p++)
        if (t[p] && t[p] < ds) { next = t[p]; break; }
    int32_t done = -1, total = 0;
    if (phase == SG_TOR_PHASE_DIR_CONSENSUS) {
        done = (int32_t)(r->pad2 - atomic_load(&s_rx_kib_at_phase));
        total = SGTOR_ETA_CONSENSUS_KIB;
        /* #137: the body's rate picks the cold table (the first known rate, kept for the start). */
        if (basis == SG_TOR_ETA_COLD && atomic_load(&s_cold_quiet) < 0) {
            int q = sgtor_eta_quiet(done, in_ms);
            if (q >= 0) {
                atomic_store(&s_cold_quiet, q);
                t = s_eta_cold_ds;
                ds = t[phase];
                next = 0;
                for (unsigned p = phase + 1u; p <= SG_TOR_PHASE_RELAY_CONNECT; p++)
                    if (t[p] && t[p] < ds) { next = t[p]; break; }
            }
        }
    } else if ((phase == SG_TOR_PHASE_DIR_CERTS || phase == SG_TOR_PHASE_DIR_MICRODESCS) && r->stage_total > 0) {
        done = (int32_t)r->stage_done;
        total = (int32_t)r->stage_total;
    }
    uint8_t by_progress = 0;
    /* #137: the consensus phase's figure is the response body's own bytes (#135: every channel's, the floor). */
    uint8_t flags = phase == SG_TOR_PHASE_DIR_CONSENSUS ? SGTOR_ETA_BODY : 0;
    uint16_t s = sgtor_eta_calc(ds, next, in_ms, done, total, flags, &e->uncertain, &by_progress, &e->phase_permille);
    if (by_progress) e->eta_basis = SG_TOR_ETA_PROGRESS;
    return s;
}

void simplego_tor_status_eta(sg_tor_eta_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    sgtor_raw_t r;
    raw_now(&r);
    uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    uint32_t in_ms = now - atomic_load(&s_phase_since_ms);
    out->version = SG_TOR_ETA_VERSION;
    out->phase = (uint8_t)atomic_load(&s_phase);
    out->eta_s = eta_progress(out->phase, atomic_load(&s_dir_stored), in_ms, &r, out);
}

void simplego_tor_status_public_v2(sg_tor_status_public_v2_t *out)
{
    if (!out) return;
    sg_tor_status_public_t v1;
    simplego_tor_status_public(&v1);
    memset(out, 0, sizeof(*out));
    memcpy(out, &v1, sizeof(v1));
    out->version = SG_TOR_STATUS_PUBLIC_V2_VERSION;
    uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    uint32_t in_ms = now - atomic_load(&s_phase_since_ms);
    /* #133: the same estimate as simplego_tor_status_eta (revised from the
     * phase's progress); the basis stays warm or cold here (v2's values). */
    sgtor_raw_t r;
    raw_now(&r);
    sg_tor_eta_t e;
    uint8_t basis;
    (void)eta(v1.phase, atomic_load(&s_dir_stored), in_ms, &basis);
    out->eta_s = eta_progress(v1.phase, atomic_load(&s_dir_stored), in_ms, &r, &e);
    out->eta_basis = basis;
}

/* #105: new circuits (simplego_tor_start.h). */
extern int sgtor_service_new_circuits(void);
int sgtor_new_circuits(void)
{
    uint32_t ms = (uint32_t)(esp_timer_get_time() / 1000);
    atomic_store(&s_renew_ms, ms ? ms : 1);
    int rc = sgtor_service_new_circuits();
    if (rc != 0) atomic_store(&s_renew_ms, 0);
    return rc;
}

void simplego_tor_status_unlocked(sg_tor_status_unlocked_t *out)
{
    if (!out) return;
    sgtor_raw_t r;
    raw_now(&r);
    memset(out, 0, sizeof(*out));
    out->clock_relays_heard = r.clock_heard > 254 ? 254 : (uint8_t)r.clock_heard;
    out->clock_relays_agree = r.clock_agree == 0xFFFF ? 0xFF : r.clock_agree > 254 ? 254 : (uint8_t)r.clock_agree;
    out->clock_spread_ds = r.clock_spread_ms < 0 ? 0xFFFF : sat16(((uint32_t)r.clock_spread_ms + 50) / 100);
    if (r.dir_age_s == INT64_MIN) {
        out->dir_age_min = -1;
    } else {
        int64_t a = r.dir_age_s < 0 ? 0 : r.dir_age_s;
        int64_t m = ((a + 150) / 300) * 5;
        out->dir_age_min = (int16_t)(m > 32765 ? 32765 : m);
    }
    out->dir_relays = sat16(((r.dir_relays + 50) / 100) * 100);
    if (r.stage == STAGE_MICRODESCS) {
        out->phase_done = sat16(((r.stage_done + 50) / 100) * 100);
        out->phase_total = sat16(((r.stage_total + 50) / 100) * 100);
    } else if (r.stage == STAGE_CERTS) {
        out->phase_done = sat16(r.stage_done);
        out->phase_total = sat16(r.stage_total);
    }
    out->dir_update_pct = fetching(r.next_stage) ? r.next_pct : 0;
    out->guards_usable = r.guards_usable == UINT32_MAX ? 0xFF : r.guards_usable > 254 ? 254 : (uint8_t)r.guards_usable;
    out->circuits_open = sat16(r.circ_open);
    out->onion_streams = sat16(r.onion_streams);
    out->link_type = (uint8_t)atomic_load(&s_link_type);
    out->reconnects = sat16(atomic_load(&s_reconnects));
    out->uptime_min = (uint32_t)(esp_timer_get_time() / 60000000LL);
    out->tor_heap_half_mb = sat16((uint32_t)((r.heap + 262144) / 524288));
}

/* #105: the UNLOCKED snapshot, v2: v1 in place, then the vanguard mode and the
 * total of primary Guards (both from Arti's configuration as it runs). */
void simplego_tor_status_unlocked_v2(sg_tor_status_unlocked_v2_t *out)
{
    if (!out) return;
    sg_tor_status_unlocked_t v1;
    simplego_tor_status_unlocked(&v1);
    memset(out, 0, sizeof(*out));
    memcpy(out, &v1, sizeof(v1));
    sgtor_raw_t r;
    raw_now(&r);
    out->version = SG_TOR_STATUS_UNLOCKED_V2_VERSION;
    out->vanguards_mode = r.vanguards <= 2 ? r.vanguards : 0xFF;
    out->guards_primary = r.guards_primary == UINT32_MAX ? 0xFF : r.guards_primary > 254 ? 254 : (uint8_t)r.guards_primary;
}
