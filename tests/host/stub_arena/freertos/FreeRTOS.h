/* Host stub (test_mem_lend): critical sections and binary semaphores on pthreads */
#pragma once
#include <pthread.h>
#include <stdint.h>
#include <stdbool.h>
typedef struct { pthread_mutex_t m; } portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED { PTHREAD_MUTEX_INITIALIZER }
#define portENTER_CRITICAL(x) pthread_mutex_lock(&(x)->m)
#define portEXIT_CRITICAL(x) pthread_mutex_unlock(&(x)->m)
typedef uint32_t TickType_t;
#define pdMS_TO_TICKS(ms) ((TickType_t)(ms))
#define portMAX_DELAY 0xFFFFFFFFu
#define pdTRUE 1
#define pdFALSE 0
