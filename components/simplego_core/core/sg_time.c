/**
 * SimpleGo - sg_time.c
 * Provenance and validity of the clock (sg_time.h)
 *
 * The policy, in one place:
 *   SG_TIME_SRC_NETWORK       (SNTP) at most PLAUSIBLE, never TRUSTED
 *   SG_TIME_SRC_MANUAL        TRUSTED only in test builds
 *                             (CONFIG_SIMPLEGO_TEST_TIME_MANUAL, console
 *                             command "time <unix>"), else at most PLAUSIBLE
 *   SG_TIME_SRC_RTC           at most PLAUSIBLE: no device reports yet that
 *                             its RTC kept power since a trusted setting
 *   SG_TIME_SRC_TOR_VERIFIED  at most PLAUSIBLE: its trust is decided later
 *   PLAUSIBLE                 the time is not before the firmware's build
 *                             date; an earlier time is UNSET
 *
 * sg_time_set() also sets the system clock to the time reported, unless
 * it is within a second of it already (SNTP sets it before it reports).
 *
 * The status is kept in RTC memory as well: the system clock keeps running
 * across a restart (esp_restart, a panic), and so does what is known about
 * it. After a power cycle the clock starts at 0 and the status is UNSET.
 *
 * Builds for the host tests too (no RTC memory, no lock, the system clock
 * is not set there).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "sg_time.h"

#include <stdio.h>
#include <string.h>
#include <sys/time.h>

#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_app_desc.h"
#include "sdkconfig.h"
static const char *TAG = "SG_TIME";
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
#define LOCK()    taskENTER_CRITICAL(&s_mux)
#define UNLOCK()  taskEXIT_CRITICAL(&s_mux)
#define LOGI(...) ESP_LOGI(TAG, __VA_ARGS__)
#define LOGW(...) ESP_LOGW(TAG, __VA_ARGS__)
#define KEEP      RTC_NOINIT_ATTR
#else
#define LOCK()    ((void)0)
#define UNLOCK()  ((void)0)
#define LOGI(...) ((void)0)
#define LOGW(...) ((void)0)
#define KEEP
#endif

#ifndef CONFIG_SIMPLEGO_TEST_TIME_MANUAL
#define CONFIG_SIMPLEGO_TEST_TIME_MANUAL 0
#endif

#define KEEP_MAGIC  0x53475431u     /* "SGT1" */

static KEEP uint32_t s_keep_magic;
static KEEP sg_time_status_t s_keep;
static sg_time_status_t s_st;
static bool s_loaded;

/* "Mmm dd yyyy" (a __DATE__ or the app description's date) at 00:00 UTC */
static time_t date_epoch(const char *d)
{
    static const char months[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    char mon[4] = {0};
    int day = 0, year = 0;
    if (!d || sscanf(d, "%3s %d %d", mon, &day, &year) != 3) return 0;
    const char *m = strstr(months, mon);
    if (!m || year < 2024 || day < 1 || day > 31) return 0;
    int mi = (int)(m - months) / 3;             /* 0..11 */
    /* days from 1970-01-01 to year-mon-day (proleptic Gregorian) */
    int y = year - (mi < 2);
    int era = y / 400;
    int yoe = y - era * 400;
    int mp = (mi + 10) % 12;                    /* March = 0 */
    int doy = (153 * mp + 2) / 5 + day - 1;
    int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    long days = (long)era * 146097 + doe - 719468;
    return (time_t)days * 86400;
}

/* The firmware's build date: the app description's (set by every build),
 * else this file's. */
static time_t build_epoch(void)
{
    static time_t t;
    if (!t) {
#ifdef ESP_PLATFORM
        t = date_epoch(esp_app_get_description()->date);
#endif
        if (!t) t = date_epoch(__DATE__);
    }
    return t;
}

/* Restore the status kept across a restart, once (caller holds the lock) */
static void load_locked(void)
{
    if (s_loaded) return;
    s_loaded = true;
    if (s_keep_magic == KEEP_MAGIC && s_keep.validity != SG_TIME_UNSET &&
        s_keep.set_at > 0 && time(NULL) >= s_keep.set_at) {
        s_st = s_keep;                          /* the clock ran on */
    } else {
        memset(&s_st, 0, sizeof(s_st));
    }
    s_keep_magic = KEEP_MAGIC;
    s_keep = s_st;
}

void sg_time_status(sg_time_status_t *out)
{
    if (!out) return;
    LOCK();
    load_locked();
    *out = s_st;
    UNLOCK();
}

sg_time_validity_t sg_time_set(time_t now, sg_time_source_t source)
{
    sg_time_validity_t v;
    if (source == SG_TIME_SRC_NONE || now <= 0) {
        v = SG_TIME_UNSET;
    } else if (now < build_epoch()) {
        v = SG_TIME_UNSET;                      /* before the firmware existed */
    } else if (source == SG_TIME_SRC_MANUAL && CONFIG_SIMPLEGO_TEST_TIME_MANUAL) {
        v = SG_TIME_TRUSTED;
    } else {
        v = SG_TIME_PLAUSIBLE;                  /* NETWORK, RTC, TOR_VERIFIED, MANUAL */
    }

    time_t cur = time(NULL);
    if (v != SG_TIME_UNSET && (now > cur + 1 || now < cur - 1)) {
#ifdef ESP_PLATFORM
        struct timeval tv = { .tv_sec = now, .tv_usec = 0 };
        settimeofday(&tv, NULL);
#endif
    }

    LOCK();
    load_locked();
    s_st.source = source;
    s_st.validity = v;
    s_st.set_at = v == SG_TIME_UNSET ? 0 : now;
    s_keep = s_st;
    UNLOCK();

#ifdef ESP_PLATFORM
    static const char *const src[] = { "none", "manual", "RTC", "network", "Tor" };
    static const char *const val[] = { "unset", "plausible", "trusted" };
    LOGI("time from %s: %s", (unsigned)source < 5 ? src[source] : "?", val[v]);
#endif
    if (v == SG_TIME_UNSET && source != SG_TIME_SRC_NONE) LOGW("time before the build date: not used");
    return v;
}
