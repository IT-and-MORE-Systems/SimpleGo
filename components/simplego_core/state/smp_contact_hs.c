/**
 * SimpleGo - smp_contact_hs.c
 * Handshake state per contact in NVS (see smp_contact_hs.h).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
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
    uint8_t reserved_key[44];   /* was the peer key of the standard handshake */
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
    snprintf(out, cap, "hsr_%02x", (unsigned)idx);
}

static bool record_valid(const hs_record_t *r, size_t len) {
    return len == sizeof(*r) && r->version == HS_RECORD_VERSION &&
           r->state > CONTACT_HS_NONE && r->state <= CONTACT_HS_CONF_RECEIVED;
}

/* Firmware of Phone 05 and the first Phone 06 builds kept the record
 * under "hs_%02x", the key of the chat history salt (smp_history.c), so
 * the two overwrote each other. A 48-byte record found there is moved to
 * its own key and the old key is deleted: the salt it replaced is gone,
 * and the history makes a new one. A 16-byte value there is the salt
 * and stays. Returns true if r now holds a valid record. */
static bool migrate_old_record(int idx, hs_record_t *r) {
    char old_key[16], key[16];
    snprintf(old_key, sizeof(old_key), "hs_%02x", (unsigned)idx);
    size_t len = 0;
    if (smp_storage_load_blob(old_key, r, sizeof(*r), &len) != ESP_OK ||
        !record_valid(r, len))
        return false;
    key_name(idx, key, sizeof(key));
    if (smp_storage_save_blob_sync(key, r, sizeof(*r)) != ESP_OK) {
        ESP_LOGE(TAG, "contact [%d]: moving the handshake state failed", idx);
        return true;    /* use it this run, try again at the next boot */
    }
    smp_storage_delete(old_key);
    ESP_LOGW(TAG, "contact [%d]: handshake state moved to its own key; "
                  "the chat history of this contact starts again", idx);
    return true;
}

const char *contact_hs_name(contact_hs_state_t st) {
    switch (st) {
    case CONTACT_HS_NONE:            return "none";
    case CONTACT_HS_WAIT_INVITATION: return "waiting for invitation";
    case CONTACT_HS_CONF_SENT:       return "confirmation sent";
    case CONTACT_HS_UNUSABLE:        return "from an old firmware, not usable";
    case CONTACT_HS_DONE:            return "connected";
    case CONTACT_HS_CONF_RECEIVED:   return "confirmation received, ours pending";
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
        bool have = smp_storage_load_blob(key, &r, sizeof(r), &len) == ESP_OK &&
                    record_valid(&r, len);
        if (!have) have = migrate_old_record(i, &r);
        if (have) {
            s_tab->state[i] = r.state;
            s_tab->flags[i] = r.flags;
        } else {
            /* No record: stored by a firmware before the handshake state
             * existed. Not counted as connected (RAM only, not written). */
            s_tab->state[i] = CONTACT_HS_UNUSABLE;
            s_tab->flags[i] = 0;
        }
        sodium_memzero(&r, sizeof(r));
        if (s_tab->state[i] == CONTACT_HS_UNUSABLE) {
            ESP_LOGW(TAG, "contact [%d]: %s; delete it and add it again", i,
                     contact_hs_name(CONTACT_HS_UNUSABLE));
        } else if (s_tab->state[i] != CONTACT_HS_DONE) {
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

void contact_hs_put_flag(int idx, uint8_t flag, bool on) {
    if (!in_range(idx) || !s_tab) return;
    portENTER_CRITICAL(&s_lock);
    uint8_t f = on ? (s_tab->flags[idx] | flag) : (s_tab->flags[idx] & (uint8_t)~flag);
    if (f != s_tab->flags[idx]) {
        s_tab->flags[idx] = f;
        s_tab->dirty[idx / 8] |= (uint8_t)(1u << (idx % 8));
    }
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

/* Write the record of idx from RAM. */
static bool write_record(int idx) {
    hs_record_t r = {0};
    portENTER_CRITICAL(&s_lock);
    r.state = s_tab->state[idx];
    r.flags = s_tab->flags[idx];
    s_tab->dirty[idx / 8] &= (uint8_t)~(1u << (idx % 8));
    portEXIT_CRITICAL(&s_lock);
    r.version = HS_RECORD_VERSION;

    if (r.state == CONTACT_HS_NONE) return true;   /* slot freed meanwhile */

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
    bool ok = write_record(idx);
    ESP_LOGI(TAG, "contact [%d]: handshake %s%s", idx, contact_hs_name(st),
             ok ? "" : " (not saved)");
    return ok;
}

void contact_hs_flush(void) {
    if (!s_tab) return;
    for (int i = 0; i < MAX_CONTACTS; i++) {
        if (s_tab->dirty[i / 8] & (1u << (i % 8))) {
            if (write_record(i))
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
