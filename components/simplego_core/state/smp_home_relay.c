/**
 * SimpleGo - smp_home_relay.c
 * The relay that holds this device's queues (see smp_home_relay.h).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "smp_home_relay.h"
#include "smp_storage.h"
#include <string.h>
#include "esp_log.h"
#include "sodium.h"

static const char *TAG = "HOME";

#define HOME_KEY            "home_relay"
#define HOME_RECORD_VERSION 1

typedef struct {
    uint8_t version;
    home_relay_t r;
} home_record_t;

home_relay_t home_relay = {0};

static bool save(void) {
    home_record_t rec = { .version = HOME_RECORD_VERSION, .r = home_relay };
    esp_err_t ret = smp_storage_save_blob_sync(HOME_KEY, &rec, sizeof(rec));
    sodium_memzero(&rec, sizeof(rec));
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "saving the home relay failed");
        return false;
    }
    return true;
}

bool home_relay_load(void) {
    home_record_t rec;
    size_t len = 0;
    bool ok = smp_storage_load_blob(HOME_KEY, &rec, sizeof(rec), &len) == ESP_OK &&
              len == sizeof(rec) && rec.version == HOME_RECORD_VERSION &&
              rec.r.host[0] != '\0' && memchr(rec.r.host, '\0', sizeof(rec.r.host)) &&
              rec.r.port != 0;
    if (ok) {
        home_relay = rec.r;
        ESP_LOGI(TAG, "home relay loaded");
    }
    sodium_memzero(&rec, sizeof(rec));
    return ok;
}

bool home_relay_set(const char *host, uint16_t port, const uint8_t key_hash[32],
                    bool persist) {
    if (!host || !host[0] || strlen(host) >= sizeof(home_relay.host) || port == 0 || !key_hash)
        return false;
    memset(home_relay.host, 0, sizeof(home_relay.host));
    strcpy(home_relay.host, host);
    home_relay.port = port;
    memcpy(home_relay.key_hash, key_hash, 32);
    ESP_LOGI(TAG, "home relay set%s", persist ? "" : " (not stored)");
    return persist ? save() : true;
}

bool home_relay_store_next(const char *host, uint16_t port, const uint8_t key_hash[32]) {
    if (!host || !host[0] || strlen(host) >= sizeof(home_relay.host) || port == 0 || !key_hash)
        return false;
    home_record_t rec = { .version = HOME_RECORD_VERSION, .r = home_relay };
    memset(rec.r.host, 0, sizeof(rec.r.host));
    strcpy(rec.r.host, host);
    rec.r.port = port;
    memcpy(rec.r.key_hash, key_hash, 32);
    esp_err_t ret = smp_storage_save_blob_sync(HOME_KEY, &rec, sizeof(rec));
    sodium_memzero(&rec, sizeof(rec));
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "storing the next home relay failed");
        return false;
    }
    ESP_LOGI(TAG, "home relay stored for the next start");
    return true;
}

bool home_relay_set_cq_e2e(const uint8_t pub[32], const uint8_t priv[32]) {
    if (!pub || !priv) return false;
    memcpy(home_relay.cq_e2e_public, pub, 32);
    memcpy(home_relay.cq_e2e_private, priv, 32);
    home_relay.has_cq_e2e = true;
    return save();
}

void home_relay_drop_old_keys(void) {
    static const char *old[] = { "queue_our", "queue_e2e" };
    for (size_t i = 0; i < sizeof(old) / sizeof(old[0]); i++) {
        if (smp_storage_exists(old[i])) {
            esp_err_t ret = smp_storage_delete(old[i]);
            ESP_LOGI(TAG, "old key %s %s", old[i], ret == ESP_OK ? "deleted" : "not deleted");
        }
    }
}
