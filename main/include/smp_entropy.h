/**
 * SimpleGo - smp_entropy.h
 * Random bytes from a real entropy source
 *
 * The ESP32-S3 hardware RNG returns true random numbers only while the
 * RF subsystem (Wi-Fi) or the SAR ADC entropy source is enabled. Before
 * esp_wifi_start() its output must be treated as pseudo-random (ESP-IDF
 * 5.5.2, api-reference/system/random). smp_entropy_fill() makes sure one
 * of the two sources is active:
 *
 *   - after Wi-Fi has started: esp_fill_random() directly,
 *   - before that: bootloader_random_enable() around esp_fill_random().
 *
 * bootloader_random_enable() must not run while the RF subsystem is in
 * use, so the Wi-Fi start is bracketed by smp_entropy_rf_starting() and
 * smp_entropy_rf_started(), which share a lock with smp_entropy_fill().
 *
 * Use smp_entropy_fill() for long-lived secrets, salts and nonces.
 *
 * SPDX-License-Identifier: AGPL-3.0
 */

#ifndef SMP_ENTROPY_H
#define SMP_ENTROPY_H

#include <stddef.h>
#include <stdbool.h>

/** Fill buf with len random bytes from an active entropy source. Thread safe. */
void smp_entropy_fill(void *buf, size_t len);

/** Call right before esp_wifi_start(). Blocks until no fill is in progress. */
void smp_entropy_rf_starting(void);

/** Call right after esp_wifi_start() returned (success or not). */
void smp_entropy_rf_started(bool ok);

/** True once Wi-Fi has started and the RF entropy source is active. */
bool smp_entropy_rf_active(void);

#endif // SMP_ENTROPY_H
