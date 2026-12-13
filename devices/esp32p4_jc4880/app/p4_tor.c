/**
 * SimpleGo - p4_tor.c
 * Phone 19d: Tor's start as the P4 shows it (p4_tor.h).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "p4_tor.h"

#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "simplego_core.h"
#include "sg_transport.h"
#include "sg_mem.h"
#include "ui_img_cache.h"

static const char *TAG = "P4_TOR";

/* The Tor component's getters and calls, if the image has them (weak:
 * without Tor the address is NULL and nothing here reports a start) */
extern void simplego_tor_status_public_v2(sg_tor_status_public_v2_t *out) __attribute__((weak));
extern void simplego_tor_status_unlocked_v2(sg_tor_status_unlocked_v2_t *out) __attribute__((weak));
extern int sgtor_new_circuits(void) __attribute__((weak));     /* simplego_tor_start.h */

static bool real_tor(void)
{
    return simplego_tor_status_public_v2 != NULL;
}

/* a new identity the user asked for: asked (Tor is still READY for a
 * moment), then left READY, then none again once it is READY */
enum { REBUILD_NONE, REBUILD_ASKED, REBUILD_RUNNING };
static uint8_t s_rebuild;
static int64_t s_rebuild_at;
#define REBUILD_ASKED_MAX_US (3000LL * 1000)    /* never left READY: done */

static void rebuild_follow(uint8_t phase)
{
    if (s_rebuild == REBUILD_ASKED) {
        if (phase != SG_TOR_PHASE_READY) s_rebuild = REBUILD_RUNNING;
        else if (esp_timer_get_time() - s_rebuild_at > REBUILD_ASKED_MAX_US) s_rebuild = REBUILD_NONE;
    } else if (s_rebuild == REBUILD_RUNNING && phase == SG_TOR_PHASE_READY) {
        s_rebuild = REBUILD_NONE;
    }
}

/* the seconds to READY as the start screen counts them down: only an
 * estimate whose basis is known (warm or cold measurements) */
static int32_t eta_of(const sg_tor_status_public_v2_t *p)
{
    bool known = p->eta_basis == SG_TOR_ETA_WARM || p->eta_basis == SG_TOR_ETA_COLD;
    return known && p->eta_s != SG_TOR_ETA_UNKNOWN ? (int32_t)p->eta_s : -1;
}

static volatile bool s_offline;     /* addendum 1: cancelled, until a restart */

const char *p4_tor_phase_name(int phase)
{
    static const char *const n[SG_TOR_PHASE_COUNT] = {
        "off", "net_link", "net_dhcp", "guards_load", "clock", "guards_connect", "dir_stored",
        "dir_consensus", "dir_certs", "dir_microdescs", "first_circuit", "relay_connect", "ready",
        "dir_update", "link_lost", "reconnecting", "blocked",
    };
    return phase >= 0 && phase < SG_TOR_PHASE_COUNT ? n[phase] : "?";
}

/* ======================================================================
 * the simulator (test builds)
 * ====================================================================*/

#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE

/* A warm start (#096, warm t96w2, shortened to about 50 s): the time a
 * phase is entered (ms after the start), the phase and Arti's progress */
typedef struct {
    uint32_t at_ms;
    uint8_t phase;
    uint8_t progress;
} sim_step_t;

static const sim_step_t SIM_WARM[] = {
    {     0, SG_TOR_PHASE_NET_LINK,       0 },
    {  1800, SG_TOR_PHASE_NET_DHCP,       0 },
    {  3200, SG_TOR_PHASE_OFF,            0 },
    {  3700, SG_TOR_PHASE_GUARDS_LOAD,    0 },
    {  8000, SG_TOR_PHASE_CLOCK,          0 },
    {  9400, SG_TOR_PHASE_DIR_STORED,    15 },
    { 19000, SG_TOR_PHASE_DIR_CERTS,     45 },
    { 29000, SG_TOR_PHASE_DIR_MICRODESCS, 100 },
    { 30200, SG_TOR_PHASE_FIRST_CIRCUIT, 100 },
    { 31400, SG_TOR_PHASE_RELAY_CONNECT, 100 },     /* Tor ready: the block goes back */
    { 50000, SG_TOR_PHASE_READY,         100 },
};
#define SIM_N       (sizeof(SIM_WARM) / sizeof(SIM_WARM[0]))
#define SIM_END_MS  50000
#define SIM_BLOCK_MS 20000
#define SIM_DIRTY   (2u * 1024 * 1024)      /* bytes the simulated Tor writes */
/* a new identity, the times the Tor chat measured on its board (#106) */
#define SIM_REBUILD_AFTER_US (360LL * 1000)     /* still READY */
#define SIM_REBUILD_END_US (11400LL * 1000)     /* RECONNECTING until then */

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static struct {
    bool armed;
    p4_torsim_kind_t armed_kind;
    bool running;               /* a simulated start (until READY or the end) */
    p4_torsim_kind_t kind;
    int64_t t0;
    sg_tor_status_public_v2_t pub;
    bool lent;                  /* the simulator holds the shared block */
    TaskHandle_t task;
    bool paused;                /* holds its phase (the 3-minute buttons) */
    int64_t paused_at;
    bool ever;                  /* a simulated start ran since the unlock */
    int64_t rebuild_t0;         /* a new identity asked then (0: none) */
} s_sim;

/* the Phone wants the block back (a lock, a calculation check): the
 * simulated Tor stops using it at once and goes on without it */
static void sim_reclaimed(void *ctx)
{
    (void)ctx;
    ESP_LOGW(TAG, "torsim: the shared block is reclaimed, the start goes on without it");
    int64_t us = sg_mem_lend_return();
    s_sim.lent = false;
    ESP_LOGI(TAG, "torsim: block back, zeroed in %lld ms", (long long)(us / 1000));
}

static void sim_lend(void)
{
    size_t n = 0;
    ui_images_trim_from_task(200);
    /* after a Cancel the page images may hold the block: they hand it back */
    if (sg_mem_arena_holder() == SG_ARENA_UI) sg_mem_arena_reclaim(SG_ARENA_LENT, 500);
    uint8_t *b = sg_mem_lend(&n, sim_reclaimed, NULL);
    if (!b) {
        ESP_LOGW(TAG, "torsim: the shared block is held (%s): not lent",
                 sg_mem_arena_user_name(sg_mem_arena_holder()));
        return;
    }
    /* what Tor's start would write into it */
    memset(b, 0x5A, n < SIM_DIRTY ? n : SIM_DIRTY);
    s_sim.lent = true;
    ESP_LOGI(TAG, "torsim: the shared block (%u KB) lent to Tor's start", (unsigned)(n / 1024));
}

static void sim_return(void)
{
    if (!s_sim.lent) return;
    s_sim.lent = false;
    int64_t us = sg_mem_lend_return();
    ESP_LOGI(TAG, "torsim: %s, sgtor_release_start_memory(): block back, %u KB zeroed in %lld ms",
             s_sim.running ? "Tor ready" : "start stopped", (unsigned)(sg_mem_arena_size() / 1024),
             (long long)(us / 1000));
}

static void sim_compute(int64_t now)
{
    uint32_t ms = (uint32_t)((now - s_sim.t0) / 1000);
    const sim_step_t *st = &SIM_WARM[0];
    for (size_t i = 0; i < SIM_N; i++) {
        if (SIM_WARM[i].at_ms <= ms) st = &SIM_WARM[i];
    }
    sg_tor_status_public_v2_t p = {
        .version = SG_TOR_STATUS_PUBLIC_V2_VERSION, .phase = st->phase, .progress = st->progress,
        .exit_path = SG_TOR_EXIT_OFF_BUILD, .tor_only = true,
    };
    p.tor_ready = st->phase >= SG_TOR_PHASE_RELAY_CONNECT;
    int32_t rem = ms >= SIM_END_MS ? 0 : (int32_t)((SIM_END_MS - ms + 999) / 1000);
    if (s_sim.kind == P4_TORSIM_BLOCK && ms >= SIM_BLOCK_MS) {
        p.phase = SG_TOR_PHASE_BLOCKED;
        p.blocked = SG_TOR_BLOCKED_GUARD_UNREACHABLE;
        p.tor_ready = false;
    }
    /* as the real interface: no estimate while waiting for the network,
     * blocked or off */
    bool est = s_sim.kind == P4_TORSIM_WARM && p.phase != SG_TOR_PHASE_BLOCKED && p.phase != SG_TOR_PHASE_OFF &&
               p.phase != SG_TOR_PHASE_NET_LINK && p.phase != SG_TOR_PHASE_NET_DHCP;
    p.eta_s = est ? (uint16_t)rem : SG_TOR_ETA_UNKNOWN;
    p.eta_basis = est ? SG_TOR_ETA_WARM : SG_TOR_ETA_NONE;
    portENTER_CRITICAL(&s_mux);
    s_sim.pub = p;
    portEXIT_CRITICAL(&s_mux);
}

static void sim_task(void *arg)
{
    (void)arg;
    uint8_t last = 0xFF;
    while (s_sim.running) {
        if (s_sim.paused) {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        sim_compute(esp_timer_get_time());
        uint8_t ph = s_sim.pub.phase;
        if (ph != last) {
            ESP_LOGI(TAG, "torsim: phase %s, progress %u, %lld ms", p4_tor_phase_name(ph), s_sim.pub.progress,
                     (long long)((esp_timer_get_time() - s_sim.t0) / 1000));
            last = ph;
        }
        if (s_sim.pub.tor_ready) sim_return();
        if (ph == SG_TOR_PHASE_READY) break;
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    /* READY is kept for the screen; running stays set until p4_tor_end
     * or the screen is done (p4_tor_start_pending reads READY) */
    s_sim.task = NULL;
    vTaskDelete(NULL);
}

static void sim_start(p4_torsim_kind_t kind)
{
    if (s_sim.running) return;
    s_sim.kind = kind;
    s_sim.t0 = esp_timer_get_time();
    s_sim.paused = false;
    s_sim.ever = true;
    s_sim.rebuild_t0 = 0;
    s_rebuild = REBUILD_NONE;
    s_sim.running = true;
    sim_compute(s_sim.t0);
    sim_lend();
    TaskHandle_t t = NULL;
    if (xTaskCreatePinnedToCore(sim_task, "torsim", 3072, NULL, 3, &t, 0) != pdPASS) {
        ESP_LOGE(TAG, "torsim: no task");
        sim_return();
        s_sim.running = false;
        return;
    }
    s_sim.task = t;
    ESP_LOGI(TAG, "torsim: a %s start begins", kind == P4_TORSIM_WARM ? "warm" : kind == P4_TORSIM_NOEST ?
             "warm (no estimate)" : "blocked");
}

static void sim_stop(void)
{
    if (!s_sim.running) return;
    s_sim.running = false;
    while (s_sim.task) vTaskDelay(pdMS_TO_TICKS(20));
    sim_return();
    ESP_LOGI(TAG, "torsim: stopped");
}

void p4_torsim_pause(bool on)
{
    if (on == s_sim.paused) return;
    int64_t now = esp_timer_get_time();
    if (on) s_sim.paused_at = now;
    else s_sim.t0 += now - s_sim.paused_at;     /* the start goes on where it held */
    s_sim.paused = on;
    ESP_LOGI(TAG, "torsim: %s", on ? "paused" : "goes on");
}

void p4_torsim_arm(bool on, p4_torsim_kind_t kind)
{
    s_sim.armed = on;
    s_sim.armed_kind = kind;
    ESP_LOGI(TAG, "torsim: %s", on ? "armed for the next unlock" : "off");
}

void p4_torsim_now(p4_torsim_kind_t kind)
{
    sim_stop();
    s_sim.running = false;
    sim_start(kind);
}

void p4_torsim_print(void)
{
    p4_tor_view_t v;
    bool on = p4_tor_view(&v);
    sg_mem_lend_stats_t ls;
    sg_mem_lend_stats(&ls);
    ESP_LOGI(TAG, "torsim: %s, phase %s, progress %u, ready %d, remaining %ld s, tor_only %d, leaks %lu/%lu/%lu; "
             "block %s; lends %lu, returns %lu, reclaims %lu (failed %lu), last zeroing %lu ms, lent %lld ms",
             on ? "start running" : "no start", p4_tor_phase_name(v.pub.phase), v.pub.progress, v.pub.tor_ready,
             (long)v.remaining_s, v.pub.tor_only, (unsigned long)v.pub.leak_direct_tcp,
             (unsigned long)v.pub.leak_dns, (unsigned long)v.pub.leak_udp,
             sg_mem_arena_user_name(sg_mem_arena_holder()), (unsigned long)ls.lends, (unsigned long)ls.returns,
             (unsigned long)ls.reclaims, (unsigned long)ls.reclaim_fails, (unsigned long)(ls.zero_us_last / 1000),
             (long long)(ls.lent_us_last / 1000));
}

#endif /* CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE */

/* ======================================================================
 * the view
 * ====================================================================*/

bool p4_tor_view(p4_tor_view_t *out)
{
    memset(out, 0, sizeof(*out));
    out->remaining_s = -1;
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
    if (s_sim.running) {
        portENTER_CRITICAL(&s_mux);
        out->pub = s_sim.pub;
        portEXIT_CRITICAL(&s_mux);
        out->sim = true;
        /* a new identity: READY, then RECONNECTING, then READY again */
        int64_t since = s_sim.rebuild_t0 ? esp_timer_get_time() - s_sim.rebuild_t0 : -1;
        if (out->pub.phase == SG_TOR_PHASE_READY && since >= SIM_REBUILD_AFTER_US && since < SIM_REBUILD_END_US) {
            out->pub.phase = SG_TOR_PHASE_RECONNECTING;
            out->pub.eta_s = SG_TOR_ETA_UNKNOWN;
            out->pub.eta_basis = SG_TOR_ETA_NONE;
        }
        out->remaining_s = eta_of(&out->pub);
        rebuild_follow(out->pub.phase);
        return true;
    }
#endif
    if (!real_tor() || simplego_core_transport_mode() != SG_TRANSPORT_TOR_STRICT) return false;
    simplego_tor_status_public_v2(&out->pub);
    out->remaining_s = eta_of(&out->pub);
    rebuild_follow(out->pub.phase);
    return true;
}

#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
/* what the simulated Tor reports to an unlocked device, from its phase;
 * the circuits move so that a page shows that it polls */
static void sim_unlocked(const sg_tor_status_public_v2_t *p, sg_tor_status_unlocked_v2_t *u)
{
    int64_t now = esp_timer_get_time();
    bool clock = p->phase > SG_TOR_PHASE_CLOCK;
    bool dir = p->phase >= SG_TOR_PHASE_DIR_STORED;
    bool ready = p->phase == SG_TOR_PHASE_READY || p->phase == SG_TOR_PHASE_DIR_UPDATE;
    bool circuits = ready || p->phase >= SG_TOR_PHASE_RELAY_CONNECT;
    bool client = p->phase >= SG_TOR_PHASE_GUARDS_CONNECT;    /* Arti runs */
    if (p->phase == SG_TOR_PHASE_RECONNECTING) circuits = false;
    u->clock_relays_heard = clock ? 3 : 0xFF;
    u->clock_relays_agree = clock ? 3 : 0xFF;
    u->clock_spread_ds = clock ? 2 : 0xFFFF;
    u->dir_age_min = dir ? (int16_t)(15 + 5 * ((now - s_sim.t0) / (5 * 60 * 1000000LL))) : -1;
    u->dir_relays = dir ? 7800 : 0xFFFF;
    u->guards_usable = p->phase >= SG_TOR_PHASE_FIRST_CIRCUIT ? 2 : 0xFF;
    u->guards_primary = client ? 3 : 0xFF;
    u->vanguards_mode = client ? 1 : 0xFF;                    /* lite, Arti's default */
    u->version = SG_TOR_STATUS_UNLOCKED_V2_VERSION;
    u->circuits_open = circuits ? (uint16_t)(3 + (now / 4000000) % 3) : 0;
    u->onion_streams = ready ? 2 : 0;
    u->link_type = SG_TOR_LINK_WIFI;
    u->reconnects = 0;          /* the user's own new circuits are not counted */
    u->tor_heap_half_mb = 17;
    u->uptime_min = (uint32_t)(now / 60000000);
}
#endif

bool p4_tor_unlocked(sg_tor_status_unlocked_v2_t *out)
{
    memset(out, 0, sizeof(*out));
    p4_tor_view_t v;
    if (!p4_tor_view(&v)) return false;
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
    if (v.sim) {
        sim_unlocked(&v.pub, out);
        return true;
    }
#endif
    if (!simplego_tor_status_unlocked_v2) return false;
    simplego_tor_status_unlocked_v2(out);
    return true;
}

bool p4_tor_rebuild_supported(void)
{
    p4_tor_view_t v;
    return p4_tor_view(&v) && (v.sim || sgtor_new_circuits != NULL);
}

bool p4_tor_rebuild_possible(void)
{
    p4_tor_view_t v;
    return p4_tor_view(&v) && (v.sim || sgtor_new_circuits != NULL) && v.pub.phase == SG_TOR_PHASE_READY &&
           s_rebuild == REBUILD_NONE;
}

bool p4_tor_rebuilding(void)
{
    p4_tor_view_t v;
    return p4_tor_view(&v) && s_rebuild != REBUILD_NONE;
}

bool p4_tor_rebuild(void)
{
    p4_tor_view_t v;
    if (!p4_tor_rebuild_possible() || !p4_tor_view(&v)) return false;
    s_rebuild_at = esp_timer_get_time();
    s_rebuild = REBUILD_ASKED;
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
    if (v.sim) {
        s_sim.rebuild_t0 = s_rebuild_at;
        ESP_LOGI(TAG, "torsim: new identity, circuits rebuilt");
        return true;
    }
#endif
    if (sgtor_new_circuits() != 0) {
        s_rebuild = REBUILD_NONE;       /* Tor is not running */
        return false;
    }
    ESP_LOGI(TAG, "new circuits asked for");
    return true;
}

bool p4_tor_start_pending(void)
{
    p4_tor_view_t v;
    if (!p4_tor_view(&v)) return false;
    switch (v.pub.phase) {
    case SG_TOR_PHASE_READY:
    case SG_TOR_PHASE_DIR_UPDATE:       /* both come only after READY */
    case SG_TOR_PHASE_RECONNECTING:
        return false;
    default:
        return true;                    /* the boot phases, a lost link, blocked */
    }
}

void p4_tor_cancel(void)
{
    s_offline = true;
    s_rebuild = REBUILD_NONE;
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
    sim_stop();
#endif
    /* The Tor component plugs in here: stop its start and return the block
     * (sgtor_release_start_memory). A block still lent comes back now. */
    if (sg_mem_lent()) sg_mem_reclaim(3000);
    ESP_LOGI(TAG, "Tor's start cancelled: offline");
}

bool p4_tor_offline(void)
{
    return s_offline;
}

void p4_tor_restart(void)
{
    s_offline = false;
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
    if (s_sim.ever) {
        s_sim.running = false;
        sim_start(s_sim.kind);
        return;
    }
#endif
    /* The Tor component plugs in here: its start again, with the block */
    ESP_LOGI(TAG, "Tor's start again");
}

void p4_tor_begin(void)
{
    /* what nothing shows is free for Tor's start (Phone 19f) */
    ui_images_trim_from_task(200);
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
    if (s_sim.armed) {
        sim_start(s_sim.armed_kind);
        return;
    }
#endif
    /* The Tor component plugs in here: once it is linked, its start gets
     * the shared block (sg_mem_lend, its reclaim callback ends its use of
     * it) and returns it from sgtor_release_start_memory(). Nothing to do
     * without it. */
}

void p4_tor_end(void)
{
    s_offline = false;
    s_rebuild = REBUILD_NONE;
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
    sim_stop();
    s_sim.ever = false;
#endif
}
