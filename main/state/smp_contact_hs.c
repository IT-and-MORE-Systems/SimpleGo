/**
 * SimpleGo - smp_contact_hs.c
 * Handshake state per contact in NVS (see smp_contact_hs.h).
 *
 * Copyright (c) 2025-2026 Sascha Dämgen, IT and More Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "smp_contact_hs.h"
#include "smp_contacts.h"   // contacts_db
#include "smp_storage.h"
#include "smp_types.h"      // MAX_CONTACTS
#include <string.h>
#include <stdio.h>
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "sodium.h"

static const char *TAG = "HS";

#define HS_RECORD_VERSION 1

typedef struct {
    uint8_t version;
    uint8_t state;
    uint8_t flags;
    uint8_t reserved;
    uint8_t peer_key[CONTACT_HS_PEER_KEY_LEN];
} hs_record_t;

/* RAM table in PSRAM: state, flags and a dirty bit per slot. */
typedef struct {
    uint8_t state[MAX_CONTACTS];
    uint8_t flags[MAX_CONTACTS];
    uint8_t dirty[(MAX_CONTACTS + 7) / 8];
} hs_table_t;

static hs_table_t *s_tab = NULL;
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;

static inline bool in_range(int idx) { return idx >= 0 && idx < MAX_CONTACTS; }

static void key_name(int idx, char *out, size_t cap) {
    snprintf(out, cap, "hs_%02x", (unsigned)idx);
}

const char *contact_hs_name(contact_hs_state_t st) {
    switch (st) {
    case CONTACT_HS_NONE:            return "none";
    case CONTACT_HS_WAIT_INVITATION: return "waiting for invitation";
    case CONTACT_HS_CONF_SENT:       return "confirmation sent";
    case CONTACT_HS_CONF_RECEIVED:   return "confirmation received";
    case CONTACT_HS_DONE:            return "connected";
    }
    return "?";
}

bool contact_hs_init(void) {
    if (!s_tab) {
        s_tab = heap_caps_calloc(1, sizeof(*s_tab), MALLOC_CAP_SPIRAM);
        if (!s_tab) {
            ESP_LOGE(TAG, "table alloc failed");
            return false;
        }
    }
    int open = 0;
    for (int i = 0; i < MAX_CONTACTS; i++) {
        if (!contacts_db.contacts[i].active) {
            s_tab->state[i] = CONTACT_HS_NONE;
            s_tab->flags[i] = 0;
            continue;
        }
        char key[16];
        key_name(i, key, sizeof(key));
        hs_record_t r;
        size_t len = 0;
        if (smp_storage_load_blob(key, &r, sizeof(r), &len) == ESP_OK &&
            len == sizeof(r) && r.version == HS_RECORD_VERSION &&
            r.state > CONTACT_HS_NONE && r.state <= CONTACT_HS_DONE) {
            s_tab->state[i] = r.state;
            s_tab->flags[i] = r.flags;
        } else {
            /* No record: connected before handshake state was stored. */
            s_tab->state[i] = CONTACT_HS_DONE;
            s_tab->flags[i] = 0;
        }
        sodium_memzero(&r, sizeof(r));
        if (s_tab->state[i] != CONTACT_HS_DONE) {
            ESP_LOGI(TAG, "contact [%d]: handshake %s, resumes", i,
                     contact_hs_name((contact_hs_state_t)s_tab->state[i]));
            open++;
        }
    }
    ESP_LOGI(TAG, "handshake state loaded (%d open)", open);
    return true;
}

contact_hs_state_t contact_hs_get(int idx) {
    if (!in_range(idx) || !s_tab) return CONTACT_HS_DONE;
    return (contact_hs_state_t)s_tab->state[idx];
}

uint8_t contact_hs_flags(int idx) {
    if (!in_range(idx) || !s_tab) return 0;
    return s_tab->flags[idx];
}

void contact_hs_begin(int idx, uint8_t flags) {
    if (!in_range(idx) || !s_tab) return;
    portENTER_CRITICAL(&s_lock);
    s_tab->state[idx] = CONTACT_HS_WAIT_INVITATION;
    s_tab->flags[idx] = flags;
    s_tab->dirty[idx / 8] |= (uint8_t)(1u << (idx % 8));
    portEXIT_CRITICAL(&s_lock);
}

void contact_hs_add_flags(int idx, uint8_t flags) {
    if (!in_range(idx) || !s_tab) return;
    portENTER_CRITICAL(&s_lock);
    s_tab->flags[idx] |= flags;
    s_tab->dirty[idx / 8] |= (uint8_t)(1u << (idx % 8));
    portEXIT_CRITICAL(&s_lock);
}

void contact_hs_forget(int idx) {
    if (!in_range(idx) || !s_tab) return;
    portENTER_CRITICAL(&s_lock);
    s_tab->state[idx] = CONTACT_HS_NONE;
    s_tab->flags[idx] = 0;
    s_tab->dirty[idx / 8] &= (uint8_t)~(1u << (idx % 8));
    portEXIT_CRITICAL(&s_lock);
}

/* Write the record of idx from RAM. peer_key NULL keeps a stored key
 * while the state is CONF_RECEIVED and clears it otherwise. */
static bool write_record(int idx, const uint8_t *peer_key) {
    hs_record_t r = {0};
    portENTER_CRITICAL(&s_lock);
    r.state = s_tab->state[idx];
    r.flags = s_tab->flags[idx];
    s_tab->dirty[idx / 8] &= (uint8_t)~(1u << (idx % 8));
    portEXIT_CRITICAL(&s_lock);
    r.version = HS_RECORD_VERSION;

    if (r.state == CONTACT_HS_NONE) return true;   /* slot freed meanwhile */
    if (r.state == CONTACT_HS_CONF_RECEIVED) {
        if (peer_key) {
            memcpy(r.peer_key, peer_key, CONTACT_HS_PEER_KEY_LEN);
        } else if (!contact_hs_peer_key(idx, r.peer_key)) {
            ESP_LOGW(TAG, "contact [%d]: no stored peer key", idx);
        }
    }

    char key[16];
    key_name(idx, key, sizeof(key));
    esp_err_t ret = smp_storage_save_blob_sync(key, &r, sizeof(r));
    sodium_memzero(&r, sizeof(r));
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "contact [%d]: saving handshake state failed", idx);
        portENTER_CRITICAL(&s_lock);
        s_tab->dirty[idx / 8] |= (uint8_t)(1u << (idx % 8));
        portEXIT_CRITICAL(&s_lock);
        return false;
    }
    return true;
}

bool contact_hs_set(int idx, contact_hs_state_t st, uint8_t add_flags) {
    if (!in_range(idx) || !s_tab) return false;
    portENTER_CRITICAL(&s_lock);
    s_tab->state[idx] = (uint8_t)st;
    s_tab->flags[idx] |= add_flags;
    portEXIT_CRITICAL(&s_lock);
    bool ok = write_record(idx, NULL);
    ESP_LOGI(TAG, "contact [%d]: handshake %s%s", idx, contact_hs_name(st),
             ok ? "" : " (not saved)");
    return ok;
}

bool contact_hs_set_conf_received(int idx, const uint8_t peer_key[CONTACT_HS_PEER_KEY_LEN]) {
    if (!in_range(idx) || !s_tab || !peer_key) return false;
    portENTER_CRITICAL(&s_lock);
    s_tab->state[idx] = CONTACT_HS_CONF_RECEIVED;
    portEXIT_CRITICAL(&s_lock);
    bool ok = write_record(idx, peer_key);
    ESP_LOGI(TAG, "contact [%d]: handshake %s%s", idx,
             contact_hs_name(CONTACT_HS_CONF_RECEIVED), ok ? "" : " (not saved)");
    return ok;
}

bool contact_hs_peer_key(int idx, uint8_t peer_key[CONTACT_HS_PEER_KEY_LEN]) {
    if (!in_range(idx) || !peer_key) return false;
    char key[16];
    key_name(idx, key, sizeof(key));
    hs_record_t r;
    size_t len = 0;
    bool ok = smp_storage_load_blob(key, &r, sizeof(r), &len) == ESP_OK &&
              len == sizeof(r) && r.version == HS_RECORD_VERSION &&
              r.state == CONTACT_HS_CONF_RECEIVED;
    if (ok) memcpy(peer_key, r.peer_key, CONTACT_HS_PEER_KEY_LEN);
    sodium_memzero(&r, sizeof(r));
    return ok;
}

void contact_hs_flush(void) {
    if (!s_tab) return;
    for (int i = 0; i < MAX_CONTACTS; i++) {
        if (s_tab->dirty[i / 8] & (1u << (i % 8))) {
            if (write_record(i, NULL))
                ESP_LOGI(TAG, "contact [%d]: handshake %s saved", i,
                         contact_hs_name((contact_hs_state_t)s_tab->state[i]));
        }
    }
}

int contact_hs_find(contact_hs_state_t st, int start) {
    if (!s_tab) return -1;
    for (int i = start < 0 ? 0 : start; i < MAX_CONTACTS; i++) {
        if (s_tab->state[i] == (uint8_t)st) return i;
    }
    return -1;
}
