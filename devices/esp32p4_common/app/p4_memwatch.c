/**
 * SimpleGo - p4_memwatch.c
 * The internal RAM of the ESP32-P4 board, watched (p4_memwatch.h).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "p4_memwatch.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "sg_mem.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "esp_timer.h"
#include "sdkconfig.h"
#if CONFIG_HEAP_TRACING_STANDALONE
#include "esp_heap_trace.h"
#endif
#if CONFIG_HEAP_TASK_TRACKING
#include "esp_heap_task_info.h"
#endif

static const char *TAG = "P4_MEM";

/* ---- allocation failures (every build) ---- */

static volatile uint32_t s_fail_n;
static volatile size_t s_fail_size;

/* called inside the allocator: count, nothing more */
static void failed_alloc(size_t size, uint32_t caps, const char *function_name)
{
    (void)caps;
    (void)function_name;
    s_fail_n++;
    s_fail_size = size;
}

uint32_t p4_mem_failures(size_t *last_size)
{
    if (last_size) *last_size = s_fail_size;
    return s_fail_n;
}

/* ---- the watcher (test builds) ---- */

#if CONFIG_SIMPLEGO_P4_MEM_WATCH

#define WATCH_PRIO      20
#define WATCH_STACK     3072
#define LOWS_MAX        24
#define LOW_STEP        2048            /* a new low: 2 KB below the last */

static const char *const s_state_names[P4_MEM_STATE_COUNT] = {
    "start", "idle", "invitation", "handshake", "message",
};

static volatile p4_mem_state_t s_state;
static size_t s_state_min[P4_MEM_STATE_COUNT];
static size_t s_state_block[P4_MEM_STATE_COUNT];
static struct {
    uint32_t ms;
    uint32_t free, block;
    uint8_t state;
} s_lows[LOWS_MAX];
static int s_n_lows;
static size_t s_low = SIZE_MAX;

/* the PSRAM's lows: a new one 256 KB below the last */
#define PLOW_STEP       (256 * 1024)
static struct {
    uint32_t ms;
    uint32_t free, block;
} s_plows[LOWS_MAX];
static int s_n_plows;
static size_t s_plow = SIZE_MAX;

#if CONFIG_HEAP_TRACING_STANDALONE
#define TRACE_RECORDS   4000
static heap_trace_record_t *s_trace_buf;
static volatile size_t s_trace_below;   /* bytes, 0: not armed */
static volatile bool s_trace_psram;     /* the mark is on the PSRAM */
static volatile bool s_trace_frozen;
static uint32_t s_trace_ms, s_trace_free;
#endif

static void watch_task(void *arg)
{
    (void)arg;
    for (;;) {
        size_t f = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
        p4_mem_state_t st = s_state;
        if (f < s_state_min[st]) {
            s_state_min[st] = f;
            s_state_block[st] = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
        }
        if (s_low == SIZE_MAX || f + LOW_STEP <= s_low) {
            s_low = f;
            int i = s_n_lows < LOWS_MAX ? s_n_lows++ : LOWS_MAX - 1;
            s_lows[i].ms = (uint32_t)(esp_timer_get_time() / 1000);
            s_lows[i].free = (uint32_t)f;
            s_lows[i].block = (uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
            s_lows[i].state = (uint8_t)st;
        }
        size_t pf = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
        if (s_plow == SIZE_MAX || pf + PLOW_STEP <= s_plow) {
            s_plow = pf;
            int i = s_n_plows < LOWS_MAX ? s_n_plows++ : LOWS_MAX - 1;
            s_plows[i].ms = (uint32_t)(esp_timer_get_time() / 1000);
            s_plows[i].free = (uint32_t)pf;
            s_plows[i].block = (uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);
        }
#if CONFIG_HEAP_TRACING_STANDALONE
        size_t tf = s_trace_psram ? pf : f;
        if (s_trace_below && !s_trace_frozen && tf < s_trace_below) {
            /* what holds the RAM now stays in the records */
            heap_trace_stop();
            s_trace_frozen = true;
            s_trace_ms = (uint32_t)(esp_timer_get_time() / 1000);
            s_trace_free = (uint32_t)tf;
        }
#endif
        vTaskDelay(1);
    }
}

void p4_mem_state(p4_mem_state_t s)
{
    if (s < P4_MEM_STATE_COUNT) s_state = s;
}

#if CONFIG_HEAP_TRACING_STANDALONE
void p4_mem_trace(int below_kb, bool psram)
{
    if (below_kb <= 0) {
        heap_trace_stop();
        s_trace_below = 0;
        return;
    }
    if (!s_trace_buf) {
        /* the records in PSRAM: they would take the RAM they measure */
        s_trace_buf = heap_caps_calloc(TRACE_RECORDS, sizeof(*s_trace_buf), MALLOC_CAP_SPIRAM);
        if (!s_trace_buf || heap_trace_init_standalone(s_trace_buf, TRACE_RECORDS) != ESP_OK) {
            ESP_LOGE(TAG, "heap trace: no buffer");
            return;
        }
    }
    s_trace_frozen = false;
    s_trace_psram = psram;
    s_trace_below = (size_t)below_kb * 1024;
    heap_trace_start(HEAP_TRACE_LEAKS);
    ESP_LOGI(TAG, "heap trace: on, kept when the %s goes below %d KB", psram ? "PSRAM" : "internal RAM", below_kb);
}

typedef struct {
    void *by[CONFIG_HEAP_TRACING_STACK_DEPTH > 0 ? CONFIG_HEAP_TRACING_STACK_DEPTH : 1];
    uint32_t bytes, count;
} site_t;

static int site_cmp(const void *a, const void *b)
{
    const site_t *x = a, *y = b;
    return (x->bytes < y->bytes) - (x->bytes > y->bytes);
}

/* the allocations (internal, or PSRAM) held at the low, summed by where
 * they were made (the PCs of the call stack: tools addr2line) */
static void trace_report(void)
{
    if (!s_trace_frozen) {
        ESP_LOGI(TAG, "heap trace: %s", s_trace_below ? "armed, the RAM did not go below the mark yet" : "off");
        return;
    }
    enum { SITES = 512 };
    site_t *s = heap_caps_calloc(SITES, sizeof(*s), MALLOC_CAP_SPIRAM);
    if (!s) return;
    int n = 0;
    uint32_t total = 0, allocs = 0;
    size_t count = heap_trace_get_count();
    for (size_t i = 0; i < count; i++) {
        heap_trace_record_t r;
        if (heap_trace_get(i, &r) != ESP_OK || !r.address || r.freed) continue;
        if (s_trace_psram ? !esp_ptr_external_ram(r.address) : !esp_ptr_internal(r.address)) continue;
        total += (uint32_t)r.size;
        allocs++;
        int k = 0;
        for (; k < n; k++) {
            if (memcmp(s[k].by, r.alloced_by, sizeof(s[k].by)) == 0) break;
        }
        if (k == n) {
            if (n == SITES) continue;
            memcpy(s[n].by, r.alloced_by, sizeof(s[n].by));
            n++;
        }
        s[k].bytes += (uint32_t)r.size;
        s[k].count++;
    }
    qsort(s, (size_t)n, sizeof(*s), site_cmp);
    ESP_LOGI(TAG, "heap trace: at %lu ms, %lu KB free: %lu %s allocations made since the start of the "
             "trace still held, %lu bytes, from %d places (the largest first)",
             (unsigned long)s_trace_ms, (unsigned long)(s_trace_free / 1024), (unsigned long)allocs,
             s_trace_psram ? "PSRAM" : "internal",
             (unsigned long)total, n);
    for (int k = 0; k < n && k < 40; k++) {
        char pcs[96];
        int o = 0;
        for (int d = 0; d < (int)(sizeof(s[k].by) / sizeof(s[k].by[0])) && o < (int)sizeof(pcs) - 12; d++) {
            o += snprintf(&pcs[o], sizeof(pcs) - (size_t)o, " %p", s[k].by[d]);
        }
        ESP_LOGI(TAG, "  %6lu bytes in %3lu:%s", (unsigned long)s[k].bytes, (unsigned long)s[k].count, pcs);
    }
    heap_caps_free(s);
}
#else
void p4_mem_trace(int below_kb, bool psram)
{
    (void)below_kb;
    (void)psram;
    ESP_LOGW(TAG, "heap trace: not in this build (CONFIG_HEAP_TRACING_STANDALONE)");
}
#endif /* CONFIG_HEAP_TRACING_STANDALONE */

/* Phone 18f addendum 1: the largest free PSRAM block during a window
 * (the Tor start screen and the chat state load after it) */
static esp_timer_handle_t s_pw_timer;
static volatile bool s_pw_on;
static size_t s_pw_first, s_pw_min_block, s_pw_min_free;
static uint32_t s_pw_n;
static int64_t s_pw_t0;

static void pw_sample(void *arg)
{
    (void)arg;
    if (!s_pw_on) return;
    size_t b = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);
    size_t f = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    if (s_pw_n == 0) s_pw_first = b;
    if (b < s_pw_min_block) s_pw_min_block = b;
    if (f < s_pw_min_free) s_pw_min_free = f;
    s_pw_n++;
}

void p4_mem_psram_window(bool on, const char *label)
{
    if (!s_pw_timer) {
        const esp_timer_create_args_t a = { .callback = pw_sample, .name = "psramwin" };
        if (esp_timer_create(&a, &s_pw_timer) != ESP_OK) return;
    }
    if (on) {
        if (s_pw_on) return;
        s_pw_n = 0;
        s_pw_min_block = SIZE_MAX;
        s_pw_min_free = SIZE_MAX;
        s_pw_t0 = esp_timer_get_time();
        s_pw_on = true;
        pw_sample(NULL);
        esp_timer_start_periodic(s_pw_timer, 100 * 1000);
        ESP_LOGI(TAG, "psramwin %s: start, largest block %u, free %u", label ? label : "", (unsigned)s_pw_first,
                 (unsigned)s_pw_min_free);
        return;
    }
    if (!s_pw_on) return;
    esp_timer_stop(s_pw_timer);
    pw_sample(NULL);
    s_pw_on = false;
    ESP_LOGI(TAG, "psramwin %s: %u samples in %lld ms; largest block at start %u, lowest largest block %u, "
             "lowest free %u", label ? label : "", (unsigned)s_pw_n,
             (long long)((esp_timer_get_time() - s_pw_t0) / 1000), (unsigned)s_pw_first,
             (unsigned)s_pw_min_block, (unsigned)s_pw_min_free);
}

#else /* !CONFIG_SIMPLEGO_P4_MEM_WATCH */

void p4_mem_psram_window(bool on, const char *label)
{
    (void)on;
    (void)label;
}


void p4_mem_state(p4_mem_state_t s)
{
    (void)s;
}

void p4_mem_trace(int below_kb, bool psram)
{
    (void)below_kb;
    (void)psram;
}

#endif /* CONFIG_SIMPLEGO_P4_MEM_WATCH */

void p4_mem_init(void)
{
    heap_caps_register_failed_alloc_callback(failed_alloc);
#if CONFIG_SIMPLEGO_P4_MEM_WATCH
    for (int i = 0; i < P4_MEM_STATE_COUNT; i++) s_state_min[i] = SIZE_MAX;
    xTaskCreate(watch_task, "p4_memwatch", WATCH_STACK, NULL, WATCH_PRIO, NULL);
#endif
}

/* the stack never used by every task (by name, in bytes) */
static void stacks_report(void)
{
#if configUSE_TRACE_FACILITY
    UBaseType_t n = uxTaskGetNumberOfTasks() + 4;
    TaskStatus_t *ts = heap_caps_calloc(n, sizeof(*ts), MALLOC_CAP_SPIRAM);
    if (!ts) return;
    n = uxTaskGetSystemState(ts, n, NULL);
    char line[200];
    int o = 0;
    for (UBaseType_t i = 0; i < n; i++) {
        o += snprintf(&line[o], sizeof(line) - (size_t)o, "%s%s %u", o ? ", " : "", ts[i].pcTaskName,
                      (unsigned)ts[i].usStackHighWaterMark);
        if (o > (int)sizeof(line) - 40 || i + 1 == n) {
            ESP_LOGI(TAG, "stack never used (bytes): %s", line);
            o = 0;
        }
    }
    heap_caps_free(ts);
#else
    /* without the trace facility: the tasks known by name */
    static const char *const names[] = {
        "main", "taskLVGL", "p4_events", "ui_work", "ui_net", "ui_test", "net_task", "smp_net", "smp_app",
        "pq_crypto", "tiT", "wifi", "esp_timer", "sys_evt", "p4_memwatch", "IDLE0", "IDLE1",
    };
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        TaskHandle_t t = xTaskGetHandle(names[i]);
        if (t) ESP_LOGI(TAG, "stack never used: %s %u bytes", names[i], (unsigned)uxTaskGetStackHighWaterMark(t));
    }
#endif
}

#if CONFIG_HEAP_TASK_TRACKING
/* the internal RAM each task holds now and held at most (since the
 * start; allocations of deleted tasks stay theirs) */
static void tasks_report(void)
{
    enum { TASKS = 48, HEAPS = TASKS * 8 };
    heap_all_tasks_stat_t st = { 0 };
    st.task_count = TASKS;
    st.heap_count = HEAPS;
    st.stat_arr = heap_caps_calloc(TASKS, sizeof(task_stat_t), MALLOC_CAP_SPIRAM);
    st.heap_stat_start = heap_caps_calloc(HEAPS, sizeof(heap_stat_t), MALLOC_CAP_SPIRAM);
    if (st.stat_arr && st.heap_stat_start && heap_caps_get_all_task_stat(&st) == ESP_OK) {
        for (size_t i = 0; i < TASKS; i++) {
            const task_stat_t *t = &st.stat_arr[i];
            if (!t->heap_stat) continue;
            size_t cur = 0, peak = 0, n = 0, pcur = 0, ppeak = 0, pn = 0;
            for (size_t h = 0; h < t->heap_count; h++) {
                const heap_stat_t *hs = &t->heap_stat[h];
                if (hs->caps & MALLOC_CAP_SPIRAM) {
                    pcur += hs->current_usage;
                    ppeak += hs->peak_usage;
                    pn += hs->alloc_count;
                    continue;
                }
                if (!(hs->caps & MALLOC_CAP_INTERNAL)) continue;
                cur += hs->current_usage;
                peak += hs->peak_usage;
                n += hs->alloc_count;
            }
            // log-ok: a FreeRTOS task name, not a contact name
            if (peak) ESP_LOGI(TAG, "internal RAM of %s%s: %u bytes in %u block(s), at most %u",
                               t->name, t->is_alive ? "" : " (deleted)", (unsigned)cur, (unsigned)n, (unsigned)peak);
            // log-ok: a FreeRTOS task name, not a contact name
            if (ppeak) ESP_LOGI(TAG, "PSRAM of %s%s: %u KB in %u block(s), at most %u KB",
                                t->name, t->is_alive ? "" : " (deleted)", (unsigned)(pcur / 1024), (unsigned)pn,
                                (unsigned)(ppeak / 1024));
        }
    }
    heap_caps_free(st.stat_arr);
    heap_caps_free(st.heap_stat_start);
}
#endif

void p4_mem_report(void)
{
    size_t last = 0;
    uint32_t fails = p4_mem_failures(&last);
    ESP_LOGI(TAG, "internal free %u KB (largest block %u KB, minimum ever %u KB), PSRAM free %u KB; "
             "%lu allocation(s) failed",
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024), (unsigned long)fails);
    if (fails) ESP_LOGW(TAG, "the last failed allocation asked for %u bytes", (unsigned)last);
#if CONFIG_SG_MEM_TRACK
    sg_mem_stats_t ms;
    sg_mem_stats(&ms);
    ESP_LOGI(TAG, "core heap (sg_mem): %u block(s), %u KB live, peak %u KB; the last lock released %u",
             (unsigned)ms.blocks, (unsigned)(ms.bytes / 1024), (unsigned)(ms.peak_bytes / 1024),
             (unsigned)ms.released);
#endif
#if CONFIG_SIMPLEGO_P4_MEM_WATCH
    for (int i = 0; i < P4_MEM_STATE_COUNT; i++) {
        if (s_state_min[i] == SIZE_MAX) continue;
        ESP_LOGI(TAG, "lowest internal free while %s: %u KB (largest block then %u KB)", s_state_names[i],
                 (unsigned)(s_state_min[i] / 1024), (unsigned)(s_state_block[i] / 1024));
    }
    for (int i = 0; i < s_n_lows; i++) {
        ESP_LOGI(TAG, "new low at %lu ms (%s): %lu KB free, largest block %lu KB", (unsigned long)s_lows[i].ms,
                 s_state_names[s_lows[i].state], (unsigned long)(s_lows[i].free / 1024),
                 (unsigned long)(s_lows[i].block / 1024));
    }
    for (int i = 0; i < s_n_plows; i++) {
        ESP_LOGI(TAG, "PSRAM: new low at %lu ms: %lu KB free, largest block %lu KB", (unsigned long)s_plows[i].ms,
                 (unsigned long)(s_plows[i].free / 1024), (unsigned long)(s_plows[i].block / 1024));
    }
#endif
    stacks_report();
#if CONFIG_HEAP_TASK_TRACKING
    tasks_report();
#endif
#if CONFIG_SIMPLEGO_P4_MEM_WATCH && CONFIG_HEAP_TRACING_STANDALONE
    trace_report();
#endif
}
