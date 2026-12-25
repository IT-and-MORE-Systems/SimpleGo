/**
 * SimpleGo - p4_broker.c
 * Phone 19w: the memory broker of the P4 (p4_broker.h).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "p4_broker.h"

#include <stdio.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_lvgl_port.h"
#include "freertos/FreeRTOS.h"

static const char *TAG = "P4_BROKER";

#define HOLDERS_MAX 8
#define PSRAM_CAPS  (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)

static struct {
    const p4_holder_t *h;
    uint32_t releases;          /* releases that freed something */
    size_t released;            /* bytes freed since the start */
} s_h[HOLDERS_MAX];
static int s_n;
static volatile bool s_pressure;
static bool s_for_tor;                  /* the need being served is Tor's (under the LVGL lock) */
static volatile bool s_off;             /* tests: no broker (as before Phone 19w) */

void p4_broker_enable(bool on)
{
    s_off = !on;
    ESP_LOGW(TAG, "broker %s", on ? "on" : "OFF (tests: every need met, nothing released)");
}

bool p4_broker_enabled(void)
{
    return !s_off;
}

static struct {
    uint32_t asked, met_at_once, met_after, short_left;
    size_t worst_short;         /* the most a need stayed short (bytes of the free total) */
    int64_t last_us;
} s_st;

void p4_broker_add(const p4_holder_t *h)
{
    if (!h || s_n >= HOLDERS_MAX) return;
    /* kept in release order */
    int i = s_n++;
    while (i > 0 && s_h[i - 1].h->order > h->order) {
        s_h[i] = s_h[i - 1];
        i--;
    }
    memset(&s_h[i], 0, sizeof(s_h[i]));
    s_h[i].h = h;
}

bool p4_broker_met(size_t free_need, size_t block_need)
{
    return heap_caps_get_free_size(PSRAM_CAPS) >= free_need &&
           heap_caps_get_largest_free_block(PSRAM_CAPS) >= block_need;
}

/* under the LVGL lock: every holder in order until met; the bytes freed */
static size_t release_until(size_t free_need, size_t block_need, bool all, char *names, size_t cap)
{
    size_t total = 0;
    size_t at = 0;
    names[0] = 0;
    for (int i = 0; i < s_n; i++) {
        if (!all && p4_broker_met(free_need, block_need)) break;
        size_t n = s_h[i].h->release ? s_h[i].h->release() : 0;
        if (!n) continue;
        s_h[i].releases++;
        s_h[i].released += n;
        total += n;
        int w = snprintf(names + at, cap - at, "%s%s %u KB", at ? ", " : "", s_h[i].h->what, (unsigned)(n / 1024));
        if (w > 0 && (size_t)w < cap - at) at += (size_t)w;
    }
    return total;
}

static bool need(size_t free_need, size_t block_need, const char *why, uint32_t lock_ms, bool tor);

bool p4_broker_need(size_t free_need, size_t block_need, const char *why, uint32_t lock_ms)
{
    return need(free_need, block_need, why, lock_ms, false);
}

bool p4_broker_need_tor(size_t free_need, size_t block_need, const char *why, uint32_t lock_ms)
{
    return need(free_need, block_need, why, lock_ms, true);
}

bool p4_broker_for_tor(void)
{
    return s_for_tor;
}

static bool need(size_t free_need, size_t block_need, const char *why, uint32_t lock_ms, bool tor)
{
    if (s_off) return true;
    s_st.asked++;
    s_st.last_us = esp_timer_get_time();
    if (p4_broker_met(free_need, block_need)) {
        s_st.met_at_once++;
        return true;
    }
    size_t f0 = heap_caps_get_free_size(PSRAM_CAPS), b0 = heap_caps_get_largest_free_block(PSRAM_CAPS);
    if (!lvgl_port_lock(lock_ms ? lock_ms : 1)) {
        ESP_LOGW(TAG, "%s: need %u KB free, block %u KB; the UI is busy, nothing released (free %u, block %u KB)",
                 why, (unsigned)(free_need / 1024), (unsigned)(block_need / 1024), (unsigned)(f0 / 1024),
                 (unsigned)(b0 / 1024));
        bool ok = p4_broker_met(free_need, block_need);
        if (!ok) s_st.short_left++;
        return ok;
    }
    char names[160];
    int64_t t0 = esp_timer_get_time();
    bool was = s_for_tor;
    s_for_tor = tor;
    size_t got = release_until(free_need, block_need, false, names, sizeof(names));
    s_for_tor = was;
    lvgl_port_unlock();
    size_t f1 = heap_caps_get_free_size(PSRAM_CAPS), b1 = heap_caps_get_largest_free_block(PSRAM_CAPS);
    bool ok = f1 >= free_need && b1 >= block_need;
    if (ok) {
        s_st.met_after++;
    } else {
        s_st.short_left++;
        size_t short_by = free_need > f1 ? free_need - f1 : 0;
        if (short_by > s_st.worst_short) s_st.worst_short = short_by;
    }
    ESP_LOGI(TAG, "%s: need %u KB free, block %u KB; was %u / %u KB; released %u KB in %lld ms (%s); now %u / %u KB: %s",
             why, (unsigned)(free_need / 1024), (unsigned)(block_need / 1024), (unsigned)(f0 / 1024),
             (unsigned)(b0 / 1024), (unsigned)(got / 1024), (long long)((esp_timer_get_time() - t0) / 1000),
             names[0] ? names : "nothing to release", (unsigned)(f1 / 1024), (unsigned)(b1 / 1024),
             ok ? "met" : "SHORT");
    return ok;
}

void p4_broker_pressure(bool on, const char *why)
{
    if (s_off) on = false;
    if (s_pressure == on) return;
    s_pressure = on;
    ESP_LOGI(TAG, "pressure %s (%s)", on ? "on" : "off", why);
}

bool p4_broker_under_pressure(void)
{
    return s_pressure;
}

void p4_broker_before_show(lv_obj_t *root)
{
    for (int i = 0; i < s_n; i++) {
        if (s_h[i].h->before_show) s_h[i].h->before_show(root);
    }
}

void p4_broker_release_all(const char *why)
{
    if (!lvgl_port_lock(1000)) return;
    char names[160];
    size_t f0 = heap_caps_get_free_size(PSRAM_CAPS);
    s_for_tor = true;
    size_t got = release_until(0, 0, true, names, sizeof(names));
    s_for_tor = false;
    lvgl_port_unlock();
    ESP_LOGI(TAG, "%s: released %u KB (%s); free %u -> %u KB, block %u KB", why, (unsigned)(got / 1024),
             names[0] ? names : "nothing", (unsigned)(f0 / 1024),
             (unsigned)(heap_caps_get_free_size(PSRAM_CAPS) / 1024),
             (unsigned)(heap_caps_get_largest_free_block(PSRAM_CAPS) / 1024));
}

typedef struct {
    size_t sum;
    uint32_t n;
} big_t;

static bool big_cb(walker_heap_into_t h, walker_block_info_t b, void *user)
{
    (void)h;
    big_t *g = user;
    if (!b.used && b.size >= 256u * 1024u) {
        g->sum += b.size;
        g->n++;
    }
    return true;
}

size_t p4_broker_big_free(uint32_t *count)
{
    big_t g = { 0, 0 };
    heap_caps_walk(PSRAM_CAPS, big_cb, &g);
    if (count) *count = g.n;
    return g.sum;
}

void p4_broker_report(void)
{
    for (int i = 0; i < s_n; i++) {
        const p4_holder_t *h = s_h[i].h;
        ESP_LOGI(TAG, "holder %s: holds %u KB; %lu release(s), %u KB released since the start", h->what,
                 (unsigned)((h->held ? h->held() : 0) / 1024), (unsigned long)s_h[i].releases,
                 (unsigned)(s_h[i].released / 1024));
    }
    ESP_LOGI(TAG, "needs: %lu asked, %lu met at once, %lu met after releases, %lu left short (worst %u KB); "
             "pressure %s; PSRAM free %u KB, largest block %u KB",
             (unsigned long)s_st.asked, (unsigned long)s_st.met_at_once, (unsigned long)s_st.met_after,
             (unsigned long)s_st.short_left, (unsigned)(s_st.worst_short / 1024), s_pressure ? "on" : "off",
             (unsigned)(heap_caps_get_free_size(PSRAM_CAPS) / 1024),
             (unsigned)(heap_caps_get_largest_free_block(PSRAM_CAPS) / 1024));
}

/* ======================================================================
 * Phone 26: grants for the App host's services (p4_broker.h)
 * ====================================================================*/

#define INTERNAL_CAPS (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)

static struct {
    const char *who;
    size_t internal, psram;
    bool used, region;
} s_g[P4_BROKER_GRANTS_MAX];
static size_t s_led_int, s_led_ps;
static int s_led_n;
static portMUX_TYPE s_g_mux = portMUX_INITIALIZER_UNLOCKED;

int p4_broker_grant(const char *who, size_t internal, size_t psram, bool region, bool resume)
{
    size_t fi = heap_caps_get_free_size(INTERNAL_CAPS), fp = heap_caps_get_free_size(PSRAM_CAPS);
    bool fit_int = internal + P4_BROKER_INTERNAL_FLOOR <= fi;
    bool fit_ps = psram == 0 || region || psram <= fp;
    bool ok = resume || (fit_int && fit_ps);
    int h = -1;
    if (ok) {
        portENTER_CRITICAL(&s_g_mux);
        for (int i = 0; i < P4_BROKER_GRANTS_MAX; i++) {
            if (s_g[i].used) continue;
            s_g[i].used = true;
            s_g[i].who = who;
            s_g[i].internal = internal;
            s_g[i].psram = psram;
            s_g[i].region = region;
            s_led_int += internal;
            s_led_ps += psram;
            s_led_n++;
            h = i;
            break;
        }
        portEXIT_CRITICAL(&s_g_mux);
    }
    ESP_LOGI(TAG, "grant %s: internal %u KB, PSRAM %u KB%s (free internal %u KB, floor %u KB; PSRAM %u KB): %s; "
             "ledger internal %u KB, PSRAM %u KB, %d grant(s)",
             who, (unsigned)(internal / 1024), (unsigned)(psram / 1024), region ? " in its region" : "",
             (unsigned)(fi / 1024), (unsigned)(P4_BROKER_INTERNAL_FLOOR / 1024), (unsigned)(fp / 1024),
             h >= 0 ? (resume ? "booked (resumed)" : "granted") : !ok ? (fit_int ? "REFUSED (PSRAM)" : "REFUSED (internal)")
                                                                     : "REFUSED (no slot)",
             (unsigned)(s_led_int / 1024), (unsigned)(s_led_ps / 1024), s_led_n);
    return h;
}

void p4_broker_grant_release(int h)
{
    if (h < 0 || h >= P4_BROKER_GRANTS_MAX) return;
    const char *who = NULL;
    portENTER_CRITICAL(&s_g_mux);
    if (s_g[h].used) {
        who = s_g[h].who;
        s_led_int -= s_g[h].internal;
        s_led_ps -= s_g[h].psram;
        s_led_n--;
        memset(&s_g[h], 0, sizeof(s_g[h]));
    }
    portEXIT_CRITICAL(&s_g_mux);
    if (who) ESP_LOGI(TAG, "grant %s released; ledger internal %u KB, PSRAM %u KB, %d grant(s)", who,
                      (unsigned)(s_led_int / 1024), (unsigned)(s_led_ps / 1024), s_led_n);
}

void p4_broker_ledger(size_t *internal, size_t *psram, int *grants)
{
    portENTER_CRITICAL(&s_g_mux);
    if (internal) *internal = s_led_int;
    if (psram) *psram = s_led_ps;
    if (grants) *grants = s_led_n;
    portEXIT_CRITICAL(&s_g_mux);
}

void p4_broker_ledger_report(void)
{
    size_t li, lp;
    int n;
    p4_broker_ledger(&li, &lp, &n);
    ESP_LOGI(TAG, "LEDGER internal %u B, PSRAM %u B, grants %d; free internal %u B (lowest %u B), PSRAM %u B", (unsigned)li,
             (unsigned)lp, n, (unsigned)heap_caps_get_free_size(INTERNAL_CAPS),
             (unsigned)heap_caps_get_minimum_free_size(INTERNAL_CAPS),
             (unsigned)heap_caps_get_free_size(PSRAM_CAPS));
    for (int i = 0; i < P4_BROKER_GRANTS_MAX; i++) {
        if (s_g[i].used) ESP_LOGI(TAG, "grant %d: %s internal %u B, PSRAM %u B%s", i, s_g[i].who,
                                  (unsigned)s_g[i].internal, (unsigned)s_g[i].psram, s_g[i].region ? " (region)" : "");
    }
}
