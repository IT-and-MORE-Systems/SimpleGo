/**
 * SimpleGo - smp_agent.c
 * SimpleX agent protocol layer implementation
 *
 * Copyright (c) 2025-2026 Sascha Dämgen, IT and More Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "smp_agent.h"
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "esp_log.h"
#include "mbedtls/gcm.h"
#include "smp_ratchet.h"
#include "smp_peer.h"
#include "mbedtls/sha256.h"
#include "sodium.h"
#include "smp_tasks.h"  // Session 32: UI notification
#include "smp_contacts.h"  // 35e: contacts_db for contact_idx computation
#include "smp_history.h"  // Session 37: encrypted chat history on SD
#include "smp_rotation.h" // Session 49: Queue Rotation (QADD/QKEY/QUSE/QTEST)
#include <time.h>          // Session 37: time(NULL) for history timestamps

#include "smp_contact_hs.h"  // fast handshake: is the PHEmpty confirmation allowed
#include "smp_chat_rx.h"     // chat message bodies: messages, edits, profile, calls
#include "smp_ratchet_sync.h" // ratchet resync: AgentRatchetKey, EREADY
#include "smp_storage.h"
#include "smp_types.h"
#include "smp_x448.h"
#include "smp_invite.h"   // inviting party: our one-time invitations
#include "smp_handshake.h" // handshake_set_active
#include "esp_heap_caps.h"

static const char *TAG = "SMP_AGENT";

// 35e: Current contact being processed (for UI routing)
static int s_agent_contact_idx = 0;

// ============================================================================
// Shared Ratchet Helpers
// ============================================================================

/**
 * Decrypt a ratchet message header using HKr then NHKr.
 *
 * @param em_header      EncMessageHeader data
 * @param em_header_len  Length of em_header
 * @param header_plain   OUT: decrypted header (caller must allocate eh_body_len + 16)
 * @param decrypt_mode   OUT: 0 = SameRatchet (HKr), 1 = AdvanceRatchet (NHKr)
 * @param eh_body_offset OUT: offset to body within em_header
 * @param eh_body_len    OUT: length of encrypted body
 * @return true on success
 */
static bool ratchet_header_try_decrypt(
    const uint8_t *em_header, uint16_t em_header_len,
    uint8_t *header_plain, int *decrypt_mode,
    int *eh_body_offset_out, uint16_t *eh_body_len_out)
{
    if (!ratchet_is_initialized()) {
        ESP_LOGE(TAG, "Ratchet NOT initialized");
        return false;
    }

    ratchet_state_t *rs = ratchet_get_state();

    // Parse EncMessageHeader structure
    uint16_t eh_version = (em_header[0] << 8) | em_header[1];
    const uint8_t *eh_iv   = &em_header[2];
    const uint8_t *eh_tag  = &em_header[18];

    uint16_t eh_body_len;
    int eh_body_offset;
    if (eh_version >= 3) {
        eh_body_len = (em_header[34] << 8) | em_header[35];
        eh_body_offset = 36;
    } else {
        eh_body_len = em_header[34];
        eh_body_offset = 35;
    }
    const uint8_t *eh_body = &em_header[eh_body_offset];

    ESP_LOGD(TAG, "ehVersion=%u, bodyLen=%u, bodyOff=%d", eh_version, eh_body_len, eh_body_offset);

    *eh_body_offset_out = eh_body_offset;
    *eh_body_len_out = eh_body_len;

    mbedtls_gcm_context gcm;
    int ret;
    bool decrypted = false;

    // Try 1: HKr (SameRatchet)
    mbedtls_gcm_init(&gcm);
    mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, rs->header_key_recv, 256);
    ret = mbedtls_gcm_auth_decrypt(&gcm, eh_body_len,
                eh_iv, 16, rs->assoc_data, 112,
                eh_tag, 16, eh_body, header_plain);
    mbedtls_gcm_free(&gcm);
    if (ret == 0) { decrypted = true; *decrypt_mode = 0; }

    // Try 2: NHKr (AdvanceRatchet)
    if (!decrypted) {
        mbedtls_gcm_init(&gcm);
        mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, rs->next_header_key_recv, 256);
        ret = mbedtls_gcm_auth_decrypt(&gcm, eh_body_len,
                    eh_iv, 16, rs->assoc_data, 112,
                    eh_tag, 16, eh_body, header_plain);
        mbedtls_gcm_free(&gcm);
        if (ret == 0) { decrypted = true; *decrypt_mode = 1; }
    }

    if (!decrypted) {
        ESP_LOGE(TAG, "Header decrypt FAILED (HKr + NHKr)");
    } else {
        ESP_LOGI(TAG, "");
        ESP_LOGI(TAG, "      +----------------------------------------------+");
        ESP_LOGI(TAG, "      |  [OK] HEADER DECRYPT SUCCESS! (%s)     |",
                 *decrypt_mode == 0 ? "SameRatchet" : "AdvanceRatchet");
        ESP_LOGI(TAG, "      +----------------------------------------------+");
    }

    return decrypted;
}

/**
 * Parse MsgHeader from decrypted header to extract peer DH key, PN, Ns.
 * Handles v2 and v3 formats including KEM field parsing.
 *
 * @param header_plain  Decrypted header plaintext
 * @param peer_dh       OUT: 56-byte peer DH public key
 * @param pn            OUT: previous chain message count
 * @param ns            OUT: current chain message number
 * @return true on success
 */
static bool ratchet_parse_msg_header(const uint8_t *header_plain,
                                      uint8_t *peer_dh, uint32_t *pn, uint32_t *ns)
{
    uint8_t key_len = header_plain[4];

    if (key_len != 68) {
        ESP_LOGE(TAG, "Unexpected DH key len %d (expected 68)", key_len);
        return false;
    }

    // DH key starts at offset 5, with 12-byte SPKI header + 56 bytes X448
    memcpy(peer_dh, &header_plain[17], 56);

    int mhp = 5 + key_len;
    uint16_t msg_version = (header_plain[2] << 8) | header_plain[3];

    // v3: KEM field parsing
    if (msg_version >= 3) {
        uint8_t kem_byte = header_plain[mhp];
        if (kem_byte == 0x30) {
            ESP_LOGD(TAG, "KEM: Nothing");
            mhp += 1;
        } else if (kem_byte == 0x31) {
            mhp += 1;
            uint8_t kem_state = header_plain[mhp++];
            ESP_LOGD(TAG, "KEM: Just, state=0x%02x", kem_state);
            if (kem_state == 0x50) {
                uint16_t pk_len = (header_plain[mhp] << 8) | header_plain[mhp + 1];
                mhp += 2 + pk_len;
            } else if (kem_state == 0x41) {
                uint16_t ct_len = (header_plain[mhp] << 8) | header_plain[mhp + 1];
                mhp += 2 + ct_len;
                uint16_t pk_len = (header_plain[mhp] << 8) | header_plain[mhp + 1];
                mhp += 2 + pk_len;
            }
        } else {
            ESP_LOGW(TAG, "Unknown KEM tag: 0x%02x", kem_byte);
            mhp += 1;
        }
    }

    *pn = (header_plain[mhp] << 24) | (header_plain[mhp + 1] << 16) |
          (header_plain[mhp + 2] << 8) | header_plain[mhp + 3];
    mhp += 4;
    *ns = (header_plain[mhp] << 24) | (header_plain[mhp + 1] << 16) |
          (header_plain[mhp + 2] << 8) | header_plain[mhp + 3];

    ESP_LOGD(TAG, "PN=%" PRIu32 ", Ns=%" PRIu32 "", *pn, *ns);
    return true;
}

/**
 * Full ratchet decrypt pipeline: header decrypt -> parse -> body decrypt.
 *
 * @param erm_data      Start of EncRatchetMessage data
 * @param erm_len       Length of EncRatchetMessage
 * @param original_len  Original message length (for bounds checking)
 * @param client_msg    Base pointer of client message (for body offset calc)
 * @param body_out      OUT: decrypted body (caller must free!)
 * @param body_out_len  OUT: decrypted body length
 * @param body_alloc_len OUT: allocated size of *body_out (caller wipes this many bytes)
 * @return true on success
 */
static bool ratchet_decrypt_message(
    const uint8_t *client_msg, size_t original_len,
    size_t erm_offset,
    uint8_t **body_out, size_t *body_out_len, size_t *body_alloc_len)
{
    *body_out = NULL;
    *body_out_len = 0;
    *body_alloc_len = 0;

    const uint8_t *erm = client_msg + erm_offset;

    // Parse EncRatchetMessage structure
    // v3: 2-byte emHeader length prefix
    uint16_t em_header_len = (erm[0] << 8) | erm[1];
    const uint8_t *em_header = &erm[2];

    ESP_LOGD(TAG, "EncRatchetMessage: emHeader len=%u", em_header_len);

    // Pre-parse eh_body_len for correct allocation size
    int eh_body_offset, decrypt_mode;
    uint16_t eh_body_len;
    {
        uint16_t eh_ver = (em_header[0] << 8) | em_header[1];
        if (eh_ver >= 3) {
            eh_body_len = (em_header[34] << 8) | em_header[35];
        } else {
            eh_body_len = em_header[34];
        }
    }

    size_t header_plain_size = (size_t)eh_body_len + 16;
    uint8_t *header_plain = malloc(header_plain_size);
    if (!header_plain) return false;

    if (!ratchet_header_try_decrypt(em_header, em_header_len,
                                     header_plain, &decrypt_mode,
                                     &eh_body_offset, &eh_body_len)) {
        sodium_memzero(header_plain, header_plain_size);
        free(header_plain);
        return false;
    }

    // Parse MsgHeader
    uint8_t peer_dh[56];
    uint32_t hdr_pn, hdr_ns;
    if (!ratchet_parse_msg_header(header_plain, peer_dh, &hdr_pn, &hdr_ns)) {
        sodium_memzero(header_plain, header_plain_size);
        free(header_plain);
        return false;
    }

    // Session 46 Teil E: Parse PQ KEM fields from decrypted header
    // and feed to ratchet state machine BEFORE body decrypt.
    {
        parsed_msg_header_t pq_hdr;
        if (pq_header_deserialize(header_plain, eh_body_len, &pq_hdr) == 0) {
            ratchet_set_recv_pq(&pq_hdr);
            if (pq_hdr.kem_tag != PQ_KEM_NOTHING) {
                ESP_LOGI(TAG, "PQ: KEM tag=0x%02x pk_valid=%d ct_valid=%d",
                         pq_hdr.kem_tag, pq_hdr.kem_pk_valid, pq_hdr.kem_ct_valid);
            }
        } else {
            ratchet_set_recv_pq(NULL);
        }
    }

    // Body decrypt
    const uint8_t *body_auth_tag = em_header + em_header_len;
    const uint8_t *body_data = em_header + em_header_len + 16;

    size_t body_offset_in_msg = (size_t)(body_data - client_msg);
    if (body_offset_in_msg >= original_len) {
        ESP_LOGE(TAG, "emBody exceeds message bounds");
        sodium_memzero(header_plain, header_plain_size);
        free(header_plain);
        return false;
    }
    size_t body_data_len = original_len - body_offset_in_msg;

    // Verify auth tag is also in bounds
    size_t auth_offset_in_msg = (size_t)(body_auth_tag - client_msg);
    if (auth_offset_in_msg + 16 > original_len) {
        ESP_LOGE(TAG, "emAuthTag exceeds message bounds");
        sodium_memzero(header_plain, header_plain_size);
        free(header_plain);
        return false;
    }

    ESP_LOGD(TAG, "Body decrypt: len=%zu", body_data_len);

    size_t body_plain_size = body_data_len + 16;
    uint8_t *body_plain = malloc(body_plain_size);
    if (!body_plain) {
        sodium_memzero(header_plain, header_plain_size);
        free(header_plain);
        return false;
    }

    size_t body_plain_len = 0;
    int ret = ratchet_decrypt_body(
        decrypt_mode == 0 ? RATCHET_MODE_SAME : RATCHET_MODE_ADVANCE,
        peer_dh, hdr_pn, hdr_ns,
        em_header, (size_t)em_header_len,
        body_auth_tag, body_data, body_data_len,
        body_plain, &body_plain_len);

    sodium_memzero(header_plain, header_plain_size);
    free(header_plain);

    if (ret != 0) {
        ESP_LOGE(TAG, "Ratchet body decrypt FAILED (%d)", ret);
        sodium_memzero(body_plain, body_plain_size);
        free(body_plain);
        return false;
    }

    *body_out = body_plain;
    *body_out_len = body_plain_len;
    *body_alloc_len = body_plain_size;
    return true;
}

// ============================================================================
// ConnInfo Handlers
// ============================================================================

/**
 * Handle 'D' tag (AgentConnInfoReply): find and log JSON.
 */
static void handle_conninfo_reply(const uint8_t *body, size_t body_len)
{
    ESP_LOGI(TAG, "Tag: 'D' = AgentConnInfoReply");
    for (size_t i = 1; i < body_len && i < 200; i++) {
        if (body[i] == '{') {
            ESP_LOGI(TAG, "JSON at offset %zu (%zu bytes, not logged)", i, body_len - i);
            break;
        }
    }
}

/**
 * Handle 'I' tag (AgentConnInfo): the peer's profile (x.info), plain or
 * compressed ('X'), read by the chat decoder.
 */
static void handle_conninfo(const uint8_t *body, size_t body_len)
{
    ESP_LOGI(TAG, "Tag: 'I' = AgentMessage INFO (peer ConnInfo, %zu bytes)", body_len - 1);
    smp_notify_ui_status("Peer info received!");
    chat_rx_conn_info(s_agent_contact_idx, body + 1, body_len - 1);
}

/**
 * Dispatch ratchet body plaintext based on tag byte.
 */
static void dispatch_body_tag(const uint8_t *body, size_t body_len)
{
    if (body_len == 0) return;

    uint8_t tag = body[0];
    switch (tag) {
        case 'D':
            handle_conninfo_reply(body, body_len);
            break;
        case 'I':
            if (body_len > 1) handle_conninfo(body, body_len);
            break;
        default:
            ESP_LOGW(TAG, "Unknown body tag: 0x%02X '%c'",
                     tag, (tag >= 0x20 && tag < 0x7f) ? (char)tag : '?');
            break;
    }
}

// ============================================================================
// PHConfirmation Handler ('K')
// ============================================================================

/**
 * AgentConfirmation at client_msg[cm_offset]: agentVersion(2) 'C'
 * e2eEncryption_ ('0' or '1') encConnInfo. Ratchet-decrypts the ConnInfo
 * and dispatches it (peer name). Returns true if it decrypted.
 */
static bool confirmation_decrypt(const uint8_t *client_msg, uint16_t original_len,
                                 size_t cm_offset)
{
    if (cm_offset + 4 > original_len) {
        ESP_LOGW(TAG, "Confirmation too short");
        return false;
    }
    uint16_t agent_version = (client_msg[cm_offset] << 8) | client_msg[cm_offset + 1];
    cm_offset += 2;

    char agent_tag = client_msg[cm_offset++];
    char maybe_tag = client_msg[cm_offset++];

    ESP_LOGD(TAG, "Agent v%u, Tag='%c', e2eEnc='%c'", agent_version, agent_tag, maybe_tag);

    if (maybe_tag == '0') {
        ESP_LOGD(TAG, "e2eEncryption_ = Nothing (X3DH already exchanged)");
    } else if (maybe_tag == '1') {
        ESP_LOGW(TAG, "e2eEncryption_ = Just - X448 Keys follow!");
    }

    // Ratchet decrypt the EncRatchetMessage
    uint8_t *body = NULL;
    size_t body_len = 0;
    size_t body_alloc_len = 0;

    smp_notify_ui_status("Decrypting peer info...");
    if (!ratchet_decrypt_message(client_msg, original_len, cm_offset, &body, &body_len,
                                 &body_alloc_len))
        return false;

    ESP_LOGI(TAG, "");
    ESP_LOGI(TAG, "      +----------------------------------------------+");
    ESP_LOGI(TAG, "      |  [SUCCESS] ConnInfo DECRYPTED! [SUCCESS]          |");
    ESP_LOGI(TAG, "      +----------------------------------------------+");
    ESP_LOGI(TAG, "      Plaintext: %zu bytes", body_len);

    dispatch_body_tag(body, body_len);
    sodium_memzero(body, body_alloc_len);
    free(body);
    return true;
}

// ============================================================================
// Ratchet Resync (AgentRatchetKey 'R', EREADY)
// ============================================================================

/* The peer's last sndMsgId per contact: EREADY carries it (the apps do not
 * act on the value). PSRAM, allocated on first use: internal RAM is short. */
static uint64_t *s_last_ext_snd_id;

static uint64_t *last_ext_snd_ids(void)
{
    if (!s_last_ext_snd_id) {
        s_last_ext_snd_id = heap_caps_calloc(MAX_CONTACTS, sizeof(uint64_t),
                                             MALLOC_CAP_SPIRAM);
    }
    return s_last_ext_snd_id;
}

static void rks_key(int idx, char *key, size_t len)
{
    snprintf(key, len, "rks_%02x", idx);
}

/* NVS "rks_XX": sha256(k1 || k2) of the last AgentRatchetKey processed, so
 * a repeated delivery of it does not start the ratchet over again. */
static bool ratchet_key_processed(int idx, const uint8_t hash[RATCHET_SYNC_HASH_LEN])
{
    char key[12];
    uint8_t h[RATCHET_SYNC_HASH_LEN];
    size_t n = 0;
    rks_key(idx, key, sizeof(key));
    if (smp_storage_load_blob(key, h, sizeof(h), &n) != ESP_OK || n != sizeof(h))
        return false;
    return memcmp(h, hash, sizeof(h)) == 0;
}

static void ratchet_key_mark(int idx, const uint8_t hash[RATCHET_SYNC_HASH_LEN])
{
    char key[12];
    rks_key(idx, key, sizeof(key));
    if (smp_storage_save_blob_sync(key, hash, RATCHET_SYNC_HASH_LEN) != ESP_OK)
        ESP_LOGW(TAG, "Ratchet key hash of contact [%d] not saved", idx);
}

static void send_eready(contact_t *contact, int idx)
{
    uint8_t m[9];
    uint64_t *ids = last_ext_snd_ids();
    ratchet_eready_encode(m, ids ? ids[idx] : 0);
    if (!peer_send_raw_agent_msg(contact, m, sizeof(m), "EREADY"))
        ESP_LOGW(TAG, "EREADY to contact [%d] not sent", idx);
}

/*
 * AgentRatchetKey from the peer (the apps: newRatchetKey): the peer starts a
 * new double ratchet after a decryption error. The device never starts a
 * resync itself, so it answers as the receiving client: new keys, our
 * AgentRatchetKey answering the peer's, then the new ratchet. The side with
 * the smaller key hash becomes the receiving ratchet; the sending side
 * sends EREADY.
 */
static void handle_ratchet_key(const uint8_t *p, size_t n, contact_t *contact)
{
    int idx = s_agent_contact_idx;
    ratchet_key_msg_t rk;
    if (ratchet_key_parse(p, n, &rk) != 0) {
        ESP_LOGW(TAG, "Malformed ratchet key from contact [%d], ignored", idx);
        return;
    }
    if (rk.e2e_version != RATCHET_SYNC_E2E_VERSION) {
        unsigned e2e_version = rk.e2e_version;
        ESP_LOGW(TAG, "Ratchet key with e2e version %u from contact [%d], ignored",
                 e2e_version, idx);
        return;
    }
    uint8_t peer_hash[RATCHET_SYNC_HASH_LEN];
    ratchet_key_hash(rk.k1, rk.k2, peer_hash);
    if (ratchet_key_processed(idx, peer_hash)) {
        ESP_LOGI(TAG, "Ratchet key of contact [%d] already processed", idx);
        return;
    }
    if (rk.has_answer) {
        /* The answer to a resync the device did not start */
        ESP_LOGW(TAG, "Ratchet key answer from contact [%d] without our resync, ignored", idx);
        ratchet_key_mark(idx, peer_hash);
        return;
    }
    if (!contact) return;

    ESP_LOGI(TAG, "[SYNC] Contact [%d] starts a new ratchet (resync)", idx);
    e2e_params_t *own = heap_caps_malloc(sizeof(*own), MALLOC_CAP_SPIRAM);
    if (!own) return;
    if (!e2e_generate_params(own)) {
        ESP_LOGE(TAG, "Ratchet resync: key generation failed");
        goto out;
    }

    uint8_t own_hash[RATCHET_SYNC_HASH_LEN];
    ratchet_key_hash(own->key1.public_key, own->key2.public_key, own_hash);
    bool we_receive = ratchet_sync_we_receive(own_hash, peer_hash);

    uint8_t env[RATCHET_SYNC_ENVELOPE_MAX];
    size_t info_off = 0;
    int env_len = ratchet_key_encode(env, sizeof(env), SMP_AGENT_VERSION_MAX,
                                     own->key1.public_key, own->key2.public_key,
                                     peer_hash, &info_off);
    /* Our answer first: if it does not reach the peer, the old ratchet stays
     * and the peer's app can start the resync again. */
    if (env_len < 0 || !peer_send_ratchet_key(contact, env, env_len, info_off)) {
        ESP_LOGE(TAG, "Ratchet resync: our ratchet key was not sent to contact [%d]", idx);
        chat_rx_info_line(idx, "Encryption not renegotiated: no connection. Ask your contact to try again.");
        goto out;
    }

    /* peer_send_ratchet_key() made idx the active slot */
    ratchet_reset();
    bool ok;
    if (we_receive) {
        ok = ratchet_x3dh_receiver(rk.k1, rk.k2, &own->key1, &own->key2) &&
             ratchet_init_receiver(&own->key2);
    } else {
        x448_keypair_t dhrs;
        ok = x448_generate_keypair(&dhrs) &&
             ratchet_x3dh_sender(rk.k1, rk.k2, &own->key1, &own->key2) &&
             ratchet_init_sender(rk.k2, &dhrs);
        sodium_memzero(&dhrs, sizeof(dhrs));
    }
    pq_nvs_reset(ratchet_get_active());
    ratchet_key_mark(idx, peer_hash);
    if (!ok) {
        ESP_LOGE(TAG, "Ratchet resync: new ratchet for contact [%d] failed", idx);
        goto out;
    }
    ESP_LOGI(TAG, "[SYNC] New ratchet for contact [%d]: %s", idx,
             we_receive ? "receiving, waits for EREADY" : "sending, EREADY follows");
    if (!we_receive) send_eready(contact, idx);
    chat_rx_info_line(idx, "Encryption renegotiated");

out:
    sodium_memzero(own, sizeof(*own));
    heap_caps_free(own);
}

// ============================================================================
// PHEmpty Handler ('_') - A_HELLO / A_MSG
// ============================================================================

/**
 * Handle a ratchet-decrypted AgentMessage 'M': the chat message body, a
 * receipt, EREADY or a queue rotation message. had_send_chain: the ratchet
 * had a send chain before this message. Returns true if the sender
 * expects a delivery receipt.
 */
static bool extract_chat_text(const uint8_t *body, size_t body_len, int contact_idx,
                              contact_t *contact, bool had_send_chain)
{
    if (body_len < 11 || body[0] != 'M') return false;

    uint8_t pmh_len = body[9];
    int inner_off = 10 + pmh_len;

    if (inner_off >= (int)body_len) return false;

    uint8_t inner_tag = body[inner_off];

    if (inner_tag == 'M') {
        // A_MSG: the chat message body (JSON, JSON batch or compressed)
        return chat_rx_msg_body(contact_idx, &body[inner_off + 1],
                                body_len - (size_t)inner_off - 1);
    } else if (inner_tag == 'H') {
        ESP_LOGD(TAG, "HELLO inside ratchet (late)");

    } else if (inner_tag == 'E') {
        // EREADY: the peer's new ratchet (resync) is ready. A receiving
        // ratchet answers with its own EREADY, as the apps do.
        ESP_LOGI(TAG, "[SYNC] EREADY from contact [%d]", contact_idx);
        if (!had_send_chain && contact) send_eready(contact, contact_idx);

    } else if (inner_tag == 'V') {
        // Session 32: Delivery Receipt ('V' = RCVD)
        // Format: 'V' + count(1) + [msg_id(8B BE) + hash_len(1) + hash(N)]...
        int voff = inner_off + 1;
        if (voff >= (int)body_len) return false;

        uint8_t receipt_count = body[voff++];
        ESP_LOGI(TAG, "");
        ESP_LOGI(TAG, "      +----------------------------------------------+");
        ESP_LOGI(TAG, "      |  [MSG] DELIVERY RECEIPT: %d message(s)            |", receipt_count);
        ESP_LOGI(TAG, "      +----------------------------------------------+");

        for (uint8_t r = 0; r < receipt_count && voff + 9 < (int)body_len; r++) {
            // Parse msg_id (8 bytes Big Endian)
            uint64_t rcpt_msg_id = 0;
            for (int b = 0; b < 8; b++) {
                rcpt_msg_id = (rcpt_msg_id << 8) | body[voff + b];
            }
            voff += 8;

            // Parse hash
            uint8_t hash_len = (voff < (int)body_len) ? body[voff++] : 0;
            ESP_LOGI(TAG, "      Receipt[%d]: msg_id=%llu, hash_len=%d",
                     r, (unsigned long long)rcpt_msg_id, hash_len);
            voff += hash_len;

            // Session 32: Push "vv" to UI
            smp_notify_receipt_received(rcpt_msg_id);
        }

        // Session 37: Update delivery high-water mark on SD history
        // SimpleX receipts come in order, so mark all up to current count
        {
            uint16_t total = 0;
            if (smp_history_get_counts((uint8_t)contact_idx, &total, NULL) == ESP_OK
                && total > 0) {
                smp_history_update_delivered((uint8_t)contact_idx, total - 1);
            }
        }
    }

    // ---- Queue Rotation Messages ----
    // Two-byte tags 'Q' + type. Agent 8: "QA" QADD (the peer moves the
    // queue we send to) and "QE" QEND (the peer moved to the new queue of
    // our own server switch). "QK", "QU", "QT" belong to the older flow.
    else if (inner_tag == 'Q' && inner_off + 1 < (int)body_len) {
        uint8_t q_sub = body[inner_off + 1];
        int payload_off = inner_off + 2;
        int payload_len = (int)body_len - payload_off;

        switch (q_sub) {
            case 'K': {
                // QKEY: Contact sends their sender key for our new queue
                ESP_LOGI(TAG, "");
                ESP_LOGI(TAG, "      +----------------------------------------------+");
                ESP_LOGI(TAG, "      |  [ROT] QKEY received from contact [%d]       |", contact_idx);
                ESP_LOGI(TAG, "      +----------------------------------------------+");

                if (rotation_is_active() && payload_len > 0) {
                    if (rotation_handle_qkey(contact_idx, &body[payload_off], payload_len)) {
                        ESP_LOGI(TAG, "      QKEY processed - sender key stored");
                    } else {
                        ESP_LOGW(TAG, "      QKEY processing failed");
                    }
                } else {
                    ESP_LOGW(TAG, "      QKEY ignored (no active rotation or empty payload)");
                }
                break;
            }
            case 'A':
                // QADD: the peer moves the queue we send to (agent 8: we
                // secure and confirm the new queue, then QEND the old one)
                ESP_LOGI(TAG, "      [ROT] QADD received from contact [%d]", contact_idx);
                if (payload_len > 0)
                    peer_switch_send_queue(contact_idx, &body[payload_off], (size_t)payload_len);
                break;
            case 'E':
                // QEND: the contact sends to the new reply queue of our
                // server switch now (agent 8)
                ESP_LOGI(TAG, "      [ROT] QEND received from contact [%d]", contact_idx);
                if (rotation_is_active() && payload_len > 0)
                    rotation_handle_qend(contact_idx, &body[payload_off], payload_len);
                break;
            case 'U':
                // QUSE: Peer says "use new queue now"
                ESP_LOGI(TAG, "      [ROT] QUSE received from contact [%d] (not handled yet)",
                         contact_idx);
                break;
            case 'T': {
                /* QTEST: App confirms the queue switch is complete.
                 * The App sends this on the NEW queue after receiving our QUSE.
                 * This means "changing address..." is done on the App side. */
                ESP_LOGI(TAG, "");
                ESP_LOGI(TAG, "      +----------------------------------------------+");
                ESP_LOGI(TAG, "      |  [ROT] QTEST received from contact [%d]      |", contact_idx);
                ESP_LOGI(TAG, "      +----------------------------------------------+");

                if (rotation_is_active()) {
                    rotation_contact_state_t st = rotation_get_contact_state(contact_idx);
                    if (st == ROT_QUSE_SENT) {
                        rotation_mark_qtest_received(contact_idx);
                        ESP_LOGI(TAG, "      QTEST processed - contact fully migrated!");
                    } else {
                        ESP_LOGW(TAG, "      QTEST ignored (contact state=%d, expected QUSE_SENT)", st);
                    }
                } else {
                    ESP_LOGW(TAG, "      QTEST ignored (no active rotation)");
                }
                break;
            }
            default:
                ESP_LOGW(TAG, "      [ROT] Unknown Q-message: Q%c (0x%02x)", q_sub, q_sub);
                break;
        }
    }
    return false;
}

/*
 * Inviting party: the joining party's confirmation on the reply queue of
 * our one-time invitation (own short link, or our contact request to an
 * address): agentVersion 'C' '1' e2eParams encConnInfo. Starts the
 * receiving ratchet from our invitation keys and its e2e params, decrypts
 * its AgentConnInfoReply and answers on its queue (smp_invite.c).
 */
static bool handle_inviter_confirmation(const uint8_t *client_msg, uint16_t original_len,
                                        contact_t *contact, int idx, bool *fast_confirmed)
{
    const uint8_t *agent = client_msg + 1;
    size_t agent_len = (size_t)original_len - 1;
    if (agent_len < 5 || agent[3] != '1') {
        ESP_LOGW(TAG, "Confirmation for our invitation without e2e params, refused");
        return false;
    }
    uint16_t ver = (uint16_t)((agent[0] << 8) | agent[1]);
    if (ver < SMP_AGENT_VERSION_MIN) {
        ESP_LOGW(TAG, "Confirmation with agent version %u, refused", ver);
        return false;
    }
    if (ver > SMP_AGENT_VERSION_MAX) ver = SMP_AGENT_VERSION_MAX;

    ratchet_e2e_params_t ep;
    size_t used = 0;
    if (ratchet_e2e_params_parse(agent + 4, agent_len - 4, &ep, &used) != 0 ||
        ep.e2e_version != RATCHET_SYNC_E2E_VERSION) {
        ESP_LOGW(TAG, "Confirmation with malformed e2e params, refused");
        return false;
    }
    e2e_params_t *own = heap_caps_malloc(sizeof(*own), MALLOC_CAP_8BIT);
    if (!own || !invite_keys_load(idx, own)) {
        ESP_LOGW(TAG, "No invitation keys for contact [%d]", idx);
        free(own);
        return false;
    }

    /* Starting with agent version 7 the inviting party starts its ratchet
     * on the confirmation, as the receiving one. */
    ratchet_set_active((uint8_t)idx);
    handshake_set_active((uint8_t)idx);
    ratchet_reset();
    bool ok = ratchet_x3dh_receiver(ep.k1, ep.k2, &own->key1, &own->key2) &&
              ratchet_init_receiver(&own->key2);
    sodium_memzero(own, sizeof(*own));
    free(own);
    if (!ok) {
        ESP_LOGE(TAG, "Ratchet for contact [%d] not started", idx);
        return false;
    }
    pq_nvs_reset((uint8_t)idx);
    if (ep.has_kem)
        ESP_LOGI(TAG, "Joining party offers a KEM key: ignored in the handshake");

    uint8_t *body = NULL;
    size_t body_len = 0, body_alloc_len = 0;
    smp_notify_ui_status("Decrypting peer info...");
    if (!ratchet_decrypt_message(client_msg, original_len, 1 + 4 + used,
                                 &body, &body_len, &body_alloc_len)) {
        ESP_LOGE(TAG, "Confirmation of contact [%d] does not decrypt", idx);
        return false;
    }
    if (body_len < 1 || body[0] != 'D') {
        ESP_LOGW(TAG, "Confirmation of contact [%d] without its queue, refused", idx);
        sodium_memzero(body, body_alloc_len);
        free(body);
        return false;
    }
    ok = invite_on_conn_info_reply(contact, idx, ver, body, body_len);
    sodium_memzero(body, body_alloc_len);
    free(body);
    if (ok && fast_confirmed) *fast_confirmed = true;
    return true;
}

/**
 * Handle PHEmpty: the fast confirmation and A_MSG (ratchet decrypt).
 */
static bool handle_empty(const uint8_t *client_msg, uint16_t original_len,
                          contact_t *contact, bool *fast_confirmed)
{
    ESP_LOGD(TAG, "PHEmpty - AgentMsgEnvelope");

    const uint8_t *agent = client_msg + 1;
    int agent_len = original_len - 1;

    if (agent_len < 3) {
        ESP_LOGW(TAG, "Agent message too short (%d)", agent_len);
        return false;
    }

    uint16_t agent_ver = (agent[0] << 8) | agent[1];
    char agent_tag = agent[2];

    if (agent_tag == 'C') {
        // Confirmation without key (PHEmpty): the peer secured our reply
        // queue itself with SKEY. Only valid if we created that queue as
        // sender-securable and our own confirmation is out; otherwise the
        // queue would stay open to anyone, so it is refused.
        int idx = s_agent_contact_idx;
        contact_hs_state_t st = contact_hs_get(idx);
        if (st == CONTACT_HS_DONE &&
            (contact_hs_flags(idx) & CONTACT_HS_RQ_SND_SECURE)) {
            ESP_LOGI(TAG, "Repeated confirmation for connected contact [%d], ignored", idx);
            return true;
        }
        if (st == CONTACT_HS_CONF_RECEIVED) {
            ESP_LOGI(TAG, "Repeated confirmation for contact [%d], our answer is retried", idx);
            return true;
        }
        if (st == CONTACT_HS_WAIT_INVITATION &&
            (contact_hs_flags(idx) & CONTACT_HS_INVITER) &&
            (contact_hs_flags(idx) & CONTACT_HS_RQ_SND_SECURE)) {
            ESP_LOGI(TAG, "[FAST] Confirmation for our invitation: joining party secured our queue");
            return handle_inviter_confirmation(client_msg, original_len, contact, idx,
                                               fast_confirmed);
        }
        if (!(contact_hs_flags(idx) & CONTACT_HS_RQ_SND_SECURE) ||
            st != CONTACT_HS_CONF_SENT) {
            ESP_LOGW(TAG, "Confirmation without sender key refused for contact [%d] "
                     "(reply queue %s, handshake %s)", idx,
                     (contact_hs_flags(idx) & CONTACT_HS_RQ_SND_SECURE)
                         ? "sender-securable" : "not sender-securable",
                     contact_hs_name(st));
            return false;
        }
        ESP_LOGI(TAG, "[FAST] Confirmation without key: peer secured our reply queue (SKEY)");
        if (!confirmation_decrypt(client_msg, original_len, 1))
            return false;
        if (fast_confirmed) *fast_confirmed = true;
        return true;

    } else if (agent_tag == 'M') {
        // A_MSG - Ratchet decrypt -> Chat text
        ESP_LOGI(TAG, "A_MSG - ratchet decrypt starting...");

        const uint8_t *erm = agent + 3;
        int erm_len = agent_len - 3;

        if (erm_len < 20 || !ratchet_is_initialized()) {
            ESP_LOGW(TAG, "Cannot ratchet decrypt (len=%d, init=%d)",
                     erm_len, ratchet_is_initialized());
            return false;
        }

        // Use the shared ratchet pipeline
        // Build a virtual "client_msg" starting from agent+3 so offsets work
        // erm_offset=0 because erm IS the EncRatchetMessage start
        uint8_t *body = NULL;
        size_t body_len = 0;
        size_t body_alloc_len = 0;
        bool had_send_chain = ratchet_has_send_chain();

        if (ratchet_decrypt_message(erm, erm_len, 0, &body, &body_len, &body_alloc_len)) {
            ESP_LOGD(TAG, "Ratchet decrypt OK (%zu bytes)", body_len);

            // The peer's sndMsgId: bytes [1-8] of AgentMessage 'M' (Int64 BE)
            uint64_t peer_snd_msg_id = 0;
            if (body_len >= 11 && body[0] == 'M') {
                for (int i = 1; i <= 8; i++) {
                    peer_snd_msg_id = (peer_snd_msg_id << 8) | body[i];
                }
                uint64_t *ids = last_ext_snd_ids();
                if (ids) ids[s_agent_contact_idx] = peer_snd_msg_id;
            }

            bool wants_receipt = extract_chat_text(body, body_len, s_agent_contact_idx,
                                                   contact, had_send_chain);
            
            // Auftrag 49b: Trigger delivery receipt for chat messages (✓✓)
            if (body_len >= 11 && body[0] == 'M') {
                // A receipt only where the apps expect one: a new message,
                // a call or a group invitation (not edits, reactions, profiles)
                if (wants_receipt) {
                    // Compute SHA256 hash of the decrypted body
                    uint8_t msg_hash[32];
                    mbedtls_sha256(body, body_len, msg_hash, 0);
                    
                    ESP_LOGI(TAG, "[MSG] Receipt data: peer_sndMsgId=%llu, hash=%02x%02x%02x%02x...",
                             (unsigned long long)peer_snd_msg_id,
                             msg_hash[0], msg_hash[1], msg_hash[2], msg_hash[3]);
                    
                    // Send receipt (reconnects if needed)
                    if (contact) {
                        peer_send_receipt(contact, peer_snd_msg_id, msg_hash);
                    } else {
                        ESP_LOGW(TAG, "[WARN]  Cannot send receipt: contact is NULL");
                    }
                    sodium_memzero(msg_hash, sizeof(msg_hash));
                }
            }

            sodium_memzero(body, body_alloc_len);
            free(body);
            return true;
        }
        return false;

    } else if (agent_tag == 'R') {
        // AgentRatchetKey: encrypted with the queue key only
        handle_ratchet_key(agent + 3, (size_t)(agent_len - 3), contact);
        return true;

    } else {
        ESP_LOGD(TAG, "Agent v%u, tag='%c'", agent_ver, agent_tag);
        return true;
    }
}

// ============================================================================
// Public API
// ============================================================================

bool smp_agent_process_message(
    const uint8_t *plaintext, size_t plaintext_len,
    contact_t *contact,
    bool *fast_confirmed)
{
    if (fast_confirmed) *fast_confirmed = false;
    if (plaintext_len < 3) {
        ESP_LOGW(TAG, "Plaintext too short (%zu bytes)", plaintext_len);
        return false;
    }

    // 35e: Compute contact index from pointer for UI routing
    if (contact) {
        s_agent_contact_idx = (int)(contact - contacts_db.contacts);
        if (s_agent_contact_idx < 0 || s_agent_contact_idx >= MAX_CONTACTS) {
            s_agent_contact_idx = 0;  // Safety fallback
        }
    }

    // unPad: 2-byte length prefix
    uint16_t original_len = (plaintext[0] << 8) | plaintext[1];
    const uint8_t *client_msg = plaintext + 2;
    if (original_len < 1 || original_len > plaintext_len - 2) {
        ESP_LOGW(TAG, "unPad: bad length %u of %zu", original_len, plaintext_len);
        return false;
    }

    ESP_LOGD(TAG, "unPad: originalLength=%u, padding=%zu",
             original_len, plaintext_len - 2 - original_len);

    uint8_t priv_tag = client_msg[0];
    ESP_LOGD(TAG, "PrivHeader tag: 0x%02x '%c'", priv_tag, priv_tag);

    switch (priv_tag) {
        case AGENT_TAG_CONFIRMATION:
            // PHConfirmation: the standard handshake, where we would secure
            // our queue with KEY. Our reply queues are sender-securable, so
            // current apps never send it.
            ESP_LOGW(TAG, "Confirmation with sender key (standard handshake) not supported, ignored");
            return false;

        case AGENT_TAG_EMPTY:
            return handle_empty(client_msg, original_len, contact, fast_confirmed);

        default:
            ESP_LOGE(TAG, "Unknown PrivHeader: 0x%02x '%c'",
                     priv_tag, (priv_tag >= 0x20 && priv_tag < 0x7f) ? priv_tag : '?');
            return false;
    }
}