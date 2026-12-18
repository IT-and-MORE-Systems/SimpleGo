/**
 * SimpleGo - test_seccode.c
 * Phone 23c: a connection's security code as SimpleX writes it: the
 * SHA-256 of the ratchet's associated data as one big-endian decimal
 * number, in groups of 5 digits (simplex-chat Types.hs verificationCode).
 * The vectors were made with Python's hashlib and int.from_bytes, apart
 * from the code; the associated data here is made up (0, 1, 2 ... and a
 * second pattern), not a contact's.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "sg_seccode.h"

#include <stdio.h>
#include <string.h>

static int s_fail, s_ok;
#define CHECK(c, msg) do { if (c) { s_ok++; printf("ok   %s\n", msg); } \
                           else { s_fail++; printf("FAIL %s (line %d)\n", msg, __LINE__); } } while (0)

static void number(const char *name, const uint8_t h[32], const char *digits, const char *text)
{
    char d[SG_SECCODE_DIGITS_MAX + 1], t[SG_SECCODE_DIGITS_MAX + 17];
    size_t n = sg_seccode_format(h, d, sizeof(d), t, sizeof(t));
    char msg[96];
    snprintf(msg, sizeof(msg), "%s: digits", name);
    CHECK(n == strlen(digits) && strcmp(d, digits) == 0, msg);
    snprintf(msg, sizeof(msg), "%s: groups of 5", name);
    CHECK(text == NULL || strcmp(t, text) == 0, msg);
}

int main(void)
{
    uint8_t h[32];

    memset(h, 0, sizeof(h));
    number("zero", h, "0", "0");
    h[31] = 1;
    number("one", h, "1", "1");
    memset(h, 0, sizeof(h));
    h[27] = 1;                                  /* 2^32 */
    number("2^32", h, "4294967296", "42949 67296");
    memset(h, 0, sizeof(h));
    h[28] = 0x3B; h[29] = 0x9A; h[30] = 0xCA; h[31] = 0x00;    /* 10^9: the divisor itself */
    number("10^9", h, "1000000000", "10000 00000");
    memset(h, 0xFF, sizeof(h));
    number("2^256-1", h,
           "115792089237316195423570985008687907853269984665640564039457584007913129639935",
           "11579 20892 37316 19542 35709 85008 68790 78532 69984 66564 05640 39457 58400 79131 29639 935");

    /* associated data 0, 1, 2 ... 111 */
    uint8_t ad[112];
    for (int i = 0; i < 112; i++) ad[i] = (uint8_t)i;
    CHECK(sg_seccode_from_ad(ad, h), "hash of the associated data");
    number("ad 0..111", h,
           "4168427534296894247919639123984294898346652991921325878423433285497033660793",
           "41684 27534 29689 42479 19639 12398 42948 98346 65299 19213 25878 42343 32854 97033 66079 3");

    /* a second pattern: 77 digits (the top word is small) */
    for (int i = 0; i < 112; i++) ad[i] = (uint8_t)((i * 7 + 3) & 255);
    CHECK(sg_seccode_from_ad(ad, h), "hash of the second pattern");
    number("ad pattern 2", h,
           "68174075671188200012775761696567097556511084505760826543596478704327810073864", NULL);

    /* the buffers: too small is refused, never cut */
    char small[10];
    memset(h, 0xFF, sizeof(h));
    CHECK(sg_seccode_format(h, small, sizeof(small), NULL, 0) == 0, "digits buffer too small");
    char d[SG_SECCODE_DIGITS_MAX + 1], t[40];
    CHECK(sg_seccode_format(h, d, sizeof(d), t, sizeof(t)) == 0, "text buffer too small");
    CHECK(sg_seccode_format(h, NULL, 0, NULL, 0) == 78, "count only");

    /* both contacts derive the same code: the same associated data, the same code */
    uint8_t ha[32], hb[32];
    sg_seccode_from_ad(ad, ha);
    sg_seccode_from_ad(ad, hb);
    CHECK(memcmp(ha, hb, 32) == 0, "same data, same hash");
    ad[0] ^= 1;
    sg_seccode_from_ad(ad, hb);
    CHECK(memcmp(ha, hb, 32) != 0, "one bit of the data changes the code");

    printf("%d ok, %d failed\n", s_ok, s_fail);
    return s_fail ? 1 : 0;
}
