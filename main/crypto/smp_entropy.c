/**
 * SimpleGo - smp_entropy.c
 * Random bytes from a real entropy source (see smp_entropy.h)
 *
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "smp_entropy.h"
#include "esp_random.h"
#include "bootloader_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static StaticSemaphore_t s_lock_buf;
static SemaphoreHandle_t s_lock = NULL;
static portMUX_TYPE s_init_mux = portMUX_INITIALIZER_UNLOCKED;
static volatile bool s_rf_active = false;

static SemaphoreHandle_t entropy_lock_handle(void)
{
    if (s_lock == NULL) {
        taskENTER_CRITICAL(&s_init_mux);
        if (s_lock == NULL) {
            s_lock = xSemaphoreCreateMutexStatic(&s_lock_buf);
        }
        taskEXIT_CRITICAL(&s_init_mux);
    }
    return s_lock;
}

void smp_entropy_fill(void *buf, size_t len)
{
    if (!buf || len == 0) return;

    SemaphoreHandle_t lock = entropy_lock_handle();
    xSemaphoreTake(lock, portMAX_DELAY);
    if (s_rf_active) {
        esp_fill_random(buf, len);
    } else {
        bootloader_random_enable();
        esp_fill_random(buf, len);
        bootloader_random_disable();
    }
    xSemaphoreGive(lock);
}

void smp_entropy_rf_starting(void)
{
    xSemaphoreTake(entropy_lock_handle(), portMAX_DELAY);
}

void smp_entropy_rf_started(bool ok)
{
    s_rf_active = ok;
    xSemaphoreGive(entropy_lock_handle());
}

bool smp_entropy_rf_active(void)
{
    return s_rf_active;
}
