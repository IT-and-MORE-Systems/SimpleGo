/**
 * SimpleGo - sg_seccode.c
 * Phone 23c: a connection's security code as SimpleX shows it (sg_seccode.h).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "sg_seccode.h"
#include "sg_crypto.h"

#include <stdbool.h>
#include <string.h>

size_t sg_seccode_format(const uint8_t hash[32], char *digits, size_t digits_cap, char *text, size_t text_cap)
{
    /* the number in 8 words, big-endian; divided by 10^9 until it is 0, the
     * remainders are the digits from the right, 9 at a time */
    uint32_t w[8];
    for (int i = 0; i < 8; i++) {
        w[i] = ((uint32_t)hash[4 * i] << 24) | ((uint32_t)hash[4 * i + 1] << 16) |
               ((uint32_t)hash[4 * i + 2] << 8) | (uint32_t)hash[4 * i + 3];
    }
    char rev[96];
    size_t n = 0;
    for (;;) {
        bool zero = true;
        for (int i = 0; i < 8; i++) if (w[i]) zero = false;
        if (zero) break;
        uint32_t rem = 0;
        for (int i = 0; i < 8; i++) {
            uint64_t cur = ((uint64_t)rem << 32) | w[i];
            w[i] = (uint32_t)(cur / 1000000000u);
            rem = (uint32_t)(cur % 1000000000u);
        }
        for (int k = 0; k < 9; k++) {
            if (n >= sizeof(rev)) return 0;
            rev[n++] = (char)('0' + rem % 10);
            rem /= 10;
        }
    }
    while (n > 1 && rev[n - 1] == '0') n--;      /* the top word's leading zeros */
    if (n == 0) rev[n++] = '0';
    if (n > SG_SECCODE_DIGITS_MAX) return 0;

    if (digits) {
        if (digits_cap < n + 1) return 0;
        for (size_t i = 0; i < n; i++) digits[i] = rev[n - 1 - i];
        digits[n] = '\0';
    }
    if (text) {
        size_t groups = (n + 4) / 5;
        if (text_cap < n + groups) return 0;           /* digits, spaces between, NUL */
        size_t o = 0;
        for (size_t i = 0; i < n; i++) {
            if (i && i % 5 == 0) text[o++] = ' ';
            text[o++] = rev[n - 1 - i];
        }
        text[o] = '\0';
    }
    memset(rev, 0, sizeof(rev));
    return n;
}

int sg_seccode_from_ad(const uint8_t ad[112], uint8_t hash[32])
{
    return sg_sha256(ad, 112, hash) == 0;
}
