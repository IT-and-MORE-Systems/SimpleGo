/**
 * SimpleGo - sg_profile.h
 * Profiles, the profile master key, the key store and the calculator lock
 *
 * docs/security/profiles-and-keys.md describes the design. In short:
 *  - two profile slots; each profile has its own master key (PMK), and all
 *    its state at rest is encrypted under keys derived from it
 *    (smp_storage.c records, the history key, vault notes);
 *  - the key store holds four sealed copies of PMKs (two per slot), always
 *    the same size; an unused entry is random bytes;
 *  - a calculation (number, sign, number) opens an entry: one Argon2id
 *    derivation, then all four entries are tried, always all four;
 *  - without the calculator the open profile's entry is sealed by the
 *    device secret alone and opens at boot.
 *
 * Calculations are passed normalised: digits, one of + - * /, digits, no
 * spaces (sg_profile_candidate). The functions that derive a key take
 * about half a second: call them from a worker task with an internal RAM
 * stack (they write flash), never from the LVGL task.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SG_PROFILE_H
#define SG_PROFILE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Longest calculation, normalised (two numbers and the sign) */
#define SG_CALC_MAX  40

/** Argon2id's memory per derivation of a calculation (a new key store's
 *  memlimit; the P4 reserves a block of this size for it at start) */
#define SG_PROFILE_ARGON2_BYTES ((size_t)9216 * 1024)

/** Returned instead of -1 when Argon2id got no memory: the calculation was
 *  not checked (never "no match") */
#define SG_PROFILE_NOMEM (-2)

/** Result of sg_profile_boot() */
typedef enum {
    SG_PROFILE_FAILED = -1,     /* no key store and none could be made */
    SG_PROFILE_OPEN = 0,        /* a profile is open (no calculator) */
    SG_PROFILE_LOCKED = 1,      /* the calculator is on: sg_profile_unlock */
} sg_profile_boot_t;

/** After NVS (and, where it exists, the SD card): read the key store. On a
 *  first start create it with slot A (a new master key, no calculator),
 *  moving the core's plaintext state into it if there is any. Without the
 *  calculator the profile opens here. */
sg_profile_boot_t sg_profile_boot(void);

/** The key store says the calculator is on. Reads only the header; works
 *  before sg_profile_boot() (the device decides on its boot screen). */
bool sg_profile_calc_enabled(void);

/** A profile is open (its records can be read and written) */
bool sg_profile_is_open(void);

/** True if s is a calculation that can open something: digits, one of
 *  + - * /, digits; at most SG_CALC_MAX characters. */
bool sg_profile_candidate(const char *s);

/** Shortest of the two numbers, in digits (0 if no candidate): the UI warns
 *  below 6. */
int sg_profile_calc_digits(const char *s);

/** Try to open a profile with calc (locked state). 1: opened (an erase the
 *  entry asks for has happened), 0: no match, -1: error, SG_PROFILE_NOMEM:
 *  not checked (no memory; check it again). Blocking. Like it, the other
 *  calls that derive a calculation return SG_PROFILE_NOMEM for that. */
int sg_profile_unlock(const char *calc);

/** Is calc a calculation of the open profile (either of its entries)?
 *  1 yes, 0 no, -1 error. Blocking. */
int sg_profile_check(const char *calc);

/** Does calc open any entry of the key store? 1 yes, 0 no, -1 error.
 *  Blocking. A new calculation must not (it would be someone's). */
int sg_profile_calc_taken(const char *calc);

/** What calc opens, with one derivation: 0 nothing, 1 the open profile,
 *  2 another entry (a new calculation must be 0), -1 error. Blocking. */
int sg_profile_calc_classify(const char *calc);

/** Switch the calculator on with calc, or change the open profile's
 *  calculation to calc (the other slot is untouched). 0 or -1. Blocking. */
int sg_profile_calc_set(const char *calc);

/** Switch the calculator off: the open profile then opens at boot.
 *  erase_emergency: the emergency profile's slot is erased (its records and
 *  files are removed in the background); otherwise it is kept and opens
 *  again once the calculator is on. 0 or -1. */
int sg_profile_calc_off(bool erase_emergency);

/** The open profile has an emergency calculation */
bool sg_profile_emergency_is_set(void);

/** Its mode: true "erase", false "keep closed". */
bool sg_profile_emergency_erases(void);

/** Set an emergency calculation (the calculator must be on). Creates the
 *  second profile in the other slot, with the open profile's name. In a
 *  profile that was itself opened as an emergency profile it instead adds a
 *  second calculation for the same profile (docs, section 8.4). 0 or -1.
 *  Blocking. */
int sg_profile_emergency_set(const char *calc, bool erase);

/** Change the mode of the emergency calculation. 0 or -1. */
int sg_profile_emergency_set_mode(bool erase);

/** The open profile was made by an emergency calculation and has not been
 *  used yet (it only looks like this one: same name). _done forgets it. */
bool sg_profile_is_new(void);
void sg_profile_new_done(void);

/** Before a lock: wipe the master key and the keys derived from it.
 *  Every later record operation fails. */
void sg_profile_wipe(void);

/** After the profile is loaded (simplego_core_run): records and files of an
 *  erased profile are removed in the background, if an erase asked for it */
void sg_profile_start_cleanup(void);

/** A lock without a restart: the cleanup stops between two files or
 *  records (the next unlock starts it again). False if it still runs
 *  after timeout_ms. */
bool sg_profile_stop_cleanup(uint32_t timeout_ms);

/** The device secret applied to in (32 bytes out): HMAC-SHA256 with a
 *  random secret kept in NVS today; the P4's HMAC peripheral with an eFuse
 *  key later. 0 or -1. */
int sg_device_secret(const uint8_t *in, size_t len, uint8_t out[32]);

/** Duration of the last unlock check (Argon2id and the four entries), in
 *  microseconds; for the measurements. */
int64_t sg_profile_last_check_us(void);

/** Test builds: the open master key (heap scan after a lock), NULL if none */
const uint8_t *sg_profile_test_pmk(void);

#ifdef __cplusplus
}
#endif

#endif /* SG_PROFILE_H */
