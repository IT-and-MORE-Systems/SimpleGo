/**
 * sg_tor_threads.c - names, priority and core of Tor's threads; console
 * writes that cannot fail (#112)
 *
 * Tor's threads are POSIX threads. Without a configuration they took the name
 * and the priority (5) of the task that started Tor, and one of them held
 * CPU 0 long enough for the task watchdog. sgtor_thread_next() is called by the
 * archive right before it spawns a thread: the thread gets its own name,
 * CONFIG_SIMPLEGO_TOR_TASK_PRIORITY, CONFIG_SIMPLEGO_TOR_TASK_CORE (-1: no
 * affinity) and a PSRAM stack; threads it spawns inherit that. #130: with a
 * region (simplego_tor_set_arena) the stack comes from the region.
 *
 * sgtor_stdio_write(): the archive's builds send every libc write() of the
 * archive here (objcopy --redefine-sym write=sgtor_stdio_write). A failed
 * write to fd 1 or 2 is reported as done (and counted): Rust's print macros
 * panic on a failed console write, and the Phone's USB console returns EIO
 * when no USB host is seen. Every other descriptor is unchanged.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <unistd.h>
#include "sdkconfig.h"
#include "esp_heap_caps.h"
#include "esp_pthread.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_freertos_hooks.h"
#include "esp_timer.h"

#ifndef CONFIG_SIMPLEGO_TOR_TASK_PRIORITY
#define CONFIG_SIMPLEGO_TOR_TASK_PRIORITY 3
#endif
#ifndef CONFIG_SIMPLEGO_TOR_TASK_CORE
#define CONFIG_SIMPLEGO_TOR_TASK_CORE -1
#endif

/* #130: with a region the stacks come from it (sg_tor_arena.c). */
extern uint32_t sgtor_heap_caps(void);
extern void sgtor_region_thread_name(const char *name);

void sgtor_thread_next(const char *name, size_t stack)
{
    esp_pthread_cfg_t cfg = esp_pthread_get_default_config();
    cfg.thread_name = name;
    cfg.stack_size = stack;
    cfg.prio = CONFIG_SIMPLEGO_TOR_TASK_PRIORITY;
    cfg.pin_to_core = CONFIG_SIMPLEGO_TOR_TASK_CORE < 0 ? tskNO_AFFINITY : CONFIG_SIMPLEGO_TOR_TASK_CORE;
    cfg.inherit_cfg = true;
    cfg.stack_alloc_caps = sgtor_heap_caps();
    sgtor_region_thread_name(name);
    (void)esp_pthread_set_cfg(&cfg);
}

/* The highest priority a Tor thread takes (the archive lowers its directory
 * work below it: tor_task_priority, tor_lower_priority). */
unsigned sgtor_task_priority_cap(unsigned p)
{
    return p < CONFIG_SIMPLEGO_TOR_TASK_PRIORITY ? p : CONFIG_SIMPLEGO_TOR_TASK_PRIORITY;
}

/* #158: the calling thread's FreeRTOS task, and a lowered thread raised to
 * Tor's priority by a stop (the archive keeps the task registered while the
 * thread runs, so it exists here). */
void *sgtor_task_current(void) { return (void *)xTaskGetCurrentTaskHandle(); }
unsigned sgtor_task_raise(void *task)
{
    if (task == NULL) return 0;
    vTaskPrioritySet((TaskHandle_t)task, sgtor_task_priority_cap(CONFIG_SIMPLEGO_TOR_TASK_PRIORITY));
    /* #160: the priority the task has now (its base priority as set; a held
     * mutex may lend it a higher one), shown in the stop's row. */
    return (unsigned)uxTaskPriorityGet((TaskHandle_t)task);
}

/* #115: the runtime's workers (network, cells, TLS, the directory reads) and
 * the streamed LZMA decoder of a consensus download. 0: the idle priority (as
 * before 0.115.0, when both ran there whatever the Tor priority). */
#ifndef CONFIG_SIMPLEGO_TOR_RUNTIME_PRIORITY
#define CONFIG_SIMPLEGO_TOR_RUNTIME_PRIORITY CONFIG_SIMPLEGO_TOR_TASK_PRIORITY
#endif
#ifndef CONFIG_SIMPLEGO_TOR_DECODE_PRIORITY
#define CONFIG_SIMPLEGO_TOR_DECODE_PRIORITY CONFIG_SIMPLEGO_TOR_TASK_PRIORITY
#endif
unsigned sgtor_runtime_priority(void) { return CONFIG_SIMPLEGO_TOR_RUNTIME_PRIORITY; }
unsigned sgtor_decode_priority(void) { return CONFIG_SIMPLEGO_TOR_DECODE_PRIORITY; }

static atomic_size_t stdio_dropped;

ssize_t sgtor_stdio_write(int fd, const void *buf, size_t n)
{
    ssize_t r = write(fd, buf, n);
    if (r < 0 && (fd == STDOUT_FILENO || fd == STDERR_FILENO)) {
        atomic_fetch_add_explicit(&stdio_dropped, n, memory_order_relaxed);
        return (ssize_t)n;
    }
    return r;
}

/* The calling task's CPU time in us, for the archive's yield points; 0 when
 * the image keeps no FreeRTOS run-time stats (then they use wall time). */
uint64_t sgtor_thread_cpu_us(void)
{
#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS && CONFIG_FREERTOS_USE_TRACE_FACILITY
    TaskStatus_t st;
    vTaskGetInfo(NULL, &st, pdFALSE, eRunning);
    return (uint64_t)st.ulRunTimeCounter;
#else
    return 0;
#endif
}

/* #123: the idle gate. Tor's threads run above the idle tasks; the archive's
 * own yield points (a 1 ms sleep every 200 ms of a thread's work) let another
 * Tor thread run, not the idle task, and during a cold start under the display
 * load core 0 stayed busy for minutes (#122: the task watchdog reported IDLE0
 * every 20 s). Each core's idle task stamps the time it last ran; at its yield
 * points a Tor thread asks sgtor_idle_gate(), which sleeps it a tick at a time
 * (at most SGTOR_GATE_TICKS) while an idle task has not run for
 * SGTOR_GATE_STARVED_US, and at most once per SGTOR_GATE_SPACING_US per
 * thread (r123a slept at every yield point while an idle task was starved
 * for 0.4 s: under the display load the cold start crawled). Priorities are
 * unchanged. */
#define SGTOR_GATE_STARVED_US 1000000
#define SGTOR_GATE_SPACING_US 100000
#define SGTOR_GATE_TICKS 5
static _Atomic int64_t idle_seen_us[2];
static atomic_bool gate_on;
static atomic_uint gate_sleeps;
static __thread int64_t gate_last_us;

static bool idle_seen0(void) { atomic_store_explicit(&idle_seen_us[0], esp_timer_get_time(), memory_order_relaxed); return true; }
static bool idle_seen1(void) { atomic_store_explicit(&idle_seen_us[1], esp_timer_get_time(), memory_order_relaxed); return true; }

void sgtor_idle_gate_start(void)
{
    if (atomic_load(&gate_on)) {
        return;
    }
    int64_t now = esp_timer_get_time();
    atomic_store(&idle_seen_us[0], now);
    atomic_store(&idle_seen_us[1], now);
    bool ok = esp_register_freertos_idle_hook_for_cpu(idle_seen0, 0) == ESP_OK;
#if !CONFIG_FREERTOS_UNICORE
    ok = ok && esp_register_freertos_idle_hook_for_cpu(idle_seen1, 1) == ESP_OK;
#else
    atomic_store(&idle_seen_us[1], INT64_MAX / 2);
#endif
    atomic_store(&gate_on, ok);
}

static int starved_core(int64_t now)
{
    for (int c = 0; c < 2; c++) {
        if (now - atomic_load_explicit(&idle_seen_us[c], memory_order_relaxed) >= SGTOR_GATE_STARVED_US) {
            return c;
        }
    }
    return -1;
}

bool sgtor_idle_gate(void)
{
    if (!atomic_load_explicit(&gate_on, memory_order_relaxed)) {
        return false;
    }
    int64_t now = esp_timer_get_time();
    int c = starved_core(now);
    if (c < 0 || now - gate_last_us < SGTOR_GATE_SPACING_US) {
        return false;
    }
    int64_t seen = atomic_load_explicit(&idle_seen_us[c], memory_order_relaxed);
    for (int i = 0; i < SGTOR_GATE_TICKS; i++) {
        vTaskDelay(1);
        atomic_fetch_add_explicit(&gate_sleeps, 1, memory_order_relaxed);
        if (atomic_load_explicit(&idle_seen_us[c], memory_order_relaxed) != seen) {
            break;
        }
    }
    gate_last_us = esp_timer_get_time();
    return true;
}

unsigned sgtor_idle_gate_sleeps(void) { return atomic_load_explicit(&gate_sleeps, memory_order_relaxed); }

size_t sgtor_stdio_dropped(void) { return atomic_load_explicit(&stdio_dropped, memory_order_relaxed); }
