/**
 * SimpleGo - smp_entropy.h
 * Random bytes from a real entropy source
 *
 * The ESP32-S3 hardware RNG returns true random numbers only while the
 * RF subsystem or the SAR ADC entropy source is active (ESP-IDF 5.5,
 * api-reference/system/random). The RF source "may only be available when
 * the RF subsystem is active (e.g., not in sleep mode)", and the firmware
 * runs Wi-Fi in the default modem-sleep mode (WIFI_PS_MIN_MODEM). The SAR
 * source must not run while Wi-Fi is in use. So neither source is
 * guaranteed once Wi-Fi runs.
 *
 * smp_entropy_fill() therefore is a DRBG: a 256-bit pool seeded from the
 * SAR ADC source before Wi-Fi starts (at the latest in
 * smp_entropy_rf_starting()), and on every call fresh hardware bytes are
 * mixed in (BLAKE2b keyed with the pool), the output is ChaCha20 under a
 * one-time key, and the pool is replaced (forward secrecy). Without Wi-Fi
 * the hardware bytes come with the SAR source enabled.
 *
 * The Wi-Fi start is bracketed by smp_entropy_rf_starting() and
 * smp_entropy_rf_started(), which share a lock with smp_entropy_fill().
 *
 * On the ESP32-P4 the radio is on a companion chip, and ESP-IDF 6.1's
 * bootloader turns the chip's entropy source (SAR ADC and ring oscillator)
 * off before the app starts: esp_fill_random() alone is only
 * pseudo-random there for the whole run. hw_fill() turns the source on
 * for each read, as on the ESP32-S3 before Wi-Fi starts; such a device
 * never calls smp_entropy_rf_starting().
 *
 * smp_entropy_install_sodium() makes libsodium's randombytes (all key
 * pairs made with crypto_*_keypair, and sntrup761, whose PQClean
 * randombytes is libsodium's) use smp_entropy_fill(). wolfCrypt's DRBG
 * (X448, the TLS key shares and random) is seeded through
 * smp_wolfssl_seed(), which reads smp_entropy_fill() too. Every random
 * value of the protocol (keys, salts, nonces, correlation ids, from which
 * the relay derives queue ids) comes from smp_entropy_fill(), never from
 * esp_fill_random() directly.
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

/** Make libsodium's randombytes use smp_entropy_fill(). Call before
 *  sodium_init(). Returns 0 on success. */
int smp_entropy_install_sodium(void);

#endif // SMP_ENTROPY_H
