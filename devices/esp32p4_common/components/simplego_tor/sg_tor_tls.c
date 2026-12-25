/**
 * sg_tor_tls.c - thread-specific values without a destructor stay readable
 * until a thread's last destructor has run (#139)
 *
 * The stop/start leak of #136 to #138 (condition variables +9 per cycle,
 * internal RAM about -1 KB per cycle, Rust blocks +35 per cycle) is the
 * thread handle of every Rust thread that ends: std::thread::Thread (an Arc
 * with the thread's name and its Parker: a pthread condvar made with
 * pthread_cond_init and a pthread mutex ESP-IDF makes lazily from internal
 * RAM on its first lock) is never dropped.
 *
 * Why (Rust nightly-2026-10-19 std, ESP-IDF 6.1.1):
 *  - riscv32imafc-esp-espidf has no target_thread_local, so std keeps its
 *    thread-locals in pthread keys (library/std/src/sys/thread_local/mod.rs:
 *    os.rs, guard/key.rs). The current thread's handle is a key WITHOUT a
 *    destructor (thread/current.rs `local_pointer! { static CURRENT; }`).
 *  - std drops it from rt::thread_cleanup (rt.rs -> thread::drop_current),
 *    which runs from the destructor of guard/key.rs's CLEANUP key, and only
 *    on its SECOND call: the first call (value DEFER) sets the value RUN so
 *    that the POSIX destructor rounds call it again later. drop_current reads
 *    CURRENT then.
 *  - POSIX (and glibc) keep values of keys without a destructor during the
 *    destructor rounds. ESP-IDF does not: pthread_local_storage.c
 *    pthread_cleanup_thread_specific_data_callback takes EVERY entry off the
 *    thread's list (SLIST_REMOVE_HEAD) and frees it as it walks, destructor or
 *    not (called from pthread_exit, pthread.c, before the task is deleted).
 *    The RUN entry is appended at the list's end, so when drop_current runs,
 *    CURRENT's entry is gone: pthread_getspecific returns NULL, drop_current
 *    sees no handle and the Arc stays.
 *  Every Rust thread that ends leaks its handle that way: Tor's own threads
 *  at each stop (tor, dirload, dirpre, dirsnap, tokio's workers) and tokio's
 *  blocking threads whenever one ends after its idle time.
 *
 * The fix, with --wrap of pthread_key_create/_delete and pthread_get/
 * setspecific (CMakeLists.txt): the values of keys made without a destructor
 * live in a small table per thread (not in ESP-IDF's list). The table itself
 * is the value of one ESP-IDF key whose destructor puts the table back at
 * the list's end as long as something was set since its last turn; so it is
 * freed only after a full turn in which no destructor set any value, i.e.
 * after Rust's CLEANUP RUN has dropped the handle. Keys with a destructor,
 * and every value ESP-IDF's list holds, stay ESP-IDF's own. When the table
 * is full or the key set is full, ESP-IDF's own functions serve the key
 * (counted: `spill`). A table found on a task other than its own (ESP-IDF's
 * idle-task cleanup of a FreeRTOS task) is freed at once.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

int __real_pthread_key_create(pthread_key_t *key, void (*dtor)(void *));
int __real_pthread_key_delete(pthread_key_t key);
void *__real_pthread_getspecific(pthread_key_t key);
int __real_pthread_setspecific(pthread_key_t key, const void *value);

#define SG_TLS_KEYS 32   /* keys without a destructor (Rust std: a handful) */
#define SG_TLS_VALUES 16 /* values per thread */
#define SG_TLS_TURNS 16  /* most turns a table takes at a thread's end */

typedef struct {
    void *owner;      /* the task the table belongs to */
    uint16_t turns;   /* times put back at the list's end */
    uint16_t sets;    /* values set on this thread since the last turn */
    uint16_t n;
    struct {
        pthread_key_t key;
        void *value;
    } v[SG_TLS_VALUES];
} sg_tls_t;

static _Atomic pthread_key_t s_plain[SG_TLS_KEYS]; /* 0: free slot (ESP-IDF's keys start at 1) */
static atomic_size_t s_plain_hi;                    /* slots used so far */
static pthread_key_t s_table_key;
static pthread_once_t s_table_once = PTHREAD_ONCE_INIT;
static atomic_bool s_table_ok;

static struct {
    atomic_size_t live, made, freed, foreign_freed, spill, turns_max, late;
} T;

static void table_end(void *p);

static void make_table_key(void)
{
    if (__real_pthread_key_create(&s_table_key, table_end) == 0) atomic_store(&s_table_ok, true);
}

static bool plain(pthread_key_t key)
{
    size_t hi = atomic_load(&s_plain_hi);
    for (size_t i = 0; i < hi && i < SG_TLS_KEYS; i++) {
        if (atomic_load(&s_plain[i]) == key) return true;
    }
    return false;
}

static sg_tls_t *table(void)
{
    if (!atomic_load(&s_table_ok)) return NULL;
    return (sg_tls_t *)__real_pthread_getspecific(s_table_key);
}

static void table_end(void *p)
{
    sg_tls_t *t = (sg_tls_t *)p;
    if (!t) return;
    bool own = t->owner == (void *)xTaskGetCurrentTaskHandle();
    if (own && t->sets != 0 && t->turns < SG_TLS_TURNS) {
        /* Something was set since the last turn: an entry may follow ours.
         * Go to the end of the list again (ESP-IDF appends, and its walk
         * takes the new entry in the same pass). */
        t->turns++;
        t->sets = 0;
        size_t m = atomic_load(&T.turns_max);
        while (t->turns > m && !atomic_compare_exchange_weak(&T.turns_max, &m, t->turns)) {}
        if (__real_pthread_setspecific(s_table_key, t) == 0) return;
    }
    if (!own) atomic_fetch_add(&T.foreign_freed, 1);
    free(t);
    atomic_fetch_sub(&T.live, 1);
    atomic_fetch_add(&T.freed, 1);
}

int __wrap_pthread_key_create(pthread_key_t *key, void (*dtor)(void *))
{
    int r = __real_pthread_key_create(key, dtor);
    if (r != 0 || dtor != NULL) return r;
    pthread_once(&s_table_once, make_table_key);
    if (!atomic_load(&s_table_ok)) return r;
    for (size_t i = 0; i < SG_TLS_KEYS; i++) {
        pthread_key_t z = 0;
        if (atomic_compare_exchange_strong(&s_plain[i], &z, *key)) {
            size_t hi = atomic_load(&s_plain_hi);
            while (hi < i + 1 && !atomic_compare_exchange_weak(&s_plain_hi, &hi, i + 1)) {}
            return r;
        }
    }
    atomic_fetch_add(&T.spill, 1); /* key set full: ESP-IDF's own list */
    return r;
}

int __wrap_pthread_key_delete(pthread_key_t key)
{
    size_t hi = atomic_load(&s_plain_hi);
    for (size_t i = 0; i < hi && i < SG_TLS_KEYS; i++) {
        pthread_key_t k = key;
        if (atomic_compare_exchange_strong(&s_plain[i], &k, 0)) {
            sg_tls_t *t = table();
            if (t) {
                for (uint16_t j = 0; j < t->n; j++) {
                    if (t->v[j].key == key) { t->v[j] = t->v[--t->n]; break; }
                }
            }
            break;
        }
    }
    return __real_pthread_key_delete(key);
}

void *__wrap_pthread_getspecific(pthread_key_t key)
{
    if (!plain(key)) return __real_pthread_getspecific(key);
    sg_tls_t *t = table();
    if (t) {
        for (uint16_t j = 0; j < t->n; j++) {
            if (t->v[j].key == key) return t->v[j].value;
        }
    }
    return __real_pthread_getspecific(key); /* spilled values, or none */
}

int __wrap_pthread_setspecific(pthread_key_t key, const void *value)
{
    sg_tls_t *t = table();
    if (t && value) t->sets++;
    if (!plain(key)) return __real_pthread_setspecific(key, value);
    if (t) {
        for (uint16_t j = 0; j < t->n; j++) {
            if (t->v[j].key == key) {
                if (value) t->v[j].value = (void *)value;
                else t->v[j] = t->v[--t->n];
                return 0;
            }
        }
    }
    if (!value) return __real_pthread_setspecific(key, NULL);
    if (!t) {
        t = (sg_tls_t *)calloc(1, sizeof *t);
        if (!t) return ENOMEM;
        t->owner = (void *)xTaskGetCurrentTaskHandle();
        if (__real_pthread_setspecific(s_table_key, t) != 0) { free(t); return ENOMEM; }
        atomic_fetch_add(&T.live, 1);
        atomic_fetch_add(&T.made, 1);
    } else if (t->turns != 0) {
        atomic_fetch_add(&T.late, 1); /* set during the thread's end (allowed, counted) */
    }
    if (t->n == SG_TLS_VALUES) {
        atomic_fetch_add(&T.spill, 1);
        return __real_pthread_setspecific(key, value);
    }
    t->v[t->n].key = key;
    t->v[t->n].value = (void *)value;
    t->n++;
    return 0;
}

/* [keys without a destructor, tables live, tables made, tables freed, tables
 * freed on another task, values served by ESP-IDF's list (full), most turns a
 * table took at a thread's end, values set during a thread's end]. */
size_t sgtor_tls_stats(int64_t *out, size_t n)
{
    if (!out || n < 8) return 0;
    size_t keys = 0, hi = atomic_load(&s_plain_hi);
    for (size_t i = 0; i < hi && i < SG_TLS_KEYS; i++) keys += atomic_load(&s_plain[i]) != 0;
    out[0] = (int64_t)keys;
    out[1] = (int64_t)atomic_load(&T.live);
    out[2] = (int64_t)atomic_load(&T.made);
    out[3] = (int64_t)atomic_load(&T.freed);
    out[4] = (int64_t)atomic_load(&T.foreign_freed);
    out[5] = (int64_t)atomic_load(&T.spill);
    out[6] = (int64_t)atomic_load(&T.turns_max);
    out[7] = (int64_t)atomic_load(&T.late);
    return 8;
}
