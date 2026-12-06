/**
 * SimpleGo - smp_entropy.c
 * The device's entropy pool (sg_entropy.h, smp_entropy.h)
 *
 * Health tests
 *   Every raw byte from the hardware RNG goes through two continuous tests
 *   before it is mixed into the pool, in the style of NIST SP 800-90B
 *   section 4.4 (no claim of compliance, see sg_entropy.h):
 *
 *   - Repetition count test (4.4.1): HT_RCT_CUTOFF equal bytes in a row
 *     fail. Cut-off C = 1 + ceil(-log2(alpha) / H).
 *   - Adaptive proportion test (4.4.2): in a window of HT_APT_WINDOW bytes,
 *     the first byte of the window occurring HT_APT_CUTOFF times or more
 *     fails. Cut-off C = 1 + CRITBINOM(W, 2^-H, 1 - alpha).
 *
 *   H = 2 bits per byte is the min-entropy the cut-offs assume, and
 *   alpha = 2^-30 the false alarm probability of one test for a source
 *   that has at least that much. H is an assumption chosen low on purpose:
 *   it is no measurement of the hardware. A source with more entropy only
 *   makes a false alarm less likely. With these values the tests catch a
 *   stuck source within 16 bytes and one value making up 190 of 512 bytes
 *   (37 percent), that is, gross failures only.
 *
 *     H = 2, alpha = 2^-30:  RCT C = 1 + ceil(30 / 2)               = 16
 *                            APT C = 1 + CRITBINOM(512, 1/4, 1-2^-30) = 190
 *
 *   Start-up test (4.3): HT_STARTUP_SAMPLES bytes through both tests,
 *   before the pool is seeded and before any output. smp_entropy_startup()
 *   runs it in simplego_core_init(), before the first key.
 *
 * Failure
 *   A failed test latches the fatal state (sg_entropy.h). A failed start-up
 *   test also counts in RTC memory that survives the restart of
 *   esp_system_abort() (not a power cycle): the first failure stops the
 *   system, so the next boot tests again; the second failure in a row puts
 *   the device into the safe state (no output ever, the core does not
 *   start, the device shows its safe-state screen) until power is removed.
 *
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "sg_entropy.h"
#include "smp_entropy.h"
#include <string.h>
#include "esp_random.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_system.h"
#include "bootloader_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "sodium.h"
#include "sdkconfig.h"

static const char *TAG = "SG_ENTROPY";

/* Health test parameters (derivation above) */
#define HT_H_BITS           2       /* assumed min-entropy per byte */
#define HT_ALPHA_LOG2       30      /* alpha = 2^-30 */
#define HT_RCT_CUTOFF       16
#define HT_APT_WINDOW       512
#define HT_APT_CUTOFF       190
#define HT_STARTUP_SAMPLES  1024

_Static_assert(HT_RCT_CUTOFF == 1 + (HT_ALPHA_LOG2 + HT_H_BITS - 1) / HT_H_BITS,
               "RCT cut-off must follow from H and alpha");

/* Failed start-up tests in a row (RTC memory, kept across a restart) */
#define RTC_MAGIC           0x53474531u     /* "SGE1" */
#define SAFE_STATE_FAILS    2

static RTC_NOINIT_ATTR uint32_t s_rtc_magic;
static RTC_NOINIT_ATTR uint32_t s_rtc_fails;

static StaticSemaphore_t s_lock_buf;
static SemaphoreHandle_t s_lock = NULL;
static portMUX_TYPE s_init_mux = portMUX_INITIALIZER_UNLOCKED;
static volatile bool s_rf_active = false;

static volatile bool s_fatal;           /* latched for the rest of the boot */
static volatile bool s_safe;            /* the safe state (implies s_fatal) */
static bool s_startup_done;

/* DRBG state: a 256-bit key seeded from the hardware source after the
 * start-up test, replaced after every output (forward secrecy). */
static uint8_t s_pool[32];
static bool s_seeded = false;
static uint64_t s_counter = 0;

/* Continuous test state, across calls (caller holds the lock) */
static struct {
    uint8_t last;
    uint16_t run;
    bool have;
} s_rct;
static struct {
    uint8_t a;          /* first byte of the window */
    uint16_t n;         /* bytes of the window seen, 0: a new window */
    uint16_t count;     /* occurrences of a */
} s_apt;

#if CONFIG_SIMPLEGO_TEST_ENTROPY_FAIL
static bool s_test_stuck = true;        /* from boot: the start-up test fails */
#elif CONFIG_SIMPLEGO_TEST_ENTROPY_HOOKS
static bool s_test_stuck = false;       /* smp_entropy_test_stuck() */
#endif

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
#if CONFIG_SIMPLEGO_TEST_ENTROPY_FAIL || CONFIG_SIMPLEGO_TEST_ENTROPY_HOOKS
    if (s_test_stuck) memset(buf, 0x5a, len);   /* a stuck source */
#endif
}

/* One raw byte through both tests; false if one fails. */
static bool ht_sample(uint8_t b)
{
    if (s_rct.have && b == s_rct.last) {
        if (++s_rct.run >= HT_RCT_CUTOFF) return false;
    } else {
        s_rct.last = b;
        s_rct.run = 1;
        s_rct.have = true;
    }

    if (s_apt.n == 0) {
        s_apt.a = b;
        s_apt.count = 1;
        s_apt.n = 1;
    } else {
        if (b == s_apt.a && ++s_apt.count >= HT_APT_CUTOFF) return false;
        if (++s_apt.n == HT_APT_WINDOW) s_apt.n = 0;
    }
    return true;
}

/* Latch the fatal state (caller holds the lock). Logs no data. */
static void latch_locked(const char *test)
{
    if (!s_fatal) ESP_LOGE(TAG, "health test failed (%s): no more random output", test);
    s_fatal = true;
    sodium_memzero(s_pool, sizeof(s_pool));
    s_seeded = false;
}

/* Hardware bytes through the health tests. False (and latched) if a test
 * failed; buf is then zeroed. Caller holds the lock. */
static bool hw_fill_tested(uint8_t *buf, size_t len, const char *what)
{
    hw_fill(buf, len);
    for (size_t i = 0; i < len; i++) {
        if (!ht_sample(buf[i])) {
            sodium_memzero(buf, len);
            latch_locked(what);
            return false;
        }
    }
    return true;
}

/* Start-up test, then the seed (caller holds the lock). Returns
 * SG_ENTROPY_OK, or SG_ENTROPY_ERR_FATAL if the test failed or the device
 * is in the safe state. The RTC count is kept here. */
static int startup_locked(void)
{
    if (s_startup_done) return s_fatal ? SG_ENTROPY_ERR_FATAL : SG_ENTROPY_OK;
    s_startup_done = true;

    if (s_rtc_magic != RTC_MAGIC) {             /* power-on: memory undefined */
        s_rtc_magic = RTC_MAGIC;
        s_rtc_fails = 0;
    }
    if (s_rtc_fails >= SAFE_STATE_FAILS) {
        s_safe = true;
        s_fatal = true;
        ESP_LOGE(TAG, "start-up test failed %u times in a row: safe state until power-off",
                 (unsigned)s_rtc_fails);
        return SG_ENTROPY_ERR_FATAL;
    }

    uint8_t chunk[64];
    bool ok = true;
    for (int done = 0; ok && done < HT_STARTUP_SAMPLES; done += (int)sizeof(chunk)) {
        ok = hw_fill_tested(chunk, sizeof(chunk), "start-up");
    }
    sodium_memzero(chunk, sizeof(chunk));
    if (!ok) {
        s_rtc_fails++;
        if (s_rtc_fails >= SAFE_STATE_FAILS) {
            s_safe = true;
            ESP_LOGE(TAG, "start-up test failed again: safe state until power-off");
        } else {
            ESP_LOGE(TAG, "start-up test failed: the system stops and tests again");
        }
        return SG_ENTROPY_ERR_FATAL;
    }
    s_rtc_fails = 0;
    ESP_LOGI(TAG, "start-up test passed (%d bytes; RCT cut-off %d, APT %d of %d)",
             HT_STARTUP_SAMPLES, HT_RCT_CUTOFF, HT_APT_CUTOFF, HT_APT_WINDOW);

    /* Seed the pool. Before Wi-Fi starts this reads the SAR ADC source,
     * which is the one source ESP-IDF guarantees here. */
    uint8_t seed[64];
    if (!hw_fill_tested(seed, sizeof(seed), "seed")) return SG_ENTROPY_ERR_FATAL;
    crypto_generichash(s_pool, sizeof(s_pool), seed, sizeof(seed),
                       (const uint8_t *)"simplego-entropy-seed", 21);
    sodium_memzero(seed, sizeof(seed));
    s_seeded = true;
    return SG_ENTROPY_OK;
}

int smp_entropy_startup(void)
{
    SemaphoreHandle_t lock = entropy_lock_handle();
    xSemaphoreTake(lock, portMAX_DELAY);
    int rc = startup_locked();
    bool safe = s_safe;
    xSemaphoreGive(lock);
    if (rc == SG_ENTROPY_OK) return 0;
    if (safe) return -1;
    sg_entropy_fatal("start-up test");          /* the next boot tests again */
}

bool smp_entropy_safe_state(void)
{
    return s_safe;
}

int sg_entropy_fill(void *buf, size_t len)
{
    if (len == 0) return SG_ENTROPY_OK;
    if (!buf) return SG_ENTROPY_ERR_FATAL;

    SemaphoreHandle_t lock = entropy_lock_handle();
    xSemaphoreTake(lock, portMAX_DELAY);

    if (s_fatal || startup_locked() != SG_ENTROPY_OK || !s_seeded) {
        xSemaphoreGive(lock);
        sodium_memzero(buf, len);
        return SG_ENTROPY_ERR_FATAL;
    }

    /* Fresh hardware bytes are mixed in on every call. While Wi-Fi is in
     * modem sleep they may be only pseudo-random; the pool keeps the
     * entropy of the SAR seed in that case. */
    uint8_t hw[32];
    if (!hw_fill_tested(hw, sizeof(hw), "continuous")) {
        xSemaphoreGive(lock);
        sodium_memzero(buf, len);
        return SG_ENTROPY_ERR_FATAL;
    }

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
    return SG_ENTROPY_OK;
}

bool sg_entropy_ok(void)
{
    return !s_fatal;
}

/* The UI hears of it where the core's events run (smp_tasks.c) */
extern void smp_notify_entropy_failed(void);

void sg_entropy_fatal(const char *where)
{
    s_fatal = true;
    ESP_LOGE(TAG, "entropy source failed (%s): stopping the system", where ? where : "?");
    smp_notify_entropy_failed();
    esp_system_abort("entropy source failed");
}

void smp_entropy_rf_starting(void)
{
    xSemaphoreTake(entropy_lock_handle(), portMAX_DELAY);
    /* Last moment the SAR ADC source may run: test and seed now (a
     * failure is latched; the next fill reports it). */
    (void)startup_locked();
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

#if CONFIG_SIMPLEGO_TEST_ENTROPY_HOOKS
void smp_entropy_test_stuck(void)
{
    xSemaphoreTake(entropy_lock_handle(), portMAX_DELAY);
    s_test_stuck = true;
    xSemaphoreGive(entropy_lock_handle());
    ESP_LOGW(TAG, "TEST: hardware source stuck from now on");
}
#endif

/* ---- libsodium randombytes backend ---- */

/* randombytes_buf and randombytes_random cannot report an error: on a
 * failure they never return (sg_entropy.h), so no caller ever gets zeroed
 * bytes as random data. */

static const char *sodium_rng_name(void)
{
    return "simplego_entropy";
}

static uint32_t sodium_rng_random(void)
{
    uint32_t v;
    if (sg_entropy_fill(&v, sizeof(v)) != SG_ENTROPY_OK) sg_entropy_fatal("randombytes_random");
    return v;
}

static void sodium_rng_buf(void *buf, size_t size)
{
    if (sg_entropy_fill(buf, size) != SG_ENTROPY_OK) sg_entropy_fatal("randombytes_buf");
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
