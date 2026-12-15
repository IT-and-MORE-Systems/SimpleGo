/**
 * sg_tor_threads.c - names, priority and core of Tor's threads; console
 * writes that cannot fail (#112)
 *
 * Tor's threads are POSIX threads. Without a configuration they took the name
 * and the priority (5) of the task that started Tor, and one of them held
 * CPU 0 long enough for the task watchdog. sgtor_thread_next() is called by the
 * archive right before it spawns a thread: the thread gets its own name,
 * CONFIG_SIMPLEGO_TOR_TASK_PRIORITY, CONFIG_SIMPLEGO_TOR_TASK_CORE (-1: no
 * affinity) and a PSRAM stack; threads it spawns inherit that.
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
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <unistd.h>
#include "sdkconfig.h"
#include "esp_heap_caps.h"
#include "esp_pthread.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#ifndef CONFIG_SIMPLEGO_TOR_TASK_PRIORITY
#define CONFIG_SIMPLEGO_TOR_TASK_PRIORITY 3
#endif
#ifndef CONFIG_SIMPLEGO_TOR_TASK_CORE
#define CONFIG_SIMPLEGO_TOR_TASK_CORE -1
#endif

void sgtor_thread_next(const char *name, size_t stack)
{
    esp_pthread_cfg_t cfg = esp_pthread_get_default_config();
    cfg.thread_name = name;
    cfg.stack_size = stack;
    cfg.prio = CONFIG_SIMPLEGO_TOR_TASK_PRIORITY;
    cfg.pin_to_core = CONFIG_SIMPLEGO_TOR_TASK_CORE < 0 ? tskNO_AFFINITY : CONFIG_SIMPLEGO_TOR_TASK_CORE;
    cfg.inherit_cfg = true;
    cfg.stack_alloc_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    (void)esp_pthread_set_cfg(&cfg);
}

/* The highest priority a Tor thread takes (the archive lowers its directory
 * work below it: tor_task_priority, tor_lower_priority). */
unsigned sgtor_task_priority_cap(unsigned p)
{
    return p < CONFIG_SIMPLEGO_TOR_TASK_PRIORITY ? p : CONFIG_SIMPLEGO_TOR_TASK_PRIORITY;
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

size_t sgtor_stdio_dropped(void) { return atomic_load_explicit(&stdio_dropped, memory_order_relaxed); }
