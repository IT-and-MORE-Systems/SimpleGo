/**
 * SimpleGo - sg_entropy.h
 * The device's entropy pool, public API
 *
 * API VERSION 1, frozen 2026-12-05 (proposal 2 of SimpleGo Engineering
 * Communication #004, approved by Sascha). Declarations only: the core
 * implements them in the messenger-side transport milestone. Any change
 * needs a new version number.
 *
 * Every random value of the device comes from this pool: SimpleX keys,
 * nonces and ids, libsodium randombytes (installed by the core), wolfCrypt's
 * DRBG seed, and the Tor component's crypto backend.
 *
 * Fail-closed policy
 *   The pool runs continuous health tests on the raw hardware bytes
 *   (repetition count and adaptive proportion tests in the style of NIST
 *   SP 800-90B section 4.4). They detect gross failures of the source, such
 *   as a stuck or disconnected input. They are no proof of entropy quality
 *   and no claim of compliance with SP 800-90B or any other standard.
 *
 *   A failed test latches a fatal state for the rest of the boot:
 *   - sg_entropy_fill() returns SG_ENTROPY_ERR_FATAL, zeroes buf, and
 *     produces no output, now and on every later call;
 *   - sg_entropy_ok() returns false;
 *   - callers that can return an error (the core's own code, wolfCrypt's
 *     seed callback, the Tor component) abort the operation and never fall
 *     back to another source;
 *   - callers that cannot return an error (libsodium randombytes_buf and
 *     randombytes_random, and everything built on them, such as
 *     crypto_box_keypair and sntrup761) never receive data: the installed
 *     libsodium implementation calls sg_entropy_fatal(), which does not
 *     return. Zeroed output is never handed out as random data.
 *
 *   sg_entropy_fatal() logs the event without any data, raises
 *   SG_EVT_ENTROPY_FAILED for the UI where possible, and stops the system
 *   (esp_system_abort). The next boot runs the start-up tests again before
 *   any key is made. A device that fails them twice in a row (count kept in
 *   RTC memory) stays in a safe state: UI only, no network, no keys.
 *
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SG_ENTROPY_H
#define SG_ENTROPY_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SG_ENTROPY_OK         0
#define SG_ENTROPY_ERR_FATAL  (-1)

/** Fill buf with len bytes. Thread safe. Returns SG_ENTROPY_OK, or
 *  SG_ENTROPY_ERR_FATAL with buf zeroed (see the policy above). len 0
 *  returns SG_ENTROPY_OK and touches nothing. */
int sg_entropy_fill(void *buf, size_t len);

/** False once the fatal state is latched. Cheap, any task. */
bool sg_entropy_ok(void);

/** Latch the fatal state and stop the system. Does not return. For
 *  callbacks that cannot report an error. */
void sg_entropy_fatal(const char *where) __attribute__((noreturn));

#ifdef __cplusplus
}
#endif

#endif /* SG_ENTROPY_H */
