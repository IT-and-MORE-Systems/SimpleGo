/**
 * SimpleGo - p4_selftest_main.c
 * ESP32-P4 bring-up of the protocol core: prints the core's version,
 * opens the plain NVS partition, runs the core's self-tests
 * (simplego_core_selftest) and times ten sntrup761 key pairs. No UI, no
 * network, no SD card; the core's platform functions keep their defaults.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include <stdio.h>
#include <stdlib.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_partition.h"
#include "nvs_flash.h"
#include "esp_chip_info.h"
#include "esp_heap_caps.h"
#include "hal/cache_ll.h"

#include "simplego_core.h"
#include "sntrup761.h"
#include "sodium.h"

static const char *TAG = "P4_TEST";

/* Phone 09, section 12: the L1 data cache needs its "undefined operation"
 * field back at 0 (round robin, hold the bus until the fetch is done),
 * as early as possible. ESP-IDF 6.1.1 sets the arbitrary strategy (2) for
 * all caches in cache_hal_init. A constructor runs before app_main. */
__attribute__((constructor))
static void p4_l1_dcache_workaround(void)
{
    cache_ll_preload_set_strategy(1, CACHE_TYPE_DATA, CACHE_LL_ID_ALL,
                                  CACHE_LL_PRELOAD_UNTIL_FETCH_DONE);
}

static int cmp_i64(const void *a, const void *b)
{
    int64_t x = *(const int64_t *)a, y = *(const int64_t *)b;
    return (x > y) - (x < y);
}

/* Ten sntrup761 key pairs (the slow step of a post-quantum contact):
 * median, minimum and maximum. */
static void time_sntrup761(void)
{
    enum { RUNS = 10 };
    uint8_t *pk = malloc(SNTRUP761_PUBLICKEYBYTES);
    uint8_t *sk = malloc(SNTRUP761_SECRETKEYBYTES);
    int64_t ms[RUNS];
    if (!pk || !sk) {
        ESP_LOGE(TAG, "sntrup761 timing: out of memory");
        free(pk);
        free(sk);
        return;
    }
    for (int i = 0; i < RUNS; i++) {
        int64_t t0 = esp_timer_get_time();
        sntrup761_keypair(pk, sk);
        ms[i] = (esp_timer_get_time() - t0) / 1000;
    }
    sodium_memzero(sk, SNTRUP761_SECRETKEYBYTES);
    free(pk);
    free(sk);
    qsort(ms, RUNS, sizeof(ms[0]), cmp_i64);
    ESP_LOGI(TAG, "sntrup761 key pair, %d runs: median %lld ms, min %lld ms, max %lld ms",
             RUNS, (ms[RUNS / 2 - 1] + ms[RUNS / 2]) / 2, ms[0], ms[RUNS - 1]);
}

/* The partition table as the app sees it, and a plain NVS. */
static void check_storage(void)
{
    esp_partition_iterator_t it = esp_partition_find(ESP_PARTITION_TYPE_ANY, ESP_PARTITION_SUBTYPE_ANY, NULL);
    for (; it; it = esp_partition_next(it)) {
        const esp_partition_t *p = esp_partition_get(it);
        ESP_LOGI(TAG, "partition %-9s type %d/0x%02x at 0x%06lx, %lu KB", p->label, p->type, p->subtype,
                 (unsigned long)p->address, (unsigned long)(p->size / 1024));
    }
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS: %s, erasing", esp_err_to_name(err));
        nvs_flash_erase();
        err = nvs_flash_init();
    }
    nvs_stats_t st = {0};
    if (err == ESP_OK) nvs_get_stats(NULL, &st);
    ESP_LOGI(TAG, "NVS (plain): %s, %u of %u entries used", esp_err_to_name(err),
             (unsigned)st.used_entries, (unsigned)st.total_entries);
}

void app_main(void)
{
    esp_chip_info_t chip;
    esp_chip_info(&chip);
    ESP_LOGI(TAG, "SimpleGo core %s on ESP32-P4 rev v%d.%d, %d cores",
             simplego_core_version(), chip.revision / 100, chip.revision % 100, chip.cores);
    ESP_LOGI(TAG, "free heap: internal %u, PSRAM %u",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));

    if (simplego_core_init() != 0) {
        ESP_LOGE(TAG, "RESULT: FAIL (simplego_core_init)");
        return;
    }
    check_storage();
    int fails = simplego_core_selftest();
    time_sntrup761();
    ESP_LOGI(TAG, "RESULT: %s (%d failed)", fails ? "FAIL" : "PASS", fails);
}
