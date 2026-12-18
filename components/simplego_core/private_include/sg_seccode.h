/**
 * SimpleGo - sg_seccode.h
 * Phone 23c: a connection's security code as SimpleX shows it.
 *
 * simplex-chat (Types.hs verificationCode, Library/Commands.hs
 * getConnectionCode): the agent hands over the SHA-256 of the ratchet's
 * associated data (rcAD = initiator's key1 || responder's key1, 2 x 56
 * bytes), and the chat writes that hash as one big-endian integer in
 * decimal, in groups of 5 digits separated by a space ("unwords . chunks 5
 * . show . os2ip"). Both contacts derive the same code. sameVerificationCode
 * ignores the spaces.
 *
 * Pure functions (no I/O): host tests reach them.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SG_SECCODE_H
#define SG_SECCODE_H

#include <stddef.h>
#include <stdint.h>

/** The code's most digits: 2^256 has 78 */
#define SG_SECCODE_DIGITS_MAX 78

/** The 32 hash bytes as a decimal number without leading zeros into digits
 *  (NUL ended, at least SG_SECCODE_DIGITS_MAX + 1 bytes) and the same in
 *  groups of 5 into text (at least SG_SECCODE_DIGITS_MAX + 17 bytes).
 *  Either may be NULL. Returns the digit count, 0 if a buffer is too small. */
size_t sg_seccode_format(const uint8_t hash[32], char *digits, size_t digits_cap, char *text, size_t text_cap);

/** The code of a connection from its 112 bytes of ratchet associated data.
 *  False if the hash cannot be made. */
int sg_seccode_from_ad(const uint8_t ad[112], uint8_t hash[32]);

#endif /* SG_SECCODE_H */
