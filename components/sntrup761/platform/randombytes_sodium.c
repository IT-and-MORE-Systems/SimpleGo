/*
 * randombytes_sodium.c - random bytes for PQClean through libsodium
 *
 * sntrup761 key generation and encapsulation take their random bytes from
 * libsodium's randombytes_buf(), not from esp_fill_random(): the SimpleGo
 * core installs its entropy pool as libsodium's random source
 * (smp_entropy_install_sodium() in simplego_core_init), so these bytes come
 * from the same seeded pool as every other key. esp_fill_random() alone is
 * only pseudo-random on the ESP32-P4 (no radio, entropy source off after
 * the bootloader) and on the ESP32-S3 while Wi-Fi is in modem sleep.
 *
 * Without the core (a test of this component alone), libsodium's own
 * ESP-IDF source is used.
 *
 * Public Domain (PQClean compatibility layer)
 */

/* sodium.h first: it declares its own randombytes(), which the PQClean
 * header renames to PQCLEAN_randombytes */
#include "sodium.h"
#include "randombytes.h"

int PQCLEAN_randombytes(uint8_t *output, size_t n) {
    randombytes_buf(output, n);
    return 0;
}
