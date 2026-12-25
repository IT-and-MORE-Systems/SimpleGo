/**
 * SimpleGo - p4_tor.c
 * Phone 19d: Tor's start as the P4 shows it (p4_tor.h).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "p4_tor.h"

#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "simplego_core.h"
#include "sg_transport.h"
#include "ui_img_cache.h"
#include "p4_broker.h"
#include "nvs.h"
#include "esp_partition.h"

static const char *TAG = "P4_TOR";

#if CONFIG_SIMPLEGO_TOR_PLATFORM
/* Phone 19t: the Tor component is in the image (a build with
 * sdkconfig.defaults.devtor, archive 0.110.0) */
#define P4_TOR_LINKED 1
#include "simplego_tor.h"
#include "simplego_tor_start.h"
#include <dirent.h>
#include <stdio.h>
#include <unistd.h>
#include <sys/stat.h>
#include "esp_heap_caps.h"
#include "freertos/idf_additions.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "sg_netleaks.h"
/* the archive's own check (exported, not in its public headers; the desk
 * board's netcount.c uses it the same way): a target Tor connected to */
extern bool sgtor_service_is_tor_target(uint32_t ip_be, uint16_t port);
#else
#define P4_TOR_LINKED 0
/* without the component nothing here reports a start (weak: NULL) */
extern void simplego_tor_status_public_v2(sg_tor_status_public_v2_t *out) __attribute__((weak));
extern void simplego_tor_status_unlocked_v2(sg_tor_status_unlocked_v2_t *out) __attribute__((weak));
extern int sgtor_new_circuits(void) __attribute__((weak));     /* simplego_tor_start.h */
extern void simplego_tor_status_eta(sg_tor_eta_t *out) __attribute__((weak));
#endif

static bool real_tor(void)
{
#if P4_TOR_LINKED
    return true;
#else
    return simplego_tor_status_public_v2 != NULL;
#endif
}

static bool has_unlocked(void)
{
#if P4_TOR_LINKED
    return true;
#else
    return simplego_tor_status_unlocked_v2 != NULL;
#endif
}

static bool has_new_circuits(void)
{
#if P4_TOR_LINKED
    return true;
#else
    return sgtor_new_circuits != NULL;
#endif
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
    bool known = p->eta_basis == SG_TOR_ETA_WARM || p->eta_basis == SG_TOR_ETA_COLD || p->eta_basis == SG_TOR_ETA_PROGRESS;
    return known && p->eta_s != SG_TOR_ETA_UNKNOWN ? (int32_t)p->eta_s : -1;
}

/* Phone 19v: Tor's region, reserved at boot while the PSRAM is in one
 * piece (16-byte aligned, as simplego_tor_set_arena wants it) */
static void *s_region;
static size_t s_region_len;
static bool s_arena_set;                /* simplego_tor_set_arena() done (once per boot) */
static volatile bool s_tor_started;     /* simplego_tor_start() since the last stop */
static volatile bool s_start_queued;    /* a start task exists and has not run yet */
/* Phone 19z5: a stop that is queued or running; a start asked meanwhile (an
 * unlock during a slow stop) waits for it and then runs (it was dropped) */
static portMUX_TYPE s_stop_mux = portMUX_INITIALIZER_UNLOCKED;
static volatile int s_stops_pending;
static volatile bool s_start_after_stop;
/* Tor's own BLOCKED (MEMORY): the Phone stops and starts it again after 30 s, twice at most */
static volatile uint8_t s_blocked_retries;
#define BLOCKED_RETRY_MS 30000
static bool region_take(void);
static bool lab_noregion(void);

static volatile bool s_offline;     /* addendum 1: cancelled, until a restart */
/* Phone 19t: the profile is in TOR_STRICT: from its stored mode at the
 * unlock (before simplego_core_load() puts that mode into effect), then
 * from every mode change */
static volatile bool s_strict;

/* ---- what Tor needs before a phase ----
 * Phone 30 (archive 0.161.0): all of Tor lives in its region, so the region
 * alone decides (simplego_tor_need, asked in region_need()). The free PSRAM
 * outside it neither serves Tor nor helps it.
 * The figures below are the rule of Phone 19w and 19x for a Tor without a
 * region ("tor region off", test builds): the free PSRAM plus what Tor holds
 * must reach the total. Measured with archive 0.122.0 as the fall of the free
 * PSRAM from Tor's start to its lowest point: a cold start 8.5 to 9.7 MiB, a
 * warm start 7.4 MiB, plus 0.8 MiB. */
#define MB_X10(n)           ((size_t)(n) * 1024u * 1024u / 10u)
#define NEED_COLD           MB_X10(105)
#define NEED_WARM           MB_X10(83)
/* Tor running: the free PSRAM itself (Tor's own heap figure does not add up
 * with the budget: a refresh admitted at 1.7 MB free with 10 MB "held"
 * aborted in run E, and Phone 19v saw one abort at 3.2 MB free). With
 * archive 0.122.0 a refresh took 2.3 and 2.4 MiB (Phone 19x, two runs);
 * the value is the higher one plus 1.1 MiB. NEED_IDENTITY is not measured
 * again. */
#define NEED_REFRESH        MB_X10(35)
#define NEED_IDENTITY       MB_X10(20)
#ifndef CONFIG_SIMPLEGO_TOR_ARENA_THRESHOLD_KB
#define CONFIG_SIMPLEGO_TOR_ARENA_THRESHOLD_KB 1024
#endif
#define NEED_BLOCK          ((size_t)CONFIG_SIMPLEGO_TOR_ARENA_THRESHOLD_KB * 1024u)
#define MEM_RETRY_MS        3000
typedef enum { NEED_K_COLD = 0, NEED_K_WARM, NEED_K_REFRESH, NEED_K_IDENTITY } need_kind_t;
static volatile bool s_mem_blocked;     /* Tor waits for memory (BLOCKED, reason MEMORY) */
static volatile bool s_need_cold;       /* stopped for a whole consensus: the next start needs NEED_COLD */
/* the archive's requests of 64 KB or more since the start (measure only):
 * 64-128 K, 128-256 K, 256-512 K, 512 K-1 M, 1 M or more; the largest below
 * 1 MiB */
static volatile uint32_t s_big_req[5];
static volatile size_t s_big_req_max;
static bool tor_need(need_kind_t k, const char *why);
static void mem_retry_arm(bool on);
#if P4_TOR_LINKED
static bool dir_stored(void);
static void memwatch_task(void *arg);
#endif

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
    { 31400, SG_TOR_PHASE_RELAY_CONNECT, 100 },     /* Tor ready */
    { 50000, SG_TOR_PHASE_READY,         100 },
};
#define SIM_N       (sizeof(SIM_WARM) / sizeof(SIM_WARM[0]))
#define SIM_END_MS  50000
#define SIM_BLOCK_MS 20000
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
    TaskHandle_t task;
    bool paused;                /* holds its phase (the 3-minute buttons) */
    int64_t paused_at;
    bool ever;                  /* a simulated start ran since the unlock */
    int64_t rebuild_t0;         /* a new identity asked then (0: none) */
} s_sim;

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
    ui_images_trim_from_task(200);   /* what nothing shows is free for Tor */
    TaskHandle_t t = NULL;
    if (xTaskCreatePinnedToCore(sim_task, "torsim", 3072, NULL, 3, &t, 0) != pdPASS) {
        ESP_LOGE(TAG, "torsim: no task");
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
    ESP_LOGI(TAG, "torsim: %s, phase %s, progress %u, ready %d, remaining %ld s, tor_only %d, leaks %lu/%lu/%lu",
             on ? "start running" : "no start", p4_tor_phase_name(v.pub.phase), v.pub.progress, v.pub.tor_ready,
             (long)v.remaining_s, v.pub.tor_only, (unsigned long)v.pub.leak_direct_tcp,
             (unsigned long)v.pub.leak_dns, (unsigned long)v.pub.leak_udp);
}

bool p4_torsim_holds_relay(void)
{
    return s_sim.running && s_sim.pub.phase != SG_TOR_PHASE_READY;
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
        out->uncertain = true;
        rebuild_follow(out->pub.phase);
        return true;
    }
#endif
    if (!real_tor() || !s_strict) return false;
#if P4_TOR_LINKED
    if (((!s_region && !lab_noregion()) || s_mem_blocked) && !s_tor_started && !s_start_queued && !s_offline) {
        /* Phone 19v: TOR_STRICT without a region (chosen while running in
         * DIRECT, no free 7 MiB block): Tor does not start before the next
         * boot; the start screen's existing "not enough memory" text.
         * Phone 19w: the same while Tor waits for the memory its start or
         * its refresh needs (the broker could not free enough) */
        out->pub.version = SG_TOR_STATUS_PUBLIC_V2_VERSION;
        out->pub.phase = SG_TOR_PHASE_BLOCKED;
        out->pub.blocked = SG_TOR_BLOCKED_MEMORY;
        out->pub.exit_path = SG_TOR_EXIT_OFF_BUILD;
        out->pub.tor_only = true;
        out->pub.eta_s = SG_TOR_ETA_UNKNOWN;
        return true;
    }
#endif
    simplego_tor_status_public_v2(&out->pub);
    /* Phone 19z5: the estimate revised from the phase's real progress (#133) with its "uncertain" flag */
    sg_tor_eta_t eta = {0};
#if P4_TOR_LINKED
    simplego_tor_status_eta(&eta);
#else
    if (simplego_tor_status_eta) simplego_tor_status_eta(&eta);    /* weak without the component */
#endif
    out->pub.eta_s = eta.eta_s;
    out->pub.eta_basis = eta.eta_basis;
    out->remaining_s = eta_of(&out->pub);
    out->uncertain = eta.uncertain != 0;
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
    if (!has_unlocked()) return false;
    simplego_tor_status_unlocked_v2(out);
    return true;
}

bool p4_tor_rebuild_supported(void)
{
    p4_tor_view_t v;
    return p4_tor_view(&v) && (v.sim || has_new_circuits());
}

bool p4_tor_rebuild_possible(void)
{
    p4_tor_view_t v;
    return p4_tor_view(&v) && (v.sim || has_new_circuits()) && v.pub.phase == SG_TOR_PHASE_READY &&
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
    /* Phone 19w: the broker first; short: Tor stays as it is */
    if (!tor_need(NEED_K_IDENTITY, "Tor's new identity")) {
        s_rebuild = REBUILD_NONE;
        return false;
    }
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

/* ======================================================================
 * Phone 19t: the real Tor's lifecycle
 * ====================================================================*/

static void (*s_stopped_fn)(void);     /* p4_tor_on_stopped */

#if P4_TOR_LINKED
/* Start and stop run on a task of their own: sgtor_start_cancel() needs at
 * least 24 KB of stack (docs/integration-phone.md 5a), more than the LVGL
 * and main tasks have free. The task exists only while it works.
 * Phone 19z: the stop's stack is in PSRAM. Neither sgtor_start_cancel() nor
 * simplego_tor_stop() touches flash or NVS on the calling thread (they queue
 * that to Tor's "sgtorflash"; comm-047), so nothing on the stop's path may
 * either. Dropping one of Tor's card files deletes it here: FAT on the SD
 * card. A start keeps an internal stack: it writes NVS. */
#define TORCTL_STACK (24 * 1024 + 2048)
/* Phone 19t: a normal start needs no such stack (it creates Tor's thread
 * and returns); only a stop (sgtor_start_cancel, in PSRAM) and a first
 * start (it stops Tor first, in internal RAM) take TORCTL_STACK */
#define TORCTL_START_STACK (8 * 1024)
/* Phone 30: one cancel waits this long; asked again until it returns 0 (only
 * then Tor's main thread is joined). A stop never waits for a save since
 * archive 0.161.0: 0.5 to 2.7 s (P4_TOR_STOP_LATE_MS) */
#define TORCTL_CANCEL_MS P4_TOR_STOP_LATE_MS
#define TORCTL_POLL_MS 50               /* simplego_tor_stopped() asked again */
#define TORCTL_WIPE_TRIES 10            /* the wipe again while its check fails, */
#define TORCTL_WIPE_GAP_MS 100          /* this long apart */
#define TORCTL_LATE_LOG_MS 10000        /* a late stop says so again */

typedef enum { CTL_START, CTL_STOP } ctl_op_t;
static bool ctl(ctl_op_t op);

/* Phone 26 (Sascha 2026-12-20): Tor counts as stopped only when nothing of it
 * runs. Phone 30: Tor's own answer (simplego_tor_stopped: its session, every
 * thread it made, its directory work, every FreeRTOS task with one of its
 * names or a stack in the region) replaces the Phone's count of tasks. */
static volatile int64_t s_lock_stop_us;    /* when a lock began Tor's stop (the wipe's time is measured from it) */
/* the last stop, for "tor stopstate" (one short line: Tor's own long lines
 * can cut log lines on the console); times after the stop began */
static struct {
    int32_t cancel_ms;          /* the cancel returned 0 */
    int32_t stopped_ms;         /* nothing of Tor runs */
    int32_t wiped_ms;           /* the region wiped */
    int32_t wipe_after_lock_ms; /* -1: not a lock's stop */
    int8_t wiped;               /* 1 ok, 0 not wiped (no region), -1 failed */
    uint32_t left_blocks, left_bytes;
    uint8_t wipe_tries;         /* the wipe and its check, until the check found all zero */
    bool intact;                /* the region's heap after it */
    uint32_t not_wiped;         /* free bytes the last check found not zero */
    uint32_t n, late;           /* stops since boot, late ones */
    volatile int64_t since_us;  /* a stop on its way: began then (0: none), */
    volatile int rc;            /* its last cancel, */
    volatile uint32_t running;  /* what of Tor still ran (simplego_tor_stopped) */
} s_last_stop = { .wipe_after_lock_ms = -1 };

static SemaphoreHandle_t s_ctl_mu;      /* one start or stop at a time */

static volatile uint32_t s_start_gen;   /* counts the starts (the start report's) */
static volatile int8_t s_prov = -1;     /* the noted Guard state: -1 not read yet */

/* ---- the Guard state's first start ----
 * Tor never creates a Guard state itself (docs/integration-phone.md 4): the
 * first start of a device is simplego_tor_start_cold(), which provisions an
 * empty one in "tor_state". The device notes that in its plain NVS (not the
 * profile's: the Guard state belongs to the device). An erased flash takes
 * both, so the next start is cold again. */
#define PROV_NS     "p4_tor"
#define PROV_KEY    "guards"

static bool prov_get(void)
{
    nvs_handle_t h;
    uint8_t v = 0;
    if (s_prov >= 0) return s_prov == 1;
    esp_err_t e = nvs_open(PROV_NS, NVS_READONLY, &h);
    if (e == ESP_ERR_NVS_NOT_FOUND) s_prov = 0;     /* never written on this device */
    if (e != ESP_OK) return false;
    e = nvs_get_u8(h, PROV_KEY, &v);
    nvs_close(h);
    if (e != ESP_OK && e != ESP_ERR_NVS_NOT_FOUND) return false;
    s_prov = (e == ESP_OK && v == 1) ? 1 : 0;
    return s_prov == 1;
}

static void prov_set(bool on)
{
    nvs_handle_t h;
    if (nvs_open(PROV_NS, NVS_READWRITE, &h) != ESP_OK) return;
    if (on) nvs_set_u8(h, PROV_KEY, 1);
    else nvs_erase_key(h, PROV_KEY);
    nvs_commit(h);
    nvs_close(h);
    s_prov = on ? 1 : 0;
}

/* Phone 37: a first start that ended before its note (a reset, a power cut or
 * a lock in its first seconds) leaves a begun Guard state behind, and Tor
 * then refuses to provision over it, on every later start. Nothing used it
 * yet: the partition is emptied before the next first start. Only when the
 * note is known to be missing, never when it could not be read. */
static void prov_clean(void)
{
    if (s_prov != 0) return;
    const esp_partition_t *part =
        esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "tor_state");
    if (!part) return;
    uint32_t buf[64];
    for (size_t o = 0; o < part->size; o += sizeof(buf)) {
        if (esp_partition_read(part, o, buf, sizeof(buf)) != ESP_OK) return;
        for (size_t i = 0; i < sizeof(buf) / sizeof(buf[0]); i++) {
            if (buf[i] == 0xFFFFFFFFu) continue;
            esp_err_t e = esp_partition_erase_range(part, 0, part->size);
            ESP_LOGW(TAG, "first start: a begun Guard state without its note, emptied: %s", esp_err_to_name(e));
            return;
        }
    }
}

/* The cold start provisions on Tor's thread, after simplego_tor_start_cold()
 * returned (Phone 19t run A: "Guard state provisioning failed" 0.2 s after
 * the start). Noted only if the start is not FAILED after PROV_WAIT_MS; on
 * this task (internal stack: an NVS write), the start/stop lock released. */
#define PROV_WAIT_MS 5000
static volatile bool s_prov_check;

static void prov_confirm(void)
{
    s_prov_check = false;
    sg_tor_status_public_v2_t p;
    for (int ms = 0; ms < PROV_WAIT_MS && s_tor_started; ms += 100) {
        simplego_tor_status_public_v2(&p);
        if (p.phase == SG_TOR_PHASE_BLOCKED && p.blocked == SG_TOR_BLOCKED_FAILED) break;
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    simplego_tor_status_public_v2(&p);
    if (p.phase == SG_TOR_PHASE_BLOCKED && p.blocked == SG_TOR_BLOCKED_FAILED) {
        ESP_LOGE(TAG, "first start failed: the Guard state is not noted as provisioned");
        return;
    }
    if (!s_tor_started) return;         /* stopped meanwhile: the next start is a first start */
    prov_set(true);
    ESP_LOGI(TAG, "first start: the Guard state noted as provisioned");
}

/* ---- the start report ----
 * From each start to READY (or its end), sampled every 200 ms: the phases,
 * Tor's heap (UNLOCKED class: the device is unlocked while Tor starts), the
 * largest free PSRAM block, the free PSRAM, the free internal RAM; then 15 s
 * more for the chat state that loads at READY. Numbers and phase names only. */
#define REPORT_STACK    4096            /* PSRAM: it only reads and logs */
#define REPORT_TICK_MS  200
#define REPORT_AFTER_MS 15000
#define REPORT_MAX_MS   (20 * 60 * 1000)

/* the archive's C heap (sg_tor_platform.c): now and peak, in bytes */
extern size_t tor_c_heap(size_t *out, size_t n);

typedef struct {
    size_t ps_block, ps_free, in_free;
    uint16_t heap_half_mb;
} report_low_t;

static void report_sample(report_low_t *l)
{
    size_t b = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);
    size_t f = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    size_t i = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    if (b < l->ps_block) l->ps_block = b;
    if (f < l->ps_free) l->ps_free = f;
    if (i < l->in_free) l->in_free = i;
    sg_tor_status_unlocked_v2_t u;
    simplego_tor_status_unlocked_v2(&u);
    if (u.tor_heap_half_mb != 0xFFFF && (l->heap_half_mb == 0xFFFF || u.tor_heap_half_mb > l->heap_half_mb))
        l->heap_half_mb = u.tor_heap_half_mb;
}

static void report_line(const char *what, int64_t ms, const report_low_t *l)
{
    size_t c[2] = { 0, 0 };
    tor_c_heap(c, 2);
    simplego_tor_arena_stats_t a = {0};
    simplego_tor_arena_stats(&a);
    unsigned bigp = (unsigned)a.text_peak;
    ESP_LOGI(TAG, "start report: region %u KB, peak %u, big-place peak %u, list peak %u, refused %u (busy %u)",
             (unsigned)(a.len / 1024), (unsigned)a.peak, bigp, (unsigned)a.list_peak,
             (unsigned)a.refused, (unsigned)a.busy_refused);
    ESP_LOGI(TAG, "start report: requests of 64-128 KB %u, 128-256 KB %u, 256-512 KB %u, 512 KB-1 MB %u, 1 MB or "
             "more %u; the largest below 1 MB %u", (unsigned)s_big_req[0], (unsigned)s_big_req[1],
             (unsigned)s_big_req[2], (unsigned)s_big_req[3], (unsigned)s_big_req[4], (unsigned)s_big_req_max);
    ESP_LOGI(TAG, "start report: %s after %lld ms; Tor's heap at most %u.%u MB, C heap peak %u KB; PSRAM lowest "
             "largest block %u, lowest free %u; internal lowest free %u (minimum since boot %u)", what,
             (long long)ms, l->heap_half_mb == 0xFFFF ? 0 : l->heap_half_mb / 2,
             l->heap_half_mb == 0xFFFF ? 0 : (l->heap_half_mb % 2) * 5, (unsigned)(c[1] / 1024),
             (unsigned)l->ps_block, (unsigned)l->ps_free, (unsigned)l->in_free,
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
}

static void report_task(void *arg)
{
    uint32_t gen = (uint32_t)(uintptr_t)arg;
    int64_t t0 = esp_timer_get_time();
    report_low_t l = { SIZE_MAX, SIZE_MAX, SIZE_MAX, 0xFFFF };
    uint8_t last = 0xFF;
    int64_t ready_at = 0;
    for (;;) {
        int64_t ms = (esp_timer_get_time() - t0) / 1000;
        if (gen != s_start_gen || !s_tor_started) {
            report_line(ready_at ? "stopped, READY was reached" : "stopped before READY", ms, &l);
            break;
        }
        report_sample(&l);
        sg_tor_status_public_v2_t p;
        simplego_tor_status_public_v2(&p);
        if (p.phase != last) {
            last = p.phase;
            if (p.phase == SG_TOR_PHASE_BLOCKED)
                ESP_LOGW(TAG, "start: phase blocked (reason %u) at %lld ms", p.blocked, (long long)ms);
            else
                ESP_LOGI(TAG, "start: phase %s at %lld ms, progress %u, estimate %d s", p4_tor_phase_name(p.phase),
                         (long long)ms, p.progress, p.eta_s == SG_TOR_ETA_UNKNOWN ? -1 : (int)p.eta_s);
        }
        if (!ready_at && p.phase == SG_TOR_PHASE_READY) {
            ready_at = ms;
            report_line("READY", ms, &l);
        }
        if (ready_at && ms - ready_at >= REPORT_AFTER_MS) {
            report_line("READY + 15 s (chat state loaded)", ms, &l);
            break;
        }
        if (ms > REPORT_MAX_MS) {
            report_line("no READY in 20 minutes", ms, &l);
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(REPORT_TICK_MS));
    }
    vTaskDeleteWithCaps(NULL);
}

/* ---- Phone 19x: measurements (test builds) ----
 * For the life of a start, sampled every 200 ms and logged per phase when the
 * phase changes ("TORM"): the phase's length and frame rate, the free PSRAM
 * and its largest block, the region's use, Tor's heap, the free internal RAM;
 * the stored directory's size and time when they change. "tor ram" lists the
 * tasks with an internal stack. Numbers, phase names and task names only. */
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
#include "esp_memory_utils.h"
#include "freertos/freertos_debug.h"
#include "ui_main.h"

static bool s_refresh_rule = true;      /* "tor refreshrule off|on" (until the next boot) */

static bool tor_task_name(const char *n)
{
    return strncmp(n, "tor", 3) == 0 && strcmp(n, "torreport") != 0 && strcmp(n, "tormem") != 0 &&
           strcmp(n, "tormeas") != 0 && strcmp(n, "torctl") != 0;
}

static void meas_tasks(bool list)
{
    UBaseType_t cap = uxTaskGetNumberOfTasks() + 8;
    TaskStatus_t *t = heap_caps_malloc(cap * sizeof(TaskStatus_t), MALLOC_CAP_SPIRAM);
    if (!t) return;
    uint32_t *end = heap_caps_malloc(cap * sizeof(uint32_t), MALLOC_CAP_SPIRAM);
    if (!end) {
        heap_caps_free(t);
        return;
    }
    vTaskSuspendAll();
    UBaseType_t n = uxTaskGetSystemState(t, cap, NULL);
    for (UBaseType_t i = 0; i < n; i++) {
        TaskSnapshot_t sn = {0};
        vTaskGetSnapshot(t[i].xHandle, &sn);
        end[i] = (uint32_t)(uintptr_t)sn.pxEndOfStack;
    }
    xTaskResumeAll();
    size_t in_sum = 0, in_n = 0, ps_sum = 0, ps_n = 0, tor_sum = 0, tor_n = 0;
    for (UBaseType_t i = 0; i < n; i++) {
        size_t size = (size_t)(end[i] - (uint32_t)(uintptr_t)t[i].pxStackBase);
        bool in = !esp_ptr_external_ram(t[i].pxStackBase);
        if (in) { in_sum += size; in_n++; }
        else { ps_sum += size; ps_n++; }
        if (tor_task_name(t[i].pcTaskName)) { tor_sum += size; tor_n++; }
        if (list)
            ESP_LOGI(TAG, "TORM task %-16s %s stack %6u, never used %6u", t[i].pcTaskName,   // log-ok: task names
                     in ? "internal" : "psram   ", (unsigned)size, (unsigned)t[i].usStackHighWaterMark);
    }
    heap_caps_free(end);
    heap_caps_free(t);
    ESP_LOGI(TAG, "TORM stacks: internal %u B in %u tasks, psram %u B in %u tasks, of these Tor's %u B in %u",
             (unsigned)in_sum, (unsigned)in_n, (unsigned)ps_sum, (unsigned)ps_n, (unsigned)tor_sum, (unsigned)tor_n);
    static const struct { const char *name; uint32_t caps; } C[] = {
        { "internal", MALLOC_CAP_INTERNAL },
        { "internal+dma", MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA },
        { "psram", MALLOC_CAP_SPIRAM },
    };
    for (size_t i = 0; i < 3; i++) {
        multi_heap_info_t h;
        heap_caps_get_info(&h, C[i].caps);
        ESP_LOGI(TAG, "TORM heap %s: total %u, free %u, lowest %u, largest %u, blocks %u", C[i].name,
                 (unsigned)(h.total_free_bytes + h.total_allocated_bytes), (unsigned)h.total_free_bytes,
                 (unsigned)h.minimum_free_bytes, (unsigned)h.largest_free_block, (unsigned)h.allocated_blocks);  // log-ok: heap names and numbers
    }
}

static void meas_store(uint64_t *last)
{
    DIR *d = opendir("/sdcard/tor");
    if (!d) return;
    struct dirent *e;
    struct stat st;
    char path[300];
    int files = 0;
    long bytes = 0;
    long long newest = 0;
    while ((e = readdir(d)) != NULL) {
        if (e->d_type == DT_DIR) continue;
        snprintf(path, sizeof(path), "/sdcard/tor/%s", e->d_name);
        if (stat(path, &st) != 0) continue;
        files++;
        bytes += st.st_size;
        if (st.st_mtime > newest) newest = st.st_mtime;
    }
    closedir(d);
    uint64_t sig = (uint64_t)bytes * 31 + (uint64_t)newest * 7 + files;
    if (sig == *last) return;
    *last = sig;
    ESP_LOGI(TAG, "TORM store: %d file(s), %ld bytes, newest %lld", files, bytes, newest);
}

typedef struct {
    int64_t t0;
    uint32_t f0, late0;
    size_t ps_low, blk_low, in_low, reg_max, c_max;
    uint16_t heap_max;
} meas_phase_t;

static void meas_reset(meas_phase_t *m)
{
    uint32_t gap;
    *m = (meas_phase_t){ .t0 = esp_timer_get_time(), .f0 = ui_fps_frames(),
                         .ps_low = SIZE_MAX, .blk_low = SIZE_MAX, .in_low = SIZE_MAX };
    ui_fps_gap_get(&gap, &m->late0);
}

static void meas_sample(meas_phase_t *m, bool walk)
{
    size_t f = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    size_t i = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    if (f < m->ps_low) m->ps_low = f;
    if (walk) {                 /* a walk of the heap: once a second */
        size_t b = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);
        if (b < m->blk_low) m->blk_low = b;
    }
    if (i < m->in_low) m->in_low = i;
    simplego_tor_arena_stats_t a = {0};
    if (simplego_tor_arena_stats(&a) == ESP_OK && a.used > m->reg_max) m->reg_max = a.used;
    size_t c[2] = { 0, 0 };
    tor_c_heap(c, 2);
    if (c[0] > m->c_max) m->c_max = c[0];
    sg_tor_status_unlocked_v2_t u;
    simplego_tor_status_unlocked_v2(&u);
    if (u.tor_heap_half_mb != 0xFFFF && u.tor_heap_half_mb > m->heap_max) m->heap_max = u.tor_heap_half_mb;
}

static void meas_line(const meas_phase_t *m, int phase, const char *what)
{
    uint32_t gap, late;
    ui_fps_gap_get(&gap, &late);
    int64_t ms = (esp_timer_get_time() - m->t0) / 1000;
    uint32_t fr = ui_fps_frames() - m->f0;
    ESP_LOGI(TAG, "TORM %s %s: %lld ms, %lu frames (%lld.%lld fps), %ld late; psram lowest %u, block lowest %u; "
             "region %u; Tor heap %u KB, C heap %u KB; internal lowest %u", what, p4_tor_phase_name(phase), (long long)ms,
             (unsigned long)fr, ms ? (long long)fr * 1000 / ms : 0, ms ? (long long)fr * 10000 / ms % 10 : 0,
             late >= m->late0 ? (long)(late - m->late0) : (long)late,
             (unsigned)m->ps_low, (unsigned)m->blk_low, (unsigned)m->reg_max, (unsigned)m->heap_max * 512u,
             (unsigned)(m->c_max / 1024), (unsigned)m->in_low);
}

static void meas_task(void *arg)
{
    uint32_t gen = (uint32_t)(uintptr_t)arg;
    meas_phase_t m;
    meas_reset(&m);
    int last = -1;
    uint64_t store = 0;
    uint32_t tick = 0;
    ESP_LOGI(TAG, "TORM begin: psram free %u, internal free %u",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    while (gen == s_start_gen && s_tor_started) {
        sg_tor_status_public_v2_t p;
        simplego_tor_status_public_v2(&p);
        if (p.phase != last) {
            if (last >= 0) meas_line(&m, last, "end of");
            ESP_LOGI(TAG, "TORM phase %s begins, psram free %u", p4_tor_phase_name(p.phase),
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
            if (p.phase == SG_TOR_PHASE_READY || p.phase == SG_TOR_PHASE_DIR_CONSENSUS ||
                p.phase == SG_TOR_PHASE_DIR_MICRODESCS || p.phase == SG_TOR_PHASE_DIR_UPDATE)
                meas_tasks(p.phase == SG_TOR_PHASE_READY);
            last = p.phase;
            meas_reset(&m);
        }
        meas_sample(&m, tick % 5 == 0);
        if (tick % 25 == 0) meas_store(&store);
        if (tick % 25 == 24) {      /* Phone 30: the region and the estimate, every 5 s */
            simplego_tor_region_stats_t r = {0};
            simplego_tor_region_stats(&r);
            sg_tor_eta_t e = {0};
            simplego_tor_status_eta(&e);
            ESP_LOGI(TAG, "TORM reg %s: used %u, peak %u, largest free %u, blocks %u, refused %u, escaped %u (live %u), "
                     "at start %u; eta %u s, uncertain %u; internal free %u, min %u", p4_tor_phase_name(last),
                     (unsigned)r.used, (unsigned)r.peak, (unsigned)r.largest_free, (unsigned)r.blocks,
                     (unsigned)r.refused, (unsigned)r.escaped, (unsigned)r.escaped_live, (unsigned)r.used_at_start,
                     (unsigned)e.eta_s, (unsigned)e.uncertain, (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                     (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
        }
        if (++tick % 300 == 0) meas_line(&m, last, "in");     /* every minute */
        vTaskDelay(pdMS_TO_TICKS(200));
    }
    if (last >= 0) meas_line(&m, last, "stopped in");
    vTaskDeleteWithCaps(NULL);
}
#endif

static int32_t since_ms(int64_t t0)
{
    return (int32_t)((esp_timer_get_time() - t0) / 1000);
}

/* Tor's stop, on the control task (nobody's lock waits for it): the cancel,
 * then Tor's own "stopped", then the wipe of the region. However late the
 * stop is, it is waited for: the region is never wiped while anything of Tor
 * runs, and no start begins before (s_stops_pending). */
static void stop_tor(void)
{
    int64_t t0 = esp_timer_get_time();
    int64_t said = 0;
    int32_t cancel_ms = -1;
    int rc = -1;
    simplego_tor_stopped_t st = {0};
    s_last_stop.since_us = t0;
    for (;;) {
        if (rc != 0) {
            rc = sgtor_start_cancel(TORCTL_CANCEL_MS);
            if (rc == 0) {
                cancel_ms = since_ms(t0);
                s_tor_started = false;
            }
        }
        bool stopped = simplego_tor_stopped(&st) == ESP_OK;
        s_last_stop.rc = rc;
        s_last_stop.running = st.running;
        if (rc == 0 && stopped) break;
        int64_t now = esp_timer_get_time();
        if (since_ms(t0) >= (int32_t)P4_TOR_STOP_LATE_MS && now - said >= (int64_t)TORCTL_LATE_LOG_MS * 1000) {
            if (!said) s_last_stop.late++;
            said = now;
            ESP_LOGW(TAG, "Tor's stop is late: %ld ms (cancel rc %d; still running 0x%lx, tasks %u, threads %u, "
                     "directory work %u)", (long)since_ms(t0), rc, (unsigned long)st.running, (unsigned)st.tasks,
                     (unsigned)st.threads, (unsigned)st.dir_work);
        }
        vTaskDelay(pdMS_TO_TICKS(TORCTL_POLL_MS));
    }
    s_last_stop.since_us = 0;
    s_last_stop.n++;
    s_last_stop.cancel_ms = cancel_ms;
    s_last_stop.stopped_ms = since_ms(t0);
    s_last_stop.wiped = 0;
    s_last_stop.wiped_ms = s_last_stop.wipe_after_lock_ms = -1;
    s_last_stop.left_blocks = s_last_stop.left_bytes = 0;
    ESP_LOGI(TAG, "Tor stopped in %ld ms (cancel %ld ms)", (long)s_last_stop.stopped_ms, (long)cancel_ms);
    if (!s_arena_set || !s_region) return;
    /* the region is a heap with its own records: Tor's wipe zeroes every free
     * byte and checks itself (never memset). It runs after every stop, also
     * one that ends in the background while the device is locked. */
    int64_t z = esp_timer_get_time();
    simplego_tor_region_wipe_t w;
    esp_err_t wr;
    int tries = 0;
    do {
        /* a lock takes the Wi-Fi down meanwhile, and Tor's link row uses the
         * region for a moment: its bytes fail the wipe's own check. Wiped
         * again until that check finds every free byte zero */
        if (tries) vTaskDelay(pdMS_TO_TICKS(TORCTL_WIPE_GAP_MS));
        memset(&w, 0, sizeof(w));
        wr = simplego_tor_region_wipe(&w);
    } while (++tries < TORCTL_WIPE_TRIES && wr != ESP_OK);
    s_last_stop.wiped = wr == ESP_OK ? 1 : -1;
    s_last_stop.wiped_ms = since_ms(t0);
    s_last_stop.left_blocks = (uint32_t)w.left_blocks;
    s_last_stop.left_bytes = (uint32_t)w.left_bytes;
    s_last_stop.wipe_tries = (uint8_t)tries;
    s_last_stop.not_wiped = (uint32_t)w.not_wiped;
    s_last_stop.intact = w.intact != 0;
    int64_t lk0 = s_lock_stop_us;
    if (lk0) {
        s_last_stop.wipe_after_lock_ms = since_ms(lk0);
        ESP_LOGI(TAG, "TORWIPE the region wiped %ld ms after the lock began Tor's stop",
                 (long)s_last_stop.wipe_after_lock_ms);
    }
    ESP_LOGI(TAG, "Tor region wipe %s in %ld ms (%d tries): wiped %u, not_wiped %u, intact %u, left %u blocks / %u B, "
             "threads_alive %u, escaped_live %u", wr == ESP_OK ? "ok" : esp_err_to_name(wr), (long)since_ms(z), tries,
             (unsigned)w.wiped, (unsigned)w.not_wiped, (unsigned)w.intact, (unsigned)w.left_blocks,
             (unsigned)w.left_bytes, (unsigned)w.threads_alive, (unsigned)w.escaped_live);
}

static void ctl_task(void *arg)
{
    ctl_op_t op = (ctl_op_t)(uintptr_t)arg;
    xSemaphoreTake(s_ctl_mu, portMAX_DELAY);
    if (op == CTL_STOP) {
        /* also what a start that failed left running */
        simplego_tor_stopped_t st;
        if (s_tor_started || simplego_tor_stopped(&st) != ESP_OK) stop_tor();
    } else if (!s_tor_started && !s_offline && s_strict) {
        /* the region goes to Tor before its first start; without one (DIRECT
         * at boot, no free 7 MiB block now) Tor does not start: the screen
         * says BLOCKED, memory, and the next boot reserves it */
        if (lab_noregion()) {
            s_arena_set = true;         /* lab: Tor allocates as 0.112.0, no region */
            ESP_LOGW(TAG, "Tor region: LAB, no region (tor region off)");
        }
        if (!s_arena_set) {
            if (!s_region) region_take();
            if (s_region && simplego_tor_set_arena(s_region, s_region_len) == ESP_OK) {
                s_arena_set = true;
                ESP_LOGI(TAG, "Tor region handed over: %u KB", (unsigned)(s_region_len / 1024));
            } else {
                ESP_LOGW(TAG, "Tor region: %s, Tor does not start until the next boot", s_region ? "refused" : "none");
                if (op == CTL_START) s_start_queued = false;
                xSemaphoreGive(s_ctl_mu);
                vTaskDelete(NULL);
                return;
            }
        }
        bool cold = !prov_get();
        /* Phone 19w: the memory first (the broker frees what nothing shows);
         * short: BLOCKED, reason MEMORY, and a new try every MEM_RETRY_MS */
        if (!tor_need(cold || s_need_cold || !dir_stored() ? NEED_K_COLD : NEED_K_WARM, "Tor's start")) {
            s_mem_blocked = true;
            mem_retry_arm(true);
            s_start_queued = false;
            xSemaphoreGive(s_ctl_mu);
            vTaskDelete(NULL);
            return;
        }
        s_mem_blocked = false;
        mem_retry_arm(false);
        memset((void *)s_big_req, 0, sizeof(s_big_req));
        s_big_req_max = 0;
        if (cold) prov_clean();
        int rc = cold ? simplego_tor_start_cold() : simplego_tor_start();
        s_tor_started = rc == 0;
        if (cold && rc == 0) s_prov_check = true;
        ESP_LOGI(TAG, "Tor's start begins (rc %d%s)", rc, cold ? ", first start: an empty Guard state" : "");
        if (s_tor_started) {
            s_start_gen++;
            if (xTaskCreatePinnedToCoreWithCaps(report_task, "torreport", REPORT_STACK,
                                                (void *)(uintptr_t)s_start_gen, 2, NULL, tskNO_AFFINITY,
                                                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS)
                ESP_LOGW(TAG, "no start report");
            /* Phone 19w: the heavy phases for the broker (its need takes
             * the LVGL lock: a stack of its own, in PSRAM) */
            if (xTaskCreatePinnedToCoreWithCaps(memwatch_task, "tormem", 4096, (void *)(uintptr_t)s_start_gen, 2,
                                                NULL, tskNO_AFFINITY, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS)
                ESP_LOGW(TAG, "no memory watch for Tor");
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
            if (xTaskCreatePinnedToCoreWithCaps(meas_task, "tormeas", 6144, (void *)(uintptr_t)s_start_gen, 2,
                                                NULL, tskNO_AFFINITY, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS)
                ESP_LOGW(TAG, "no measurement task");
#endif
        }
    }
    if (op == CTL_START) s_start_queued = false;
    if (op == CTL_STOP) s_lock_stop_us = 0;
    bool again = false;
    if (op == CTL_STOP) {
        portENTER_CRITICAL(&s_stop_mux);
        s_stops_pending--;
        again = s_stops_pending == 0 && s_start_after_stop;
        if (s_stops_pending == 0) s_start_after_stop = false;
        portEXIT_CRITICAL(&s_stop_mux);
    }
    xSemaphoreGive(s_ctl_mu);
    if (op == CTL_STOP) {               /* PSRAM stack: never prov_confirm() (NVS) */
        if (p4_tor_stop_over() && s_stopped_fn) s_stopped_fn();
        if (again && s_strict && !s_offline) {
            ESP_LOGI(TAG, "the start that waited for the stop begins");
            ctl(CTL_START);
        }
        vTaskDeleteWithCaps(NULL);
        return;
    }
    if (s_prov_check) prov_confirm();
    vTaskDelete(NULL);
}

static bool ctl(ctl_op_t op)
{
    if (!s_ctl_mu) return false;
    if (op == CTL_START) {
        /* the unlock asks twice (p4_tor_begin, then the stored mode in
         * simplego_core_load): one start task, not two stacks at once */
        if (s_stops_pending > 0) {
            s_start_after_stop = true;
            ESP_LOGI(TAG, "Tor is still stopping: the start follows the stop");
            return true;
        }
        if (s_tor_started || s_start_queued) return true;
        s_start_queued = true;
    }
    if (op == CTL_STOP) {
        /* Phone 30: a stop on its way is the stop (no start can come before it
         * has ended); a second task would only wait behind it */
        portENTER_CRITICAL(&s_stop_mux);
        bool on_its_way = s_stops_pending > 0;
        if (!on_its_way) s_stops_pending = 1;
        portEXIT_CRITICAL(&s_stop_mux);
        if (on_its_way) return true;
    }
    uint32_t stack = op == CTL_START && s_prov == 1 ? TORCTL_START_STACK : TORCTL_STACK;
    BaseType_t made = op == CTL_STOP
        ? xTaskCreatePinnedToCoreWithCaps(ctl_task, "torctl", stack, (void *)(uintptr_t)op, 4, NULL,
                                          tskNO_AFFINITY, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
        : xTaskCreatePinnedToCore(ctl_task, "torctl", stack, (void *)(uintptr_t)op, 4, NULL, tskNO_AFFINITY);
    if (made != pdPASS) {
        ESP_LOGE(TAG, "no task for Tor's %s", op == CTL_STOP ? "stop" : "start");
        if (op == CTL_START) s_start_queued = false;
        if (op == CTL_STOP) {
            portENTER_CRITICAL(&s_stop_mux);
            s_stops_pending--;
            portEXIT_CRITICAL(&s_stop_mux);
        }
        return false;
    }
    return true;
}

/* ---- Phone 19w: Tor's memory before a phase ---- */

/* the stored directory is on the card (a warm start; a stored one that is
 * too old for a diff is found when the start begins to fetch a whole
 * consensus: memwatch_task) */
static volatile int16_t s_dir_age_min = -1;     /* as Tor last reported it (minutes, -1: not known) */

static bool dir_stored(void)
{
    DIR *d = opendir("/sdcard/tor");
    if (!d) return false;
    struct dirent *e;
    bool any = false;
    while (!any && (e = readdir(d)) != NULL) any = e->d_type != DT_DIR;
    closedir(d);
    return any;
}

static const char *const NEED_KIND[] = { "cold", "warm", "refresh", "identity" };

/* Phone 30: judged inside Tor's region alone. False: no region is set (the
 * broker's rule applies). why NULL: no log line. */
static bool region_need(need_kind_t k, const char *why, bool *met)
{
    static const sg_tor_need_kind_t KIND[] = { SG_TOR_NEED_COLD, SG_TOR_NEED_WARM, SG_TOR_NEED_REFRESH,
                                               SG_TOR_NEED_IDENTITY };
    simplego_tor_need_t n;
    if (simplego_tor_need(KIND[k], s_tor_started, &n) != ESP_OK) return false;
    *met = n.met != 0;
    if (!why) return true;
    if (n.met)
        ESP_LOGI(TAG, "memory for %s (%s), in the region: needs %u KB, has %u KB; block %u KB, largest %u KB: met",
                 why, NEED_KIND[k], (unsigned)(n.need / 1024), (unsigned)(n.have / 1024),
                 (unsigned)(n.block_need / 1024), (unsigned)(n.largest / 1024));
    else
        ESP_LOGW(TAG, "memory for %s (%s), in the region: needs %u KB, has %u KB, short by %u KB; block %u KB, "
                 "largest %u KB: SHORT", why, NEED_KIND[k], (unsigned)(n.need / 1024), (unsigned)(n.have / 1024),
                 (unsigned)(n.short_by / 1024), (unsigned)(n.block_need / 1024), (unsigned)(n.largest / 1024));
    return true;
}

static bool tor_need(need_kind_t k, const char *why)
{
    if (!p4_broker_enabled()) return true;      /* tests: no check (as before Phone 19w) */
    bool met;
    if (region_need(k, why, &met)) return met;
    static const size_t TOTAL[] = { NEED_COLD, NEED_WARM, NEED_REFRESH, NEED_IDENTITY };
    size_t have = 0;
    if (k != NEED_K_REFRESH && k != NEED_K_IDENTITY && s_tor_started) {
        sg_tor_status_unlocked_v2_t u;
        simplego_tor_status_unlocked_v2(&u);
        if (u.tor_heap_half_mb != 0xFFFF) have = (size_t)u.tor_heap_half_mb * 512u * 1024u;
    }
    size_t need = TOTAL[k] > have ? TOTAL[k] - have : 0;
    /* a block of the region's threshold only for a start (the refresh's
     * and a new identity's large blocks go to the region) */
    size_t blk = k == NEED_K_REFRESH || k == NEED_K_IDENTITY ? 0 : NEED_BLOCK;
    bool ok = p4_broker_need_tor(need, blk, why, 2000);
    size_t f = heap_caps_get_free_size(MALLOC_CAP_SPIRAM), b = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);
    uint32_t nbig = 0;
    size_t big = p4_broker_big_free(&nbig);
    ESP_LOGI(TAG, "memory for %s (%s): Tor needs %u KB with %u KB held, block %u KB; free %u KB, block %u KB, "
             "in blocks of 256 KB or more %u KB (%u): %s%s",
             why, NEED_KIND[k], (unsigned)(TOTAL[k] / 1024), (unsigned)(have / 1024), (unsigned)(NEED_BLOCK / 1024),
             (unsigned)(f / 1024), (unsigned)(b / 1024), (unsigned)(big / 1024), (unsigned)nbig, ok ? "met" : "SHORT",
             ok ? "" : b < blk && f >= need ? " (no block large enough)" : "");
    if (!ok) ESP_LOGW(TAG, "memory for %s: short by %u KB", why, (unsigned)((need > f ? need - f : 0) / 1024));
    return ok;
}

/* a new try of a start that waits for memory: a cheap look every
 * MEM_RETRY_MS, a full try every 20th (it logs) */
static esp_timer_handle_t s_mem_retry;
static uint32_t s_mem_tries;

static void mem_retry_cb(void *arg)
{
    (void)arg;
    if (!s_mem_blocked || s_tor_started || s_start_queued || s_offline || !s_strict) return;
    bool cold = !prov_get() || s_need_cold || !dir_stored();
    bool met;
    if (!region_need(cold ? NEED_K_COLD : NEED_K_WARM, NULL, &met))
        met = p4_broker_met(cold ? NEED_COLD : NEED_WARM, NEED_BLOCK);
    if (++s_mem_tries % 20 != 0 && !met) return;
    ESP_LOGI(TAG, "Tor waits for memory: trying the start again (try %lu)", (unsigned long)s_mem_tries);
    ctl(CTL_START);
}

static void mem_retry_arm(bool on)
{
    if (!s_mem_retry) {
        const esp_timer_create_args_t a = { .callback = mem_retry_cb, .name = "tormemretry" };
        if (esp_timer_create(&a, &s_mem_retry) != ESP_OK) return;
    }
    if (on && !esp_timer_is_active(s_mem_retry)) {
        s_mem_tries = 0;
        esp_timer_start_periodic(s_mem_retry, (uint64_t)MEM_RETRY_MS * 1000);
    } else if (!on && esp_timer_is_active(s_mem_retry)) {
        esp_timer_stop(s_mem_retry);
    }
}

/* Tor's heavy phases while it runs: the start until READY, the directory
 * refresh, a reconnect (a new identity). Pressure on meanwhile; the refresh
 * asks the broker as it begins, and if its memory cannot be found Tor stops
 * cleanly and waits (BLOCKED, MEMORY) instead of failing an allocation. */
#define MEMWATCH_MS     250

static bool refresh_rule(void)
{
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
    return s_refresh_rule;
#else
    return true;
#endif
}

static void memwatch_task(void *arg)
{
    uint32_t gen = (uint32_t)(uintptr_t)arg;
    uint8_t last = 0xFF;
    int64_t blocked_t0 = 0;
    while (gen == s_start_gen && s_tor_started) {
        sg_tor_status_public_v2_t p;
        simplego_tor_status_public_v2(&p);
        /* Phone 19z5: Tor's own BLOCKED, reason MEMORY (the Phone's own admission has its retry) */
        if (p.phase == SG_TOR_PHASE_BLOCKED && p.blocked == SG_TOR_BLOCKED_MEMORY && !s_mem_blocked) {
            int64_t now = esp_timer_get_time();
            if (!blocked_t0) blocked_t0 = now;
            if (now - blocked_t0 >= (int64_t)BLOCKED_RETRY_MS * 1000 && s_blocked_retries < 2) {
                s_blocked_retries++;
                ESP_LOGW(TAG, "Tor is BLOCKED (memory) for 30 s: stop and start again (retry %u of 2)",
                         (unsigned)s_blocked_retries);
                s_start_after_stop = true;
                ctl(CTL_STOP);
                break;
            }
        } else {
            blocked_t0 = 0;
        }
        if (p.phase != last) {
            bool heavy = p.phase != SG_TOR_PHASE_READY;
            p4_broker_pressure(heavy, p4_tor_phase_name(p.phase));
            /* a start that fetches a whole consensus (the stored one is gone
             * or too old, which a start after a boot cannot know before) needs
             * a cold start's memory; the refresh its own */
            bool consensus = p.phase == SG_TOR_PHASE_DIR_CONSENSUS;
            if ((consensus && !tor_need(NEED_K_COLD, "Tor's consensus download")) ||
                (p.phase == SG_TOR_PHASE_DIR_UPDATE && refresh_rule() && !tor_need(NEED_K_REFRESH, "Tor's directory refresh"))) {
                ESP_LOGW(TAG, "the memory for Tor's %s is not there: Tor stops and waits (BLOCKED, MEMORY)",
                         consensus ? "consensus download" : "refresh");
                if (consensus) s_need_cold = true;
                s_mem_blocked = true;
                ctl(CTL_STOP);
                mem_retry_arm(true);
                break;
            }
            if (p.phase == SG_TOR_PHASE_READY) s_need_cold = false;
            last = p.phase;
        }
        if (p.phase == SG_TOR_PHASE_READY || p.phase == SG_TOR_PHASE_DIR_UPDATE) {
            sg_tor_status_unlocked_v2_t u;
            simplego_tor_status_unlocked_v2(&u);
            s_dir_age_min = u.dir_age_min;
        }
        vTaskDelay(pdMS_TO_TICKS(MEMWATCH_MS));
    }
    p4_broker_pressure(false, "Tor stopped");
    vTaskDeleteWithCaps(NULL);
}

/* ---- the last chance: an allocation of Tor's found no room ----
 * The archive's global allocator calls lab_alloc and lab_realloc
 * (sg_tor_platform.c); the link wraps them (device.cmake). A null would end
 * in Rust's allocation abort, so first the broker frees what nothing shows
 * and the allocation is tried once more. */
extern void *__real_lab_alloc(size_t bytes, size_t alignment);
extern void *__real_lab_realloc(void *p, size_t bytes);
static volatile uint32_t s_rescue_n, s_rescue_ok;
static void big_req(size_t bytes)
{
    if (bytes < 65536) return;
    int k = bytes < 131072 ? 0 : bytes < 262144 ? 1 : bytes < 524288 ? 2 : bytes < 1048576 ? 3 : 4;
    s_big_req[k]++;
    if (k < 4 && bytes > s_big_req_max) s_big_req_max = bytes;
}

static bool rescue(size_t bytes, size_t align)
{
    s_rescue_n++;
    size_t f = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    ESP_LOGW(TAG, "Tor's allocation of %u B found no room (free %u KB, block %u KB): asking the broker",
             (unsigned)bytes, (unsigned)(f / 1024),
             (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) / 1024));
    return p4_broker_need_tor(f + bytes, bytes + align + 64, "Tor's allocation", 500);
}

void *__wrap_lab_alloc(size_t bytes, size_t alignment)
{
    big_req(bytes);
    void *p = __real_lab_alloc(bytes, alignment);
    if (p || !bytes) return p;
    rescue(bytes, alignment);
    p = __real_lab_alloc(bytes, alignment);
    if (p) s_rescue_ok++;
    else ESP_LOGE(TAG, "Tor's allocation of %u B: still no room", (unsigned)bytes);
    return p;
}

void *__wrap_lab_realloc(void *old, size_t bytes)
{
    big_req(bytes);
    void *p = __real_lab_realloc(old, bytes);
    if (p || !bytes) return p;
    rescue(bytes, 16);
    p = __real_lab_realloc(old, bytes);
    if (p) s_rescue_ok++;
    else ESP_LOGE(TAG, "Tor's reallocation to %u B: still no room", (unsigned)bytes);
    return p;
}
#else
static bool tor_need(need_kind_t k, const char *why)
{
    (void)k;
    (void)why;
    return true;
}
static void mem_retry_arm(bool on)
{
    (void)on;
}
#endif

/* Phone 19u: Tor's region (see region_take) */

/* Test builds: "tor region off|on" (stored in plain NVS, next boot): no
 * region at all, Tor allocates as 0.112.0; a lab aid to get a stored
 * directory while the region build cannot finish a refresh */
static bool lab_noregion(void)
{
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE && P4_TOR_LINKED
    static int8_t v = -1;
    if (v < 0) {
        nvs_handle_t h;
        uint8_t b = 0;
        v = 0;
        if (nvs_open("p4_tor", NVS_READONLY, &h) == ESP_OK) {
            if (nvs_get_u8(h, "labnoreg", &b) == ESP_OK && b == 1) v = 1;
            nvs_close(h);
        }
    }
    return v == 1;
#else
    return false;
#endif
}

static bool region_take(void)
{
#if P4_TOR_LINKED
    if (lab_noregion()) return false;
    if (s_region) return true;
    s_region = heap_caps_aligned_calloc(16, 1, P4_TOR_REGION_BYTES, MALLOC_CAP_SPIRAM);
    if (!s_region) return false;
    s_region_len = P4_TOR_REGION_BYTES;
    return true;
#else
    return false;
#endif
}

/* At boot, before anything fragments the PSRAM: only when Tor is to run
 * (the stored mode is TOR_STRICT; with the Tor App: "the App is active") */
/* ---- template release 1: the Tor App ---- */

#define APP_NS      "p4_tor"
#define APP_REMOVED "removed"

bool p4_tor_linked(void)
{
    return P4_TOR_LINKED;
}

bool p4_tor_app_removed(void)
{
    nvs_handle_t h;
    uint8_t v = 0;
    if (nvs_open(APP_NS, NVS_READONLY, &h) != ESP_OK) return false;
    esp_err_t e = nvs_get_u8(h, APP_REMOVED, &v);
    nvs_close(h);
    return e == ESP_OK && v == 1;
}

void p4_tor_app_set_removed(bool on)
{
    nvs_handle_t h;
    if (nvs_open(APP_NS, NVS_READWRITE, &h) != ESP_OK) return;
    if (on) nvs_set_u8(h, APP_REMOVED, 1);
    else nvs_erase_key(h, APP_REMOVED);
    nvs_commit(h);
    nvs_close(h);
    ESP_LOGI(TAG, "Tor App %s", on ? "noted removed" : "installed again");
}

bool p4_tor_stopped(void)
{
#if P4_TOR_LINKED
    /* a stop on its way ends with the wipe; only without one is Tor itself
     * asked (never two tasks at once: its list of tasks is one static) */
    if (s_tor_started || s_start_queued || s_stops_pending != 0) return false;
    simplego_tor_stopped_t st;
    return simplego_tor_stopped(&st) == ESP_OK;
#else
    return true;
#endif
}

bool p4_tor_stop_over(void)
{
#if P4_TOR_LINKED
    /* the control task's stop ends only with Tor's own "stopped" */
    return !s_tor_started && !s_start_queued && s_stops_pending == 0;
#else
    return true;
#endif
}

/* Phone 33: a caller of p4_tor_stop_wait_ms is in its loop */
static volatile bool s_stop_waiting;
static void (*s_stop_wait_fn)(void);

bool p4_tor_stop_waiting(void)
{
    return s_stop_waiting;
}

void p4_tor_on_stopped(void (*fn)(void))
{
    s_stopped_fn = fn;
}

void p4_tor_on_stop_wait(void (*fn)(void))
{
    s_stop_wait_fn = fn;
}

#if P4_TOR_LINKED
static void stop_waiting_set(bool on)
{
    s_stop_waiting = on;
    if (s_stop_wait_fn) s_stop_wait_fn();
}
#endif

bool p4_tor_stop_wait_ms(uint32_t ms)
{
#if P4_TOR_LINKED
    int64_t t0 = esp_timer_get_time();
    if (!p4_tor_stopped()) {
        ctl(CTL_STOP);
        stop_waiting_set(true);
        while (!p4_tor_stopped() && esp_timer_get_time() - t0 < (int64_t)ms * 1000) vTaskDelay(pdMS_TO_TICKS(100));
        stop_waiting_set(false);
    }
    bool ok = p4_tor_stopped();
    ESP_LOGI(TAG, "Tor App: Tor %s (waited %ld ms of %lu)", ok ? "stopped" : "has NOT stopped yet",
             (long)since_ms(t0), (unsigned long)ms);
    return ok;
#else
    (void)ms;
    return true;
#endif
}

int p4_tor_app_wipe(void)
{
#if P4_TOR_LINKED
    if (simplego_core_transport_mode() == SG_TRANSPORT_TOR_STRICT) {
        ESP_LOGW(TAG, "Tor App: not wiped, Tor is still to run (TOR_STRICT)");
        return -1;
    }
    /* Phone 26: a stop still on its way is waited for */
    if (!p4_tor_stop_wait_ms(P4_TOR_STOP_WAIT_MS)) {
        ESP_LOGW(TAG, "Tor App: not wiped, Tor still runs");
        return -1;
    }
    /* the Guard state: the whole partition, and the note that it exists */
    const esp_partition_t *part =
        esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "tor_state");
    esp_err_t e = part ? esp_partition_erase_range(part, 0, part->size) : ESP_ERR_NOT_FOUND;
    prov_set(false);
    /* the stored directory */
    int n = 0, failed = 0;
    DIR *d = opendir("/sdcard/tor");
    if (d) {
        struct dirent *de;
        char path[300];
        while ((de = readdir(d)) != NULL) {
            if (de->d_type == DT_DIR) continue;
            snprintf(path, sizeof(path), "/sdcard/tor/%s", de->d_name);
            if (unlink(path) == 0) n++;
            else failed++;
        }
        closedir(d);
    }
    ESP_LOGI(TAG, "Tor App wiped: Guard state %s, directory %d file(s) removed, %d failed",
             e == ESP_OK ? "erased" : e == ESP_ERR_NOT_FOUND ? "not on this device" : "NOT erased", n, failed);
    return (e == ESP_OK || e == ESP_ERR_NOT_FOUND) && failed == 0 ? 0 : -1;
#else
    ESP_LOGI(TAG, "Tor App wiped (not in this build: no data)");
    return 0;
#endif
}

bool p4_tor_region_reserve(void)
{
#if P4_TOR_LINKED
    if (s_region) return true;
    nvs_flash_init();           /* the stored mode is in plain NVS; a no-op if already up */
    /* template release 1: only while the Tor App is active (TOR_STRICT)
     * and not removed */
    if (p4_tor_app_removed() || !simplego_core_stored_tor_strict()) return false;
    return region_take();
#else
    return false;
#endif
}

void p4_tor_arena_log(void)
{
#if P4_TOR_LINKED
    simplego_tor_arena_stats_t a = {0};
    if (simplego_tor_arena_stats(&a) != ESP_OK) {
        ESP_LOGI(TAG, "arena: none");
        return;
    }
    unsigned bigp = (unsigned)a.text_peak;
    ESP_LOGI(TAG, "arena: len %u, used %u, peak %u, largest free %u, big-place peak %u, list peak %u, refused %u (busy %u), "
             "biggest %u", (unsigned)a.len, (unsigned)a.used, (unsigned)a.peak, (unsigned)a.largest_free,
             bigp, (unsigned)a.list_peak, (unsigned)a.refused, (unsigned)a.busy_refused,
             (unsigned)a.biggest);
#else
    ESP_LOGI(TAG, "arena: not in this build");
#endif
}

bool p4_tor_region(void **base, size_t *len)
{
    if (base) *base = s_region;
    if (len) *len = s_region_len;
    return s_region != NULL;
}

void p4_tor_init(void)
{
#if P4_TOR_LINKED
    s_ctl_mu = xSemaphoreCreateMutex();
    /* Phone 19z5: the region before Tor's init (its first blocks must land in
     * it); p4_tor_region_reserve() took it at boot when the Tor App is active */
    if (s_region && !lab_noregion() && !s_arena_set && simplego_tor_set_arena(s_region, s_region_len) == ESP_OK) {
        s_arena_set = true;
        ESP_LOGI(TAG, "Tor region handed over before init: %u KB", (unsigned)(s_region_len / 1024));
    }
    /* the store (/sdcard/tor) and the start ceiling come from Kconfig */
    simplego_tor_init();
    /* Phone 19t: the leak counters from lwIP (sg_netleaks.h); what tells
     * Tor's own connects apart is set in p4_tor_register() */
    simplego_tor_status_set_net_counts(sg_netleaks_get);
    simplego_tor_status_init();
    ESP_LOGI(TAG, "Tor linked: start ceiling %d KiB", CONFIG_SIMPLEGO_TOR_START_CEILING_KB);
#endif
}

void p4_tor_register(void)
{
#if P4_TOR_LINKED
    /* after simplego_core_init(): in a test build this replaces the
     * fault-injecting test transport, so TOR_STRICT is real Tor */
    simplego_core_register_tor_transport(simplego_tor_transport());
    /* Phone 30: a lock resets the core's static state, this pointer with it:
     * set again with every core start, or each connect of Tor's own after an
     * unlock counts as a leak. A connect to a target Tor did not connect to,
     * DNS lookups and UDP other than DHCP are what counts. */
    sg_netleaks_set_classifier(sgtor_service_is_tor_target);
#endif
}

void p4_tor_mode(bool strict)
{
    s_strict = strict;
#if P4_TOR_LINKED
    if (strict) ctl(CTL_START);
    else ctl(CTL_STOP);
#else
    (void)strict;
#endif
}

void p4_tor_link(bool up)
{
#if P4_TOR_LINKED
    simplego_tor_status_link(up, SG_TOR_LINK_WIFI);
    if (!up) simplego_tor_network_changed(false);
#else
    (void)up;
#endif
}

void p4_tor_ip(bool up)
{
#if P4_TOR_LINKED
    simplego_tor_network_changed(up);
#else
    (void)up;
#endif
}

#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE && P4_TOR_LINKED
#define TOR_DIR         "/sdcard/tor"
#define TOR_DIR_KEPT    "/sdcard/torkeep"

/* the files of a folder; how many (0 without it) */
static int dir_files(const char *dir)
{
    int n = 0;
    DIR *d = opendir(dir);
    if (!d) return 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (e->d_type != DT_DIR) n++;
    }
    closedir(d);
    return n;
}

/* the files of a folder removed; how many */
static int dir_empty(const char *dir, int *failed)
{
    int n = 0;
    DIR *d = opendir(dir);
    if (!d) return 0;
    struct dirent *e;
    char path[300];
    while ((e = readdir(d)) != NULL) {
        if (e->d_type == DT_DIR) continue;
        snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
        if (unlink(path) == 0) n++;
        else (*failed)++;
    }
    closedir(d);
    return n;
}

/* the files of a folder copied into another one; how many */
static int dir_copy(const char *from, const char *to, int *failed)
{
    enum { CHUNK = 32 * 1024 };
    int n = 0;
    uint8_t *buf = heap_caps_malloc(CHUNK, MALLOC_CAP_SPIRAM);
    mkdir(to, 0775);
    DIR *d = buf ? opendir(from) : NULL;
    if (!d) {
        (*failed)++;
        free(buf);
        return 0;
    }
    struct dirent *e;
    char path[300];
    while ((e = readdir(d)) != NULL) {
        if (e->d_type == DT_DIR) continue;
        snprintf(path, sizeof(path), "%s/%s", from, e->d_name);
        FILE *in = fopen(path, "rb");
        snprintf(path, sizeof(path), "%s/%s", to, e->d_name);
        FILE *out = fopen(path, "wb");
        bool ok = in && out;
        size_t got;
        while (ok && (got = fread(buf, 1, CHUNK, in)) > 0) ok = fwrite(buf, 1, got, out) == got;
        if (in) {
            ok = ok && !ferror(in);
            fclose(in);
        }
        if (out && fclose(out) != 0) ok = false;
        if (ok) n++;
        else (*failed)++;
    }
    closedir(d);
    free(buf);
    return n;
}
#endif

/* Test console "tor [cold|dirclear|data]": the real Tor's state (phase
 * names and numbers only); cold: the next start provisions an empty Guard
 * state; dirkeep, dirback, dirdrop: the stored directory copied aside, put
 * back, the copy removed; dirclear: the stored directory on the card goes (Tor stopped
 * only); data: what Tor keeps on the device, counted (Phone 22a) */
void p4_tor_console(const char *arg)
{
    while (*arg == ' ') arg++;
#if P4_TOR_LINKED
    if (strcmp(arg, "cold") == 0) {
        prov_set(false);
        ESP_LOGI(TAG, "tor: the next start is a first start (empty Guard state)");
        return;
    }
    if (strcmp(arg, "region off") == 0 || strcmp(arg, "region on") == 0) {
        nvs_handle_t h;
        if (nvs_open("p4_tor", NVS_READWRITE, &h) == ESP_OK) {
            nvs_set_u8(h, "labnoreg", arg[7] == 'o' && arg[8] == 'f' ? 1 : 0);
            nvs_commit(h);
            nvs_close(h);
        }
        ESP_LOGW(TAG, "tor: region %s from the next boot", arg + 7);
        return;
    }
    if (strcmp(arg, "stopstate") == 0) {
        ESP_LOGI(TAG, "TORSTOP #%lu (%lu late): cancel %ld ms, stopped %ld ms, region %s %ld ms, %ld ms after the lock, "
                 "left %lu blocks / %lu B; now: started %d, start queued %d, stops pending %d, tasks %u",
                 (unsigned long)s_last_stop.n, (unsigned long)s_last_stop.late, (long)s_last_stop.cancel_ms,
                 (long)s_last_stop.stopped_ms, s_last_stop.wiped > 0 ? "wiped" : s_last_stop.wiped < 0 ? "WIPE FAILED"
                 : "NOT WIPED", (long)s_last_stop.wiped_ms, (long)s_last_stop.wipe_after_lock_ms,
                 (unsigned long)s_last_stop.left_blocks, (unsigned long)s_last_stop.left_bytes, s_tor_started,
                 s_start_queued, s_stops_pending, (unsigned)uxTaskGetNumberOfTasks());
        ESP_LOGI(TAG, "TORSTOP wipe: %u tries, not wiped %lu B, heap %s", s_last_stop.wipe_tries,
                 (unsigned long)s_last_stop.not_wiped, s_last_stop.intact ? "intact" : "not checked or damaged");
        if (s_last_stop.since_us)
            ESP_LOGI(TAG, "TORSTOP on its way: %ld ms, cancel rc %d, still running 0x%lx",
                     (long)since_ms(s_last_stop.since_us), s_last_stop.rc, (unsigned long)s_last_stop.running);
        return;
    }
    if (strcmp(arg, "ram") == 0) {
        meas_tasks(true);
        return;
    }
    if (strcmp(arg, "refreshrule off") == 0 || strcmp(arg, "refreshrule on") == 0) {
        s_refresh_rule = arg[13] == 'n';
        ESP_LOGW(TAG, "tor: the refresh rule is %s until the next boot", s_refresh_rule ? "on" : "OFF");
        return;
    }
    if (strcmp(arg, "dirclear") == 0) {
        if (s_tor_started) {
            ESP_LOGW(TAG, "tor: Tor runs; lock first");
            return;
        }
        int failed = 0, n = dir_empty(TOR_DIR, &failed);
        ESP_LOGI(TAG, "tor: stored directory cleared, %d file(s) removed, %d failed", n, failed);
        return;
    }
    if (strcmp(arg, "dirkeep") == 0 || strcmp(arg, "dirback") == 0 || strcmp(arg, "dirdrop") == 0) {
        /* Phone 30: a start with a stored directory that has expired, as often
         * as needed: kept once, put back later */
        if (s_tor_started) {
            ESP_LOGW(TAG, "tor: Tor runs; lock first");
            return;
        }
        bool back = arg[3] == 'b';
        /* Phone 33: without a kept copy the present directory stays */
        if (back && !dir_files(TOR_DIR_KEPT)) {
            ESP_LOGW(TAG, "tor: dirback: there is no kept copy, the stored directory is left as it is");
            return;
        }
        int failed = 0, n = 0;
        dir_empty(back ? TOR_DIR : TOR_DIR_KEPT, &failed);
        if (arg[3] != 'd') n = dir_copy(back ? TOR_DIR_KEPT : TOR_DIR, back ? TOR_DIR : TOR_DIR_KEPT, &failed);
        ESP_LOGI(TAG, "tor: %s, %d file(s), %d failed", arg, n, failed);
        return;
    }
    if (strcmp(arg, "data") == 0) {
        /* Phone 22a: what Tor keeps on the device, counts only: the Guard
         * state partition's bytes that are not erased (0xFF), the stored
         * directory's files and bytes */
        const esp_partition_t *part =
            esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "tor_state");
        uint32_t used = 0;
        static uint8_t blk[512];
        for (size_t off = 0; part && off < part->size; off += sizeof(blk)) {
            if (esp_partition_read(part, off, blk, sizeof(blk)) != ESP_OK) break;
            for (size_t i = 0; i < sizeof(blk); i++) used += blk[i] != 0xFF;
        }
        int files = 0;
        long bytes = 0;
        DIR *d = opendir("/sdcard/tor");
        if (d) {
            struct dirent *e;
            char path[300];
            struct stat st;
            while ((e = readdir(d)) != NULL) {
                if (e->d_type == DT_DIR) continue;
                snprintf(path, sizeof(path), "/sdcard/tor/%s", e->d_name);
                files++;
                if (stat(path, &st) == 0) bytes += st.st_size;
            }
            closedir(d);
        }
        ESP_LOGI(TAG, "tor data: Guard state partition %s, %lu byte(s) not erased; /sdcard/tor %s, %d file(s), %ld "
                 "byte(s); provisioned %d, removed %d", part ? "found" : "missing", (unsigned long)used,
                 d ? "there" : "missing", files, bytes, prov_get(), p4_tor_app_removed());  // log-ok: counts only
        return;
    }
    sg_tor_status_public_v2_t p;
    sg_tor_status_unlocked_v2_t u;
    simplego_tor_status_public_v2(&p);
    simplego_tor_status_unlocked_v2(&u);
    size_t c[2] = { 0, 0 };
    tor_c_heap(c, 2);
    ESP_LOGI(TAG, "tor: %s, strict %d, offline %d, provisioned %d; phase %s, progress %u, blocked %u, ready %d, "
             "estimate %d s (basis %u); heap %u.%u MB, C heap %u KB (peak %u KB); dir age %d min, guards %u of %u, "
             "circuits %u, reconnects %u; leaks %lu/%lu/%lu",
             s_tor_started ? "started" : "stopped", s_strict, s_offline, prov_get(), p4_tor_phase_name(p.phase),
             p.progress, p.blocked, p.tor_ready, p.eta_s == SG_TOR_ETA_UNKNOWN ? -1 : (int)p.eta_s, p.eta_basis,
             u.tor_heap_half_mb == 0xFFFF ? 0 : u.tor_heap_half_mb / 2,
             u.tor_heap_half_mb == 0xFFFF ? 0 : (u.tor_heap_half_mb % 2) * 5, (unsigned)(c[0] / 1024),
             (unsigned)(c[1] / 1024), u.dir_age_min, u.guards_usable, u.guards_primary, u.circuits_open,
             u.reconnects, (unsigned long)p.leak_direct_tcp, (unsigned long)p.leak_dns, (unsigned long)p.leak_udp);
#else
    (void)arg;
    ESP_LOGI(TAG, "tor: not in this build");
#endif
}
#endif

void p4_tor_cancel(void)
{
    s_offline = true;
    s_rebuild = REBUILD_NONE;
    s_mem_blocked = false;              /* Phone 19w: no new try while offline */
    mem_retry_arm(false);
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
    sim_stop();
#endif
#if P4_TOR_LINKED
    ctl(CTL_STOP);      /* sgtor_start_cancel() on a task of its own */
#endif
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
    ui_images_trim_from_task(200);
#if P4_TOR_LINKED
    if (s_strict) ctl(CTL_START);
#endif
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
#if P4_TOR_LINKED
    /* Phone 19t: the profile's stored mode, so Tor starts and the chat state
     * waits before simplego_core_load() (which confirms the mode) */
    s_strict = simplego_core_stored_tor_strict();
    if (s_strict) ctl(CTL_START);
#endif
}

void p4_tor_end(void)
{
#if P4_TOR_LINKED
    /* Phone 26 (Sascha 2026-12-20): the lock never waits; Tor finishes its
     * stop (and a save) in the background */
    if (!p4_tor_stopped()) {
        /* the lock comes here twice (the Tor App's lock state, then the core's
         * end): the first one began the stop */
        if (!s_lock_stop_us) s_lock_stop_us = esp_timer_get_time();
        ctl(CTL_STOP);
    }
#endif
    s_strict = false;
    s_offline = false;
    s_rebuild = REBUILD_NONE;
    s_mem_blocked = false;
    mem_retry_arm(false);
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
    sim_stop();
    s_sim.ever = false;
#endif
}
