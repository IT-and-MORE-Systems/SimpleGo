/* Host stub (test_mem_lend): a binary semaphore, ticks are milliseconds */
#pragma once
#include "FreeRTOS.h"
#include <stdlib.h>
#include <time.h>
#include <errno.h>
typedef struct { pthread_mutex_t m; pthread_cond_t c; int v; } host_sem_t;
typedef host_sem_t *SemaphoreHandle_t;
static inline SemaphoreHandle_t xSemaphoreCreateBinary(void)
{
    host_sem_t *s = calloc(1, sizeof(*s));
    pthread_mutex_init(&s->m, NULL);
    pthread_cond_init(&s->c, NULL);
    return s;
}
static inline void vSemaphoreDelete(SemaphoreHandle_t s) { free(s); }
static inline int xSemaphoreGive(SemaphoreHandle_t s)
{
    pthread_mutex_lock(&s->m);
    s->v = 1;
    pthread_cond_broadcast(&s->c);
    pthread_mutex_unlock(&s->m);
    return 1;
}
static inline int xSemaphoreTake(SemaphoreHandle_t s, TickType_t ms)
{
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    t.tv_sec += ms / 1000;
    t.tv_nsec += (long)(ms % 1000) * 1000000L;
    if (t.tv_nsec >= 1000000000L) { t.tv_sec++; t.tv_nsec -= 1000000000L; }
    pthread_mutex_lock(&s->m);
    int rc = 0;
    while (!s->v && rc != ETIMEDOUT) rc = pthread_cond_timedwait(&s->c, &s->m, &t);
    int got = s->v;
    s->v = 0;
    pthread_mutex_unlock(&s->m);
    return got;
}
