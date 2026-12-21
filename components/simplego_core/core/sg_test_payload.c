/**
 * SimpleGo - sg_test_payload.c
 * Phone 27, test builds only (CONFIG_SIMPLEGO_TEST_LINK_PASTE): serial
 * console lines for the lab's limit and App payload checks. Texts and
 * payloads are made here from a seed (SHA-256 in counter mode), so the lab
 * compares hashes, and nothing typed is logged:
 *
 *   msgtest SLOT LEN [a|u] [SEED]   a text of LEN bytes to contact SLOT
 *                                   (a: letters and digits; u: with umlauts,
 *                                   quotes and newlines, which cost more as
 *                                   sent); logs its cost, SHA-256 and the
 *                                   core's answer
 *   apptest route ID                a test route for App ID ID: it logs what
 *                                   it receives (length, SHA-256)
 *   apptest unroute ID
 *   apptest send SLOT ID LEN [SEED] LEN payload bytes to SLOT as ID's
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "sdkconfig.h"
#if CONFIG_SIMPLEGO_TEST_LINK_PASTE

#include "sg_test_payload.h"
#include "sg_app_payload.h"
#include "simplego_core.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "sodium.h"

static const char *TAG = "TEST27";

/* the seed's byte stream: SHA-256(seed || counter) */
static void stream(uint32_t seed, uint8_t *out, size_t n)
{
    uint8_t in[8], h[32];
    for (uint32_t ctr = 0; n > 0; ctr++) {
        memcpy(in, &seed, 4);
        memcpy(in + 4, &ctr, 4);
        crypto_hash_sha256(h, in, sizeof(in));
        size_t k = n < 32 ? n : 32;
        memcpy(out, h, k);
        out += k;
        n -= k;
    }
}

static void hex32(const uint8_t *d, size_t n, char out[65])
{
    uint8_t h[32];
    crypto_hash_sha256(h, d, n);
    for (int i = 0; i < 32; i++) snprintf(out + 2 * i, 3, "%02x", h[i]);
}

/* a text of exactly len bytes (UTF-8, never a character in part) */
static void make_text(char *t, size_t len, bool rich, uint32_t seed)
{
    static const char abc[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 .";
    static const char *const extra[] = { "\xC3\xA4", "\"", "\n", "\xE2\x82\xAC", "\\", "\xC3\x9F" };
    uint8_t *r = heap_caps_malloc(len + 1, MALLOC_CAP_SPIRAM);
    if (!r) { memset(t, 'x', len); t[len] = '\0'; return; }
    stream(seed, r, len + 1);
    size_t o = 0;
    for (size_t i = 0; o < len; i++) {
        uint8_t b = r[i % (len + 1)];
        const char *tok = NULL;
        if (rich && b < 40) tok = extra[b % 6];
        size_t k = tok ? strlen(tok) : 1;
        if (o + k > len) { t[o++] = 'x'; continue; }
        if (tok) memcpy(t + o, tok, k);
        else t[o] = abc[b % 64];
        o += k;
    }
    t[len] = '\0';
    sodium_memzero(r, len + 1);
    heap_caps_free(r);
}

static void route_payload(int slot, const uint8_t *data, size_t len, void *ctx)
{
    char hex[65];
    hex32(data, len, hex);
    ESP_LOGI(TAG, "TEST: route %s got from [%d] len %u sha256 %s", (const char *)ctx, slot, (unsigned)len, hex);
}

static void route_status(int slot, uint32_t seq, sg_app_pay_status_t st, void *ctx)
{
    ESP_LOGI(TAG, "TEST: route %s seq %lu to [%d] %s", (const char *)ctx, (unsigned long)seq, slot,
             st == SG_APP_PAY_SENT ? "SENT" : "FAILED");
}

/* the test routes' App IDs (their ctx) */
static char s_ids[SG_APP_ROUTES_MAX][SG_APP_ID_MAX + 1];

static bool apptest(const char *a)
{
    char id[SG_APP_ID_MAX + 2] = "";
    if (sscanf(a, "route %49s", id) == 1 && strncmp(a, "route ", 6) == 0) {
        /* one character more than an ID may have is read, so a long ID is
         * refused here, not cut (and GCC 14 on the ESP32-S3 sees that the
         * copy below always fits: -Werror=format-truncation, Phone 27c) */
        size_t n = strlen(id);
        if (n > SG_APP_ID_MAX) {
            ESP_LOGI(TAG, "TEST: apptest route: %s", sg_app_pay_err_name(SG_APP_PAY_E_ARG));
            return true;
        }
        int i = 0;
        while (i < SG_APP_ROUTES_MAX && s_ids[i][0]) i++;
        if (i == SG_APP_ROUTES_MAX) i = 0;
        memcpy(s_ids[i], id, n + 1);
        sg_app_route_t r = { .on_payload = route_payload, .on_status = route_status, .ctx = s_ids[i] };
        int rc = sg_app_route_register(id, &r);
        if (rc != SG_APP_PAY_OK) s_ids[i][0] = '\0';
        ESP_LOGI(TAG, "TEST: apptest route %s: %s", id, sg_app_pay_err_name(rc));
        return true;
    }
    if (sscanf(a, "unroute %49s", id) == 1 && strncmp(a, "unroute ", 8) == 0) {
        sg_app_route_unregister(id);
        for (int i = 0; i < SG_APP_ROUTES_MAX; i++)
            if (strcmp(s_ids[i], id) == 0) s_ids[i][0] = '\0';
        ESP_LOGI(TAG, "TEST: apptest unroute %s: done", id);
        return true;
    }
    int slot = -1;
    unsigned len = 0, seed = 1;
    if (sscanf(a, "send %d %49s %u %u", &slot, id, &len, &seed) >= 3 && strncmp(a, "send ", 5) == 0) {
        uint8_t *d = heap_caps_malloc(len ? len : 1, MALLOC_CAP_SPIRAM);
        if (!d) return true;
        stream(seed, d, len);
        char hex[65];
        hex32(d, len, hex);
        uint32_t seq = 0;
        int rc = sg_app_payload_send(slot, id, d, len, &seq);
        ESP_LOGI(TAG, "TEST: apptest send to [%d] %s len %u sha256 %s: %s seq %lu", slot, id, len, hex,
                 sg_app_pay_err_name(rc), (unsigned long)seq);
        sodium_memzero(d, len);
        heap_caps_free(d);
        return true;
    }
    return false;
}

static bool msgtest(const char *a)
{
    int slot = -1;
    unsigned len = 0, seed = 1;
    char kind = 'a';
    int got = sscanf(a, "%d %u %c %u", &slot, &len, &kind, &seed);
    if (got < 2 || len == 0 || len > 20000) return false;
    char *t = heap_caps_malloc(len + 1, MALLOC_CAP_SPIRAM);
    if (!t) return true;
    make_text(t, len, kind == 'u', seed);
    char hex[65];
    hex32((const uint8_t *)t, len, hex);
    size_t cost = simplego_core_text_cost(t);
    static uint32_t seq = 0x50000000u;
    int rc = simplego_core_send_msg(slot, t, ++seq, NULL, false);
    ESP_LOGI(TAG, "TEST: msgtest to [%d] len %u cost %u (max %d) sha256 %s: rc %d%s seq %lu", slot, len,
             (unsigned)cost, SG_TEXT_MAX, hex, rc,
             rc == SG_SEND_OK ? " queued" : rc == SG_SEND_E_TOO_LONG ? " refused: too long" : " refused",
             (unsigned long)seq);
    sodium_memzero(t, len + 1);
    heap_caps_free(t);
    return true;
}

bool sg_test_payload_line(const char *line)
{
    if (!line) return false;
    if (strncmp(line, "msgtest ", 8) == 0) return msgtest(line + 8);
    if (strncmp(line, "apptest ", 8) == 0) return apptest(line + 8);
    return false;
}

#endif /* CONFIG_SIMPLEGO_TEST_LINK_PASTE */
