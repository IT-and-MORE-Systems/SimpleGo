/**
 * SimpleGo - smp_entropy.c
 * Random bytes from a real entropy source (see smp_entropy.h)
 *
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "smp_entropy.h"
#include <string.h>
#include "esp_random.h"
#include "bootloader_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "sodium.h"

static StaticSemaphore_t s_lock_buf;
static SemaphoreHandle_t s_lock = NULL;
static portMUX_TYPE s_init_mux = portMUX_INITIALIZER_UNLOCKED;
static volatile bool s_rf_active = false;

/* DRBG state: a 256-bit key seeded from the SAR ADC source before Wi-Fi
 * starts, replaced after every output (forward secrecy). */
static uint8_t s_pool[32];
static bool s_seeded = false;
static uint64_t s_counter = 0;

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

/* Hardware RNG output, with the SAR ADC source enabled when the RF
 * subsystem is not running. Caller holds the lock. */
static void hw_fill(uint8_t *buf, size_t len)
{
    if (s_rf_active) {
        esp_fill_random(buf, len);
    } else {
        bootloader_random_enable();
        esp_fill_random(buf, len);
        bootloader_random_disable();
    }
}

/* Seed the pool. Before Wi-Fi starts this reads the SAR ADC source, which
 * is the one source ESP-IDF guarantees here. Caller holds the lock. */
static void seed_pool(void)
{
    uint8_t seed[64];
    hw_fill(seed, sizeof(seed));
    crypto_generichash(s_pool, sizeof(s_pool), seed, sizeof(seed),
                       (const uint8_t *)"simplego-entropy-seed", 21);
    sodium_memzero(seed, sizeof(seed));
    s_seeded = true;
}

void smp_entropy_fill(void *buf, size_t len)
{
    if (!buf || len == 0) return;

    SemaphoreHandle_t lock = entropy_lock_handle();
    xSemaphoreTake(lock, portMAX_DELAY);

    if (!s_seeded) {
        seed_pool();
    }

    /* Fresh hardware bytes are mixed in on every call. While Wi-Fi is in
     * modem sleep they may be only pseudo-random; the pool keeps the
     * entropy of the SAR seed in that case. */
    uint8_t hw[32];
    hw_fill(hw, sizeof(hw));

    uint8_t ctr[8];
    for (int i = 0; i < 8; i++) ctr[i] = (uint8_t)(s_counter >> (8 * i));
    s_counter++;

    uint8_t okm[64];   /* [stream key | next pool] */
    crypto_generichash_state st;
    crypto_generichash_init(&st, s_pool, sizeof(s_pool), sizeof(okm));
    crypto_generichash_update(&st, hw, sizeof(hw));
    crypto_generichash_update(&st, ctr, sizeof(ctr));
    crypto_generichash_final(&st, okm, sizeof(okm));

    static const uint8_t zero_nonce[crypto_stream_chacha20_NONCEBYTES] = {0};
    crypto_stream_chacha20((uint8_t *)buf, len, zero_nonce, okm);
    memcpy(s_pool, okm + 32, 32);

    sodium_memzero(okm, sizeof(okm));
    sodium_memzero(hw, sizeof(hw));
    sodium_memzero(&st, sizeof(st));

    xSemaphoreGive(lock);
}

void smp_entropy_rf_starting(void)
{
    xSemaphoreTake(entropy_lock_handle(), portMAX_DELAY);
    /* Last moment the SAR ADC source may run: seed now. */
    if (!s_seeded) {
        seed_pool();
    }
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

/* ---- libsodium randombytes backend ---- */

static const char *sodium_rng_name(void)
{
    return "simplego_entropy";
}

static uint32_t sodium_rng_random(void)
{
    uint32_t v;
    smp_entropy_fill(&v, sizeof(v));
    return v;
}

static void sodium_rng_buf(void *buf, size_t size)
{
    smp_entropy_fill(buf, size);
}

static randombytes_implementation s_sodium_rng = {
    .implementation_name = sodium_rng_name,
    .random = sodium_rng_random,
    .stir = NULL,
    .uniform = NULL,
    .buf = sodium_rng_buf,
    .close = NULL,
};

int smp_entropy_install_sodium(void)
{
    return randombytes_set_implementation(&s_sodium_rng);
}
