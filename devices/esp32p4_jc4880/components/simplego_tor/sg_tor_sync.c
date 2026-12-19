/**
 * sg_tor_sync.c - the FreeRTOS objects behind Tor's mutexes and condition
 * variables in Tor's region (#137)
 *
 * Rust's std::sync::Mutex and Condvar are POSIX objects on ESP-IDF. ESP-IDF
 * makes each from internal RAM (pthread.c pthread_mutex_init: an
 * esp_pthread_mutex_t of 8 B and a FreeRTOS mutex of 92 B; pthread_cond_var.c
 * pthread_cond_init: an esp_pthread_cond_t and a newlib recursive lock, again
 * a FreeRTOS mutex). At a cold start's lowest point Tor held about 25 KB of
 * internal RAM that way (the Phone's comm-050).
 *
 * The component links with --wrap for pthread_mutex_init/_destroy and
 * pthread_cond_init/_destroy (CMakeLists.txt). With a region
 * (simplego_tor_set_arena) and on one of Tor's threads (sgtor_thread_next
 * named it), the object is one block of the region, made by Tor's counted
 * heap (sgtor_heap_alloc: the foreign figure stays exact): ESP-IDF's own
 * struct, then the FreeRTOS object's static buffer, created with the static
 * API (xSemaphoreCreate*MutexStatic, as xSemaphoreCreate*MutexWithCaps does
 * with a buffer from heap_caps_malloc). Lock, unlock, wait and signal stay
 * ESP-IDF's own functions on ESP-IDF's own struct layout. Destroy recognizes
 * the block by its address (in the region) and frees it the same way
 * (vSemaphoreDelete of a static object frees nothing; then the block).
 * Everywhere else (no region, another task, the region full) ESP-IDF's own
 * functions run unchanged.
 *
 * Why the region is allowed for these objects (ESP-IDF 6.1.1):
 *  - no ISR: pthread mutexes and condition variables are task-level APIs
 *    (pthread.c takes them with xSemaphoreTake/xSemaphoreTakeRecursive and a
 *    timeout; a mutex cannot be taken from an ISR at all, queue.c
 *    xQueueSemaphoreTake asserts it is not called from one);
 *  - cache disabled: a flash operation (esp_flash, spi_flash cache_utils.c
 *    spi_flash_disable_interrupts_caches_and_other_cpu) suspends the scheduler
 *    on both cores (vTaskSuspendAll, also in spi_flash_op_block_func on the
 *    other core) before it disables the cache, and allows only IRAM ISRs; the
 *    tick ISR then only counts pended ticks (tasks.c xTaskIncrementTick with
 *    the scheduler suspended), so no task and no kernel list operation touches
 *    a queue in PSRAM while the cache is off. Tor's code itself runs from
 *    flash, so none of it runs then either.
 *  - the IDF manual (FreeRTOS supplemental features, "Creating objects with
 *    specific capabilities") lets a queue or semaphore live in external RAM
 *    under exactly these conditions; xSemaphoreCreateMutexWithCaps exists for it.
 * Not moved: mutexes ESP-IDF itself initializes lazily (a static
 * PTHREAD_MUTEX_INITIALIZER, e.g. the thread parker's) inside pthread.c,
 * which --wrap cannot reach (references inside their own object file).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <sys/lock.h>
#include <sys/queue.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

/* sg_tor_arena.c */
extern void *sgtor_heap_alloc(size_t bytes, size_t align);
extern void sgtor_heap_free(void *p);
extern bool sgtor_region_holds(const void *p);
extern bool sgtor_region_tor_task(void);

int __real_pthread_mutex_init(pthread_mutex_t *m, const pthread_mutexattr_t *attr);
int __real_pthread_mutex_destroy(pthread_mutex_t *m);
int __real_pthread_cond_init(pthread_cond_t *cv, const pthread_condattr_t *attr);
int __real_pthread_cond_destroy(pthread_cond_t *cv);

/* ESP-IDF 6.1.1's own layouts (pthread.c esp_pthread_mutex_t,
 * pthread_cond_var.c esp_pthread_cond_t); its lock, wait and signal
 * functions read these. */
typedef struct {
    SemaphoreHandle_t sem;
    int type;
} sg_idf_mutex_t;
struct sg_idf_waiter;
typedef struct {
    _lock_t lock;
    TAILQ_HEAD(, sg_idf_waiter) waiter_list;
} sg_idf_cond_t;

/* One region block per object: ESP-IDF's struct first (its address is the
 * pthread handle), then the FreeRTOS object's buffer. */
typedef struct {
    sg_idf_mutex_t m;
    StaticSemaphore_t buf;
} sg_mutex_block_t;
typedef struct {
    sg_idf_cond_t c;
    StaticSemaphore_t buf;
} sg_cond_block_t;

static struct {
    atomic_size_t mutex_live, cond_live;       /* in the region now */
    atomic_size_t mutex_made, cond_made;       /* in the region since boot */
    atomic_size_t mutex_outside, cond_outside; /* Tor's, made by ESP-IDF (internal RAM): region full */
    atomic_size_t busy;                        /* destroy refused (EBUSY), the object stays */
} S;

static bool here(void)
{
    return sgtor_region_tor_task();
}

int __wrap_pthread_mutex_init(pthread_mutex_t *m, const pthread_mutexattr_t *attr)
{
    if (!m || !here()) return __real_pthread_mutex_init(m, attr);
    int type = PTHREAD_MUTEX_NORMAL;
    if (attr) {
        if (pthread_mutexattr_gettype(attr, &type) != 0) return EINVAL;
        if (type != PTHREAD_MUTEX_NORMAL && type != PTHREAD_MUTEX_RECURSIVE && type != PTHREAD_MUTEX_ERRORCHECK) return EINVAL;
    }
    sg_mutex_block_t *b = sgtor_heap_alloc(sizeof *b, 0);
    if (b && !sgtor_region_holds(b)) { sgtor_heap_free(b); b = NULL; }
    if (!b) {
        atomic_fetch_add(&S.mutex_outside, 1);
        return __real_pthread_mutex_init(m, attr);
    }
    b->m.type = type;
    b->m.sem = type == PTHREAD_MUTEX_RECURSIVE ? xSemaphoreCreateRecursiveMutexStatic(&b->buf)
                                               : xSemaphoreCreateMutexStatic(&b->buf);
    if (!b->m.sem) {
        sgtor_heap_free(b);
        atomic_fetch_add(&S.mutex_outside, 1);
        return __real_pthread_mutex_init(m, attr);
    }
    *m = (pthread_mutex_t)(uintptr_t)&b->m;
    atomic_fetch_add(&S.mutex_live, 1);
    atomic_fetch_add(&S.mutex_made, 1);
    return 0;
}

int __wrap_pthread_mutex_destroy(pthread_mutex_t *m)
{
    if (!m || *m == (pthread_mutex_t)PTHREAD_MUTEX_INITIALIZER) return __real_pthread_mutex_destroy(m);
    sg_mutex_block_t *b = (sg_mutex_block_t *)(uintptr_t)*m;
    if (!b || !sgtor_region_holds(b)) return __real_pthread_mutex_destroy(m);
    /* As pthread.c: busy if it cannot be taken now (an error-checking mutex
     * held by the caller is taken already); then given back and deleted. */
    bool mine = b->m.type == PTHREAD_MUTEX_ERRORCHECK && xSemaphoreGetMutexHolder(b->m.sem) == xTaskGetCurrentTaskHandle();
    if (!mine) {
        BaseType_t ok = b->m.type == PTHREAD_MUTEX_RECURSIVE ? xSemaphoreTakeRecursive(b->m.sem, 0) : xSemaphoreTake(b->m.sem, 0);
        if (ok != pdTRUE) { atomic_fetch_add(&S.busy, 1); return EBUSY; }
    }
    if (b->m.type == PTHREAD_MUTEX_RECURSIVE) (void)xSemaphoreGiveRecursive(b->m.sem);
    else (void)xSemaphoreGive(b->m.sem);
    vSemaphoreDelete(b->m.sem);   /* static: frees nothing */
    *m = 0;
    sgtor_heap_free(b);
    atomic_fetch_sub(&S.mutex_live, 1);
    return 0;
}

int __wrap_pthread_cond_init(pthread_cond_t *cv, const pthread_condattr_t *attr)
{
    if (!cv || !here()) return __real_pthread_cond_init(cv, attr);
    sg_cond_block_t *b = sgtor_heap_alloc(sizeof *b, 0);
    if (b && !sgtor_region_holds(b)) { sgtor_heap_free(b); b = NULL; }
    if (!b) {
        atomic_fetch_add(&S.cond_outside, 1);
        return __real_pthread_cond_init(cv, attr);
    }
    memset(b, 0, sizeof *b);
    /* The newlib lock ESP-IDF uses for the waiter list: a recursive mutex
     * (locks.c _lock_init_recursive stores the handle in the _lock_t). */
    SemaphoreHandle_t s = xSemaphoreCreateRecursiveMutexStatic(&b->buf);
    if (!s) {
        sgtor_heap_free(b);
        atomic_fetch_add(&S.cond_outside, 1);
        return __real_pthread_cond_init(cv, attr);
    }
    b->c.lock = (_lock_t)(uintptr_t)s;
    TAILQ_INIT(&b->c.waiter_list);
    *cv = (pthread_cond_t)(uintptr_t)&b->c;
    atomic_fetch_add(&S.cond_live, 1);
    atomic_fetch_add(&S.cond_made, 1);
    return 0;
}

int __wrap_pthread_cond_destroy(pthread_cond_t *cv)
{
    if (!cv || *cv == (pthread_cond_t)PTHREAD_COND_INITIALIZER) return __real_pthread_cond_destroy(cv);
    sg_cond_block_t *b = (sg_cond_block_t *)(uintptr_t)*cv;
    if (!b || !sgtor_region_holds(b)) return __real_pthread_cond_destroy(cv);
    /* As pthread_cond_var.c: busy while a waiter is on the list. */
    _lock_acquire_recursive(&b->c.lock);
    bool busy = !TAILQ_EMPTY(&b->c.waiter_list);
    _lock_release_recursive(&b->c.lock);
    if (busy) { atomic_fetch_add(&S.busy, 1); return EBUSY; }
    *cv = 0;
    vSemaphoreDelete((SemaphoreHandle_t)(uintptr_t)b->c.lock);   /* static: frees nothing */
    sgtor_heap_free(b);
    atomic_fetch_sub(&S.cond_live, 1);
    return 0;
}

/* [mutexes in the region now, condition variables now, mutexes made there
 * since boot, condition variables made there since boot, Tor's mutexes made
 * in internal RAM (region full), condition variables likewise, destroys
 * refused as busy, bytes per mutex block, bytes per condition variable block]. */
size_t sgtor_region_sync(int64_t *out, size_t n)
{
    if (!out || n < 9) return 0;
    out[0] = (int64_t)atomic_load(&S.mutex_live);
    out[1] = (int64_t)atomic_load(&S.cond_live);
    out[2] = (int64_t)atomic_load(&S.mutex_made);
    out[3] = (int64_t)atomic_load(&S.cond_made);
    out[4] = (int64_t)atomic_load(&S.mutex_outside);
    out[5] = (int64_t)atomic_load(&S.cond_outside);
    out[6] = (int64_t)atomic_load(&S.busy);
    out[7] = (int64_t)sizeof(sg_mutex_block_t);
    out[8] = (int64_t)sizeof(sg_cond_block_t);
    return 9;
}
