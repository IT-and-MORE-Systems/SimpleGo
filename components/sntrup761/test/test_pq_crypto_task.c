/*
 * test_pq_crypto_task.c - Self-test of the PQ crypto task (test builds only)
 *
 * Enabled by CONFIG_SIMPLEGO_TEST_PQ_TASK (menu "SimpleGo tests", off by
 * default). Two parts:
 *
 *   1. Timing: 20 runs each of keygen, enc and dec through the task API,
 *      measured end to end in the caller (queue wait included), reported
 *      as median and maximum.
 *   2. Forced timeouts: 200 rounds of keygen, enc and dec with a 1 ms
 *      timeout, so the caller gives up while the worker still computes.
 *      After every round: heap_caps_check_integrity_all(true), and a check
 *      that no output buffer of a call that did not return ESP_OK was
 *      written later. At the end: no request object left alive, free heap
 *      before and after.
 *
 * The test runs in its own task on core 1 (the crypto task is on core 0),
 * so a 1 ms timeout really expires while the worker is busy.
 *
 * Copyright (c) 2025-2026 Sascha Daemgen, IT and More Systems
 * License: AGPL-3.0
 */

#include "sdkconfig.h"
#include "sntrup761_test.h"

#if CONFIG_SIMPLEGO_TEST_PQ_TASK

#include "pq_crypto_task.h"
#include "sntrup761.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "freertos/idf_additions.h"
#include <stdlib.h>
#include <string.h>
#include <sodium.h>

static const char *TAG = "pq_selftest";

#define TIMING_RUNS        20
#define TIMEOUT_ROUNDS     200
#define FORCED_TIMEOUT_MS  1
#define LONG_TIMEOUT_MS    60000
#define CANARY             0xA5

typedef struct {
    uint8_t pk[SNTRUP761_PUBLICKEYBYTES];
    uint8_t sk[SNTRUP761_SECRETKEYBYTES];
    uint8_t ct[SNTRUP761_CIPHERTEXTBYTES];
    uint8_t ss_enc[SNTRUP761_BYTES];
    uint8_t ss_dec[SNTRUP761_BYTES];
    /* Outputs of the forced-timeout calls */
    uint8_t t_pk[SNTRUP761_PUBLICKEYBYTES];
    uint8_t t_sk[SNTRUP761_SECRETKEYBYTES];
    uint8_t t_ct[SNTRUP761_CIPHERTEXTBYTES];
    uint8_t t_ss_enc[SNTRUP761_BYTES];
    uint8_t t_ss_dec[SNTRUP761_BYTES];
    int64_t d_keygen[TIMING_RUNS];
    int64_t d_enc[TIMING_RUNS];
    int64_t d_dec[TIMING_RUNS];
} selftest_buf_t;

static SemaphoreHandle_t s_done;
static volatile int s_result;

static int cmp_i64(const void *a, const void *b) {
    int64_t x = *(const int64_t *)a, y = *(const int64_t *)b;
    return (x > y) - (x < y);
}

static void report(const char *label, int64_t *d, int n) {
    qsort(d, n, sizeof(d[0]), cmp_i64);
    int64_t median = (n % 2) ? d[n / 2] : (d[n / 2 - 1] + d[n / 2]) / 2;
    ESP_LOGI(TAG, "TIMING %-6s n=%d min=%lld us median=%lld us max=%lld us",
             label, n, (long long)d[0], (long long)median, (long long)d[n - 1]);
}

static bool all_canary(const uint8_t *p, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (p[i] != CANARY) return false;
    }
    return true;
}

/* Part 1. Returns 0 on success. */
static int run_timing(selftest_buf_t *b) {
    for (int i = 0; i < TIMING_RUNS; i++) {
        int64_t t0 = esp_timer_get_time();
        if (pq_crypto_keygen(b->pk, b->sk, LONG_TIMEOUT_MS) != ESP_OK) {
            ESP_LOGE(TAG, "keygen failed in run %d", i);
            return 1;
        }
        int64_t t1 = esp_timer_get_time();
        if (pq_crypto_enc(b->ct, b->ss_enc, b->pk, LONG_TIMEOUT_MS) != ESP_OK) {
            ESP_LOGE(TAG, "enc failed in run %d", i);
            return 2;
        }
        int64_t t2 = esp_timer_get_time();
        if (pq_crypto_dec(b->ss_dec, b->ct, b->sk, LONG_TIMEOUT_MS) != ESP_OK) {
            ESP_LOGE(TAG, "dec failed in run %d", i);
            return 3;
        }
        int64_t t3 = esp_timer_get_time();
        if (sodium_memcmp(b->ss_enc, b->ss_dec, SNTRUP761_BYTES) != 0) {
            ESP_LOGE(TAG, "shared secrets differ in run %d", i);
            return 4;
        }
        b->d_keygen[i] = t1 - t0;
        b->d_enc[i] = t2 - t1;
        b->d_dec[i] = t3 - t2;
    }
    report("keygen", b->d_keygen, TIMING_RUNS);
    report("enc", b->d_enc, TIMING_RUNS);
    report("dec", b->d_dec, TIMING_RUNS);
    return 0;
}

/* Part 2. Uses b->pk, b->sk, b->ct from part 1 as valid inputs. */
static int run_forced_timeouts(selftest_buf_t *b) {
    int ok = 0, timeouts = 0, other = 0;
    /* Which outputs of the previous round must still hold the canary */
    bool watch_keygen = false, watch_enc = false, watch_dec = false;

    size_t free_int_before = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    size_t free_psram_before = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    ESP_LOGI(TAG, "TIMEOUT start: %d rounds, timeout %d ms, free internal %u, free PSRAM %u",
             TIMEOUT_ROUNDS, FORCED_TIMEOUT_MS,
             (unsigned)free_int_before, (unsigned)free_psram_before);

    for (int r = 0; r < TIMEOUT_ROUNDS; r++) {
        /* Outputs of calls that did not succeed must never be written later */
        if ((watch_keygen && (!all_canary(b->t_pk, sizeof(b->t_pk)) ||
                              !all_canary(b->t_sk, sizeof(b->t_sk)))) ||
            (watch_enc && (!all_canary(b->t_ct, sizeof(b->t_ct)) ||
                           !all_canary(b->t_ss_enc, sizeof(b->t_ss_enc)))) ||
            (watch_dec && !all_canary(b->t_ss_dec, sizeof(b->t_ss_dec)))) {
            ESP_LOGE(TAG, "round %d: caller buffer written after the call returned", r);
            return 10;
        }

        memset(b->t_pk, CANARY, sizeof(b->t_pk));
        memset(b->t_sk, CANARY, sizeof(b->t_sk));
        memset(b->t_ct, CANARY, sizeof(b->t_ct));
        memset(b->t_ss_enc, CANARY, sizeof(b->t_ss_enc));
        memset(b->t_ss_dec, CANARY, sizeof(b->t_ss_dec));

        esp_err_t e1 = pq_crypto_keygen(b->t_pk, b->t_sk, FORCED_TIMEOUT_MS);
        esp_err_t e2 = pq_crypto_enc(b->t_ct, b->t_ss_enc, b->pk, FORCED_TIMEOUT_MS);
        esp_err_t e3 = pq_crypto_dec(b->t_ss_dec, b->ct, b->sk, FORCED_TIMEOUT_MS);

        esp_err_t e[3] = { e1, e2, e3 };
        for (int k = 0; k < 3; k++) {
            if (e[k] == ESP_OK) ok++;
            else if (e[k] == ESP_ERR_TIMEOUT) timeouts++;
            else other++;
        }
        watch_keygen = (e1 != ESP_OK);
        watch_enc = (e2 != ESP_OK);
        watch_dec = (e3 != ESP_OK);

        if (!heap_caps_check_integrity_all(true)) {
            ESP_LOGE(TAG, "round %d: heap integrity check FAILED", r);
            return 11;
        }
    }

    /* Drain: FIFO queue, so when this returns every earlier request has
     * been handled. Then wait for the worker to drop its last reference. */
    if (pq_crypto_dec(b->ss_dec, b->ct, b->sk, LONG_TIMEOUT_MS) != ESP_OK) {
        ESP_LOGE(TAG, "drain dec failed");
        return 12;
    }
    for (int i = 0; i < 200 && pq_crypto_live_requests() != 0; i++) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }

    if ((watch_keygen && (!all_canary(b->t_pk, sizeof(b->t_pk)) ||
                          !all_canary(b->t_sk, sizeof(b->t_sk)))) ||
        (watch_enc && (!all_canary(b->t_ct, sizeof(b->t_ct)) ||
                       !all_canary(b->t_ss_enc, sizeof(b->t_ss_enc)))) ||
        (watch_dec && !all_canary(b->t_ss_dec, sizeof(b->t_ss_dec)))) {
        ESP_LOGE(TAG, "final: caller buffer written after the call returned");
        return 13;
    }
    if (!heap_caps_check_integrity_all(true)) {
        ESP_LOGE(TAG, "final heap integrity check FAILED");
        return 14;
    }

    uint32_t live = pq_crypto_live_requests();
    size_t free_int_after = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    size_t free_psram_after = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    ESP_LOGI(TAG, "TIMEOUT done: calls ok=%d timeout=%d other=%d, live requests=%u",
             ok, timeouts, other, (unsigned)live);
    ESP_LOGI(TAG, "TIMEOUT heap: internal %u -> %u (%+d), PSRAM %u -> %u (%+d)",
             (unsigned)free_int_before, (unsigned)free_int_after,
             (int)free_int_after - (int)free_int_before,
             (unsigned)free_psram_before, (unsigned)free_psram_after,
             (int)free_psram_after - (int)free_psram_before);

    if (live != 0) {
        ESP_LOGE(TAG, "request objects leaked: %u", (unsigned)live);
        return 15;
    }
    if (timeouts == 0) {
        ESP_LOGE(TAG, "no call timed out, the test did not exercise the timeout path");
        return 16;
    }
    return 0;
}

static void selftest_task(void *arg) {
    int res;
    selftest_buf_t *b = heap_caps_calloc(1, sizeof(*b), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (b == NULL) {
        res = -1;
    } else {
        res = run_timing(b);
        if (res == 0) {
            res = run_forced_timeouts(b);
        }
        sodium_memzero(b, sizeof(*b));
        heap_caps_free(b);
    }
    s_result = res;
    xSemaphoreGive(s_done);
    vTaskDeleteWithCaps(NULL);
}

int pq_crypto_selftest_run(void) {
    ESP_LOGW(TAG, "=== PQ crypto task self-test (TEST BUILD) ===");
    s_done = xSemaphoreCreateBinary();
    if (s_done == NULL) {
        return -1;
    }
    s_result = -1;
    if (xTaskCreatePinnedToCoreWithCaps(selftest_task, "pq_selftest", 6144, NULL,
                                        3, NULL, 1, MALLOC_CAP_SPIRAM) != pdPASS) {
        vSemaphoreDelete(s_done);
        return -1;
    }
    xSemaphoreTake(s_done, portMAX_DELAY);
    vSemaphoreDelete(s_done);
    if (s_result == 0) {
        ESP_LOGW(TAG, "=== PQ crypto task self-test: PASS ===");
    } else {
        ESP_LOGE(TAG, "=== PQ crypto task self-test: FAIL (%d) ===", s_result);
    }
    return s_result;
}

#else

int pq_crypto_selftest_run(void) {
    return 0;
}

#endif /* CONFIG_SIMPLEGO_TEST_PQ_TASK */
