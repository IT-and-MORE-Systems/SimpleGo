/**
 * SimpleGo - smp_peer.c
 * Peer server connection and AgentConfirmation implementation
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "smp_tls.h"        // smp_tls_unanswered_ms()
#include "smp_rx_watch.h"   // SMP_RX_DEAD_MS
#include "smp_peer.h"
#include "smp_types.h"
#include "smp_network.h"
#include "smp_crypto.h"
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "sg_entropy.h"    // random bytes from the fail-closed entropy pool
#include "esp_heap_caps.h"
#include "sodium.h"
#include "smp_x448.h"      // NEU: X448 E2E Ratchet
#include "smp_ratchet.h"   // NEU
#include "reply_queue.h"   // per-contact reply queues
#include "smp_handshake.h"
#include "smp_storage.h"   // NVS persistence
#include "smp_contacts.h"  // contact index resolution
#include "smp_tasks.h"    // Session 47: smp_notify_ui_status for connect progress
#include "smp_servers.h"  // keyHash of known relays
#include "smp_cmd.h"      // SKEY, SEND head, signed transmission
#include "smp_contact_hs.h" // is our reply queue sender-securable
#include "smp_chat.h"       // connInfo JSON with the escaped profile name
#include "smp_utils.h"      // smp_big_alloc
#include "sg_transport_core.h" // isolation per contact slot

// Phone 02a (D.4): e2e_params holds two X448 private keys
static void e2e_params_free(e2e_params_t *p) {
    if (p) {
        sodium_memzero(p, sizeof(*p));
        free(p);
    }
}

static const char *TAG = "SMP_PEER";

/* e2eEncConfirmationLength: a confirmation is padded to this size */
#define E2E_ENC_CONFIRMATION_LENGTH 15904
/* e2eEncConnInfoLength: the ratchet pads a ConnInfo to this size */
#define E2E_ENC_CONN_INFO_LENGTH 14832

// ============== Global Definitions ==============

peer_queue_t pending_peer = {0};
peer_connection_t peer_conn = {0};
bool pending_peer_snd_secure = false;
uint16_t pending_peer_agent_version = SMP_AGENT_VERSION_MAX;

const char *peer_queue_host(const peer_queue_t *q)
{
    return q ? smp_host_choose(q->host, q->onion_host, smp_onion_allowed()) : NULL;
}

void peer_queue_set_hosts(peer_queue_t *q, const smp_hosts_t *h)
{
    snprintf(q->host, sizeof(q->host), "%s", h->clear[0] ? h->clear : h->onion);
    snprintf(q->onion_host, sizeof(q->onion_host), "%s", h->onion);
}

// ============== Peer Connection State ==============

static struct {
    smp_session_t s;
    bool connected;
    char last_host[64];          // relay of the active contact, for reconnect
    int last_port;
    uint8_t last_key_hash[32];   // its keyHash; all zero means unknown
    int last_slot;               // contact slot of the target, -1 none (LGET)
    uint8_t conn_key_hash[32];   // keyHash the open connection was verified with
    int conn_slot;               // isolation of the open connection: slot,
    uint32_t conn_gen;           //   and that slot's generation
} peer_state = { .last_slot = -1, .conn_slot = -1 };

// ============== Send Keys ==============

/* After a queue switch the peer started (QADD), we send to the new queue
 * with keys of that switch: NVS "sndk_XX". Before any switch the sender
 * key is the reply queue's and the DH key the contact's. Loaded with the
 * contact's peer state. */
#define PEER_SNDK_MAGIC 0x4B
typedef struct {
    uint8_t magic;
    uint8_t auth_public[crypto_sign_PUBLICKEYBYTES];
    uint8_t auth_private[crypto_sign_SECRETKEYBYTES];
    uint8_t dh_public[32];
    uint8_t dh_secret[32];
} peer_send_keys_t;

static peer_send_keys_t s_sndk;
static int s_sndk_idx = -1;

static void sndk_key(int idx, char *key, size_t len)
{
    snprintf(key, len, "sndk_%02x", idx);
}

static void sndk_load(int idx)
{
    char key[12];
    size_t got = 0;
    sodium_memzero(&s_sndk, sizeof(s_sndk));
    s_sndk_idx = -1;
    sndk_key(idx, key, sizeof(key));
    if (smp_storage_exists(key) &&
        smp_storage_load_blob(key, &s_sndk, sizeof(s_sndk), &got) == ESP_OK &&
        got == sizeof(s_sndk) && s_sndk.magic == PEER_SNDK_MAGIC) {
        s_sndk_idx = idx;
    } else {
        sodium_memzero(&s_sndk, sizeof(s_sndk));
    }
}

/* The sender key and the DH key pair for the contact's peer queue. The DH
 * keys are copied (the caller wipes them); NULL if there is none. */
static const uint8_t *peer_send_keys(contact_t *contact, int cidx,
                                     uint8_t dh_priv[32], uint8_t dh_pub[32])
{
    if (cidx >= 0 && cidx == s_sndk_idx) {
        memcpy(dh_priv, s_sndk.dh_secret, 32);
        memcpy(dh_pub, s_sndk.dh_public, 32);
        return s_sndk.auth_private;
    }
    memcpy(dh_priv, contact->rcv_dh_secret, 32);
    memcpy(dh_pub, contact->rcv_dh_public, 32);
    if (cidx < 0) return NULL;
    reply_queue_t *rq = reply_queue_get(cidx);
    if (!rq || !rq->valid) return NULL;
    /* Session 49/50: after our own server switch the peer queue still
     * expects the keys from before it */
    if (rq->has_peer_dh) {
        memcpy(dh_priv, rq->peer_dh_secret, 32);
        memcpy(dh_pub, rq->peer_dh_public, 32);
    }
    return rq->has_peer_auth ? rq->peer_auth_private : rq->rcv_auth_private;
}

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

bool peer_connect(const char *host, int port, const uint8_t key_hash[32], int slot) {
    if (!host || !host[0]) {
        /* the relay's address has no host for this mode (an onion host
         * only, in DIRECT: smp_host_choose) */
        ESP_LOGE(TAG, "[FAIL] the relay has no host usable in this transport mode");
        smp_notify_ui_status(smp_conn_ui_text(SMP_CONN_ERR_UNREACHABLE));
        return false;
    }
    ESP_LOGI(TAG, "");
    ESP_LOGI(TAG, "[CONN] CONNECTING TO PEER SERVER...");

    if (peer_state.connected) {
        peer_disconnect();
    }
    peer_set_target(host, port, key_hash);
    peer_state.last_slot = slot;

    /* No keyHash, no connection (smp_server_connect refuses it too). */
    if (sodium_is_zero(peer_state.last_key_hash, 32)) {
        ESP_LOGE(TAG, "   [FAIL] No key hash known for the peer server: not connecting");
        smp_notify_ui_status(smp_conn_ui_text(SMP_CONN_ERR_NO_KEYHASH));
        return false;
    }

    uint8_t *block = smp_big_alloc(SMP_BLOCK_SIZE);
    if (!block) {
        ESP_LOGE(TAG, "   [FAIL] Block alloc failed");
        return false;
    }
    int rc = smp_server_connect(host, port, peer_state.last_key_hash, SG_PURPOSE_PEER, slot,
                                block, &peer_state.s);
    free(block);
    if (rc != SMP_CONN_OK) {
        ESP_LOGE(TAG, "   [FAIL] %s", smp_conn_strerror(rc));
        smp_notify_ui_status(smp_conn_ui_text(rc));
        return false;
    }

    memcpy(peer_state.conn_key_hash, peer_state.last_key_hash, 32);
    peer_state.conn_slot = slot;
    peer_state.conn_gen = sg_core_slot_generation(slot);
    peer_state.connected = true;
    peer_conn.connected = true;
    memcpy(peer_conn.session_id, peer_state.s.session_id, 32);
    return true;
}

/* Reconnect to the relay of the active contact. */
static bool peer_reconnect(void) {
    /* the mode may have changed since the target was set: choose again
     * from the active contact's hosts (smp_host_choose) */
    if (peer_state.last_slot >= 0 && pending_peer.valid) {
        const char *h = peer_queue_host(&pending_peer);
        if (h && strcmp(h, peer_state.last_host) != 0) {
            snprintf(peer_state.last_host, sizeof(peer_state.last_host), "%s", h);
        }
    }
    if (peer_state.last_host[0] == '\0' || peer_state.last_port == 0) {
        ESP_LOGE(TAG, "   [FAIL] No relay known for reconnect");
        return false;
    }
    return peer_connect(peer_state.last_host, peer_state.last_port,
                        peer_state.last_key_hash, peer_state.last_slot);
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
    if (contact_hs_flags(contact_idx) & CONTACT_HS_PEER_GONE) {
        ESP_LOGW(TAG, "contact [%d] deleted the chat: not sent", contact_idx);
        return false;
    }

    // Save old host for comparison (the one connected to)
    char old_host[64];
    int old_port = pending_peer.port;
    snprintf(old_host, sizeof(old_host), "%s", peer_state.last_host);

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
        (strcmp(old_host, peer_state.last_host) != 0 || old_port != pending_peer.port ||
         sodium_memcmp(peer_state.conn_key_hash, peer_state.last_key_hash, 32) != 0)) {
        ESP_LOGW(TAG, "peer_prepare: server changed, disconnecting");
        peer_disconnect();
    }
    // Where streams can share a circuit (not DIRECT), a connection opened
    // for another contact slot, or for this slot before it was freed, is
    // not reused (isolation tuple, sg_transport.h)
    if (peer_state.connected && sg_core_isolation_matters() &&
        (peer_state.conn_slot != contact_idx ||
         peer_state.conn_gen != sg_core_slot_generation(contact_idx))) {
        ESP_LOGI(TAG, "peer_prepare: connection of another contact slot, disconnecting");
        peer_disconnect();
    }
    // A connection that answered nothing for SMP_RX_DEAD_MS after a
    // command is lost (smp_rx_watch.h): opened again for this send
    if (peer_state.connected && smp_tls_unanswered_ms(peer_state.s.tls) >= SMP_RX_DEAD_MS) {
        ESP_LOGW(TAG, "peer_prepare: no answer for %lu s after a command: connection lost",
                 (unsigned long)(smp_tls_unanswered_ms(peer_state.s.tls) / 1000));
        peer_disconnect();
    }
    peer_state.last_slot = contact_idx;

    ESP_LOGI(TAG, "peer_prepare: contact [%d] -> %s:%d, queue %02x%02x%02x%02x...",
             contact_idx, peer_state.last_host, pending_peer.port,
             pending_peer.queue_id[0], pending_peer.queue_id[1],
             pending_peer.queue_id[2], pending_peer.queue_id[3]);
    return true;
}

// ============== Relay errors on SEND ==============

/* A SEND to an established contact failed: if the relay answered with an
 * error, record what it means for the contact. ERR AUTH: the peer deleted
 * its queue (our key is the one it accepted before). */
static void peer_note_send_failure(contact_t *contact)
{
    smp_err_t err;
    if (!handshake_last_send_error(&err)) {
        /* no answer: if not a byte came back since the command, the
         * connection's receive direction is suspect (smp_rx_watch.h): the
         * next send opens a new one instead of writing into it again */
        if (peer_state.connected && smp_tls_unanswered_ms(peer_state.s.tls) > 0) {
            ESP_LOGW(TAG, "no answer on the contact's relay connection: closed");
            peer_disconnect();
        }
        return;
    }
    int idx = (int)(contact - &contacts_db.contacts[0]);
    switch (err.kind) {
    case SMP_ERR_AUTH:
        if (contact_hs_get(idx) == CONTACT_HS_DONE)
            smp_contact_problem(idx, CONTACT_HS_PEER_GONE, NULL);
        break;
    case SMP_ERR_BLOCKED:
        smp_contact_problem(idx, CONTACT_HS_BLOCKED, &err);
        break;
    case SMP_ERR_QUOTA:
        ESP_LOGW(TAG, "contact [%d]: queue full, try again later", idx);
        smp_notify_ui_status("Contact's queue is full");
        break;
    default:
        break;
    }
}

/* Relay error of the last confirmation attempt (SKEY or its SEND). */
static smp_err_t s_conf_err;
static bool s_conf_err_set = false;

static void conf_note_error(const uint8_t *cmd, int cmd_len)
{
    if (smp_cmd_parse_err(cmd, cmd_len, &s_conf_err) == 0) {
        s_conf_err_set = true;
        ESP_LOGW(TAG, "   [WARN] relay error: ERR %s", s_conf_err.code);
    }
}

bool peer_confirmation_refused(void)
{
    return s_conf_err_set &&
           (s_conf_err.kind == SMP_ERR_AUTH || s_conf_err.kind == SMP_ERR_BLOCKED);
}

// ============== AgentConfirmation ==============

/* Fast handshake, sending side: secure the peer's queue with our sender
 * key (SKEY). The command is signed with that same key. Returns
 * true on OK. The relay accepts SKEY again with the same key, so a retry
 * after a reset is harmless. */
static bool peer_send_skey(uint8_t *block, const uint8_t *snd_id, uint8_t snd_id_len,
                           const uint8_t sender_pub[32], const uint8_t sender_priv[64])
{
    uint8_t corr[SMP_CORR_ID_LEN];
    if (sg_entropy_fill(corr, sizeof(corr)) != SG_ENTROPY_OK) {
        ESP_LOGE(TAG, "   [FAIL] no random bytes: SKEY aborted");
        return false;
    }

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
    ESP_LOGW(TAG, "   [WARN] SKEY refused");
    conf_note_error(cmd, cmd_len);
    return false;
}

/*
 * Send one agent envelope to a peer queue over the open peer connection:
 * ClientMessage (PrivHeader PHEmpty + envelope), padded to the confirmation
 * length, crypto_box with our DH key and the queue's, PubHeader with our DH
 * public key (client version 4), SEND signed with sign_priv (NULL: not
 * signed, a contact request to an address). Returns true on OK.
 */
static bool peer_send_envelope(uint8_t *block, const uint8_t *queue_id, int queue_id_len,
                               const uint8_t peer_dh[32], const uint8_t our_dh_secret[32],
                               const uint8_t our_dh_public[32], const uint8_t *sign_priv,
                               const uint8_t *env, size_t env_len)
{
    const size_t hdr_len = 2 + 1 + 1 + 44;
    const size_t cm_cap = hdr_len + 24 + E2E_ENC_CONFIRMATION_LENGTH + crypto_box_MACBYTES;
    const size_t sb_cap = cm_cap + 128;
    bool ok = false;

    if (queue_id_len <= 0 || queue_id_len > 32 || 1 + env_len > E2E_ENC_CONFIRMATION_LENGTH - 2)
        return false;

    uint8_t *padded = smp_big_alloc(E2E_ENC_CONFIRMATION_LENGTH);
    uint8_t *client_msg = smp_big_alloc(cm_cap);
    uint8_t *send_body = smp_big_alloc(sb_cap);
    uint8_t *transmission = smp_big_alloc(sb_cap + 1 + crypto_sign_BYTES);
    if (!padded || !client_msg || !send_body || !transmission) {
        ESP_LOGE(TAG, "   [FAIL] Out of memory for the envelope");
        goto out;
    }

    /* unpadded length (2 bytes BE), PHEmpty '_', the envelope, '#' fill */
    size_t pp = 1 + env_len;
    padded[0] = (uint8_t)(pp >> 8);
    padded[1] = (uint8_t)pp;
    int ph = smp_cmd_priv_header_empty(&padded[2], 1);
    if (ph != 1) goto out;
    memcpy(&padded[3], env, env_len);
    memset(&padded[2 + pp], '#', E2E_ENC_CONFIRMATION_LENGTH - 2 - pp);

    /* ClientMsgEnvelope: PubHeader, nonce, box */
    size_t cmp = 0;
    client_msg[cmp++] = 0x00;
    client_msg[cmp++] = 0x04;
    client_msg[cmp++] = '1';
    client_msg[cmp++] = 44;
    memcpy(&client_msg[cmp], X25519_SPKI_HEADER, 12);
    cmp += 12;
    memcpy(&client_msg[cmp], our_dh_public, 32);
    cmp += 32;
    uint8_t *nonce = &client_msg[cmp];
    if (sg_entropy_fill(nonce, 24) != SG_ENTROPY_OK) {
        ESP_LOGE(TAG, "   [FAIL] no random bytes: envelope aborted");
        goto out;
    }
    cmp += 24;
    if (crypto_box_easy(&client_msg[cmp], padded, E2E_ENC_CONFIRMATION_LENGTH, nonce,
                        peer_dh, our_dh_secret) != 0) {
        ESP_LOGE(TAG, "   [FAIL] Encryption failed");
        goto out;
    }
    cmp += E2E_ENC_CONFIRMATION_LENGTH + crypto_box_MACBYTES;

    uint8_t corr[SMP_CORR_ID_LEN];
    if (sg_entropy_fill(corr, sizeof(corr)) != SG_ENTROPY_OK) {
        ESP_LOGE(TAG, "   [FAIL] no random bytes: envelope aborted");
        goto out;
    }
    int sbp = smp_cmd_send_head(send_body, sb_cap, corr, queue_id, (uint8_t)queue_id_len, true);
    if (sbp < 0 || !smp_cmd_send_fits(cmp) || (size_t)sbp + cmp > sb_cap) {
        ESP_LOGE(TAG, "   [FAIL] SEND does not fit (%u bytes)", (unsigned)cmp);
        goto out;
    }
    memcpy(&send_body[sbp], client_msg, cmp);
    sbp += (int)cmp;

    int tp;
    if (sign_priv) {
        /* Signed bytes [32][sessionId][body]; on the wire [64][sig][body]. */
        uint8_t *to_sign = smp_big_alloc(1 + 32 + (size_t)sbp);
        int sign_len = to_sign ? smp_cmd_authorized(to_sign, 1 + 32 + (size_t)sbp,
                                                    peer_state.s.session_id,
                                                    send_body, (size_t)sbp) : -1;
        uint8_t sig[crypto_sign_BYTES];
        if (sign_len > 0)
            crypto_sign_detached(sig, NULL, to_sign, (unsigned long long)sign_len, sign_priv);
        free(to_sign);
        tp = sign_len > 0 ? smp_cmd_transmission(transmission, sb_cap + 1 + crypto_sign_BYTES,
                                                 sig, crypto_sign_BYTES,
                                                 send_body, (size_t)sbp) : -1;
    } else {
        tp = smp_cmd_transmission(transmission, sb_cap + 1 + crypto_sign_BYTES,
                                  NULL, 0, send_body, (size_t)sbp);
    }
    if (tp < 0) {
        ESP_LOGE(TAG, "   [FAIL] Transmission does not fit");
        goto out;
    }

    if (smp_write_command_block(peer_state.s.tls, block, transmission, (size_t)tp) != 0) {
        ESP_LOGE(TAG, "   [FAIL] Send failed");
        goto out;
    }
    int content_len = smp_read_block(peer_state.s.tls, block, 10000);
    const uint8_t *cmd;
    int cmd_len;
    if (content_len < 0 || smp_response_command(block + 2, content_len, &cmd, &cmd_len) != 0) {
        ESP_LOGW(TAG, "   [WARN] No response received (timeout or error)");
        goto out;
    }
    if (cmd_len == 2 && cmd[0] == 'O' && cmd[1] == 'K') {
        ok = true;
    } else {
        ESP_LOGE(TAG, "   [FAIL] Refused by the relay");
        conf_note_error(cmd, cmd_len);
    }

out:
    if (padded) {
        sodium_memzero(padded, E2E_ENC_CONFIRMATION_LENGTH);
        free(padded);
    }
    free(client_msg);
    free(send_body);
    free(transmission);
    return ok;
}

/* Our confirmation to pending_peer: secure its queue with our sender key
 * (SKEY; skipped when LKEY of a short link already did), then send the
 * envelope signed with that key. */
static bool peer_send_confirmation_env(contact_t *contact, int idx,
                                       const uint8_t *env, size_t env_len, bool secured)
{
    reply_queue_t *rq = reply_queue_get(idx);
    if (!rq || !rq->valid) {
        ESP_LOGE(TAG, "[FAIL] RQ[%d] not valid: cannot send confirmation", idx);
        return false;
    }
    /* Session 50: After rotation, use old auth keys for peer-send */
    const uint8_t *auth_pub = rq->has_peer_auth ? rq->peer_auth_public : rq->rcv_auth_public;
    const uint8_t *auth_priv = rq->has_peer_auth ? rq->peer_auth_private : rq->rcv_auth_private;

    uint8_t *block = heap_caps_malloc(SMP_BLOCK_SIZE, MALLOC_CAP_8BIT);
    if (!block) return false;

    bool ok = true;
    if (secured) {
        ESP_LOGI(TAG, "   [FAST] Queue secured with LKEY already: no SKEY");
    } else {
        ESP_LOGI(TAG, "   [FAST] SKEY (SMP v%u)", peer_state.s.version);
        ok = peer_send_skey(block, pending_peer.queue_id, (uint8_t)pending_peer.queue_id_len,
                            auth_pub, auth_priv);
        ESP_LOGI(TAG, "   [FAST] %s", ok ? "SKEY accepted" : "SKEY failed");
    }
    if (ok) {
        smp_notify_ui_status("Sending confirmation...");
        ok = peer_send_envelope(block, pending_peer.queue_id, pending_peer.queue_id_len,
                                pending_peer.dh_public, contact->rcv_dh_secret,
                                contact->rcv_dh_public, auth_priv, env, env_len);
    }
    free(block);
    return ok;
}

/* The connInfo of our confirmations: x.info with our profile name. */
static int conn_info_json(char *out, size_t cap)
{
    char display_name[32];
    storage_get_display_name(display_name, sizeof(display_name));
    /* The name is escaped: a quote in it must not break the peer's x.info */
    return smp_chat_conn_info_json(out, cap, display_name);
}

bool pending_peer_secured = false;

bool send_agent_confirmation(contact_t *contact, int contact_idx, bool *fast_out) {
    if (fast_out) *fast_out = false;
    s_conf_err_set = false;
    bool secured = pending_peer_secured;
    pending_peer_secured = false;
    if (!peer_state.connected || !pending_peer.valid || !pending_peer.has_dh) {
        ESP_LOGE(TAG, "[FAIL] Cannot send CONF: not ready");
        return false;
    }
    if (contact_idx < 0 || contact_idx >= MAX_CONTACTS ||
        !contacts_db.contacts[contact_idx].active) {
        ESP_LOGE(TAG, "[FAIL] Invalid contact_idx %d", contact_idx);
        return false;
    }
    // Fast handshake only: the peer's queue must be sender-securable, we
    // secure it ourselves with SKEY before the confirmation (or LKEY did).
    if (!pending_peer_snd_secure) {
        ESP_LOGE(TAG, "[FAIL] Peer queue is not sender-securable (no q=m): not supported");
        return false;
    }
    if (!pending_peer.has_e2e) {
        ESP_LOGE(TAG, "[FAIL] No E2E keys from peer!");
        return false;
    }

    ESP_LOGI(TAG, "[SEND] Agent confirmation to queue %02x%02x%02x%02x... (%d bytes)",
             pending_peer.queue_id[0], pending_peer.queue_id[1],
             pending_peer.queue_id[2], pending_peer.queue_id[3], pending_peer.queue_id_len);

    // ========== AgentConnInfoReply: 'D' + NonEmpty SMPQueueInfo + connInfo ==========
    char conn_info[320];
    int json_len = conn_info_json(conn_info, sizeof(conn_info));
    if (json_len < 0) {
        ESP_LOGE(TAG, "[FAIL] ConnInfo does not fit");
        return false;
    }
    uint8_t agent_conn_info[512];
    int aci_len = 0;
    agent_conn_info[aci_len++] = 'D';
    agent_conn_info[aci_len++] = 0x01;  // 1 queue in list
    int qi_len = reply_queue_encode_info(contact_idx, &agent_conn_info[aci_len],
        (int)sizeof(agent_conn_info) - aci_len,
        (contact_hs_flags(contact_idx) & CONTACT_HS_RQ_SND_SECURE) != 0);
    if (qi_len < 0 || aci_len + qi_len + json_len > (int)sizeof(agent_conn_info)) {
        ESP_LOGE(TAG, "[FAIL] Failed to encode queue info!");
        return false;
    }
    aci_len += qi_len;
    memcpy(&agent_conn_info[aci_len], conn_info, (size_t)json_len);
    aci_len += json_len;

    // ========== E2E ratchet parameters, X3DH, ratchet ==========
    e2e_params_t *e2e_params = heap_caps_malloc(sizeof(e2e_params_t), MALLOC_CAP_8BIT);
    uint8_t *agent_msg = smp_big_alloc(E2E_ENC_CONFIRMATION_LENGTH);
    bool ok = false;
    if (!e2e_params || !agent_msg) goto done;
    if (!e2e_generate_params(e2e_params)) {
        ESP_LOGE(TAG, "[FAIL] Failed to generate E2E params!");
        goto done;
    }
    uint8_t e2e_encoded[1800];
    int e2e_len = e2e_encode_params(e2e_params, e2e_encoded);

    // Set the active ratchet/handshake slot before X3DH
    ratchet_set_active((uint8_t)contact_idx);
    handshake_set_active((uint8_t)contact_idx);

    smp_notify_ui_status("X3DH key agreement...");
    if (!ratchet_x3dh_sender(pending_peer.e2e_key1, pending_peer.e2e_key2,
                             &e2e_params->key1, &e2e_params->key2) ||
        !ratchet_init_sender(pending_peer.e2e_key2, &e2e_params->key2)) {
        ESP_LOGE(TAG, "[FAIL] X3DH or ratchet init failed!");
        goto done;
    }

    // ========== AgentConfirmation: version 'C' '1' e2eParams encConnInfo ==========
    size_t amp = 0;
    agent_msg[amp++] = (uint8_t)(pending_peer_agent_version >> 8);
    agent_msg[amp++] = (uint8_t)(pending_peer_agent_version & 0xFF);
    agent_msg[amp++] = 'C';
    agent_msg[amp++] = '1';
    memcpy(&agent_msg[amp], e2e_encoded, (size_t)e2e_len);
    amp += (size_t)e2e_len;
    size_t enc_len = 0;
    if (ratchet_encrypt(agent_conn_info, (size_t)aci_len, &agent_msg[amp], &enc_len,
                        E2E_ENC_CONN_INFO_LENGTH) != 0 ||
        amp + enc_len > E2E_ENC_CONFIRMATION_LENGTH) {
        ESP_LOGE(TAG, "[FAIL] Ratchet encrypt failed!");
        goto done;
    }
    amp += enc_len;

    if (peer_send_confirmation_env(contact, contact_idx, agent_msg, amp, secured)) {
        ESP_LOGI(TAG, "[SUCCESS] Confirmation accepted by the relay");
        smp_notify_ui_status("Waiting for peer...");
        // The peer counts this confirmation as our message 1:
        // our next message is 2, chained to its body's hash.
        handshake_set_confirmation_sent(agent_conn_info, (size_t)aci_len);
        peer_save_state((uint8_t)contact_idx);
        if (fast_out) *fast_out = true;
        ok = true;
    }

done:
    if (e2e_params) e2e_params_free(e2e_params);
    if (agent_msg) {
        sodium_memzero(agent_msg, E2E_ENC_CONFIRMATION_LENGTH);
        free(agent_msg);
    }
    sodium_memzero(agent_conn_info, sizeof(agent_conn_info));
    return ok;
}

bool peer_send_inviter_confirmation(contact_t *contact, int contact_idx,
                                    uint16_t agent_version)
{
    s_conf_err_set = false;
    if (!peer_state.connected || !pending_peer.valid || !pending_peer.has_dh ||
        !pending_peer_snd_secure) {
        ESP_LOGE(TAG, "[FAIL] Cannot send our confirmation: peer queue not ready");
        return false;
    }
    char conn_info[320];
    int json_len = conn_info_json(conn_info, sizeof(conn_info));
    if (json_len < 0) return false;

    /* AgentConnInfo: 'I' + connInfo */
    uint8_t body[1 + 320];
    body[0] = 'I';
    memcpy(&body[1], conn_info, (size_t)json_len);
    size_t body_len = 1 + (size_t)json_len;

    uint8_t *agent_msg = smp_big_alloc(E2E_ENC_CONFIRMATION_LENGTH);
    if (!agent_msg) return false;
    bool ok = false;

    /* AgentConfirmation without e2e params: version 'C' '0' encConnInfo,
     * encrypted with the ratchet the joining party's confirmation started */
    ratchet_set_active((uint8_t)contact_idx);
    handshake_set_active((uint8_t)contact_idx);
    size_t amp = 0;
    agent_msg[amp++] = (uint8_t)(agent_version >> 8);
    agent_msg[amp++] = (uint8_t)(agent_version & 0xFF);
    agent_msg[amp++] = 'C';
    agent_msg[amp++] = '0';
    size_t enc_len = 0;
    if (ratchet_encrypt(body, body_len, &agent_msg[amp], &enc_len,
                        E2E_ENC_CONN_INFO_LENGTH) != 0 ||
        amp + enc_len > E2E_ENC_CONFIRMATION_LENGTH) {
        ESP_LOGE(TAG, "[FAIL] Ratchet encrypt failed!");
        goto done;
    }
    amp += enc_len;

    if (peer_send_confirmation_env(contact, contact_idx, agent_msg, amp, false)) {
        ESP_LOGI(TAG, "[SUCCESS] Our confirmation accepted by the relay");
        handshake_set_confirmation_sent(body, body_len);
        peer_save_state((uint8_t)contact_idx);
        ok = true;
    }

done:
    sodium_memzero(agent_msg, E2E_ENC_CONFIRMATION_LENGTH);
    free(agent_msg);
    sodium_memzero(body, sizeof(body));
    return ok;
}

bool peer_send_invitation(const uint8_t *queue_id, int queue_id_len,
                          const uint8_t queue_dh[32], const uint8_t *env, size_t env_len)
{
    s_conf_err_set = false;
    if (!peer_state.connected) return false;
    uint8_t eph_pub[32], eph_sec[32];
    crypto_box_keypair(eph_pub, eph_sec);
    uint8_t *block = heap_caps_malloc(SMP_BLOCK_SIZE, MALLOC_CAP_8BIT);
    bool ok = block && peer_send_envelope(block, queue_id, queue_id_len, queue_dh,
                                          eph_sec, eph_pub, NULL, env, env_len);
    free(block);
    sodium_memzero(eph_sec, sizeof(eph_sec));
    return ok;
}

int peer_link_data(uint8_t *block, const uint8_t *link_id, uint8_t link_id_len,
                   const uint8_t *auth_pub, const uint8_t *auth_priv, smp_lnk_t *out)
{
    if (!peer_state.connected || !block || !out) return -1;
    uint8_t corr[SMP_CORR_ID_LEN];
    if (sg_entropy_fill(corr, sizeof(corr)) != SG_ENTROPY_OK) return -1;
    uint8_t body[128];
    int body_len = auth_pub
        ? smp_cmd_lkey_body(body, sizeof(body), corr, link_id, link_id_len, auth_pub)
        : smp_cmd_lget_body(body, sizeof(body), corr, link_id, link_id_len);
    if (body_len < 0) return -1;

    uint8_t trans[1 + crypto_sign_BYTES + 128];
    int tlen;
    if (auth_pub) {
        uint8_t to_sign[1 + 32 + 128];
        int sign_len = smp_cmd_authorized(to_sign, sizeof(to_sign), peer_state.s.session_id,
                                          body, (size_t)body_len);
        if (sign_len < 0) return -1;
        uint8_t sig[crypto_sign_BYTES];
        crypto_sign_detached(sig, NULL, to_sign, (unsigned long long)sign_len, auth_priv);
        tlen = smp_cmd_transmission(trans, sizeof(trans), sig, crypto_sign_BYTES,
                                    body, (size_t)body_len);
    } else {
        tlen = smp_cmd_transmission(trans, sizeof(trans), NULL, 0, body, (size_t)body_len);
    }
    if (tlen < 0) return -1;
    if (smp_write_command_block(peer_state.s.tls, block, trans, (size_t)tlen) != 0) return -1;

    int content_len = smp_read_block(peer_state.s.tls, block, 15000);
    const uint8_t *cmd;
    int cmd_len;
    if (content_len < 0 || smp_response_command(block + 2, content_len, &cmd, &cmd_len) != 0)
        return -1;
    if (smp_cmd_parse_lnk(cmd, cmd_len, out) == 0) return 0;
    smp_err_t err;
    if (smp_cmd_parse_err(cmd, cmd_len, &err) == 0) {
        ESP_LOGW(TAG, "   [WARN] link data refused: ERR %s", err.code);
        return err.kind == SMP_ERR_AUTH ? -3 : -2;
    }
    return -2;
}

// ============== Send Chat Message ==============

bool peer_send_chat_message(contact_t *contact, const char *message) {
    return peer_send_chat_message_ex(contact, message, NULL) == PEER_SEND_OK;
}

peer_send_result_t peer_send_chat_message_ex(contact_t *contact, const char *message,
                                             const char *msg_id) {
    // Load correct peer state for THIS contact
    if (!peer_prepare_for_contact(contact)) {
        ESP_LOGE(TAG, "[FAIL] peer_send_chat_message: peer_prepare failed!");
        return PEER_SEND_FAILED;
    }

    // Reconnect to peer if needed
    if (!peer_state.connected) {
        if (peer_state.last_host[0] == '\0' || peer_state.last_port == 0) {
            ESP_LOGE(TAG, "[FAIL] peer_send_chat_message: no saved peer host/port!");
            return PEER_SEND_FAILED;
        }
        ESP_LOGI(TAG, "   [SYNC] Reconnecting to peer server...");
        if (!peer_reconnect()) {
            ESP_LOGE(TAG, "[FAIL] peer_send_chat_message: reconnect failed!");
            return PEER_SEND_NO_CONNECTION;     /* nothing encrypted yet */
        }
        ESP_LOGI(TAG, "   [OK] Peer reconnected!");
        ESP_LOGI(TAG, "   New peer session ID prefix: %02x%02x%02x%02x",
                 peer_state.s.session_id[0], peer_state.s.session_id[1],
                 peer_state.s.session_id[2], peer_state.s.session_id[3]);
    }

    if (!pending_peer.valid || !pending_peer.has_dh) {
        ESP_LOGE(TAG, "[FAIL] peer_send_chat_message: no pending peer data!");
        return PEER_SEND_FAILED;
    }

    uint8_t *block = heap_caps_malloc(SMP_BLOCK_SIZE, MALLOC_CAP_8BIT);
    if (!block) {
        ESP_LOGE(TAG, "[FAIL] peer_send_chat_message: malloc failed!");
        return PEER_SEND_FAILED;
    }

    uint8_t our_dh_private[32];
    uint8_t our_dh_public[32];

    // Resolve per-contact auth key and DH keys
    int msg_cidx = (contact >= &contacts_db.contacts[0] &&
                    contact < &contacts_db.contacts[MAX_CONTACTS])
                   ? (int)(contact - &contacts_db.contacts[0]) : -1;
    const uint8_t *msg_auth_private =
        peer_send_keys(contact, msg_cidx, our_dh_private, our_dh_public);

    if (!msg_auth_private) {
        ESP_LOGE(TAG, "[FAIL] peer_send_chat_message: no reply queue for this contact");
        sodium_memzero(our_dh_private, sizeof(our_dh_private));
        free(block);
        return PEER_SEND_FAILED;
    }

    /* from here the message is encrypted (the ratchet moves) and written */
    handshake_use_chat_msg_id(msg_id);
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

    handshake_use_chat_msg_id(NULL);
    if (!ok) peer_note_send_failure(contact);
    sodium_memzero(our_dh_private, sizeof(our_dh_private));
    free(block);
    return ok ? PEER_SEND_OK : PEER_SEND_FAILED;
}

peer_send_result_t peer_send_chat_json(contact_t *contact, const char *json, size_t len) {
    return peer_send_chat_json_as(contact, json, len, NULL);
}

peer_send_result_t peer_send_chat_json_as(contact_t *contact, const char *json, size_t len,
                                          const char *msg_id) {
    if (!json || !len) return PEER_SEND_FAILED;
    handshake_use_chat_body(json, len);
    peer_send_result_t r = peer_send_chat_message_ex(contact, "", msg_id);
    handshake_use_chat_body(NULL, 0);   /* also when nothing was sent */
    return r;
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
        ESP_LOGI(TAG, "   [SYNC] Reconnecting to peer server...");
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
    const uint8_t *rcpt_auth_private =
        peer_send_keys(contact, rcpt_cidx, our_dh_private, our_dh_public);

    if (!rcpt_auth_private) {
        ESP_LOGE(TAG, "[FAIL] peer_send_receipt: no reply queue for this contact");
        sodium_memzero(our_dh_private, sizeof(our_dh_private));
        free(block);
        return false;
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

    if (!ok) peer_note_send_failure(contact);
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
        ESP_LOGI(TAG, "   [SYNC] Reconnecting to peer server...");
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
    const uint8_t *auth_private =
        peer_send_keys(contact, cidx, our_dh_private, our_dh_public);

    if (!auth_private) {
        ESP_LOGE(TAG, "[FAIL] peer_send_raw_agent_msg: no reply queue for this contact");
        sodium_memzero(our_dh_private, sizeof(our_dh_private));
        free(block);
        return false;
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
        true, label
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

    if (!ok) peer_note_send_failure(contact);
    sodium_memzero(our_dh_private, sizeof(our_dh_private));
    free(block);
    return ok;
}

bool peer_send_ratchet_key(contact_t *contact, const uint8_t *envelope, int envelope_len,
                           size_t info_off)
{
    if (!peer_prepare_for_contact(contact)) {
        ESP_LOGE(TAG, "[FAIL] peer_send_ratchet_key: peer_prepare failed!");
        return false;
    }
    if (!peer_state.connected) {
        if (peer_state.last_host[0] == '\0' || peer_state.last_port == 0 || !peer_reconnect()) {
            ESP_LOGE(TAG, "[FAIL] peer_send_ratchet_key: no connection to the peer's relay");
            return false;
        }
    }
    if (!pending_peer.valid || !pending_peer.has_dh) {
        ESP_LOGE(TAG, "[FAIL] peer_send_ratchet_key: no pending peer data!");
        return false;
    }

    uint8_t *block = heap_caps_malloc(SMP_BLOCK_SIZE, MALLOC_CAP_8BIT);
    if (!block) return false;

    uint8_t our_dh_private[32];
    uint8_t our_dh_public[32];
    int cidx = (contact >= &contacts_db.contacts[0] &&
                contact < &contacts_db.contacts[MAX_CONTACTS])
               ? (int)(contact - &contacts_db.contacts[0]) : -1;
    const uint8_t *auth_private =
        peer_send_keys(contact, cidx, our_dh_private, our_dh_public);
    if (!auth_private) {
        ESP_LOGE(TAG, "[FAIL] peer_send_ratchet_key: no reply queue for this contact");
        sodium_memzero(our_dh_private, sizeof(our_dh_private));
        free(block);
        return false;
    }

    bool ok = send_ratchet_key_message(
        peer_state.s.tls, block, peer_state.s.session_id,
        pending_peer.queue_id, pending_peer.queue_id_len,
        pending_peer.dh_public, our_dh_private, our_dh_public,
        auth_private, envelope, envelope_len, info_off);

    if (!ok && handshake_has_retry_pending()) {
        ESP_LOGW(TAG, "Ratchet key write failed - reconnect + retry...");
        peer_disconnect();
        if (peer_reconnect())
            ok = handshake_retry_send(peer_state.s.tls, block, peer_state.s.session_id);
    }

    if (!ok) peer_note_send_failure(contact);
    sodium_memzero(our_dh_private, sizeof(our_dh_private));
    free(block);
    return ok;
}

// ============== Queue Switch Started by the Peer (agent 8) ==============
/*
 * The peer moves the queue we send to (its receive queue) to another relay:
 *   QADD [(newQueueUri, Just replacedAddr)]   on our receive queue
 * We, the queue sender, with agent version 8 (rpcAddress):
 *   1. make a sender key and a DH key pair for the new queue,
 *   2. secure it with SKEY,
 *   3. send a confirmation without connInfo on it: PHEmpty +
 *      AgentConfirmation {agentVersion, e2eEncryption_ = Nothing, ""},
 *      our new DH public key in the envelope header,
 *   4. send QEND [replacedAddr] on the old queue (on the new one only if
 *      that fails), and send everything after that to the new queue.
 * The peer never sends QKEY, QUSE or QTEST in this flow.
 *
 * Until the switch is complete its keys are kept in NVS "sws_XX", so a
 * repeated QADD (the device restarted before the ACK) reuses them and the
 * relay takes the same SKEY again.
 */

#define PEER_SWS_MAGIC 0x53
typedef struct {
    uint8_t magic;
    uint8_t sid[24];
    uint8_t sid_len;
    peer_send_keys_t keys;
} peer_switch_rec_t;

typedef struct {
    const uint8_t *p;
    size_t n;
    size_t o;
    bool bad;
} rd_t;

static uint8_t rd_u8(rd_t *r)
{
    if (r->o + 1 > r->n) { r->bad = true; return 0; }
    return r->p[r->o++];
}

static const uint8_t *rd_bytes(rd_t *r, size_t len)
{
    if (r->o + len > r->n) { r->bad = true; return NULL; }
    const uint8_t *b = &r->p[r->o];
    r->o += len;
    return b;
}

/* SMPServer: hosts (count, then shortStrings), port, keyHash. Every host
 * kind is noted in *hosts; the one to use is smp_hosts_use(). */
static void rd_server(rd_t *r, smp_hosts_t *hosts, int *port, uint8_t key_hash[32])
{
    memset(hosts, 0, sizeof(*hosts));
    uint8_t n_hosts = rd_u8(r);
    if (n_hosts == 0) r->bad = true;
    for (uint8_t i = 0; i < n_hosts && !r->bad; i++) {
        uint8_t hl = rd_u8(r);
        const uint8_t *h = rd_bytes(r, hl);
        if (h) smp_hosts_add(hosts, (const char *)h, hl);
    }
    uint8_t pl = rd_u8(r);
    const uint8_t *ps = rd_bytes(r, pl);
    int pv = 0;
    for (uint8_t i = 0; ps && i < pl; i++) {
        if (ps[i] < '0' || ps[i] > '9') { r->bad = true; break; }
        pv = pv * 10 + (ps[i] - '0');
        if (pv > 65535) { r->bad = true; break; }
    }
    *port = pl == 0 ? 5223 : pv;
    uint8_t kl = rd_u8(r);
    const uint8_t *kh = rd_bytes(r, kl);
    if (kl != 32 || !kh) { r->bad = true; return; }
    memcpy(key_hash, kh, 32);
    if (!smp_hosts_use(hosts)) r->bad = true;
}

/* The confirmation on the new queue (step 3), SEND signed with the new key */
static bool peer_send_switch_confirmation(uint8_t *block, const uint8_t *sid, uint8_t sid_len,
                                          const uint8_t peer_dh[32], const peer_send_keys_t *k)
{
    /* ClientMessage: PHEmpty + AgentConfirmation {version 'C' Nothing ""} */
    uint8_t cm[5] = { '_', (uint8_t)(SMP_AGENT_VERSION_MAX >> 8),
                      (uint8_t)(SMP_AGENT_VERSION_MAX & 0xFF), 'C', '0' };

    const size_t plen = E2E_ENC_CONFIRMATION_LENGTH;
    uint8_t *padded = heap_caps_malloc(plen, MALLOC_CAP_SPIRAM);
    /* header(2 + 1 + 1 + 44) + nonce(24) + ciphertext + MAC */
    const size_t env_cap = 48 + 24 + plen + crypto_box_MACBYTES;
    uint8_t *env = heap_caps_malloc(env_cap, MALLOC_CAP_SPIRAM);
    const size_t send_cap = env_cap + 128;
    uint8_t *send_body = heap_caps_malloc(send_cap, MALLOC_CAP_SPIRAM);
    uint8_t *to_sign = heap_caps_malloc(1 + 32 + send_cap, MALLOC_CAP_SPIRAM);
    uint8_t *trans = heap_caps_malloc(send_cap + 1 + crypto_sign_BYTES + 8, MALLOC_CAP_SPIRAM);
    bool ok = false;
    if (!padded || !env || !send_body || !to_sign || !trans) goto out;

    padded[0] = 0;
    padded[1] = sizeof(cm);
    memcpy(&padded[2], cm, sizeof(cm));
    memset(&padded[2 + sizeof(cm)], '#', plen - 2 - sizeof(cm));

    size_t e = 0;
    env[e++] = 0x00;                      /* phVersion: SMP client version 4 */
    env[e++] = SMP_CLIENT_VERSION_QUEUE_INFO;
    env[e++] = '1';                       /* Just e2ePubKey */
    env[e++] = 44;
    memcpy(&env[e], X25519_SPKI_HEADER, 12);
    e += 12;
    memcpy(&env[e], k->dh_public, 32);
    e += 32;
    uint8_t *nonce = &env[e];
    if (sg_entropy_fill(nonce, 24) != SG_ENTROPY_OK) goto out;
    e += 24;
    if (crypto_box_easy(&env[e], padded, plen, nonce, peer_dh, k->dh_secret) != 0) goto out;
    e += plen + crypto_box_MACBYTES;

    uint8_t corr[SMP_CORR_ID_LEN];
    if (sg_entropy_fill(corr, sizeof(corr)) != SG_ENTROPY_OK) goto out;
    int sbp = smp_cmd_send_head(send_body, send_cap, corr, sid, sid_len, true);
    if (sbp < 0 || !smp_cmd_send_fits(e) || (size_t)sbp + e > send_cap) goto out;
    memcpy(&send_body[sbp], env, e);
    sbp += (int)e;

    int sign_len = smp_cmd_authorized(to_sign, 1 + 32 + send_cap, peer_state.s.session_id,
                                      send_body, (size_t)sbp);
    if (sign_len < 0) goto out;
    uint8_t sig[crypto_sign_BYTES];
    crypto_sign_detached(sig, NULL, to_sign, (unsigned long long)sign_len, k->auth_private);
    int tlen = smp_cmd_transmission(trans, send_cap + 1 + crypto_sign_BYTES + 8,
                                    sig, crypto_sign_BYTES, send_body, (size_t)sbp);
    if (tlen < 0) goto out;

    if (smp_write_command_block(peer_state.s.tls, block, trans, tlen) != 0) goto out;
    int content_len = smp_read_block(peer_state.s.tls, block, 10000);
    const uint8_t *cmd;
    int cmd_len;
    if (content_len >= 0 && smp_response_command(block + 2, content_len, &cmd, &cmd_len) == 0) {
        if (cmd_len == 2 && cmd[0] == 'O' && cmd[1] == 'K') {
            ok = true;
        } else {
            smp_err_t err;
            if (smp_cmd_parse_err(cmd, cmd_len, &err) == 0)
                ESP_LOGW(TAG, "   [ROT] confirmation on the new queue: ERR %s", err.code);
        }
    }

out:
    if (padded) { sodium_memzero(padded, plen); heap_caps_free(padded); }
    if (env) heap_caps_free(env);
    if (send_body) heap_caps_free(send_body);
    if (to_sign) heap_caps_free(to_sign);
    if (trans) heap_caps_free(trans);
    return ok;
}

bool peer_switch_send_queue(int idx, const uint8_t *payload, size_t len)
{
    if (idx < 0 || idx >= MAX_CONTACTS || !contacts_db.contacts[idx].active) return false;
    contact_t *contact = &contacts_db.contacts[idx];

    /* ---- Parse: count, then the first (newQueueUri, Maybe SndQAddr) ---- */
    rd_t r = { .p = payload, .n = len };
    uint8_t count = rd_u8(&r);
    if (count == 0) r.bad = true;
    uint8_t vh_min = rd_u8(&r), vl_min = rd_u8(&r);
    uint8_t vh_max = rd_u8(&r), vl_max = rd_u8(&r);
    uint16_t vmin = (uint16_t)(vh_min << 8 | vl_min), vmax = (uint16_t)(vh_max << 8 | vl_max);
    smp_hosts_t hosts;
    int port = 0;
    uint8_t key_hash[32];
    rd_server(&r, &hosts, &port, key_hash);
    const char *host = smp_hosts_use(&hosts);
    uint8_t sid_len = rd_u8(&r);
    const uint8_t *sid = rd_bytes(&r, sid_len);
    uint8_t dh_len = rd_u8(&r);
    const uint8_t *dh = rd_bytes(&r, dh_len);
    char mode = 0;
    if (!r.bad && r.o < r.n && strchr("MCTF", (char)r.p[r.o])) mode = (char)r.p[r.o++];
    uint8_t has_old = rd_u8(&r);
    size_t old_start = r.o;
    smp_hosts_t old_hosts;
    int old_port = 0;
    uint8_t old_kh[32];
    const uint8_t *old_sid = NULL;
    uint8_t old_sid_len = 0;
    if (has_old == '1') {
        rd_server(&r, &old_hosts, &old_port, old_kh);
        old_sid_len = rd_u8(&r);
        old_sid = rd_bytes(&r, old_sid_len);
    }
    size_t old_end = r.o;

    if (r.bad || !sid || sid_len == 0 || sid_len > 24 || !dh || dh_len != 44 ||
        memcmp(dh, X25519_SPKI_HEADER, 12) != 0) {
        ESP_LOGW(TAG, "[ROT] QADD from contact [%d] malformed, ignored", idx);
        return false;
    }
    if (has_old != '1' || !old_sid) {
        ESP_LOGW(TAG, "[ROT] QADD from contact [%d] without the replaced queue: not supported", idx);
        return false;
    }
    if (vmin > SMP_CLIENT_VERSION_QUEUE_INFO || vmax < SMP_CLIENT_VERSION_QUEUE_INFO) {
        ESP_LOGW(TAG, "[ROT] QADD from contact [%d]: queue version %u-%u not supported",
                 idx, vmin, vmax);
        return false;
    }
    if (mode != 'M' && mode != 'T') {
        ESP_LOGW(TAG, "[ROT] QADD from contact [%d]: new queue is not sender-securable", idx);
        return false;
    }

    /* ---- The replaced queue must be the one we send to ---- */
    if (!peer_load_state((uint8_t)idx)) return false;
    if (pending_peer.queue_id_len == sid_len &&
        memcmp(pending_peer.queue_id, sid, sid_len) == 0) {
        ESP_LOGI(TAG, "[ROT] QADD from contact [%d] repeated: already switched", idx);
        return true;
    }
    if (pending_peer.queue_id_len != old_sid_len ||
        memcmp(pending_peer.queue_id, old_sid, old_sid_len) != 0) {
        ESP_LOGW(TAG, "[ROT] QADD from contact [%d] replaces a queue we do not send to, ignored", idx);
        return false;
    }

    ESP_LOGI(TAG, "[ROT] Contact [%d] moves our send queue: %s:%d -> %s:%d",
             idx, peer_state.last_host, pending_peer.port, host ? host : "?", port);
    smp_notify_ui_status("Contact changes relay...");

    /* ---- Keys: reuse those of an unfinished switch to the same queue ---- */
    char sws_key[12];
    snprintf(sws_key, sizeof(sws_key), "sws_%02x", idx);
    peer_switch_rec_t *rec = heap_caps_calloc(1, sizeof(*rec), MALLOC_CAP_SPIRAM);
    if (!rec) return false;
    size_t got = 0;
    bool reuse = smp_storage_exists(sws_key) &&
                 smp_storage_load_blob(sws_key, rec, sizeof(*rec), &got) == ESP_OK &&
                 got == sizeof(*rec) && rec->magic == PEER_SWS_MAGIC &&
                 rec->sid_len == sid_len && memcmp(rec->sid, sid, sid_len) == 0;
    if (!reuse) {
        sodium_memzero(rec, sizeof(*rec));
        rec->magic = PEER_SWS_MAGIC;
        memcpy(rec->sid, sid, sid_len);
        rec->sid_len = sid_len;
        rec->keys.magic = PEER_SNDK_MAGIC;
        crypto_sign_keypair(rec->keys.auth_public, rec->keys.auth_private);
        crypto_box_keypair(rec->keys.dh_public, rec->keys.dh_secret);
        /* Write before send: the relay must never hold a key we lost */
        if (smp_storage_save_blob_sync(sws_key, rec, sizeof(*rec)) != ESP_OK) {
            ESP_LOGE(TAG, "[ROT] switch keys not saved, not switching");
            sodium_memzero(rec, sizeof(*rec));
            heap_caps_free(rec);
            return false;
        }
    }

    /* ---- The new peer queue ---- */
    peer_queue_t old_peer = pending_peer;
    peer_queue_t new_peer = pending_peer;
    peer_queue_set_hosts(&new_peer, &hosts);
    new_peer.port = port;
    memcpy(new_peer.key_hash, key_hash, 32);
    memset(new_peer.queue_id, 0, sizeof(new_peer.queue_id));
    memcpy(new_peer.queue_id, sid, sid_len);
    new_peer.queue_id_len = sid_len;
    memcpy(new_peer.dh_public, &dh[12], 32);
    new_peer.has_dh = 1;

    bool ok = false;
    uint8_t *block = heap_caps_malloc(SMP_BLOCK_SIZE, MALLOC_CAP_8BIT);
    if (block && peer_connect(peer_queue_host(&new_peer), new_peer.port, new_peer.key_hash, idx)) {
        ok = peer_send_skey(block, sid, sid_len, rec->keys.auth_public, rec->keys.auth_private);
        if (!ok) ESP_LOGW(TAG, "[ROT] SKEY on the new queue failed");
        ok = ok && peer_send_switch_confirmation(block, sid, sid_len, new_peer.dh_public,
                                                 &rec->keys);
    }
    if (block) free(block);
    if (!ok) {
        /* The peer's QADD is redelivered if we fail before the ACK; the
         * keys stay for that retry */
        ESP_LOGE(TAG, "[ROT] Contact [%d]: switch to the new queue failed", idx);
        sodium_memzero(rec, sizeof(*rec));
        heap_caps_free(rec);
        smp_notify_ui_status("Relay change failed");
        return false;
    }
    ESP_LOGI(TAG, "[ROT] Contact [%d]: new queue secured and confirmed", idx);

    /* ---- QEND [replaced address] on the old queue ---- */
    size_t addr_len = old_end - old_start;
    size_t qe_len = 3 + addr_len;
    uint8_t *qe = heap_caps_malloc(qe_len, MALLOC_CAP_SPIRAM);
    bool qend_old = false;
    if (qe) {
        qe[0] = 'Q';
        qe[1] = 'E';
        qe[2] = 1;
        memcpy(&qe[3], &payload[old_start], addr_len);
        qend_old = peer_send_raw_agent_msg(contact, qe, (int)qe_len, "QEND");
    }

    /* ---- From now on: the new queue ---- */
    char sndk[12];
    sndk_key(idx, sndk, sizeof(sndk));
    pending_peer = new_peer;
    bool saved = smp_storage_save_blob_sync(sndk, &rec->keys, sizeof(rec->keys)) == ESP_OK &&
                 peer_save_state((uint8_t)idx);
    if (saved) {
        smp_storage_delete(sws_key);
        s_sndk = rec->keys;
        s_sndk_idx = idx;
    } else {
        ESP_LOGE(TAG, "[ROT] Contact [%d]: new queue not saved", idx);
        pending_peer = old_peer;
    }

    if (saved && !qend_old && qe) {
        ESP_LOGW(TAG, "[ROT] QEND on the old queue failed, sent on the new one");
        peer_send_raw_agent_msg(contact, qe, (int)qe_len, "QEND");
    }
    if (qe) heap_caps_free(qe);
    sodium_memzero(rec, sizeof(*rec));
    heap_caps_free(rec);
    sodium_memzero(&old_peer, sizeof(old_peer));
    sodium_memzero(&new_peer, sizeof(new_peer));

    if (saved) {
        ESP_LOGI(TAG, "[ROT] Contact [%d] now receives our messages on %s:%d", idx,
                 host ? host : "?", port);
        smp_notify_ui_status("Contact changed relay");
    }
    return saved;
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
    ESP_LOGI(TAG, "   queueId: %02x%02x%02x%02x... (%d)",
             pending_peer.queue_id[0], pending_peer.queue_id[1],
             pending_peer.queue_id[2], pending_peer.queue_id[3],
             pending_peer.queue_id_len);
    return true;
}

bool peer_load_state(uint8_t contact_idx) {
    char key[12];
    snprintf(key, sizeof(key), "peer_%02x", contact_idx);

    if (!smp_storage_exists(key)) {
        ESP_LOGI(TAG, "peer_load_state: '%s' not found", key);
        return false;
    }

    size_t loaded_len = 0;
    peer_queue_t loaded;
    memset(&loaded, 0, sizeof(loaded));
    esp_err_t ret = smp_storage_load_blob(key, &loaded, sizeof(peer_queue_t), &loaded_len);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "[FAIL] peer_load_state('%s') FAILED: %s", key, esp_err_to_name(ret));
        return false;
    }

    if (loaded_len == PEER_QUEUE_V1_SIZE) {
        memset(loaded.onion_host, 0, sizeof(loaded.onion_host));   /* stored before Phone 18t */
    } else if (loaded_len != sizeof(peer_queue_t)) {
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
    sndk_load(contact_idx);

    // Set peer_state reconnect info so send functions can reconnect
    const char *use = peer_queue_host(&pending_peer);
    peer_set_target(use ? use : "", pending_peer.port, pending_peer.key_hash);

    ESP_LOGI(TAG, "[LOAD] Peer state restored: '%s' (%zu bytes)", key, loaded_len);
    ESP_LOGI(TAG, "   queueId: %02x%02x%02x%02x... (%d)",
             pending_peer.queue_id[0], pending_peer.queue_id[1],
             pending_peer.queue_id[2], pending_peer.queue_id[3],
             pending_peer.queue_id_len);
    ESP_LOGI(TAG, "   dh: %s, e2e: %s",
             pending_peer.has_dh ? "[OK]" : "[FAIL]",
             pending_peer.has_e2e ? "[OK]" : "[FAIL]");
    return true;
}