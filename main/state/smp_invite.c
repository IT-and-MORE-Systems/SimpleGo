/**
 * SimpleGo - smp_invite.c
 * One-time invitations the device makes (see smp_invite.h).
 *
 * Copyright (c) 2025-2026 Sascha Dämgen, IT and More Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "smp_invite.h"

#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "sodium.h"

#include "reply_queue.h"
#include "smp_chat_rx.h"
#include "smp_cmd.h"
#include "smp_contact_hs.h"
#include "smp_contacts.h"
#include "smp_handshake.h"
#include "smp_peer.h"
#include "smp_ratchet.h"
#include "smp_storage.h"
#include "smp_tasks.h"

static const char *TAG = "SMP_INVITE";

/* ============== The inviting party's keys ============== */

#define INV_MAGIC 0x49

typedef struct {
    uint8_t magic;
    x448_keypair_t key1;
    x448_keypair_t key2;
} inv_record_t;

static volatile int s_staged_slot = -1;

/* State kept in PSRAM, not in the scarce internal RAM: the keys of a new
 * invitation until the App Task saves them. Allocated once by
 * invite_init(). */
typedef struct invite_mem invite_mem_t;
static invite_mem_t *s_mem;
static inv_record_t *staged(void);
#define s_staged (*staged())

static void inv_key(int slot, char *key, size_t len)
{
    snprintf(key, len, "inv_%02x", slot);
}

void invite_keys_stage(int slot, const e2e_params_t *keys)
{
    if (!s_mem) return;
    s_staged_slot = -1;
    s_staged.magic = INV_MAGIC;
    s_staged.key1 = keys->key1;
    s_staged.key2 = keys->key2;
    s_staged_slot = slot;
}

bool invite_keys_save(int slot, const e2e_params_t *keys)
{
    inv_record_t r = { .magic = INV_MAGIC, .key1 = keys->key1, .key2 = keys->key2 };
    char key[12];
    inv_key(slot, key, sizeof(key));
    bool ok = smp_storage_save_blob_sync(key, &r, sizeof(r)) == ESP_OK;
    sodium_memzero(&r, sizeof(r));
    if (!ok) ESP_LOGE(TAG, "inviter keys of contact [%d] not saved", slot);
    return ok;
}

void invite_keys_flush(void)
{
    int slot = s_staged_slot;
    if (slot < 0 || !s_mem) return;
    e2e_params_t k = { 0 };
    k.key1 = s_staged.key1;
    k.key2 = s_staged.key2;
    if (invite_keys_save(slot, &k) && s_staged_slot == slot) {
        s_staged_slot = -1;
        sodium_memzero(&s_staged, sizeof(s_staged));
    }
    sodium_memzero(&k, sizeof(k));
}

bool invite_keys_load(int slot, e2e_params_t *keys)
{
    memset(keys, 0, sizeof(*keys));
    if (s_mem && slot == s_staged_slot && s_staged.magic == INV_MAGIC) {
        keys->key1 = s_staged.key1;
        keys->key2 = s_staged.key2;
        return true;
    }
    inv_record_t r;
    size_t got = 0;
    char key[12];
    inv_key(slot, key, sizeof(key));
    bool ok = smp_storage_exists(key) &&
              smp_storage_load_blob(key, &r, sizeof(r), &got) == ESP_OK &&
              got == sizeof(r) && r.magic == INV_MAGIC;
    if (ok) {
        keys->key1 = r.key1;
        keys->key2 = r.key2;
    }
    sodium_memzero(&r, sizeof(r));
    return ok;
}

void invite_keys_delete(int slot)
{
    char key[12];
    if (s_mem && slot == s_staged_slot) {
        s_staged_slot = -1;
        sodium_memzero(&s_staged, sizeof(s_staged));
    }
    inv_key(slot, key, sizeof(key));
    smp_storage_delete(key);
}

/* ============== Inviting party: our confirmation ============== */

static bool send_inviter_confirmation(int idx, uint16_t agent_version)
{
    contact_t *c = &contacts_db.contacts[idx];
    if (!peer_connect(pending_peer.host, pending_peer.port, pending_peer.key_hash))
        return false;
    bool ok = peer_send_inviter_confirmation(c, idx, agent_version);
    peer_disconnect();
    if (ok) invite_keys_delete(idx);
    return ok;
}

bool invite_on_conn_info_reply(contact_t *contact, int idx, uint16_t agent_version,
                               const uint8_t *body, size_t body_len)
{
    (void)contact;
    if (body_len < 2 || body[0] != 'D' || body[1] == 0) {
        ESP_LOGW(TAG, "contact [%d]: confirmation without queue info", idx);
        return false;
    }
    /* NonEmpty SMPQueueInfo: we send to the first queue */
    smp_queue_info_t qi, first;
    memset(&first, 0, sizeof(first));
    size_t o = 2;
    for (uint8_t q = 0; q < body[1]; q++) {
        size_t used = 0;
        if (smp_cmd_parse_queue_info(body + o, body_len - o, &qi, &used) != 0) {
            ESP_LOGW(TAG, "contact [%d]: malformed queue info", idx);
            return false;
        }
        if (q == 0) first = qi;
        o += used;
    }
    if (first.mode != 'M') {
        ESP_LOGW(TAG, "contact [%d]: peer queue is not sender-securable: not supported", idx);
        return false;
    }

    /* the joining party's profile */
    if (o < body_len) chat_rx_conn_info(idx, body + o, body_len - o);

    memset(&pending_peer, 0, sizeof(pending_peer));
    strncpy(pending_peer.host, first.host, sizeof(pending_peer.host) - 1);
    pending_peer.port = first.port;
    memcpy(pending_peer.key_hash, first.key_hash, 32);
    memcpy(pending_peer.queue_id, first.snd_id, first.snd_id_len);
    pending_peer.queue_id_len = first.snd_id_len;
    memcpy(pending_peer.dh_public, first.dh_public, 32);
    pending_peer.has_dh = 1;
    pending_peer.valid = 1;
    pending_peer_snd_secure = true;
    pending_peer_agent_version = agent_version;
    peer_save_state((uint8_t)idx);
    contact_hs_set(idx, CONTACT_HS_CONF_RECEIVED, 0);

    smp_notify_ui_status("Sending confirmation...");
    if (send_inviter_confirmation(idx, agent_version)) return true;
    ESP_LOGW(TAG, "contact [%d]: our confirmation not sent, retried later", idx);
    return false;
}

bool invite_retry_confirmation(int idx)
{
    if (contact_hs_get(idx) != CONTACT_HS_CONF_RECEIVED || !peer_load_state((uint8_t)idx))
        return false;
    pending_peer_snd_secure = true;
    ratchet_set_active((uint8_t)idx);
    handshake_set_active((uint8_t)idx);
    /* The agreed version is not stored: current apps agree on our highest. */
    return send_inviter_confirmation(idx, SMP_AGENT_VERSION_MAX);
}

/* ============== Memory ============== */

struct invite_mem {
    inv_record_t staged;
};

static inv_record_t *staged(void) { return &s_mem->staged; }

bool invite_init(void)
{
    if (s_mem) return true;
    s_mem = heap_caps_calloc(1, sizeof(*s_mem), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_mem) ESP_LOGE(TAG, "no memory for invitations");
    return s_mem != NULL;
}
