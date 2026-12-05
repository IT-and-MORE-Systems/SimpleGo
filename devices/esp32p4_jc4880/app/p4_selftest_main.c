/**
 * SimpleGo - p4_selftest_main.c
 * ESP32-P4 bring-up of the protocol core: prints the core's version and
 * runs its self-tests (simplego_core_selftest). No UI, no network, no
 * storage; the core's platform functions keep their defaults.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include <stdio.h>
#include "esp_log.h"
#include "esp_chip_info.h"
#include "esp_heap_caps.h"
#include "hal/cache_ll.h"

#include "simplego_core.h"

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
    int fails = simplego_core_selftest();
    ESP_LOGI(TAG, "RESULT: %s (%d failed)", fails ? "FAIL" : "PASS", fails);
}
