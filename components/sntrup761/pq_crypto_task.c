/*
 * pq_crypto_task.c - Dedicated crypto task for post-quantum operations
 *
 * Architecture:
 *   - 80 KB stack in PSRAM (heap_caps_malloc + xTaskCreateStatic)
 *   - PSRAM is safe here: this task does NOT write NVS (the ESP32-S3
 *     hardware constraint only affects NVS/flash writes, which disable
 *     the cache that PSRAM depends on). SHA-512 hardware accelerator
 *     uses memory-mapped peripheral registers, not DMA.
 *   - Waits on FreeRTOS queue for work items
 *   - Serializes all sntrup761 operations (keygen, encap, decap)
 *   - Supports background keypair pre-computation
 *
 * Request ownership (fix for the timeout use-after-free, Phone 02a):
 *   - Every blocking call allocates ONE request object on the heap. It
 *     holds the operation, its own copies of all inputs, its own output
 *     buffers, the result code, the completion semaphore and a reference
 *     count of 2 (caller and worker).
 *   - The queue carries only the pointer to that object.
 *   - The worker computes into the object's buffers, stores the result,
 *     gives the semaphore and drops its reference.
 *   - The caller waits. On success it copies the outputs into its own
 *     buffers and drops its reference. On timeout it copies nothing,
 *     marks the object abandoned and drops its reference.
 *   - Whoever drops the last reference wipes the whole object (all secret
 *     buffers), deletes the semaphore and frees the object.
 *   Nothing the caller owns is ever written after a call has returned.
 *
 * Why PSRAM: Internal SRAM has only ~6 KB free after SimpleGo boots
 * (measured Session 46). 80 KB from internal SRAM is impossible.
 * PSRAM has ~7.9 MB free. Decision documented and approved.
 *
 * NVS persistence of PQ keys is handled by smp_app_task (SRAM stack).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * License: AGPL-3.0
 */

#include "pq_crypto_task.h"
#include "sntrup761.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include <string.h>
#include <sodium.h>
#include "esp_heap_caps.h"

static const char *TAG = "pq_crypto";

/* ---- Request types ---- */

typedef enum {
    PQ_OP_KEYGEN,
    PQ_OP_ENC,
    PQ_OP_DEC,
    PQ_OP_PRECOMPUTE,  /* background keypair generation */
} pq_op_type_t;

/*
 * One request. Owned jointly by the caller and the worker through refs.
 * All key material lives inside the object, never in caller memory.
 *
 *   KEYGEN: out pk, sk
 *   ENC:    in pk;      out ct, ss
 *   DEC:    in ct, sk;  out ss
 */
typedef struct {
    pq_op_type_t op;
    int result;                  /* written by the worker, read by the caller after done */
    SemaphoreHandle_t done_sem;  /* given by the worker when result is final */
    uint8_t refs;                /* protected by s_req_lock */
    bool abandoned;              /* set by the caller on timeout, protected by s_req_lock */
    uint8_t pk[SNTRUP761_PUBLICKEYBYTES];
    uint8_t sk[SNTRUP761_SECRETKEYBYTES];
    uint8_t ct[SNTRUP761_CIPHERTEXTBYTES];
    uint8_t ss[SNTRUP761_BYTES];
} pq_request_t;

/* Marker queued for background pre-computation. It has no caller and no
 * buffers; the worker recognises it by address and never frees it. */
static uint8_t s_precompute_marker;
#define PQ_PRECOMPUTE_MARKER ((pq_request_t *)(void *)&s_precompute_marker)

/* Marker queued by pq_crypto_task_deinit(): the worker finishes the
 * operation it is in (it may hold the SHA peripheral or the entropy lock),
 * then gives s_stopped and waits to be deleted. */
static uint8_t s_stop_marker;
#define PQ_STOP_MARKER ((pq_request_t *)(void *)&s_stop_marker)
static StaticSemaphore_t s_stopped_buf;
static SemaphoreHandle_t s_stopped = NULL;

/* ---- Static state ---- */

static TaskHandle_t s_crypto_task = NULL;
static QueueHandle_t s_request_queue = NULL;

/* Protects refs, abandoned and s_live_requests of every request object. */
static portMUX_TYPE s_req_lock = portMUX_INITIALIZER_UNLOCKED;
static uint32_t s_live_requests = 0;

/* xTaskCreateStatic resources - stack allocated from PSRAM at runtime */
static StaticTask_t s_crypto_task_tcb;
static StackType_t *s_crypto_stack = NULL;  /* heap_caps_malloc(PSRAM) */

/* Pre-computed keypair buffer */
static uint8_t s_precomp_pk[SNTRUP761_PUBLICKEYBYTES];
static uint8_t s_precomp_sk[SNTRUP761_SECRETKEYBYTES];
static volatile bool s_precomp_ready = false;
static SemaphoreHandle_t s_precomp_mutex = NULL;

/* ---- Request object lifetime ---- */

static pq_request_t *req_alloc(pq_op_type_t op) {
    /* About 4 KB: PSRAM first (internal SRAM is scarce), internal as fallback. */
    pq_request_t *req = heap_caps_calloc(1, sizeof(*req), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (req == NULL) {
        req = heap_caps_calloc(1, sizeof(*req), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    if (req == NULL) {
        return NULL;
    }
    req->done_sem = xSemaphoreCreateBinary();
    if (req->done_sem == NULL) {
        heap_caps_free(req);
        return NULL;
    }
    req->op = op;
    req->result = -1;
    req->refs = 2;  /* caller + worker */
    req->abandoned = false;

    taskENTER_CRITICAL(&s_req_lock);
    s_live_requests++;
    taskEXIT_CRITICAL(&s_req_lock);
    return req;
}

/* Wipe and free. Only called by whoever dropped the last reference. */
static void req_destroy(pq_request_t *req) {
    vSemaphoreDelete(req->done_sem);
    sodium_memzero(req, sizeof(*req));
    heap_caps_free(req);

    taskENTER_CRITICAL(&s_req_lock);
    s_live_requests--;
    taskEXIT_CRITICAL(&s_req_lock);
}

/* Drop one reference; the last one destroys the object. */
static void req_release(pq_request_t *req) {
    bool last;
    taskENTER_CRITICAL(&s_req_lock);
    last = (--req->refs == 0);
    taskEXIT_CRITICAL(&s_req_lock);
    if (last) {
        req_destroy(req);
    }
}

static bool req_is_abandoned(pq_request_t *req) {
    bool abandoned;
    taskENTER_CRITICAL(&s_req_lock);
    abandoned = req->abandoned;
    taskEXIT_CRITICAL(&s_req_lock);
    return abandoned;
}

/* ---- Internal: execute operations (worker side, own buffers only) ---- */

static void handle_request(pq_request_t *req) {
    if (req_is_abandoned(req)) {
        /* Caller already gave up; do not spend time on secret material
         * nobody will read. */
        req->result = -1;
        return;
    }

    int64_t t0 = esp_timer_get_time();
    int ret = -1;
    switch (req->op) {
        case PQ_OP_KEYGEN:
            ret = sntrup761_keypair(req->pk, req->sk);
            break;
        case PQ_OP_ENC:
            ret = sntrup761_enc(req->ct, req->ss, req->pk);
            break;
        case PQ_OP_DEC:
            ret = sntrup761_dec(req->ss, req->ct, req->sk);
            break;
        default:
            break;
    }
    req->result = ret;
    ESP_LOGD(TAG, "op %d: %lld us (%d)", (int)req->op,
             (long long)(esp_timer_get_time() - t0), ret);
}

static void handle_precompute(void) {
    if (s_precomp_ready) {
        ESP_LOGD(TAG, "precompute: keypair already available, skipping");
        return;
    }

    uint8_t pk[SNTRUP761_PUBLICKEYBYTES];
    uint8_t sk[SNTRUP761_SECRETKEYBYTES];

    int64_t t0 = esp_timer_get_time();
    int ret = sntrup761_keypair(pk, sk);
    int64_t dt = esp_timer_get_time() - t0;

    if (ret == 0) {
        xSemaphoreTake(s_precomp_mutex, portMAX_DELAY);
        memcpy(s_precomp_pk, pk, sizeof(s_precomp_pk));
        memcpy(s_precomp_sk, sk, sizeof(s_precomp_sk));
        s_precomp_ready = true;
        xSemaphoreGive(s_precomp_mutex);
        ESP_LOGI(TAG, "precomputed keypair ready (%lld us)", (long long)dt);
    } else {
        ESP_LOGE(TAG, "precompute keygen failed: %d", ret);
    }

    /* Wipe local copies */
    sodium_memzero(pk, sizeof(pk));
    sodium_memzero(sk, sizeof(sk));
}

/* ---- Task function ---- */

static void crypto_task(void *arg) {
    pq_request_t *req;

    ESP_LOGI(TAG, "crypto task started on core %d, stack %d bytes",
             xPortGetCoreID(), PQ_CRYPTO_TASK_STACK_SIZE);

    /* Report initial stack */
    UBaseType_t hwm = uxTaskGetStackHighWaterMark(NULL);
    ESP_LOGI(TAG, "initial stack free: %u bytes",
             (unsigned int)(hwm * sizeof(StackType_t)));

    while (1) {
        if (xQueueReceive(s_request_queue, &req, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        if (req == PQ_PRECOMPUTE_MARKER) {
            handle_precompute();
            continue;
        }
        if (req == PQ_STOP_MARKER) {
            xSemaphoreGive(s_stopped);
            for (;;) vTaskSuspend(NULL);    /* deleted by deinit */
        }

        handle_request(req);

        /* The semaphore stays valid until the last reference is dropped,
         * and this task still holds one. */
        xSemaphoreGive(req->done_sem);
        req_release(req);
    }
}

/* ---- Public API: init/deinit ---- */

esp_err_t pq_crypto_task_init(void) {
    if (s_crypto_task != NULL) {
        ESP_LOGW(TAG, "already initialized");
        return ESP_OK;
    }

    s_stopped = xSemaphoreCreateBinaryStatic(&s_stopped_buf);

    /* Create pre-computation mutex */
    s_precomp_mutex = xSemaphoreCreateMutex();
    if (s_precomp_mutex == NULL) {
        ESP_LOGE(TAG, "failed to create precomp mutex");
        return ESP_ERR_NO_MEM;
    }

    /* Create request queue: it carries pointers to request objects */
    s_request_queue = xQueueCreate(PQ_CRYPTO_QUEUE_DEPTH, sizeof(pq_request_t *));
    if (s_request_queue == NULL) {
        ESP_LOGE(TAG, "failed to create request queue");
        vSemaphoreDelete(s_precomp_mutex);
        s_precomp_mutex = NULL;
        return ESP_ERR_NO_MEM;
    }

    /* Allocate 80 KB stack from PSRAM explicitly.
     *
     * Why PSRAM is safe for this task:
     *   1. No NVS writes (flash ops disable cache, PSRAM depends on cache)
     *   2. SHA-512 peripheral is memory-mapped, not DMA-based
     *   3. All crypto is pure computation, no SPI/flash interaction
     *
     * Internal SRAM budget: only ~6 KB free after boot (Session 46 measurement).
     * PSRAM budget: ~7.9 MB free. 80 KB is negligible.
     */
    size_t stack_words = PQ_CRYPTO_TASK_STACK_SIZE / sizeof(StackType_t);
    s_crypto_stack = (StackType_t *)heap_caps_malloc(
        PQ_CRYPTO_TASK_STACK_SIZE, MALLOC_CAP_SPIRAM);

    if (s_crypto_stack == NULL) {
        ESP_LOGE(TAG, "failed to allocate %d bytes from PSRAM for crypto stack",
                 PQ_CRYPTO_TASK_STACK_SIZE);
        ESP_LOGE(TAG, "free PSRAM: %u bytes",
                 (unsigned int)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
        vQueueDelete(s_request_queue);
        s_request_queue = NULL;
        vSemaphoreDelete(s_precomp_mutex);
        s_precomp_mutex = NULL;
        return ESP_ERR_NO_MEM;
    }

    /* Create task with static stack (PSRAM) and static TCB (BSS/SRAM). */
    s_crypto_task = xTaskCreateStaticPinnedToCore(
        crypto_task,
        "pq_crypto",
        stack_words,
        NULL,
        PQ_CRYPTO_TASK_PRIORITY,
        s_crypto_stack,
        &s_crypto_task_tcb,
        PQ_CRYPTO_TASK_CORE
    );

    if (s_crypto_task == NULL) {
        /* Should never happen with xTaskCreateStatic, but be defensive */
        ESP_LOGE(TAG, "xTaskCreateStaticPinnedToCore returned NULL");
        heap_caps_free(s_crypto_stack);
        s_crypto_stack = NULL;
        vQueueDelete(s_request_queue);
        s_request_queue = NULL;
        vSemaphoreDelete(s_precomp_mutex);
        s_precomp_mutex = NULL;
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "initialized (stack %d KB PSRAM, core %d)",
             PQ_CRYPTO_TASK_STACK_SIZE / 1024, PQ_CRYPTO_TASK_CORE);
    ESP_LOGI(TAG, "free PSRAM: %u bytes, free SRAM: %u bytes",
             (unsigned int)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
             (unsigned int)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));

    return ESP_OK;
}

esp_err_t pq_crypto_task_deinit(void) {
    esp_err_t err = ESP_OK;
    if (s_crypto_task != NULL) {
        /* Ahead of every queued request: the worker ends its current
         * operation and stops. A keygen takes about a second. */
        pq_request_t *stop = PQ_STOP_MARKER;
        bool stopped = s_request_queue != NULL && s_stopped != NULL &&
                       xQueueSendToFront(s_request_queue, &stop, pdMS_TO_TICKS(5000)) == pdTRUE &&
                       xSemaphoreTake(s_stopped, pdMS_TO_TICKS(5000)) == pdTRUE;
        if (!stopped) {
            /* it may hold a lock: the caller must not go on as if it had stopped */
            ESP_LOGE(TAG, "the crypto task did not stop");
            return ESP_ERR_TIMEOUT;
        }
        vTaskDelete(s_crypto_task);
        s_crypto_task = NULL;
    }
    if (s_crypto_stack != NULL) {
        /* Wipe stack memory before freeing (may contain key material) */
        sodium_memzero(s_crypto_stack, PQ_CRYPTO_TASK_STACK_SIZE);
        heap_caps_free(s_crypto_stack);
        s_crypto_stack = NULL;
    }
    if (s_request_queue != NULL) {
        /* Drop the worker's reference of every request still queued */
        pq_request_t *req;
        while (xQueueReceive(s_request_queue, &req, 0) == pdTRUE) {
            if (req != PQ_PRECOMPUTE_MARKER && req != PQ_STOP_MARKER) {
                req->result = -1;
                xSemaphoreGive(req->done_sem);
                req_release(req);
            }
        }
        vQueueDelete(s_request_queue);
        s_request_queue = NULL;
    }
    if (s_precomp_mutex != NULL) {
        /* Wipe pre-computed keys before destroying */
        xSemaphoreTake(s_precomp_mutex, portMAX_DELAY);
        sodium_memzero(s_precomp_pk, sizeof(s_precomp_pk));
        sodium_memzero(s_precomp_sk, sizeof(s_precomp_sk));
        s_precomp_ready = false;
        xSemaphoreGive(s_precomp_mutex);
        vSemaphoreDelete(s_precomp_mutex);
        s_precomp_mutex = NULL;
    }
    if (s_stopped != NULL) {
        vSemaphoreDelete(s_stopped);
        s_stopped = NULL;
    }
    ESP_LOGI(TAG, "deinitialized");
    return err;
}

/* ---- Internal: submit blocking request ---- */

/*
 * Queue req and wait. Returns ESP_OK only if the worker finished with
 * result 0 within the timeout; the caller may then read req's outputs
 * and must call req_release(). On any other return the request has
 * already been released here and must not be touched again.
 *
 * timeout_ms covers the whole call: waiting for a free queue slot and
 * waiting for the result. (A fixed 100 ms for the slot made a call with
 * a long timeout fail while the worker ran one 1.3 s keygen and the
 * queue held abandoned requests.)
 */
static esp_err_t submit_request(pq_request_t *req, uint32_t timeout_ms) {
    TickType_t wait = (timeout_ms == 0) ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms);
    if (wait == 0) {
        wait = 1;
    }
    TickType_t start = xTaskGetTickCount();

    if (xQueueSend(s_request_queue, &req, wait) != pdTRUE) {
        /* Never queued: the worker will never see it, drop both refs. */
        ESP_LOGE(TAG, "request queue full");
        req_release(req);
        req_release(req);
        return ESP_ERR_TIMEOUT;
    }

    if (wait != portMAX_DELAY) {
        TickType_t used = xTaskGetTickCount() - start;
        wait = (used < wait) ? wait - used : 0;
    }
    if (xSemaphoreTake(req->done_sem, wait) != pdTRUE) {
        ESP_LOGE(TAG, "operation timed out after %lu ms", (unsigned long)timeout_ms);
        taskENTER_CRITICAL(&s_req_lock);
        req->abandoned = true;
        taskEXIT_CRITICAL(&s_req_lock);
        req_release(req);
        return ESP_ERR_TIMEOUT;
    }

    if (req->result != 0) {
        req_release(req);
        return ESP_FAIL;
    }
    return ESP_OK;
}

static pq_request_t *new_request(pq_op_type_t op) {
    if (s_request_queue == NULL || s_crypto_task == NULL) {
        ESP_LOGE(TAG, "crypto task not initialized");
        return NULL;
    }
    pq_request_t *req = req_alloc(op);
    if (req == NULL) {
        ESP_LOGE(TAG, "failed to allocate request");
    }
    return req;
}

/* ---- Public API: blocking operations ---- */

esp_err_t pq_crypto_keygen(uint8_t *pk, uint8_t *sk, uint32_t timeout_ms) {
    if (pk == NULL || sk == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_request_queue == NULL || s_crypto_task == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    pq_request_t *req = new_request(PQ_OP_KEYGEN);
    if (req == NULL) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = submit_request(req, timeout_ms);
    if (err == ESP_OK) {
        memcpy(pk, req->pk, SNTRUP761_PUBLICKEYBYTES);
        memcpy(sk, req->sk, SNTRUP761_SECRETKEYBYTES);
        req_release(req);
    }
    return err;
}

esp_err_t pq_crypto_enc(uint8_t *ct, uint8_t *ss, const uint8_t *pk,
                         uint32_t timeout_ms) {
    if (ct == NULL || ss == NULL || pk == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_request_queue == NULL || s_crypto_task == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    pq_request_t *req = new_request(PQ_OP_ENC);
    if (req == NULL) {
        return ESP_ERR_NO_MEM;
    }
    memcpy(req->pk, pk, SNTRUP761_PUBLICKEYBYTES);
    esp_err_t err = submit_request(req, timeout_ms);
    if (err == ESP_OK) {
        memcpy(ct, req->ct, SNTRUP761_CIPHERTEXTBYTES);
        memcpy(ss, req->ss, SNTRUP761_BYTES);
        req_release(req);
    }
    return err;
}

esp_err_t pq_crypto_dec(uint8_t *ss, const uint8_t *ct, const uint8_t *sk,
                         uint32_t timeout_ms) {
    if (ss == NULL || ct == NULL || sk == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_request_queue == NULL || s_crypto_task == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    pq_request_t *req = new_request(PQ_OP_DEC);
    if (req == NULL) {
        return ESP_ERR_NO_MEM;
    }
    memcpy(req->ct, ct, SNTRUP761_CIPHERTEXTBYTES);
    memcpy(req->sk, sk, SNTRUP761_SECRETKEYBYTES);
    esp_err_t err = submit_request(req, timeout_ms);
    if (err == ESP_OK) {
        memcpy(ss, req->ss, SNTRUP761_BYTES);
        req_release(req);
    }
    return err;
}

/* ---- Public API: pre-computation ---- */

esp_err_t pq_crypto_precompute_keypair(void) {
    if (s_precomp_ready) {
        return ESP_ERR_INVALID_STATE;  /* Already have one */
    }
    if (s_request_queue == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    pq_request_t *marker = PQ_PRECOMPUTE_MARKER;
    if (xQueueSend(s_request_queue, &marker, 0) != pdTRUE) {
        ESP_LOGW(TAG, "precompute: queue full, will retry later");
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGD(TAG, "precompute: keygen queued");
    return ESP_OK;
}

bool pq_crypto_get_precomputed(uint8_t *pk, uint8_t *sk) {
    if (!s_precomp_ready || s_precomp_mutex == NULL) {
        return false;
    }

    xSemaphoreTake(s_precomp_mutex, portMAX_DELAY);
    if (!s_precomp_ready) {
        xSemaphoreGive(s_precomp_mutex);
        return false;
    }

    memcpy(pk, s_precomp_pk, SNTRUP761_PUBLICKEYBYTES);
    memcpy(sk, s_precomp_sk, SNTRUP761_SECRETKEYBYTES);

    /* Wipe and mark consumed */
    sodium_memzero(s_precomp_pk, sizeof(s_precomp_pk));
    sodium_memzero(s_precomp_sk, sizeof(s_precomp_sk));
    s_precomp_ready = false;

    xSemaphoreGive(s_precomp_mutex);

    ESP_LOGD(TAG, "precomputed keypair consumed");
    return true;
}

bool pq_crypto_has_precomputed(void) {
    return s_precomp_ready;
}

uint32_t pq_crypto_live_requests(void) {
    uint32_t n;
    taskENTER_CRITICAL(&s_req_lock);
    n = s_live_requests;
    taskEXIT_CRITICAL(&s_req_lock);
    return n;
}

void pq_crypto_get_stats(uint32_t *stack_free, uint32_t *sram_free,
                          bool *precomp_ready) {
    if (stack_free != NULL) {
        if (s_crypto_task != NULL) {
            *stack_free = uxTaskGetStackHighWaterMark(s_crypto_task)
                          * sizeof(StackType_t);
        } else {
            *stack_free = 0;
        }
    }
    if (sram_free != NULL) {
        /* Report PSRAM free since that's where crypto stack lives */
        *sram_free = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    }
    if (precomp_ready != NULL) {
        *precomp_ready = s_precomp_ready;
    }
}
