/**
 * SimpleGo - smp_peer.c
 * Peer server connection and AgentConfirmation implementation
 *
 * Copyright (c) 2025-2026 Sascha Dämgen, IT and More Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "smp_peer.h"
#include "smp_types.h"
#include "smp_network.h"
#include "smp_crypto.h"
#include <string.h>
#include <unistd.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_heap_caps.h"
#include "mbedtls/sha256.h"
#include "sodium.h"
#include "smp_x448.h"      // NEU: X448 E2E Ratchet
#include "smp_ratchet.h"   // NEU
#include "smp_queue.h"     // NEU: Für unsere Queue
#include "reply_queue.h"   // per-contact reply queues
#include "smp_handshake.h"
#include "smp_storage.h"   // NVS persistence
#include "smp_contacts.h"  // contact index resolution
#include "smp_tasks.h"    // Session 47: smp_notify_ui_status for connect progress
#include "smp_servers.h"  // keyHash of known relays
#include "smp_cmd.h"      // SKEY, SEND head, signed transmission
#include "smp_contact_hs.h" // is our reply queue sender-securable

// Phone 02a (D.4): e2e_params holds two X448 private keys
static void e2e_params_free(e2e_params_t *p) {
    if (p) {
        sodium_memzero(p, sizeof(*p));
        free(p);
    }
}

static const char *TAG = "SMP_PEER";

// ============== Global Definitions ==============

peer_queue_t pending_peer = {0};
peer_connection_t peer_conn = {0};
bool pending_peer_snd_secure = false;

// ============== Peer Connection State ==============

static struct {
    smp_session_t s;
    bool connected;
    char last_host[64];          // relay of the active contact, for reconnect
    int last_port;
    uint8_t last_key_hash[32];   // its keyHash; all zero means unknown
    uint8_t conn_key_hash[32];   // keyHash the open connection was verified with
} peer_state = {0};

// ============== Peer Connection ==============

/* Remember the relay of the active contact for reconnects. A contact stored
 * before keyHash pinning has no keyHash: then the server list is asked. */
static void peer_set_target(const char *host, int port, const uint8_t key_hash[32]) {
    strncpy(peer_state.last_host, host, sizeof(peer_state.last_host) - 1);
    peer_state.last_host[sizeof(peer_state.last_host) - 1] = '\0';
    peer_state.last_port = port;
    if (key_hash && !sodium_is_zero(key_hash, 32)) {
        memcpy(peer_state.last_key_hash, key_hash, 32);
    } else {
        smp_server_t *srv = smp_servers_find_by_host(host);
        if (srv) {
            memcpy(peer_state.last_key_hash, srv->key_hash, 32);
        } else {
            sodium_memzero(peer_state.last_key_hash, 32);
        }
    }
}

bool peer_connect(const char *host, int port, const uint8_t key_hash[32]) {
    ESP_LOGI(TAG, "");
    ESP_LOGI(TAG, "[CONN] CONNECTING TO PEER SERVER...");
    ESP_LOGI(TAG, "   Host: %s:%d", host, port);

    if (peer_state.connected) {
        peer_disconnect();
    }
    peer_set_target(host, port, key_hash);

    /* No keyHash, no connection (smp_server_connect refuses it too). */
    if (sodium_is_zero(peer_state.last_key_hash, 32)) {
        ESP_LOGE(TAG, "   [FAIL] No key hash known for %s: not connecting", host);
        smp_notify_ui_status(smp_conn_ui_text(SMP_CONN_ERR_NO_KEYHASH));
        return false;
    }

    uint8_t *block = heap_caps_malloc(SMP_BLOCK_SIZE, MALLOC_CAP_8BIT);
    if (!block) {
        ESP_LOGE(TAG, "   [FAIL] Block alloc failed");
        return false;
    }
    int rc = smp_server_connect(host, port, peer_state.last_key_hash, block, &peer_state.s);
    free(block);
    if (rc != SMP_CONN_OK) {
        ESP_LOGE(TAG, "   [FAIL] %s", smp_conn_strerror(rc));
        smp_notify_ui_status(smp_conn_ui_text(rc));
        return false;
    }

    memcpy(peer_state.conn_key_hash, peer_state.last_key_hash, 32);
    peer_state.connected = true;
    peer_conn.connected = true;
    memcpy(peer_conn.session_id, peer_state.s.session_id, 32);
    return true;
}

/* Reconnect to the relay of the active contact. */
static bool peer_reconnect(void) {
    if (peer_state.last_host[0] == '\0' || peer_state.last_port == 0) {
        ESP_LOGE(TAG, "   [FAIL] No relay known for reconnect");
        return false;
    }
    return peer_connect(peer_state.last_host, peer_state.last_port,
                        peer_state.last_key_hash);
}

void peer_disconnect(void) {
    if (peer_state.connected || peer_state.s.tls) {
        smp_server_disconnect(&peer_state.s);
        peer_state.connected = false;
        peer_conn.connected = false;
        sodium_memzero(peer_conn.session_id, sizeof(peer_conn.session_id));
        ESP_LOGI(TAG, "   [DISC] Peer connection closed");
    }
}

// ============== Per-Contact Peer State ==============

/**
 * Prepare peer_state and pending_peer for a specific contact.
 * Loads the correct peer_XX from NVS, sets ratchet/handshake active index,
 * and disconnects if currently connected to a different server.
 * 
 * This is the KEY FIX for multi-contact: without this, all send functions
 * use whatever pending_peer was last set (always the last contact's data).
 */
static bool peer_prepare_for_contact(contact_t *contact) {
    // Resolve contact index from pointer
    int contact_idx = -1;
    if (contact >= &contacts_db.contacts[0] &&
        contact < &contacts_db.contacts[MAX_CONTACTS]) {
        contact_idx = (int)(contact - &contacts_db.contacts[0]);
    }
    if (contact_idx < 0 || !contacts_db.contacts[contact_idx].active) {
        ESP_LOGE(TAG, "peer_prepare_for_contact: invalid contact!");
        return false;
    }

    // Save old host for comparison
    char old_host[64];
    int old_port = pending_peer.port;
    strncpy(old_host, pending_peer.host, sizeof(old_host) - 1);
    old_host[63] = '\0';

    // Load this contact's peer state from NVS
    if (!peer_load_state(contact_idx)) {
        ESP_LOGE(TAG, "peer_prepare_for_contact: peer_%02x not found!", contact_idx);
        return false;
    }

    // Set active ratchet + handshake for this contact
    ratchet_set_active(contact_idx);
    handshake_set_active(contact_idx);

    // If connected to a DIFFERENT server, or verified with another keyHash
    // than this contact's, disconnect first
    if (peer_state.connected &&
        (strcmp(old_host, pending_peer.host) != 0 || old_port != pending_peer.port ||
         sodium_memcmp(peer_state.conn_key_hash, peer_state.last_key_hash, 32) != 0)) {
        ESP_LOGW(TAG, "peer_prepare: server changed %s:%d -> %s:%d, disconnecting",
                 old_host, old_port, pending_peer.host, pending_peer.port);
        peer_disconnect();
    }

    ESP_LOGI(TAG, "peer_prepare: contact [%d] -> %s:%d, queue %02x%02x%02x%02x...",
             contact_idx, pending_peer.host, pending_peer.port,
             pending_peer.queue_id[0], pending_peer.queue_id[1],
             pending_peer.queue_id[2], pending_peer.queue_id[3]);
    return true;
}

// ============== AgentConfirmation ==============

/* Fast handshake, sending side: secure the peer's queue with our sender
 * key (SKEY, SMP 9+). The command is signed with that same key. Returns
 * true on OK. The relay accepts SKEY again with the same key, so a retry
 * after a reset is harmless. */
static bool peer_send_skey(uint8_t *block, const uint8_t *snd_id, uint8_t snd_id_len,
                           const uint8_t sender_pub[32], const uint8_t sender_priv[64])
{
    uint8_t corr[SMP_CORR_ID_LEN];
    esp_fill_random(corr, sizeof(corr));

    uint8_t body[128];
    int body_len = smp_cmd_skey_body(body, sizeof(body), corr, snd_id, snd_id_len, sender_pub);
    uint8_t to_sign[1 + 32 + 128];
    int sign_len = body_len < 0 ? -1 :
        smp_cmd_authorized(to_sign, sizeof(to_sign), peer_state.s.session_id,
                           body, (size_t)body_len);
    if (sign_len < 0) return false;

    uint8_t sig[crypto_sign_BYTES];
    crypto_sign_detached(sig, NULL, to_sign, (unsigned long long)sign_len, sender_priv);

    uint8_t trans[1 + crypto_sign_BYTES + 128];
    int tlen = smp_cmd_transmission(trans, sizeof(trans), sig, crypto_sign_BYTES,
                                    body, (size_t)body_len);
    if (tlen < 0) return false;

    if (smp_write_command_block(peer_state.s.tls, block, trans, tlen) != 0) {
        ESP_LOGE(TAG, "   [FAIL] SKEY send failed");
        return false;
    }
    int content_len = smp_read_block(peer_state.s.tls, block, 10000);
    const uint8_t *cmd;
    int cmd_len;
    if (content_len < 0 || smp_response_command(block + 2, content_len, &cmd, &cmd_len) != 0) {
        ESP_LOGW(TAG, "   [WARN] SKEY: no answer");
        return false;
    }
    if (cmd_len == 2 && cmd[0] == 'O' && cmd[1] == 'K') return true;
    ESP_LOGW(TAG, "   [WARN] SKEY refused: %.*s", cmd_len < 30 ? cmd_len : 30, cmd);  // public error code
    return false;
}

bool send_agent_confirmation(contact_t *contact, int contact_idx, bool *fast_out) {
    if (fast_out) *fast_out = false;
    if (!peer_state.connected || !pending_peer.valid || !pending_peer.has_dh) {
        ESP_LOGE(TAG, "[FAIL] Cannot send CONF: not ready");
        return false;
    }

    ESP_LOGI(TAG, "");
    ESP_LOGI(TAG, "+----------------------------------------+");
    ESP_LOGI(TAG, "|  [SEND] SENDING AGENT CONFIRMATION (v0.1.14 Format)              |");
    ESP_LOGI(TAG, "+----------------------------------------+");
    ESP_LOGI(TAG, "   To queue: %02x%02x%02x%02x... (%d bytes)",
             pending_peer.queue_id[0], pending_peer.queue_id[1],
             pending_peer.queue_id[2], pending_peer.queue_id[3],
             pending_peer.queue_id_len);

    uint8_t *block = heap_caps_malloc(SMP_BLOCK_SIZE, MALLOC_CAP_8BIT);
    if (!block) return false;

    // Fast handshake (SMP 9+): if the peer's queue is sender-securable, we
    // secure it ourselves with SKEY before the confirmation (see below).
    // Otherwise the confirmation carries our key and the peer uses KEY.

    // ========== Build connInfo (ChatMessage JSON) ==========
    char display_name[32];
    storage_get_display_name(display_name, sizeof(display_name));

    char conn_info_buf[256];
    snprintf(conn_info_buf, sizeof(conn_info_buf),
        "{\"v\":\"1-16\",\"event\":\"x.info\",\"params\":{\"profile\":{\"displayName\":\"%s\",\"fullName\":\"\"}}}",
        display_name);
    const char *conn_info_json = conn_info_buf;    int json_len = (int)strlen(conn_info_json);

    ESP_LOGI(TAG, "   [INFO] ConnInfo JSON (%d bytes)", json_len);

    // ========== Build AgentConnInfoReply ==========
    // Format: 'D' + smpQueues (NonEmpty SMPQueueInfo) + connInfo (Tail)
    if (!our_queue.valid) {
        ESP_LOGE(TAG, "[FAIL] Our queue not created! Call queue_create() first!");
        free(block);
        return false;
    }

    uint8_t agent_conn_info[512];
    int aci_len = 0;

    // Tag = 'D' for AgentConnInfoReply (joining party sends this)
    agent_conn_info[aci_len++] = 'D';

    // smpQueues = NonEmpty list with 1 element
    agent_conn_info[aci_len++] = 0x01;  // 1 queue in list

    int queue_info_len = -1;

    // Use explicit contact_idx from caller, NOT pointer arithmetic!
    int peer_contact_idx = contact_idx;
    if (peer_contact_idx < 0 || peer_contact_idx >= MAX_CONTACTS ||
        !contacts_db.contacts[peer_contact_idx].active) {
        ESP_LOGE(TAG, "[FAIL] Invalid contact_idx %d, falling back to 0", contact_idx);
        peer_contact_idx = 0;
    }
    ESP_LOGI(TAG, "peer_contact_idx = %d (EXPLICIT from caller)", peer_contact_idx);

    if (peer_contact_idx >= 0) {
        reply_queue_t *rq = reply_queue_get(peer_contact_idx);
        if (rq && rq->valid) {
            queue_info_len = reply_queue_encode_info(peer_contact_idx,
                &agent_conn_info[aci_len], sizeof(agent_conn_info) - (size_t)aci_len,
                (contact_hs_flags(peer_contact_idx) & CONTACT_HS_RQ_SND_SECURE) != 0);
            ESP_LOGI(TAG, "Using per-contact reply queue RQ[%d]", peer_contact_idx);
        } else if (peer_contact_idx > 0) {
            // NEVER use our_queue for non-zero contacts - it sends WRONG queue info!
            ESP_LOGE(TAG, "RQ[%d] NOT VALID and slot > 0 - cannot send confirmation!", peer_contact_idx);
            ESP_LOGE(TAG, "   This means reply_queue_create() data was lost.");
            ESP_LOGE(TAG, "   Check if subscribe_all_contacts() overwrites PSRAM via reply_queue_load()");
            free(block);
            return false;
        }
    }

    // Fallback to legacy global our_queue (ONLY for Contact 0 / legacy mode)
    if (queue_info_len < 0) {
        queue_info_len = queue_encode_info(&agent_conn_info[aci_len],
            sizeof(agent_conn_info) - (size_t)aci_len);
        ESP_LOGW(TAG, "Fallback to legacy our_queue for CONFIRMATION (contact 0)");
    }
    if (queue_info_len < 0) {
        ESP_LOGE(TAG, "[FAIL] Failed to encode queue info!");
        free(block);
        return false;
    }
    aci_len += queue_info_len;
    // connInfo = JSON tail (no extra length prefix here)
        memcpy(&agent_conn_info[aci_len], conn_info_json, (size_t)json_len);
        aci_len += json_len;

        ESP_LOGI(TAG, "   [PKG] AgentConnInfoReply: %d bytes (tag='D' + queue + JSON)", aci_len);

    // ========== Generate E2E Ratchet Parameters ==========
    e2e_params_t *e2e_params = (e2e_params_t *)heap_caps_malloc(sizeof(e2e_params_t), MALLOC_CAP_8BIT);
    if (!e2e_params) {
        ESP_LOGE(TAG, "[FAIL] Failed to allocate e2e_params!");
        free(block);
        return false;
    }

    if (!e2e_generate_params(e2e_params)) {
        ESP_LOGE(TAG, "[FAIL] Failed to generate E2E params!");
        e2e_params_free(e2e_params);
        free(block);
        return false;
    }

    // Encode E2E params (SndE2ERatchetParams format)
    uint8_t e2e_encoded[1800];
    int e2e_len = e2e_encode_params(e2e_params, e2e_encoded);
    ESP_LOGI(TAG, "   [LOCK] E2E params: %d bytes", e2e_len);

    // ========== X3DH + Ratchet Encryption ==========
    // Set active ratchet/handshake slot BEFORE X3DH
    // Without this, Contact 2's ratchet overwrites Contact 1's rat_00!
    if (peer_contact_idx >= 0) {
        ratchet_set_active((uint8_t)peer_contact_idx);
        handshake_set_active((uint8_t)peer_contact_idx);
        ESP_LOGI(TAG, "[SYNC] Set active ratchet+handshake to slot [%d]", peer_contact_idx);
    }

    if (!pending_peer.has_e2e) {
        ESP_LOGE(TAG, "[FAIL] No E2E keys from peer!");
        e2e_params_free(e2e_params);
        free(block);
        return false;
    }

    // X3DH sender
    smp_notify_ui_status("X3DH key agreement...");
    if (!ratchet_x3dh_sender(pending_peer.e2e_key1, pending_peer.e2e_key2, &e2e_params->key1, &e2e_params->key2)) {
        ESP_LOGE(TAG, "[FAIL] X3DH failed!");
        e2e_params_free(e2e_params);
        free(block);
        return false;
    }

    // Ratchet init (global state)
    if (!ratchet_init_sender(pending_peer.e2e_key2, &e2e_params->key2)) {
        ESP_LOGE(TAG, "[FAIL] Ratchet init failed!");
        e2e_params_free(e2e_params);
        free(block);
        return false;
    }

    // Encrypt AgentConnInfo with ratchet
    #define ENC_CONN_INFO_SIZE (1 + 123 + 16 + 14832 + 100)  // ~15072 bytes
    uint8_t *enc_conn_info = malloc(ENC_CONN_INFO_SIZE);
    if (!enc_conn_info) {
        ESP_LOGE(TAG, "[FAIL] Failed to allocate enc_conn_info!");
        e2e_params_free(e2e_params);
        free(block);
        return false;
    }
    size_t enc_conn_info_len = 0;

    if (ratchet_encrypt(agent_conn_info, (size_t)aci_len, enc_conn_info, &enc_conn_info_len, 14832) != 0) {
        ESP_LOGE(TAG, "[FAIL] Ratchet encrypt failed!");
        free(enc_conn_info);
        e2e_params_free(e2e_params);
        free(block);
        return false;
    }

    // BUG #19 FIX: Removed debug self-decrypt test that was here.
    // ratchet_decrypt() has side effects (DH ratchet step) that corrupted
    // header_key_recv, root_key, chain_key_recv, and dh_peer when called
    // on our own message. The DH key in our header (dh_self) differs from
    // dh_peer, triggering a spurious ratchet step that overwrote the keys
    // needed to decrypt incoming messages from the peer.

    ESP_LOGI(TAG, "   [SEC] encConnInfo encrypted: %d bytes", (int)enc_conn_info_len);
    smp_notify_ui_status("Sending confirmation...");

    // ========== Build AgentConfirmation ==========
    uint8_t *agent_msg = malloc(20000);
    if (!agent_msg) {
        ESP_LOGE(TAG, "[FAIL] Failed to allocate agent_msg!");
        free(enc_conn_info);
        e2e_params_free(e2e_params);
        free(block);
        return false;
}
    int amp = 0;

    // agentVersion = 7 (2 bytes Big Endian)
    agent_msg[amp++] = 0x00;
    agent_msg[amp++] = 0x07;

    // Type = 'C' (Confirmation)
    agent_msg[amp++] = 'C';

    // Maybe tag for E2E params: ASCII '1' or '0'
    agent_msg[amp++] = '1';

    // E2E params first
    memcpy(&agent_msg[amp], e2e_encoded, (size_t)e2e_len);
    amp += e2e_len;

    // encConnInfo after params (Tail = no length prefix!)
    memcpy(&agent_msg[amp], enc_conn_info, enc_conn_info_len);
    amp += (int)enc_conn_info_len;

    ESP_LOGI(TAG, "    [MSG] AgentConfirmation: %d bytes", amp);

    // ========== Build ClientMessage Plaintext ==========
    // PrivHeader for Confirmation = 'K' + Length + Ed25519 SPKI
    uint8_t *plaintext = malloc(20000);
    if (!plaintext) {
        ESP_LOGE(TAG, "[FAIL] Failed to allocate plaintext!");
        free(agent_msg);
        free(enc_conn_info);
        e2e_params_free(e2e_params);
        free(block);
        return false;
    }
    int pp = 0;

    // Resolve per-contact auth key for PrivHeader + SEND signing
    uint8_t *sender_auth_public = our_queue.rcv_auth_public;
    uint8_t *sender_auth_private = our_queue.rcv_auth_private;
    if (peer_contact_idx >= 0) {
        reply_queue_t *rq_auth = reply_queue_get(peer_contact_idx);
        if (rq_auth && rq_auth->valid) {
            /* Session 50: After rotation, use old auth keys for peer-send */
            sender_auth_public = rq_auth->has_peer_auth
                               ? rq_auth->peer_auth_public : rq_auth->rcv_auth_public;
            sender_auth_private = rq_auth->has_peer_auth
                                ? rq_auth->peer_auth_private : rq_auth->rcv_auth_private;
            ESP_LOGI(TAG, "   Using RQ[%d] auth key for PrivHeader%s",
                     peer_contact_idx, rq_auth->has_peer_auth ? " (peer backup)" : "");
        }
    }

    // Fast handshake: the peer's queue is sender-securable (q=m / k=s)
    // and the relay speaks SMP 9+. On any SKEY failure we fall back to the
    // standard confirmation, which still works on such a queue.
    bool fast = false;
    if (pending_peer_snd_secure) {
        if (peer_state.s.version >= SMP_VERSION_SND_SECURE) {
            ESP_LOGI(TAG, "   [FAST] Peer queue is sender-securable: SKEY (SMP v%u)",
                     peer_state.s.version);
            fast = peer_send_skey(block, pending_peer.queue_id, (uint8_t)pending_peer.queue_id_len,
                                  sender_auth_public, sender_auth_private);
            ESP_LOGI(TAG, "   [FAST] %s", fast ? "SKEY accepted, fast handshake"
                                              : "SKEY failed, standard handshake");
        } else {
            ESP_LOGI(TAG, "   Peer relay speaks SMP v%u: standard handshake", peer_state.s.version);
        }
    }

    // PrivHeader: 'K' + our sender key (PHConfirmation, the peer secures
    // its queue with KEY), or '_' (PHEmpty, we already secured it)
    int ph_len = smp_cmd_priv_header(&plaintext[pp], 20000 - (size_t)pp,
                                     fast ? NULL : sender_auth_public);
    if (ph_len < 0) {
        free(plaintext);
        free(agent_msg);
        free(enc_conn_info);
        e2e_params_free(e2e_params);
        free(block);
        return false;
    }
    pp += ph_len;

    // AgentMsgEnvelope (AgentConfirmation)
    memcpy(&plaintext[pp], agent_msg, (size_t)amp);
    pp += amp;
    free(agent_msg);        // these three were never freed (about 55 KB per call)
    free(enc_conn_info);

    ESP_LOGI(TAG, "   [NOTE] ClientMessage plaintext: %d bytes (PrivHeader + AgentMsg)", pp);

    // ========== Encrypt with Peer's DH Key (crypto_box) ==========
    uint8_t nonce[24];
    esp_fill_random(nonce, 24);

    // Build PADDED plaintext with SimpleX padding scheme
    // e2eEncConfirmationLength = 15904 bytes
    #define E2E_ENC_CONFIRMATION_LENGTH 15904
    
    uint8_t *padded = (pp <= E2E_ENC_CONFIRMATION_LENGTH - 2)
                    ? malloc(E2E_ENC_CONFIRMATION_LENGTH) : NULL;
    if (!padded) {
        ESP_LOGE(TAG, "   [FAIL] Failed to allocate padding buffer!");
        sodium_memzero(plaintext, (size_t)pp);
        free(plaintext);
        e2e_params_free(e2e_params);
        free(block);
        return false;
    }
    
    // 2-Byte Length Prefix (Big Endian) - message length
    uint16_t msg_len = pp;  // pp = plaintext length
    padded[0] = (msg_len >> 8) & 0xFF;  // High byte
    padded[1] = msg_len & 0xFF;         // Low byte
    
    // Copy actual plaintext
    memcpy(&padded[2], plaintext, pp);
    sodium_memzero(plaintext, (size_t)pp);
    free(plaintext);
    
    // Fill rest with '#' (0x23)
    int pad_start = 2 + pp;
    memset(&padded[pad_start], '#', E2E_ENC_CONFIRMATION_LENGTH - pad_start);
    
    int padded_len = E2E_ENC_CONFIRMATION_LENGTH;

// crypto_box with PADDED plaintext
    uint8_t *encrypted = malloc(24 + E2E_ENC_CONFIRMATION_LENGTH + crypto_box_MACBYTES);
    if (!encrypted) {
        ESP_LOGE(TAG, "   [FAIL] Failed to allocate encrypted buffer!");
        free(padded);
        e2e_params_free(e2e_params);
        free(block);
        return false;
    }
    memcpy(encrypted, nonce, 24);
    if (crypto_box_easy(&encrypted[24], padded, (unsigned long long)padded_len, nonce,
                        pending_peer.dh_public, contact->rcv_dh_secret) != 0) {
        ESP_LOGE(TAG, "   [FAIL] Encryption failed!");
        free(padded);
        free(encrypted);
        e2e_params_free(e2e_params);
        free(block);
        return false;
    }
    
    free(padded);  // free after successful encryption

    // IMPORTANT: encrypted_len must use padded_len!
    int encrypted_len = 24 + padded_len + crypto_box_MACBYTES;
    ESP_LOGI(TAG, "   [LOCK] Encrypted: %d bytes (nonce + ciphertext + MAC)", encrypted_len);

    // ========== Wrap in SMP ClientMsgEnvelope ==========
    // PubHeader = [Version (2B BE)][Maybe '1'][len=44][X25519 SPKI]
    // Body = [nonce+ciphertext+mac]
    uint8_t *client_msg = malloc(24 + E2E_ENC_CONFIRMATION_LENGTH + crypto_box_MACBYTES + 100);
    if (!client_msg) {
        ESP_LOGE(TAG, "   [FAIL] Failed to allocate client_msg buffer!");
        free(encrypted);
        e2e_params_free(e2e_params);
        free(block);
        return false;
    }
    int cmp = 0;

    // SMP client version 4
    client_msg[cmp++] = 0x00;
    client_msg[cmp++] = 0x04;

    // Maybe tag: ASCII '1'
    client_msg[cmp++] = '1';

    // LENGTH PREFIX for 44-byte X25519 SPKI - FIX
    client_msg[cmp++] = 44;  // 0x2C

    // X25519 DH public key SPKI
    memcpy(&client_msg[cmp], X25519_SPKI_HEADER, 12);
    cmp += 12;
    memcpy(&client_msg[cmp], contact->rcv_dh_public, 32);
    cmp += 32;

    // Encrypted body
    // Nonce (24 bytes) sent separately, not part of encrypted body
    memcpy(&client_msg[cmp], nonce, 24);
    cmp += 24;

    // Ciphertext + MAC (without the first 24 nonce bytes)
    memcpy(&client_msg[cmp], &encrypted[24], (size_t)(encrypted_len - 24));
    cmp += (encrypted_len - 24);

    ESP_LOGI(TAG, "   [PKG] Client message: %d bytes (PubHeader + encrypted)", cmp);

    #define SEND_BUFFER_SIZE (E2E_ENC_CONFIRMATION_LENGTH + 200)
    uint8_t *send_body = malloc(SEND_BUFFER_SIZE);
    if (!send_body) {
        ESP_LOGE(TAG, "   [FAIL] Failed to allocate send_body!");
        free(client_msg);
        free(encrypted);
        e2e_params_free(e2e_params);
        free(block);
        return false;
    }
    int sbp = 0;

    // corrId entityId(peer queue) "SEND T " - 24-byte corrId when signed
    {
        uint8_t corr[SMP_CORR_ID_LEN] = {'C'};
        uint8_t corr_len = 1;
        if (fast) {
            esp_fill_random(corr, sizeof(corr));
            corr_len = SMP_CORR_ID_LEN;
        }
        sbp = smp_cmd_send_head(send_body, SEND_BUFFER_SIZE, corr, corr_len,
                                pending_peer.queue_id, (uint8_t)pending_peer.queue_id_len, true);
        if (sbp < 0 || (size_t)sbp + (size_t)cmp > SEND_BUFFER_SIZE) {
            ESP_LOGE(TAG, "   [FAIL] SEND does not fit");
            free(send_body);
            free(client_msg);
            free(encrypted);
            e2e_params_free(e2e_params);
            free(block);
            return false;
        }
    }

    // MsgBody (no length prefix for SEND)
    memcpy(&send_body[sbp], client_msg, (size_t)cmp);
    sbp += cmp;

    ESP_LOGI(TAG, "   [MAIL] SEND body: %d bytes", sbp);

    // ========== Build Transmission ==========
    uint8_t *transmission = malloc(SEND_BUFFER_SIZE + 100);
    if (!transmission) {
        ESP_LOGE(TAG, "   [FAIL] Failed to allocate transmission!");
        free(send_body);
        free(client_msg);
        free(encrypted);
        e2e_params_free(e2e_params);
        free(block);
        return false;
    }
    int tp;
    if (fast) {
        // The queue is secured with our key: SEND must be signed with it.
        // Signed bytes [32][sessionId][body]; on the wire [64][sig][body].
        uint8_t *to_sign = heap_caps_malloc(1 + 32 + (size_t)sbp, MALLOC_CAP_SPIRAM);
        int sign_len = to_sign ? smp_cmd_authorized(to_sign, 1 + 32 + (size_t)sbp,
                                                    peer_state.s.session_id,
                                                    send_body, (size_t)sbp) : -1;
        uint8_t sig[crypto_sign_BYTES];
        if (sign_len > 0)
            crypto_sign_detached(sig, NULL, to_sign, (unsigned long long)sign_len,
                                 sender_auth_private);
        if (to_sign) heap_caps_free(to_sign);
        tp = sign_len > 0 ? smp_cmd_transmission(transmission, SEND_BUFFER_SIZE + 100,
                                                 sig, crypto_sign_BYTES,
                                                 send_body, (size_t)sbp) : -1;
    } else {
        // Unsecured queue: no authorization. SMP v7+: the sessionId is not sent.
        tp = smp_cmd_transmission(transmission, SEND_BUFFER_SIZE + 100,
                                  NULL, 0, send_body, (size_t)sbp);
    }
    if (tp < 0) {
        ESP_LOGE(TAG, "   [FAIL] Transmission does not fit");
        free(transmission);
        free(send_body);
        free(client_msg);
        free(encrypted);
        e2e_params_free(e2e_params);
        free(block);
        return false;
    }

    ESP_LOGI(TAG, "   [NET] Transmission: %d bytes", tp);

    // ========== Send ==========
    int ret = smp_write_command_block(peer_state.s.tls, block, transmission, tp);
    if (ret != 0) {
        ESP_LOGE(TAG, "   [FAIL] Send failed!");
        free(transmission);
        free(send_body);
        free(client_msg);
        free(encrypted);
        e2e_params_free(e2e_params);
        free(block);
        return false;
    }

    ESP_LOGI(TAG, "   [SEND] SEND command sent! Waiting for response...");

    // Wait for response
    int content_len = smp_read_block(peer_state.s.tls, block, 10000);
    if (content_len >= 0) {
        uint8_t *resp = block + 2;

        ESP_LOGI(TAG, "   [RECV] Response (%d bytes)", content_len);

        const uint8_t *cmd;
        int cmd_len;
        if (smp_response_command(resp, content_len, &cmd, &cmd_len) == 0) {
            if (cmd_len == 2 && cmd[0] == 'O' && cmd[1] == 'K') {
                ESP_LOGI(TAG, "");
                ESP_LOGI(TAG, "+----------------------------------------+");
                ESP_LOGI(TAG, "|   [SUCCESS] CONFIRMATION ACCEPTED BY SERVER! [SUCCESS]            |");
                ESP_LOGI(TAG, "|                                                              |");
                ESP_LOGI(TAG, "|   Server accepted our message.                               |");
                ESP_LOGI(TAG, "|   Now waiting for SimpleX App to process it...               |");
                ESP_LOGI(TAG, "+----------------------------------------+");

                smp_notify_ui_status("Waiting for peer...");
                ESP_LOGI(TAG, "");
                ESP_LOGI(TAG, "   [SEND] Starting HELLO handshake...");

                if (pending_peer.has_dh && pending_peer.valid) {
                    uint8_t our_dh_private[32];
                    uint8_t our_dh_public[32];
                    memcpy(our_dh_private, contact->rcv_dh_secret, 32);   // Invitation DH (same as Confirmation!)
                    memcpy(our_dh_public,  contact->rcv_dh_public,  32);  // Matching public key

                    bool hello_ok = complete_handshake(
                        peer_state.s.tls,
                        block,
                        peer_state.s.session_id,
                        pending_peer.queue_id,
                        pending_peer.queue_id_len,
                        pending_peer.dh_public,
                        our_dh_private,
                        our_dh_public,
                        ratchet_get_state(),
                        sender_auth_private  // per-contact key
                    );
                    sodium_memzero(our_dh_private, sizeof(our_dh_private));

                    if (hello_ok) {
                        ESP_LOGI(TAG, "   [OK] HELLO handshake complete!");
                    } else {
                        ESP_LOGW(TAG, "   [WARN]  HELLO handshake failed (connection may still work)");
                    }
                } else {
                    ESP_LOGW(TAG, "   [WARN]  No peer DH key available, skipping HELLO");
                }

                // The peer counts this confirmation as our message 1:
                // our next message is 2, chained to its body's hash.
                handshake_set_confirmation_sent(agent_conn_info, (size_t)aci_len);

                // Persist peer state after successful handshake
                peer_save_state(peer_contact_idx >= 0 ? (uint8_t)peer_contact_idx : 0);
                if (fast_out) *fast_out = fast;
                ESP_LOGI(TAG, "   Handshake: %s", fast ? "fast (SKEY, no KEY from the peer needed)"
                                                    : "standard (peer secures its queue with KEY)");

                free(transmission);
                free(send_body);
                free(client_msg);
                free(encrypted);
                e2e_params_free(e2e_params);
                free(block);
                return true;

            } else if (cmd_len >= 3 && memcmp(cmd, "ERR", 3) == 0) {
                ESP_LOGE(TAG, "   [FAIL] Server error: %.*s", cmd_len < 30 ? cmd_len : 30, cmd);
            }
        }
    } else {
        ESP_LOGW(TAG, "   [WARN] No response received (timeout or error)");
    }

    free(transmission);
    free(send_body);
    free(client_msg);
    free(encrypted);
    e2e_params_free(e2e_params);
    free(block);
    return false;
}

// ============== Send HELLO ==============

bool peer_send_hello(contact_t *contact) {
    // Load correct peer state for THIS contact
    if (!peer_prepare_for_contact(contact)) {
        ESP_LOGE(TAG, "[FAIL] peer_send_hello: peer_prepare failed!");
        return false;
    }

    // Reconnect to peer if connection was closed
    if (!peer_state.connected) {
        if (peer_state.last_host[0] == '\0' || peer_state.last_port == 0) {
            ESP_LOGE(TAG, "[FAIL] peer_send_hello: no saved peer host/port!");
            return false;
        }
        ESP_LOGI(TAG, "   [SYNC] Reconnecting to peer server %s:%d...", 
                 peer_state.last_host, peer_state.last_port);
        if (!peer_reconnect()) {
            ESP_LOGE(TAG, "[FAIL] peer_send_hello: reconnect failed!");
            return false;
        }
        ESP_LOGI(TAG, "   [OK] Peer reconnected!");
    }

    if (!pending_peer.valid || !pending_peer.has_dh) {
        ESP_LOGE(TAG, "[FAIL] peer_send_hello: no pending peer data!");
        return false;
    }

    uint8_t *block = heap_caps_malloc(SMP_BLOCK_SIZE, MALLOC_CAP_8BIT);
    if (!block) {
        ESP_LOGE(TAG, "[FAIL] peer_send_hello: malloc failed!");
        return false;
    }

    uint8_t our_dh_private[32];
    uint8_t our_dh_public[32];

    // Resolve per-contact auth key and DH keys
    int hello_cidx = (contact >= &contacts_db.contacts[0] &&
                      contact < &contacts_db.contacts[MAX_CONTACTS])
                     ? (int)(contact - &contacts_db.contacts[0]) : -1;
    uint8_t *hello_auth_private = our_queue.rcv_auth_private;

    memcpy(our_dh_private, contact->rcv_dh_secret, 32);
    memcpy(our_dh_public,  contact->rcv_dh_public,  32);

    if (hello_cidx >= 0) {
        reply_queue_t *rq = reply_queue_get(hello_cidx);
        if (rq && rq->valid) {
            /* Session 50: After rotation, use old auth keys for peer-send */
            hello_auth_private = rq->has_peer_auth
                               ? rq->peer_auth_private : rq->rcv_auth_private;
            if (rq->has_peer_dh) {
                memcpy(our_dh_private, rq->peer_dh_secret, 32);
                memcpy(our_dh_public,  rq->peer_dh_public,  32);
            }
        }
    }

    bool ok = send_hello_message(
        peer_state.s.tls,
        block,
        peer_state.s.session_id,
        pending_peer.queue_id,
        pending_peer.queue_id_len,
        pending_peer.dh_public,
        our_dh_private,
        our_dh_public,
        ratchet_get_state(),
        hello_auth_private  // per-contact key
    );

    sodium_memzero(our_dh_private, sizeof(our_dh_private));
    free(block);
    return ok;
}

// ============== Send Chat Message ==============

bool peer_send_chat_message(contact_t *contact, const char *message) {
    // Load correct peer state for THIS contact
    if (!peer_prepare_for_contact(contact)) {
        ESP_LOGE(TAG, "[FAIL] peer_send_chat_message: peer_prepare failed!");
        return false;
    }

    // Reconnect to peer if needed
    if (!peer_state.connected) {
        if (peer_state.last_host[0] == '\0' || peer_state.last_port == 0) {
            ESP_LOGE(TAG, "[FAIL] peer_send_chat_message: no saved peer host/port!");
            return false;
        }
        ESP_LOGI(TAG, "   [SYNC] Reconnecting to peer server %s:%d...",
                 peer_state.last_host, peer_state.last_port);
        if (!peer_reconnect()) {
            ESP_LOGE(TAG, "[FAIL] peer_send_chat_message: reconnect failed!");
            return false;
        }
        ESP_LOGI(TAG, "   [OK] Peer reconnected!");
        ESP_LOGI(TAG, "   New peer session ID prefix: %02x%02x%02x%02x",
                 peer_state.s.session_id[0], peer_state.s.session_id[1],
                 peer_state.s.session_id[2], peer_state.s.session_id[3]);
    }

    if (!pending_peer.valid || !pending_peer.has_dh) {
        ESP_LOGE(TAG, "[FAIL] peer_send_chat_message: no pending peer data!");
        return false;
    }

    uint8_t *block = heap_caps_malloc(SMP_BLOCK_SIZE, MALLOC_CAP_8BIT);
    if (!block) {
        ESP_LOGE(TAG, "[FAIL] peer_send_chat_message: malloc failed!");
        return false;
    }

    uint8_t our_dh_private[32];
    uint8_t our_dh_public[32];

    // Resolve per-contact auth key and DH keys
    int msg_cidx = (contact >= &contacts_db.contacts[0] &&
                    contact < &contacts_db.contacts[MAX_CONTACTS])
                   ? (int)(contact - &contacts_db.contacts[0]) : -1;
    uint8_t *msg_auth_private = our_queue.rcv_auth_private;

    // Default: use contact DH
    memcpy(our_dh_private, contact->rcv_dh_secret, 32);
    memcpy(our_dh_public,  contact->rcv_dh_public,  32);

    if (msg_cidx >= 0) {
        reply_queue_t *rq = reply_queue_get(msg_cidx);
        if (rq && rq->valid) {
            /* Session 50: After rotation, use old auth keys for peer-send */
            msg_auth_private = rq->has_peer_auth
                             ? rq->peer_auth_private : rq->rcv_auth_private;
            /* Session 49: After rotation, contact->rcv_dh has NEW values
             * for decrypt on new server. Peer-send needs OLD values. */
            if (rq->has_peer_dh) {
                memcpy(our_dh_private, rq->peer_dh_secret, 32);
                memcpy(our_dh_public,  rq->peer_dh_public,  32);
            }
        }
    }

    bool ok = send_chat_message(
        peer_state.s.tls,
        block,
        peer_state.s.session_id,
        pending_peer.queue_id,
        pending_peer.queue_id_len,
        pending_peer.dh_public,
        our_dh_private,
        our_dh_public,
        ratchet_get_state(),
        msg_auth_private,  // per-contact key
        message
    );

    if (!ok && handshake_has_retry_pending()) {
        // Write failed on "alive but degraded" connection.
        // FORCE-Reconnect: don't check peer_state.connected, just tear down and rebuild.
        ESP_LOGW(TAG, "Write failed - FORCE reconnect + retry...");

        peer_disconnect();

        if (peer_reconnect()) {
            ESP_LOGI(TAG, "Reconnected! Retrying failed send...");
            ok = handshake_retry_send(peer_state.s.tls, block, peer_state.s.session_id);

            if (ok) {
                ESP_LOGI(TAG, "Retry successful!");
            } else {
                ESP_LOGW(TAG, "Retry failed - buffer preserved for next attempt");
            }
        } else {
            ESP_LOGE(TAG, "Reconnect failed - retry buffer preserved");
        }
    }

    sodium_memzero(our_dh_private, sizeof(our_dh_private));
    free(block);
    return ok;
}

// ============== Send Delivery Receipt ==============

bool peer_send_receipt(contact_t *contact, uint64_t peer_snd_msg_id, const uint8_t *msg_hash) {
    ESP_LOGI(TAG, "[MSG] SENDING DELIVERY RECEIPT (A_RCVD)");
    
    // Load correct peer state for THIS contact
    if (!peer_prepare_for_contact(contact)) {
        ESP_LOGE(TAG, "[FAIL] peer_send_receipt: peer_prepare failed!");
        return false;
    }

    // Reconnect to peer if needed
    if (!peer_state.connected) {
        if (peer_state.last_host[0] == '\0' || peer_state.last_port == 0) {
            ESP_LOGE(TAG, "[FAIL] peer_send_receipt: no saved peer host/port!");
            return false;
        }
        ESP_LOGI(TAG, "   [SYNC] Reconnecting to peer server %s:%d...",
                 peer_state.last_host, peer_state.last_port);
        if (!peer_reconnect()) {
            ESP_LOGE(TAG, "[FAIL] peer_send_receipt: reconnect failed!");
            return false;
        }
        ESP_LOGI(TAG, "   [OK] Peer reconnected!");
    }

    if (!pending_peer.valid || !pending_peer.has_dh) {
        ESP_LOGE(TAG, "[FAIL] peer_send_receipt: no pending peer data!");
        return false;
    }

    uint8_t *block = heap_caps_malloc(SMP_BLOCK_SIZE, MALLOC_CAP_8BIT);
    if (!block) {
        ESP_LOGE(TAG, "[FAIL] peer_send_receipt: malloc failed!");
        return false;
    }

    uint8_t our_dh_private[32];
    uint8_t our_dh_public[32];

    // Use per-contact reply queue auth key and DH keys
    int rcpt_cidx = (contact >= &contacts_db.contacts[0] &&
                     contact < &contacts_db.contacts[MAX_CONTACTS])
                    ? (int)(contact - &contacts_db.contacts[0]) : -1;
    const uint8_t *rcpt_auth_private = our_queue.rcv_auth_private;  // fallback

    memcpy(our_dh_private, contact->rcv_dh_secret, 32);
    memcpy(our_dh_public,  contact->rcv_dh_public,  32);

    if (rcpt_cidx >= 0) {
        reply_queue_t *rq = reply_queue_get(rcpt_cidx);
        if (rq && rq->valid) {
            /* Session 50: After rotation, use old auth keys for peer-send */
            rcpt_auth_private = rq->has_peer_auth
                              ? rq->peer_auth_private : rq->rcv_auth_private;
            if (rq->has_peer_dh) {
                memcpy(our_dh_private, rq->peer_dh_secret, 32);
                memcpy(our_dh_public,  rq->peer_dh_public,  32);
            }
        }
    }

    bool ok = send_receipt_message(
        peer_state.s.tls,
        block,
        peer_state.s.session_id,
        pending_peer.queue_id,
        pending_peer.queue_id_len,
        pending_peer.dh_public,
        our_dh_private,
        our_dh_public,
        ratchet_get_state(),
        rcpt_auth_private,
        peer_snd_msg_id,
        msg_hash
    );

    if (!ok && handshake_has_retry_pending()) {
        // Write failed on "alive but degraded" connection.
        // FORCE-Reconnect: don't check peer_state.connected, just tear down and rebuild.
        ESP_LOGW(TAG, "Receipt write failed - FORCE reconnect + retry...");

        peer_disconnect();

        if (peer_reconnect()) {
            ESP_LOGI(TAG, "Reconnected! Retrying failed receipt...");
            ok = handshake_retry_send(peer_state.s.tls, block, peer_state.s.session_id);

            if (ok) {
                ESP_LOGI(TAG, "Receipt retry successful!");
            } else {
                ESP_LOGW(TAG, "Receipt retry failed - buffer preserved for next attempt");
            }
        } else {
            ESP_LOGE(TAG, "Reconnect failed - receipt retry buffer preserved");
        }
    }

    sodium_memzero(our_dh_private, sizeof(our_dh_private));
    free(block);
    return ok;
}

// ============== Send Raw Agent Message (Queue Rotation) ==============

bool peer_send_raw_agent_msg(contact_t *contact,
                              const uint8_t *a_message, int a_message_len,
                              const char *label) {
    // Load correct peer state for THIS contact
    if (!peer_prepare_for_contact(contact)) {
        ESP_LOGE(TAG, "[FAIL] peer_send_raw_agent_msg: peer_prepare failed!");
        return false;
    }

    // Reconnect to peer if needed
    if (!peer_state.connected) {
        if (peer_state.last_host[0] == '\0' || peer_state.last_port == 0) {
            ESP_LOGE(TAG, "[FAIL] peer_send_raw_agent_msg: no saved peer host/port!");
            return false;
        }
        ESP_LOGI(TAG, "   [SYNC] Reconnecting to peer server %s:%d...",
                 peer_state.last_host, peer_state.last_port);
        if (!peer_reconnect()) {
            ESP_LOGE(TAG, "[FAIL] peer_send_raw_agent_msg: reconnect failed!");
            return false;
        }
        ESP_LOGI(TAG, "   [OK] Peer reconnected!");
    }

    if (!pending_peer.valid || !pending_peer.has_dh) {
        ESP_LOGE(TAG, "[FAIL] peer_send_raw_agent_msg: no pending peer data!");
        return false;
    }

    uint8_t *block = heap_caps_malloc(SMP_BLOCK_SIZE, MALLOC_CAP_8BIT);
    if (!block) {
        ESP_LOGE(TAG, "[FAIL] peer_send_raw_agent_msg: malloc failed!");
        return false;
    }

    uint8_t our_dh_private[32];
    uint8_t our_dh_public[32];

    // Resolve per-contact auth key and DH keys
    int cidx = (contact >= &contacts_db.contacts[0] &&
                contact < &contacts_db.contacts[MAX_CONTACTS])
               ? (int)(contact - &contacts_db.contacts[0]) : -1;
    const uint8_t *auth_private = our_queue.rcv_auth_private;  // fallback

    // Default: use contact DH
    memcpy(our_dh_private, contact->rcv_dh_secret, 32);
    memcpy(our_dh_public,  contact->rcv_dh_public,  32);

    if (cidx >= 0) {
        reply_queue_t *rq = reply_queue_get(cidx);
        if (rq && rq->valid) {
            /* Session 50: After rotation, use old auth keys for peer-send */
            auth_private = rq->has_peer_auth
                         ? rq->peer_auth_private : rq->rcv_auth_private;
            /* Session 49: After rotation, use old DH for peer-send */
            if (rq->has_peer_dh) {
                memcpy(our_dh_private, rq->peer_dh_secret, 32);
                memcpy(our_dh_public,  rq->peer_dh_public,  32);
            }
        }
    }

    bool ok = send_raw_agent_message(
        peer_state.s.tls,
        block,
        peer_state.s.session_id,
        pending_peer.queue_id,
        pending_peer.queue_id_len,
        pending_peer.dh_public,
        our_dh_private,
        our_dh_public,
        ratchet_get_state(),
        auth_private,
        a_message,
        a_message_len,
        'Q', true, label
    );

    if (!ok && handshake_has_retry_pending()) {
        ESP_LOGW(TAG, "%s write failed - FORCE reconnect + retry...", label);

        peer_disconnect();

        if (peer_reconnect()) {
            ESP_LOGI(TAG, "Reconnected! Retrying failed %s...", label);
            ok = handshake_retry_send(peer_state.s.tls, block, peer_state.s.session_id);

            if (ok) {
                ESP_LOGI(TAG, "%s retry successful!", label);
            } else {
                ESP_LOGW(TAG, "%s retry failed - buffer preserved", label);
            }
        } else {
            ESP_LOGE(TAG, "Reconnect failed - %s retry buffer preserved", label);
        }
    }

    sodium_memzero(our_dh_private, sizeof(our_dh_private));
    free(block);
    return ok;
}

// ============== Persistence ==============

bool peer_save_state(uint8_t contact_idx) {
    if (!pending_peer.valid) {
        ESP_LOGW(TAG, "peer_save_state: pending_peer not valid, skipping");
        return false;
    }

    // Dynamic NVS key per contact (was hardcoded "peer_00")
    char key[12];
    snprintf(key, sizeof(key), "peer_%02x", contact_idx);

    esp_err_t ret = smp_storage_save_blob_sync(key, &pending_peer, sizeof(peer_queue_t));
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "[FAIL] peer_save_state('%s') FAILED: %s", key, esp_err_to_name(ret));
        return false;
    }

    ESP_LOGI(TAG, "[SAVE] Peer state saved: '%s' (%zu bytes)", key, sizeof(peer_queue_t));
    ESP_LOGI(TAG, "   host: %s:%d, queueId: %02x%02x%02x%02x... (%d)",
             pending_peer.host, pending_peer.port,
             pending_peer.queue_id[0], pending_peer.queue_id[1],
             pending_peer.queue_id[2], pending_peer.queue_id[3],
             pending_peer.queue_id_len);
    return true;
}

bool peer_load_state(uint8_t contact_idx) {
    // Dynamic NVS key per contact (was hardcoded "peer_00")
    char key[12];
    snprintf(key, sizeof(key), "peer_%02x", contact_idx);

    if (!smp_storage_exists(key)) {
        // Backward compat: try legacy "peer_00" for slot 0
        if (contact_idx == 0 && smp_storage_exists("peer_00")) {
            snprintf(key, sizeof(key), "peer_00");
            ESP_LOGI(TAG, "peer_load_state: using legacy key 'peer_00'");
        } else {
            ESP_LOGI(TAG, "peer_load_state: '%s' not found", key);
            return false;
        }
    }

    size_t loaded_len = 0;
    peer_queue_t loaded;
    esp_err_t ret = smp_storage_load_blob(key, &loaded, sizeof(peer_queue_t), &loaded_len);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "[FAIL] peer_load_state('%s') FAILED: %s", key, esp_err_to_name(ret));
        return false;
    }

    if (loaded_len != sizeof(peer_queue_t)) {
        ESP_LOGE(TAG, "[FAIL] peer_load_state: size mismatch! got %zu, expected %zu",
                 loaded_len, sizeof(peer_queue_t));
        return false;
    }
    if (!loaded.valid) {
        ESP_LOGW(TAG, "[FAIL] peer_load_state: loaded state has valid=false!");
        return false;
    }
    if (loaded.host[0] == '\0' || loaded.port == 0) {
        ESP_LOGW(TAG, "[FAIL] peer_load_state: host or port empty!");
        return false;
    }
    if (loaded.queue_id_len <= 0 || loaded.queue_id_len > 32) {
        ESP_LOGW(TAG, "[FAIL] peer_load_state: invalid queue_id_len=%d", loaded.queue_id_len);
        return false;
    }

    // Accept loaded state
    memcpy(&pending_peer, &loaded, sizeof(peer_queue_t));

    // Set peer_state reconnect info so send functions can reconnect
    peer_set_target(pending_peer.host, pending_peer.port, pending_peer.key_hash);

    ESP_LOGI(TAG, "[LOAD] Peer state restored: '%s' (%zu bytes)", key, loaded_len);
    ESP_LOGI(TAG, "   host: %s:%d, queueId: %02x%02x%02x%02x... (%d)",
             pending_peer.host, pending_peer.port,
             pending_peer.queue_id[0], pending_peer.queue_id[1],
             pending_peer.queue_id[2], pending_peer.queue_id[3],
             pending_peer.queue_id_len);
    ESP_LOGI(TAG, "   dh: %s, e2e: %s",
             pending_peer.has_dh ? "[OK]" : "[FAIL]",
             pending_peer.has_e2e ? "[OK]" : "[FAIL]");
    return true;
}