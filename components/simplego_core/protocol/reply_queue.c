/**
 * SimpleGo - reply_queue.c
 * Per-contact reply queue creation, lookup, and NVS persistence
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "reply_queue.h"
#include "smp_home_relay.h"  // home_relay (server info)
#include "smp_types.h"       // MAX_CONTACTS
#include "smp_contacts.h"    // ED25519_SPKI_HEADER, X25519_SPKI_HEADER
#include <string.h>
#include <stdio.h>
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "sodium.h"
#include "smp_tls.h"
#include "smp_network.h"   // smp_write_command_block, smp_read_block
#include "smp_cmd.h"       // NEW/IDS at the negotiated SMP version
#include "sg_entropy.h"     // corrIds (the sender id is derived from one)
#include "smp_short_link.h" // link data of our own invitation

static const char *TAG = "RQ";

// ============== Global PSRAM Pointer ==============

reply_queue_db_t *reply_queue_db = NULL;

// ============== Lifecycle ==============

bool reply_queues_init(void)
{
    if (reply_queue_db) {
        ESP_LOGD(TAG, "Reply queue DB already initialized");
        return true;
    }

    reply_queue_db = (reply_queue_db_t *)heap_caps_calloc(
        1, sizeof(reply_queue_db_t), MALLOC_CAP_SPIRAM);

    if (!reply_queue_db) {
        ESP_LOGE(TAG, "PSRAM alloc failed! Need %zu bytes", sizeof(reply_queue_db_t));
        return false;
    }

    ESP_LOGI(TAG, "Reply queue DB: %zu bytes PSRAM (%d slots)",
             sizeof(reply_queue_db_t), MAX_CONTACTS);
    return true;
}

// ============== Lookup ==============

reply_queue_t *reply_queue_get(int slot)
{
    if (!reply_queue_db || slot < 0 || slot >= MAX_CONTACTS) {
        return NULL;
    }
    return &reply_queue_db->queues[slot];
}

int find_reply_queue_by_rcv_id(const uint8_t *entity_id, int entity_len)
{
    if (!reply_queue_db || !entity_id || entity_len <= 0) {
        return -1;
    }

    for (int i = 0; i < MAX_CONTACTS; i++) {
        reply_queue_t *rq = &reply_queue_db->queues[i];
        if (!rq->valid) continue;
        if (rq->rcv_id_len == entity_len &&
            memcmp(rq->rcv_id, entity_id, entity_len) == 0) {
            return i;
        }
    }
    return -1;
}

// ============== NVS Persistence ==============

// NVS key format: "rq_XX" where XX = hex slot number
static void make_nvs_key(int slot, char *key_buf, int key_buf_size)
{
    snprintf(key_buf, key_buf_size, "rq_%02x", slot);
}

bool reply_queue_save(int slot)
{
    reply_queue_t *rq = reply_queue_get(slot);
    if (!rq || !rq->valid) {
        ESP_LOGE(TAG, "RQ[%d] save: invalid slot", slot);
        return false;
    }

    char key[16];
    make_nvs_key(slot, key, sizeof(key));

    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "RQ[%d] NVS open failed: %s", slot, esp_err_to_name(err));
        return false;
    }

    err = nvs_set_blob(h, key, rq, sizeof(reply_queue_t));
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "RQ[%d] NVS set_blob failed: %s", slot, esp_err_to_name(err));
        nvs_close(h);
        return false;
    }

    err = nvs_commit(h);
    nvs_close(h);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "RQ[%d] NVS commit failed: %s", slot, esp_err_to_name(err));
        return false;
    }

    ESP_LOGI(TAG, "RQ[%d] saved to NVS (%s, %zu bytes)", slot, key, sizeof(reply_queue_t));
    return true;
}

bool reply_queue_load(int slot)
{
    reply_queue_t *rq = reply_queue_get(slot);
    if (!rq) {
        ESP_LOGE(TAG, "RQ[%d] load: invalid slot", slot);
        return false;
    }

    // 35f GUARD: Never overwrite valid PSRAM data with NVS
    // reply_queue_create() sets valid=true in PSRAM but defers NVS save.
    // If subscribe_all_contacts() triggers load before NVS save,
    // the memset below would destroy the valid PSRAM data.
    if (rq->valid) {
        ESP_LOGD(TAG, "RQ[%d] already valid in PSRAM, skip NVS load", slot);
        return true;
    }

    char key[16];
    make_nvs_key(slot, key, sizeof(key));

    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &h);
    if (err != ESP_OK) {
        return false;  // Normal at first boot, no log spam
    }

    size_t len = sizeof(reply_queue_t);
    err = nvs_get_blob(h, key, rq, &len);
    nvs_close(h);

    if (err != ESP_OK || len != sizeof(reply_queue_t)) {
        memset(rq, 0, sizeof(reply_queue_t));
        return false;
    }

    if (!rq->valid) {
        memset(rq, 0, sizeof(reply_queue_t));
        return false;
    }

    ESP_LOGI(TAG, "RQ[%d] loaded from NVS (rcv_id_len=%d)", slot, rq->rcv_id_len);
    return true;
}

int reply_queues_load_all(void)
{
    if (!reply_queue_db) {
        ESP_LOGE(TAG, "Cannot load: DB not initialized");
        return 0;
    }

    int loaded = 0;
    for (int i = 0; i < MAX_CONTACTS; i++) {
        if (reply_queue_load(i)) {
            loaded++;
        }
    }

    ESP_LOGI(TAG, "Loaded %d reply queues from NVS", loaded);
    return loaded;
}

// ============== Queue Creation (NEW command on main SSL) ==============

/* NEW (with link data if link is set), IDS. Buffers of the link variant are
 * about 16 KB each: PSRAM. */
static int rq_create(smp_tls_t *ssl, uint8_t *block,
                     const uint8_t *session_id, uint16_t version, int slot,
                     bool want_snd_secure, bool *snd_secure_out,
                     reply_queue_link_t *link)
{
    if (snd_secure_out) *snd_secure_out = false;
    if (!reply_queue_db || slot < 0 || slot >= MAX_CONTACTS) {
        ESP_LOGE(TAG, "RQ create: invalid params (slot=%d)", slot);
        return -1;
    }
    if (link && (!want_snd_secure || !home_relay.host[0])) return -1;

    reply_queue_t *rq = &reply_queue_db->queues[slot];
    memset(rq, 0, sizeof(reply_queue_t));

    ESP_LOGI(TAG, "");
    const char *with_data = link ? " (with link data)" : "";
    ESP_LOGI(TAG, "=== RQ[%d] Creating reply queue on main SSL%s ===", slot, with_data);

    // --- Generate keypairs ---

    // Ed25519 auth keypair
    crypto_sign_keypair(rq->rcv_auth_public, rq->rcv_auth_private);

    // X25519 DH keypair (for server-level encryption)
    crypto_box_keypair(rq->rcv_dh_public, rq->rcv_dh_private);

    // X25519 E2E keypair (separate, for per-queue E2E encryption)
    crypto_box_keypair(rq->e2e_public, rq->e2e_private);

    ESP_LOGI(TAG, "RQ[%d] keypairs generated (auth+DH+E2E)", slot);

    uint8_t corr[SMP_CORR_ID_LEN];
    if (sg_entropy_fill(corr, sizeof(corr)) != SG_ENTROPY_OK) {
        /* before the buffers below exist: only the new keys to wipe */
        ESP_LOGE(TAG, "RQ[%d] no random bytes: NEW aborted", slot);
        sodium_memzero(rq, sizeof(*rq));
        return -2;
    }

    /* Link data: the relay takes the sender id we derive from the corrId,
     * so the fixed data can name the queue before it exists. */
    const size_t cap = link ? SMP_BLOCK_SIZE : 256;
    uint8_t *enc_fixed = NULL, *enc_user = NULL, *work = NULL;
    uint8_t *trans_body = NULL, *to_sign = NULL, *transmission = NULL;
    uint8_t want_snd_id[24];
    int ret = -2;

    trans_body = heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    to_sign = heap_caps_malloc(1 + 32 + cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    transmission = heap_caps_malloc(1 + crypto_sign_BYTES + cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!trans_body || !to_sign || !transmission) goto out;

    smp_new_link_t nl;
    if (link) {
        enc_fixed = heap_caps_malloc(SL_ENC_FIXED_LEN, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        enc_user = heap_caps_malloc(SL_ENC_USER_LEN, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        work = heap_caps_malloc(SL_USER_PAD_LEN, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!enc_fixed || !enc_user || !work) goto out;

        sl_sender_id(corr, sizeof(corr), want_snd_id);
        uint8_t root_pub[32], root_sec[64];
        crypto_sign_keypair(root_pub, root_sec);
        sl_own_inv_t in = {
            .host = home_relay.host, .port = home_relay.port, .key_hash = home_relay.key_hash,
            .snd_id = want_snd_id, .snd_id_len = sizeof(want_snd_id),
            .dh_public = rq->e2e_public,
            .e2e_key1 = link->e2e_key1, .e2e_key2 = link->e2e_key2,
            .root_public = root_pub, .root_secret = root_sec,
            .user_data = link->user_data, .user_data_len = link->user_data_len,
        };
        sl_err_t e = sl_encode_invitation(&in, link->link_key, enc_fixed, enc_user,
                                          work, SL_USER_PAD_LEN);
        /* the root key signs the link data once: it is not kept (no LSET) */
        sodium_memzero(root_sec, sizeof(root_sec));
        if (e != SL_OK) {
            ESP_LOGE(TAG, "RQ[%d] link data not built: %s", slot, sl_err_str(e));
            goto out;
        }
        nl.snd_id = want_snd_id;
        nl.snd_id_len = sizeof(want_snd_id);
        nl.enc_fixed = enc_fixed;
        nl.enc_fixed_len = SL_ENC_FIXED_LEN;
        nl.enc_user = enc_user;
        nl.enc_user_len = SL_ENC_USER_LEN;
    }

    // --- NEW at the negotiated version (smp_cmd.c) ---
    // The queue is created sender-securable (mode M): the
    // peer then secures it itself with SKEY and no KEY is needed here.
    int trans_body_len = smp_cmd_new_body_link(trans_body, cap, corr,
                                               rq->rcv_auth_public, rq->rcv_dh_public,
                                               version, want_snd_secure, link ? &nl : NULL);
    if (trans_body_len < 0) {
        ESP_LOGE(TAG, "RQ[%d] NEW body does not fit", slot);
        goto out;
    }

    ESP_LOGI(TAG, "RQ[%d] NEW body: %d bytes (SMP v%u, %s)", slot, trans_body_len,
             version, want_snd_secure ? "mode M" : "no mode");

    // --- Sign [32][sessionId][body]; transmission [64][sig][body] ---
    int sign_len = smp_cmd_authorized(to_sign, 1 + 32 + cap, session_id,
                                      trans_body, (size_t)trans_body_len);
    if (sign_len < 0) {
        ESP_LOGE(TAG, "RQ[%d] NEW transmission does not fit", slot);
        goto out;
    }
    uint8_t signature[crypto_sign_BYTES];
    crypto_sign_detached(signature, NULL, to_sign, (unsigned long long)sign_len,
                         rq->rcv_auth_private);

    int tpos = smp_cmd_transmission(transmission, 1 + crypto_sign_BYTES + cap,
                                    signature, crypto_sign_BYTES,
                                    trans_body, (size_t)trans_body_len);
    if (tpos < 0) {
        ESP_LOGE(TAG, "RQ[%d] NEW transmission does not fit", slot);
        goto out;
    }

    // --- Send via smp_write_command_block (NOT direct ssl_write!) ---
    ESP_LOGI(TAG, "RQ[%d] Sending NEW command...", slot);
    if (smp_write_command_block(ssl, block, transmission, tpos) != 0) {
        ESP_LOGE(TAG, "RQ[%d] NEW send failed", slot);
        goto out;
    }
    ESP_LOGI(TAG, "RQ[%d] NEW sent (%d bytes)", slot, tpos);

    // --- Read IDS response via smp_read_block (NOT direct ssl_read!) ---
    int content_len = smp_read_block(ssl, block, 15000);
    if (content_len < 0) {
        ESP_LOGE(TAG, "RQ[%d] IDS read failed: %d", slot, content_len);
        ret = -3;
        goto out;
    }

    // --- Parse IDS: bounded, at the negotiated version ---
    const uint8_t *cmd;
    int cmd_len;
    smp_ids_t ids;
    ret = -4;
    if (smp_response_command(block + 2, content_len, &cmd, &cmd_len) != 0) {
        ESP_LOGE(TAG, "RQ[%d] malformed response to NEW (%d bytes)", slot, content_len);
        goto out;
    }
    if (cmd_len >= 3 && memcmp(cmd, "ERR", 3) == 0) {
        ESP_LOGE(TAG, "RQ[%d] Server error: %.*s", slot, cmd_len < 30 ? cmd_len : 30, cmd);
        goto out;
    }
    if (smp_cmd_parse_ids(cmd, cmd_len, version, &ids) != 0) {
        ESP_LOGE(TAG, "RQ[%d] IDS not found or malformed (%d bytes)", slot, cmd_len);
        goto out;
    }
    if (link) {
        /* the link names the queue by the sender id we derived and by the
         * link id the relay returns */
        if (!ids.snd_secure || !ids.has_link_id || ids.link_id_len != SL_LINK_ID_LEN ||
            ids.snd_id_len != sizeof(want_snd_id) ||
            memcmp(ids.snd_id, want_snd_id, sizeof(want_snd_id)) != 0) {
            ESP_LOGE(TAG, "RQ[%d] relay did not take the link data", slot);
            goto out;
        }
        memcpy(link->link_id, ids.link_id, SL_LINK_ID_LEN);
    }
    memcpy(rq->rcv_id, ids.rcv_id, ids.rcv_id_len);
    rq->rcv_id_len = ids.rcv_id_len;
    memcpy(rq->snd_id, ids.snd_id, ids.snd_id_len);
    rq->snd_id_len = ids.snd_id_len;
    memcpy(rq->srv_dh_public, ids.srv_dh_public, 32);
    if (snd_secure_out) *snd_secure_out = ids.snd_secure;
    if (want_snd_secure && !ids.snd_secure) {
        ESP_LOGW(TAG, "RQ[%d] relay did not make the queue sender-securable", slot);
    }

    // --- Compute shared secret (rcv_dh_private * srv_dh_public) ---
    if (crypto_box_beforenm(rq->shared_secret, rq->srv_dh_public, rq->rcv_dh_private) != 0) {
        ESP_LOGE(TAG, "RQ[%d] DH shared secret computation failed", slot);
        ret = -7;
        goto out;
    }

    rq->valid = true;

    ESP_LOGI(TAG, "RQ[%d] created: rcv_id (%d) %02x%02x%02x%02x..., snd_id (%d) %02x%02x%02x%02x...",
             slot, rq->rcv_id_len, rq->rcv_id[0], rq->rcv_id[1], rq->rcv_id[2], rq->rcv_id[3],
             rq->snd_id_len, rq->snd_id[0], rq->snd_id[1], rq->snd_id[2], rq->snd_id[3]);

    // --- NVS persist deferred (network_task runs on PSRAM stack, ---
    // --- NVS/SPI flash disables cache = crash if stack in PSRAM) ---
    // Data is valid in PSRAM. Save from internal-SRAM task later.
    ESP_LOGI(TAG, "RQ[%d] NVS save deferred (PSRAM stack)", slot);
    ret = 0;

out:
    if (ret != 0) sodium_memzero(rq, sizeof(*rq));
    if (work) {
        sodium_memzero(work, SL_USER_PAD_LEN);
        heap_caps_free(work);
    }
    if (enc_fixed) heap_caps_free(enc_fixed);
    if (enc_user) heap_caps_free(enc_user);
    if (trans_body) heap_caps_free(trans_body);
    if (to_sign) heap_caps_free(to_sign);
    if (transmission) heap_caps_free(transmission);
    return ret;
}

int reply_queue_create(smp_tls_t *ssl, uint8_t *block,
                       const uint8_t *session_id, uint16_t version, int slot,
                       bool want_snd_secure, bool *snd_secure_out)
{
    return rq_create(ssl, block, session_id, version, slot, want_snd_secure,
                     snd_secure_out, NULL);
}

int reply_queue_create_link(smp_tls_t *ssl, uint8_t *block,
                            const uint8_t *session_id, uint16_t version, int slot,
                            reply_queue_link_t *link)
{
    bool snd_secure = false;
    if (!link) return -1;
    int r = rq_create(ssl, block, session_id, version, slot, true, &snd_secure, link);
    return (r == 0 && !snd_secure) ? -4 : r;
}

// ============== SMPQueueInfo Encoding ==============

int reply_queue_encode_info(int slot, uint8_t *buf, int max_len, bool sender_can_secure)
{
    reply_queue_t *rq = reply_queue_get(slot);
    if (!rq || !rq->valid) {
        ESP_LOGE(TAG, "RQ[%d] encode_info: invalid", slot);
        return -1;
    }

    // Server info of the home relay (all our queues are there)
    if (!home_relay.host[0]) {
        ESP_LOGE(TAG, "RQ[%d] encode_info: no home relay", slot);
        return -2;
    }

    // SMPQueueInfo, client version 4 (smp_cmd.c): server, per-contact
    // senderId, E2E public key; queue mode 'M' if sender-securable.
    if (max_len <= 0) return -3;
    int p = smp_cmd_queue_info(buf, (size_t)max_len, home_relay.host,
                               home_relay.port, home_relay.key_hash,
                               rq->snd_id, rq->snd_id_len, rq->e2e_public,
                               sender_can_secure);
    if (p < 0) return -3;

    ESP_LOGI(TAG, "RQ[%d] encode_info: %d bytes (snd_id_len=%d, mode %s)",
             slot, p, rq->snd_id_len, sender_can_secure ? "M, sender secures" : "recipient secures");
    return p;
}
