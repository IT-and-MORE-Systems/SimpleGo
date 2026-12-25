/*
 * Host stand-ins for the libsodium parts the host tests do not build:
 * sodium_init picks implementations of algorithms the tests never use
 * (Argon2, BLAKE2b, AEGIS). The reference code stays selected.
 *
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef HOST_ARGON2            /* test_profile links the real ones */
int _crypto_pwhash_argon2_pick_best_implementation(void) { return 0; }
#endif
#ifndef HOST_ARGON2
int _crypto_generichash_blake2b_pick_best_implementation(void) { return 0; }
#endif
int _crypto_aead_aegis128l_pick_best_implementation(void) { return 0; }
int _crypto_aead_aegis256_pick_best_implementation(void) { return 0; }
