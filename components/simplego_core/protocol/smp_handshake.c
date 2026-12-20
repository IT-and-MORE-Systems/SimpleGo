/**
 * SimpleGo - smp_handshake.c
 * SMP connection handshake protocol implementation
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "smp_handshake.h"
#include "smp_types.h"
#include "smp_contacts.h"
#include "smp_network.h"
#include "smp_ratchet.h"
#include <string.h>
#include <stdio.h>
#include <time.h>
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "smp_utils.h"        // smp_big_alloc
#include "sg_entropy.h"    // random bytes from the fail-closed entropy pool
#include "smp_cmd.h"         // SEND head, size limit
#include "sg_crypto.h"
#include "sodium.h"
#include "smp_storage.h"
#include "smp_chat_rx.h"      // chat message ids
#include "smp_chat.h"         // JSON escaping of the text

static const char *TAG = "SMP_HAND";

// Per-contact handshake state
#define MAX_HANDSHAKE_STATES 128

typedef struct {
    uint64_t msg_id;           // Sequential message ID
    uint8_t prev_msg_hash[32]; // Hash of previous message
    ratchet_state_t *ratchet;  // Pointer to ratchet state
} handshake_entry_t;

static handshake_entry_t *handshake_array = NULL;
static uint8_t active_handshake_idx = 0;

// Convenience macro -- existing code works unchanged
#define handshake_state (handshake_array[active_handshake_idx])

// Retry buffer: holds encrypted transmission after write failure.
// Needed because ratchet has already advanced - re-encryption would desync.
// After reconnect, session_id changes - signature must be re-computed.
typedef struct {
    uint8_t *transmission;      // encrypted payload (PSRAM)
    size_t   transmission_len;  // payload length
    uint8_t  prev_msg_hash[32]; // SHA-256 of plaintext, for handshake_save_state after retry
    uint8_t  snd_auth_private[64]; // Ed25519 signing key for re-signing after reconnect
    uint8_t  contact_slot;      // which contact this belongs to
    bool     pending;           // retry waiting?
} retry_buffer_t;

static retry_buffer_t s_retry = {0};

bool handshake_multi_init(void) {
    if (handshake_array) return true;

    handshake_array = (handshake_entry_t *)heap_caps_calloc(
        MAX_HANDSHAKE_STATES, sizeof(handshake_entry_t), MALLOC_CAP_SPIRAM);

    if (!handshake_array) {
        ESP_LOGE(TAG, "Failed to allocate handshake array in PSRAM!");
        return false;
    }

    active_handshake_idx = 0;
    ESP_LOGI(TAG, "Handshake array allocated: %d slots, %zu bytes in PSRAM",
             MAX_HANDSHAKE_STATES,
             MAX_HANDSHAKE_STATES * sizeof(handshake_entry_t));
    return true;
}

void handshake_set_active(uint8_t idx) {
    if (idx < MAX_HANDSHAKE_STATES && handshake_array) {
        // Save current state before switching
        if (active_handshake_idx != idx) {
            handshake_save_state();
        }
        active_handshake_idx = idx;
        handshake_load_state();
    }
}

// ============== Chat Message Building (A_MSG) ==============

/**
 * Build A_MSG message:
 * 
 * agentMessage = %s"M" agentMsgHeader aMessage
 * agentMsgHeader = agentMsgId prevMsgHash
 * aMessage = %s"M" msgBody
 * msgBody = UTF-8 text
 * 
 * Byte layout:
 *   [0]      'M'     AgentMessage tag
 *   [1-8]    Int64   sndMsgId (Big-Endian)
 *   [9]      len     prevMsgHash length (0 or 32)
 *   [10-41]  hash    prevMsgHash (if len=32)
 *   [N]      'M'     A_MSG tag
 *   [N+1..]  text    msgBody (UTF-8)
 */
static char s_last_chat_msg_id[17];
static char s_next_chat_msg_id[17];     /* handshake_use_chat_msg_id: one-shot */

const char *handshake_last_chat_msg_id(void) {
    return s_last_chat_msg_id;
}

void handshake_use_chat_msg_id(const char *msg_id) {
    if (msg_id && strlen(msg_id) == sizeof(s_next_chat_msg_id) - 1) {
        memcpy(s_next_chat_msg_id, msg_id, sizeof(s_next_chat_msg_id));
    } else {
        s_next_chat_msg_id[0] = '\0';
    }
}

/* Phone 18f: a whole chat message body (JSON) to send instead of a text,
 * one-shot like the message id; the caller keeps it until the send ends */
static const char *s_raw_body;
static size_t s_raw_len;

void handshake_use_chat_body(const char *json, size_t len) {
    s_raw_body = json;
    s_raw_len = json ? len : 0;
}

#define CHAT_BODY_MAX 15000     /* a body that still fits the ratchet's padded message */
#define AGENT_MSG_PADDED 15840  /* e2eEncAgentMsgLength without PQ (smp_ratchet.c takes 2222 off for PQ) */
/* 'M' + agentMsgId(8) + prevMsgHash(1+32) + 'M': the agent message around a body */
#define AGENT_MSG_HEAD 43

static int build_chat_message(const char *message, uint8_t *output, int max_len) {
    int p = 0;
    
    // msgBody carries a random msgId the peer's reactions refer to. It is
    // drawn first, so a failed entropy pool aborts before the message
    // counter moves.
    if (s_next_chat_msg_id[0]) {
        memcpy(s_last_chat_msg_id, s_next_chat_msg_id, sizeof(s_last_chat_msg_id));
        s_next_chat_msg_id[0] = '\0';
    } else if (!chat_rx_new_msg_id(s_last_chat_msg_id)) {
        ESP_LOGE(TAG, "no random bytes: A_MSG aborted");
        return -1;
    }
    
    // agentMessage tag = 'M'
    output[p++] = 'M';
    
    // agentMsgId = 8 bytes Big-Endian
    handshake_state.msg_id++;
    uint64_t msg_id = handshake_state.msg_id;
    output[p++] = (msg_id >> 56) & 0xFF;
    output[p++] = (msg_id >> 48) & 0xFF;
    output[p++] = (msg_id >> 40) & 0xFF;
    output[p++] = (msg_id >> 32) & 0xFF;
    output[p++] = (msg_id >> 24) & 0xFF;
    output[p++] = (msg_id >> 16) & 0xFF;
    output[p++] = (msg_id >> 8) & 0xFF;
    output[p++] = msg_id & 0xFF;
    
    // prevMsgHash = shortString
    if (handshake_state.msg_id == 1) {
        output[p++] = 0x00;  // empty
    } else {
        output[p++] = 32;
        memcpy(&output[p], handshake_state.prev_msg_hash, 32);
        p += 32;
    }
    
    // aMessage = A_MSG = 'M' + msgBody (ChatMessage JSON)
    output[p++] = 'M';
    
    if (s_raw_body) {
        /* Phone 18f: the caller's JSON as it is (it carries its own msgId) */
        if (p + (int)s_raw_len > max_len) return -1;
        memcpy(&output[p], s_raw_body, s_raw_len);
        return p + (int)s_raw_len;
    }

    // msgBody = ChatMessage JSON format, with the random msgId drawn
    // above. The text is JSON-escaped; nothing is written past max_len.
    char pre[128];
    int pre_len = snprintf(pre, sizeof(pre),
        "{\"v\":\"1-16\",\"msgId\":\"%s\",\"event\":\"x.msg.new\","
        "\"params\":{\"content\":{\"type\":\"text\",\"text\":\"", s_last_chat_msg_id);
    static const char post[] = "\"}}}";
    if (pre_len <= 0 || p + pre_len > max_len) return -1;
    memcpy(&output[p], pre, (size_t)pre_len);
    p += pre_len;
    int room = max_len - p - ((int)sizeof(post) - 1);
    int esc_len = room > 0 ? smp_chat_json_escape(message, (char *)&output[p], (size_t)room) : -1;
    if (esc_len < 0) return -1;
    p += esc_len;
    if (p + (int)sizeof(post) - 1 > max_len) return -1;
    memcpy(&output[p], post, sizeof(post) - 1);
    p += sizeof(post) - 1;
    return p;
}

/*
 * agentMsgEnvelope = agentVersion %s"M" encAgentMessage
 * encAgentMessage = doubleRatchetEncryptedMessage
 */
static int build_agent_msg_envelope(
    ratchet_state_t *ratchet,
    const uint8_t *plaintext,
    int plain_len,
    uint8_t *output,
    int max_len
) {
    int p = 0;
    
    // agentVersion = 2 bytes Big-Endian: our highest version, as the apps
    // do; a peer raises the agreed version of the connection to it.
    output[p++] = (uint8_t)(SMP_AGENT_VERSION_MAX >> 8);
    output[p++] = (uint8_t)(SMP_AGENT_VERSION_MAX & 0xFF);
    
    // Message type = 'M' (AgentMsgEnvelope)
    output[p++] = 'M';
    
    // encAgentMessage (Tail = no length prefix!)
    size_t enc_len = 0;
    if (ratchet_encrypt(plaintext, plain_len, &output[p], &enc_len, AGENT_MSG_PADDED) != 0) {
        ESP_LOGE(TAG, "   [FAIL] Ratchet encryption failed!");
        return -1;
    }
    p += enc_len;
    
    ESP_LOGI(TAG, "   [PKG] AgentMsgEnvelope: %d bytes", p);
    return p;
}

// ============== Response Errors ==============

/* The relay's error for the last SEND (cleared when a SEND starts). */
static smp_err_t s_last_send_err;
static bool s_has_last_send_err = false;

bool handshake_last_send_error(smp_err_t *out) {
    if (!s_has_last_send_err) return false;
    if (out) *out = s_last_send_err;
    return true;
}

/* Keep and log the relay's ERR from the first transmission. */
static void log_response_error(const uint8_t *resp, int content_len, const char *label) {
    const uint8_t *cmd;
    int cmd_len;
    if (smp_response_command(resp, content_len, &cmd, &cmd_len) != 0) {
        ESP_LOGE(TAG, "   [STOP] [%s] Malformed server response", label);
        return;
    }
    if (smp_cmd_parse_err(cmd, cmd_len, &s_last_send_err) != 0) {
        ESP_LOGE(TAG, "   [STOP] [%s] Unexpected server response", label);
        return;
    }
    s_has_last_send_err = true;
    ESP_LOGE(TAG, "   [STOP] [%s] Server Error: ERR %s", label, s_last_send_err.code);
}

// ============== Shared Encrypt+Send Pipeline ==============

/**
 * Shared encrypt+send pipeline for all outgoing agent messages.
 * Extracted from send_chat_message - zero code duplication.
 *
 * Pipeline: AgentMessage -> Ratchet Encrypt -> AgentMsgEnvelope ->
 *   PrivHeader('_') -> ClientMessage -> E2E Pad -> crypto_box ->
 *   PubHeader -> SEND (signed) -> OK check -> update prev_msg_hash
 *
 * @param notify    true = 'T' (push notification), false = 'F' (silent)
 * @param label     Logging label (e.g. "A_MSG", "RECEIPT")
 * @param envelope  NULL: msg_plain is an AgentMessage, ratchet-encrypted
 *                  into an AgentMsgEnvelope. Otherwise the whole envelope,
 *                  sent with the queue encryption only (AgentRatchetKey);
 *                  msg_plain is then what the hash chain covers.
 */
static bool encrypt_and_send_agent_msg(
    smp_tls_t *ssl,
    uint8_t *block,
    const uint8_t *session_id,
    const uint8_t *peer_queue_id,
    int peer_queue_id_len,
    const uint8_t *peer_dh_public,
    const uint8_t *our_dh_private,
    const uint8_t *our_dh_public,
    ratchet_state_t *ratchet,
    const uint8_t *snd_auth_private,
    const uint8_t *msg_plain,
    int msg_plain_len,
    bool notify,
    const char *label,
    const uint8_t *envelope,
    int envelope_in_len
) {
    #define SEND_BUFFER_SIZE 17000
    #define E2E_PADDED_LENGTH 16000
    s_has_last_send_err = false;
    
    // 1. Build AgentMsgEnvelope (Ratchet encrypt)
    uint8_t *agent_envelope = smp_big_alloc(SEND_BUFFER_SIZE);
    if (!agent_envelope) {
        ESP_LOGE(TAG, "   [FAIL] [%s] malloc agent_envelope failed!", label);
        return false;
    }
    
    // PrivHeader '_' at offset 0, AgentMsgEnvelope at offset 1
    agent_envelope[0] = '_';
    int envelope_len;
    if (envelope) {
        envelope_len = (envelope_in_len > 0 && envelope_in_len < SEND_BUFFER_SIZE - 1)
                     ? envelope_in_len : -1;
        if (envelope_len > 0) memcpy(agent_envelope + 1, envelope, (size_t)envelope_len);
    } else {
        envelope_len = build_agent_msg_envelope(ratchet, msg_plain, msg_plain_len,
                                                agent_envelope + 1, SEND_BUFFER_SIZE - 1);
    }
    if (envelope_len < 0) {
        ESP_LOGE(TAG, "   [FAIL] [%s] Ratchet encrypt failed!", label);
        sodium_memzero(agent_envelope, SEND_BUFFER_SIZE);
        free(agent_envelope);
        return false;
    }
    int total_plain_len = 1 + envelope_len;

    ESP_LOGD(TAG, "   [%s] ClientMessage: %d bytes", label, total_plain_len);

    // 2. E2E Pad: [Word16 BE len][ClientMessage][0x23 padding -> 16000]
    uint8_t *padded = smp_big_alloc(E2E_PADDED_LENGTH);
    if (!padded) {
        ESP_LOGE(TAG, "   [FAIL] [%s] malloc padded failed!", label);
        sodium_memzero(agent_envelope, SEND_BUFFER_SIZE);
        free(agent_envelope);
        return false;
    }

    padded[0] = (total_plain_len >> 8) & 0xFF;
    padded[1] = total_plain_len & 0xFF;
    memcpy(&padded[2], agent_envelope, total_plain_len);
    memset(&padded[2 + total_plain_len], '#', E2E_PADDED_LENGTH - 2 - total_plain_len);
    sodium_memzero(agent_envelope, SEND_BUFFER_SIZE);
    free(agent_envelope);
    
    // 3. crypto_box: PubHeader + nonce + encrypted
    uint8_t nonce[24];
    if (sg_entropy_fill(nonce, 24) != SG_ENTROPY_OK) {
        ESP_LOGE(TAG, "   [FAIL] [%s] no random bytes: send aborted", label);
        sodium_memzero(padded, E2E_PADDED_LENGTH);
        free(padded);
        return false;
    }
    
    uint8_t *client_msg = smp_big_alloc(SEND_BUFFER_SIZE);
    if (!client_msg) {
        ESP_LOGE(TAG, "   [FAIL] [%s] malloc client_msg failed!", label);
        sodium_memzero(padded, E2E_PADDED_LENGTH);
        free(padded);
        return false;
    }
    int cmp = 0;
    
    // PubHeader: version 4
    client_msg[cmp++] = 0x00;
    client_msg[cmp++] = 0x04;
    
    // PubHeader: '0' = Nothing (no new DH key)
    client_msg[cmp++] = '0';
    
    // Nonce
    memcpy(&client_msg[cmp], nonce, 24);
    cmp += 24;
    
    // Encrypt
    uint8_t *enc_buf = smp_big_alloc(E2E_PADDED_LENGTH + crypto_box_MACBYTES);
    if (!enc_buf) {
        ESP_LOGE(TAG, "   [FAIL] [%s] malloc enc_buf failed!", label);
        free(client_msg);
        sodium_memzero(padded, E2E_PADDED_LENGTH);
        free(padded);
        return false;
    }

    if (crypto_box_easy(enc_buf, padded, E2E_PADDED_LENGTH,
                        nonce, peer_dh_public, our_dh_private) != 0) {
        ESP_LOGE(TAG, "   [FAIL] [%s] crypto_box failed!", label);
        free(enc_buf);
        free(client_msg);
        sodium_memzero(padded, E2E_PADDED_LENGTH);
        free(padded);
        return false;
    }
    int enc_len = E2E_PADDED_LENGTH + crypto_box_MACBYTES;
    sodium_memzero(padded, E2E_PADDED_LENGTH);
    free(padded);
    
    memcpy(&client_msg[cmp], enc_buf, enc_len);
    cmp += enc_len;
    free(enc_buf);
    
    ESP_LOGD(TAG, "   [%s] ClientMsgEnvelope: %d bytes", label, cmp);
    
    // 4. Build SEND command
    uint8_t *send_body = smp_big_alloc(SEND_BUFFER_SIZE);
    if (!send_body) {
        free(client_msg);
        return false;
    }
    // corrId(24 random) entityId(peer queue) "SEND " flags ' '
    // (flags 'T' = notification, 'F' = silent); the body must fit one SEND.
    uint8_t corr[SMP_CORR_ID_LEN];
    if (sg_entropy_fill(corr, sizeof(corr)) != SG_ENTROPY_OK) {
        ESP_LOGE(TAG, "   [FAIL] [%s] no random bytes: send aborted", label);
        free(client_msg);
        free(send_body);
        return false;
    }
    int sbp = smp_cmd_send_fits((size_t)cmp)
            ? smp_cmd_send_head(send_body, SEND_BUFFER_SIZE, corr,
                                peer_queue_id, (uint8_t)peer_queue_id_len, notify)
            : -1;
    if (sbp < 0 || (size_t)sbp + (size_t)cmp > SEND_BUFFER_SIZE) {
        ESP_LOGE(TAG, "   [FAIL] [%s] SEND too large (%d bytes)", label, cmp);
        free(client_msg);
        free(send_body);
        return false;
    }
    
    // MsgBody
    memcpy(&send_body[sbp], client_msg, cmp);
    sbp += cmp;
    free(client_msg);
    
    ESP_LOGD(TAG, "   [%s] SEND body: %d bytes (notify=%c)", label, sbp, notify ? 'T' : 'F');
    
    // 5. Sign: authorized = sessionId + send_body
    uint8_t *authorized = smp_big_alloc(SEND_BUFFER_SIZE);
    if (!authorized) {
        free(send_body);
        return false;
    }
    int ap = 0;
    
    authorized[ap++] = 32;
    memcpy(&authorized[ap], session_id, 32);
    ap += 32;
    
    memcpy(&authorized[ap], send_body, sbp);
    ap += sbp;
    free(send_body);
    
    uint8_t signature[64];
    ESP_LOGD(TAG, "   SIG session ID prefix: %02x%02x%02x%02x",
             session_id[0], session_id[1], session_id[2], session_id[3]);
    crypto_sign_detached(signature, NULL, authorized, ap, snd_auth_private);
    
    ESP_LOGD(TAG, "   [%s] Signed SEND (%d bytes)", label, ap);
    
    // 6. Transmission = [sigLen][signature][send_body]
    //    the sessionId is signed but not sent
    uint8_t *transmission = smp_big_alloc(SEND_BUFFER_SIZE);
    if (!transmission) {
        free(authorized);
        return false;
    }
    int tp = 0;

    transmission[tp++] = 64;
    memcpy(&transmission[tp], signature, 64);
    tp += 64;

    memcpy(&transmission[tp], authorized + 33, ap - 33);
    tp += ap - 33;
    free(authorized);
    
    ESP_LOGD(TAG, "   [%s] Transmission: %d bytes", label, tp);
    
    // Pre-compute prev_msg_hash BEFORE network write.
    // On failure: also kept in the retry buffer.
    uint8_t pre_msg_hash[32];
    sg_sha256(msg_plain, msg_plain_len, pre_msg_hash);

    // Write before send (Phone 18t): this message's id and hash are the
    // chain's head from now on, stored before a byte leaves. A message
    // written without an answer may still have arrived; the next one must
    // not reuse its id (the peer reports a duplicate) nor chain on the one
    // before it (a bad hash). If it was lost, the peer reports it skipped,
    // as for any lost message.
    memcpy(handshake_state.prev_msg_hash, pre_msg_hash, 32);
    if (!handshake_save_state()) {
        ESP_LOGE(TAG, "   [%s] message id not stored: not sent", label);
        free(transmission);
        sodium_memzero(pre_msg_hash, sizeof(pre_msg_hash));
        return false;
    }

    // 7. Send!
    int ret = smp_write_command_block(ssl, block, transmission, tp);

    if (ret != 0) {
        ESP_LOGE(TAG, "   [%s] Write failed: %d - saving retry buffer", label, ret);

        // Free old retry buffer if any
        if (s_retry.transmission) {
            sodium_memzero(s_retry.transmission, s_retry.transmission_len);
            free(s_retry.transmission);
        }

        // Move to PSRAM retry buffer (internal SRAM too scarce for long-term hold)
        s_retry.transmission = (uint8_t *)heap_caps_malloc(tp, MALLOC_CAP_SPIRAM);
        if (s_retry.transmission) {
            memcpy(s_retry.transmission, transmission, tp);
            s_retry.transmission_len = tp;
            memcpy(s_retry.prev_msg_hash, pre_msg_hash, 32);
            memcpy(s_retry.snd_auth_private, snd_auth_private, 64);
            s_retry.contact_slot = active_handshake_idx;
            s_retry.pending = true;
            ESP_LOGI(TAG, "   [%s] Retry buffer: %d bytes saved in PSRAM", label, tp);
        } else {
            ESP_LOGE(TAG, "   [%s] PSRAM alloc FAILED! Message lost.", label);
            s_retry.pending = false;
        }

        free(transmission);
        sodium_memzero(pre_msg_hash, sizeof(pre_msg_hash));
        return false;
    }

    free(transmission);

    ESP_LOGI(TAG, "   [%s] sent! Waiting for response...", label);

    // 8. Wait for response
    int content_len = smp_read_block(ssl, block, 10000);
    if (content_len < 0) {
        ESP_LOGE(TAG, "   [FAIL] [%s] No response!", label);
        sodium_memzero(pre_msg_hash, sizeof(pre_msg_hash));
        return false;
    }

    uint8_t *resp = block + 2;

    if (smp_response_is_ok(resp, content_len)) {
        ESP_LOGI(TAG, "   [%s] Server accepted!", label);
        /* id and hash were stored before the write */
        sodium_memzero(pre_msg_hash, sizeof(pre_msg_hash));
        return true;
    }

    sodium_memzero(pre_msg_hash, sizeof(pre_msg_hash));

    // Check for error
    ESP_LOGW(TAG, "   [%s] Response not OK (%d bytes)", label, content_len);
    
    log_response_error(resp, content_len, label);
    
    return false;
}

// ============== Send Chat Message ==============

/**
 * Send a chat message to peer via A_MSG.
 */
bool send_chat_message(
    smp_tls_t *ssl,
    uint8_t *block,
    const uint8_t *session_id,
    const uint8_t *peer_queue_id,
    int peer_queue_id_len,
    const uint8_t *peer_dh_public,
    const uint8_t *our_dh_private,
    const uint8_t *our_dh_public,
    ratchet_state_t *ratchet,
    const uint8_t *snd_auth_private,
    const char *message
) {
    ESP_LOGI(TAG, "");
    ESP_LOGI(TAG, "+----------------------------------------+");
    ESP_LOGI(TAG, "|  [SEND] SENDING CHAT MESSAGE (A_MSG)                              |");
    ESP_LOGI(TAG, "+----------------------------------------+");
    
    handshake_state.ratchet = ratchet;
    
    // Build A_MSG plaintext (msgId and JSON escaping included). Phone 18f:
    // a whole body (a file's message, its description) needs more room.
    size_t plain_cap = s_raw_body ? s_raw_len + 128 : 1024;
    /* Phone 27: a body that does not fit this contact's ratchet message is
     * refused here, before the message id or the ratchet moves */
    size_t body_room = ratchet_max_plaintext(AGENT_MSG_PADDED);
    body_room = body_room > AGENT_MSG_HEAD ? body_room - AGENT_MSG_HEAD : 0;
    if (s_raw_body && (s_raw_len > CHAT_BODY_MAX || s_raw_len > body_room)) {
        ESP_LOGE(TAG, "   [FAIL] chat body too large");
        s_raw_body = NULL;
        return false;
    }
    uint8_t *msg_plain = heap_caps_malloc(plain_cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!msg_plain) {
        s_raw_body = NULL;
        return false;
    }
    int msg_plain_len = build_chat_message(message, msg_plain, (int)plain_cap);
    s_raw_body = NULL;
    if (msg_plain_len < 0) {
        ESP_LOGE(TAG, "   [FAIL] Failed to build A_MSG!");
        sodium_memzero(msg_plain, plain_cap);
        free(msg_plain);
        return false;
    }

    bool ok = encrypt_and_send_agent_msg(
        ssl, block, session_id, peer_queue_id, peer_queue_id_len,
        peer_dh_public, our_dh_private, our_dh_public,
        ratchet, snd_auth_private,
        msg_plain, msg_plain_len,
        true, "A_MSG", NULL, 0
    );
    sodium_memzero(msg_plain, plain_cap);
    free(msg_plain);

    if (ok) {
        ESP_LOGI(TAG, "");
        ESP_LOGI(TAG, "+----------------------------------------+");
        ESP_LOGI(TAG, "|  [SUCCESS] A_MSG ACCEPTED BY SERVER! [SUCCESS]                     |");
        ESP_LOGI(TAG, "|  Message sent to peer!                                  |");
        ESP_LOGI(TAG, "+----------------------------------------+");
    }
    
    return ok;
}

// ============== Delivery Receipt (A_RCVD) ==============

/**
 * Build A_RCVD (delivery receipt) message.
 *
 * Format:
 *   agentMessage = 'M' + sndMsgId(8B) + prevMsgHash + 'V' + Word16(count=1) + receipt
 *   receipt = agentMsgId(8B) + msgHash(shortString 32B) + rcptInfo(Large 0B)
 *
 * @param peer_snd_msg_id  The sndMsgId from the received message (peer's msg_id)
 * @param msg_hash         SHA256 hash of the decrypted body (32 bytes)
 * @param output           Output buffer
 * @param max_len          Output buffer size
 * @return length of built message, or -1 on error
 */
static int build_receipt_message(uint64_t peer_snd_msg_id, const uint8_t *msg_hash,
                                  uint8_t *output, int max_len) {
    int p = 0;
    
    // agentMessage tag = 'M'
    output[p++] = 'M';
    
    // agentMsgId = 8 bytes Big-Endian (our sequential message ID)
    handshake_state.msg_id++;
    uint64_t msg_id = handshake_state.msg_id;
    output[p++] = (msg_id >> 56) & 0xFF;
    output[p++] = (msg_id >> 48) & 0xFF;
    output[p++] = (msg_id >> 40) & 0xFF;
    output[p++] = (msg_id >> 32) & 0xFF;
    output[p++] = (msg_id >> 24) & 0xFF;
    output[p++] = (msg_id >> 16) & 0xFF;
    output[p++] = (msg_id >> 8) & 0xFF;
    output[p++] = msg_id & 0xFF;
    
    // prevMsgHash = shortString
    if (handshake_state.msg_id == 1) {
        output[p++] = 0x00;  // empty (shouldn't happen for receipt, but safe)
    } else {
        output[p++] = 32;
        memcpy(&output[p], handshake_state.prev_msg_hash, 32);
        p += 32;
    }
    
    // aMessage = A_RCVD = 'V' (delivery receipt tag)
    output[p++] = 'V';
    
    // Word8 count = 1 (one receipt) - verified from App's own receipt
    output[p++] = 0x01;
    
    // receipt = agentMsgId(8B) + msgHash(shortString) + rcptInfo(Large)
    
    // agentMsgId = peer's sndMsgId (8 bytes BE)
    output[p++] = (peer_snd_msg_id >> 56) & 0xFF;
    output[p++] = (peer_snd_msg_id >> 48) & 0xFF;
    output[p++] = (peer_snd_msg_id >> 40) & 0xFF;
    output[p++] = (peer_snd_msg_id >> 32) & 0xFF;
    output[p++] = (peer_snd_msg_id >> 24) & 0xFF;
    output[p++] = (peer_snd_msg_id >> 16) & 0xFF;
    output[p++] = (peer_snd_msg_id >> 8) & 0xFF;
    output[p++] = peer_snd_msg_id & 0xFF;
    
    // msgHash = shortString (Word8 len + hash)
    output[p++] = 32;  // len = 32
    memcpy(&output[p], msg_hash, 32);
    p += 32;
    
    // rcptInfo = Large (Word16 BE len + data) - empty (len=0)
    // Verified: App sends Word16, not Word32
    output[p++] = 0x00;
    output[p++] = 0x00;
    
    ESP_LOGI(TAG, "   [MSG] Receipt: msg_id=%llu, peer_sndMsgId=%llu, %d bytes",
             (unsigned long long)msg_id, (unsigned long long)peer_snd_msg_id, p);
    
    return p;
}

/**
 * Send a delivery receipt (A_RCVD) to peer.
 * Uses shared encrypt_and_send_agent_msg() - silent (no push notification).
 *
 * @param peer_snd_msg_id  The sndMsgId from the received message
 * @param msg_hash         SHA256 hash of the decrypted body (32 bytes)
 */
bool send_receipt_message(
    smp_tls_t *ssl,
    uint8_t *block,
    const uint8_t *session_id,
    const uint8_t *peer_queue_id,
    int peer_queue_id_len,
    const uint8_t *peer_dh_public,
    const uint8_t *our_dh_private,
    const uint8_t *our_dh_public,
    ratchet_state_t *ratchet,
    const uint8_t *snd_auth_private,
    uint64_t peer_snd_msg_id,
    const uint8_t *msg_hash
) {
    ESP_LOGI(TAG, "");
    ESP_LOGI(TAG, "+----------------------------------------+");
    ESP_LOGI(TAG, "|  [MSG] SENDING DELIVERY RECEIPT (A_RCVD)                        |");
    ESP_LOGI(TAG, "+----------------------------------------+");
    
    handshake_state.ratchet = ratchet;
    
    // Build receipt plaintext
    uint8_t rcpt_plain[256];
    int rcpt_plain_len = build_receipt_message(peer_snd_msg_id, msg_hash,
                                                rcpt_plain, sizeof(rcpt_plain));
    if (rcpt_plain_len < 0) {
        ESP_LOGE(TAG, "   [FAIL] Failed to build receipt!");
        sodium_memzero(rcpt_plain, sizeof(rcpt_plain));
        return false;
    }

    bool ok = encrypt_and_send_agent_msg(
        ssl, block, session_id, peer_queue_id, peer_queue_id_len,
        peer_dh_public, our_dh_private, our_dh_public,
        ratchet, snd_auth_private,
        rcpt_plain, rcpt_plain_len,
        false, "RECEIPT", NULL, 0  // silent, no push notification
    );
    sodium_memzero(rcpt_plain, sizeof(rcpt_plain));

    if (ok) {
        ESP_LOGI(TAG, "   [OK] Receipt delivered! (✓✓ in app)");
    }
    
    return ok;
}

// ============== Raw Agent Message (Queue Rotation) ==============

/**
 * Build agentMessage with a raw aMessage payload.
 * Used for QADD ("QA"), QKEY ("QK"), QUSE ("QU"), QTEST ("QT").
 *
 * Format: agentMessage = 'M' + agentMsgHeader + aMessage
 *   agentMsgHeader = agentMsgId(8B BE) + prevMsgHash(shortString)
 *   aMessage = raw payload (caller provides tag + data)
 *
 * @param a_message     Raw aMessage payload (e.g. "QA" + sndQueues binary)
 * @param a_message_len Length of aMessage
 * @param output        Output buffer for full agentMessage
 * @param max_len       Output buffer size
 * @return length of built message, or -1 on error
 */
static int build_raw_agent_message(const uint8_t *a_message, int a_message_len,
                                    uint8_t *output, int max_len) {
    int p = 0;

    // agentMessage tag = 'M'
    if (p + 1 > max_len) return -1;
    output[p++] = 'M';

    // agentMsgId = 8 bytes Big-Endian
    if (p + 8 > max_len) return -1;
    handshake_state.msg_id++;
    uint64_t msg_id = handshake_state.msg_id;
    output[p++] = (msg_id >> 56) & 0xFF;
    output[p++] = (msg_id >> 48) & 0xFF;
    output[p++] = (msg_id >> 40) & 0xFF;
    output[p++] = (msg_id >> 32) & 0xFF;
    output[p++] = (msg_id >> 24) & 0xFF;
    output[p++] = (msg_id >> 16) & 0xFF;
    output[p++] = (msg_id >> 8) & 0xFF;
    output[p++] = msg_id & 0xFF;

    // prevMsgHash = shortString
    if (handshake_state.msg_id == 1) {
        if (p + 1 > max_len) return -1;
        output[p++] = 0x00;  // empty
    } else {
        if (p + 1 + 32 > max_len) return -1;
        output[p++] = 32;
        memcpy(&output[p], handshake_state.prev_msg_hash, 32);
        p += 32;
    }

    // aMessage = raw payload from caller (tag + data)
    if (p + a_message_len > max_len) return -1;
    memcpy(&output[p], a_message, a_message_len);
    p += a_message_len;

    return p;
}

/**
 * Send a raw agent message (QADD/QKEY/QUSE/QTEST) to peer.
 * Uses the same encrypt pipeline as A_MSG and A_RCVD.
 *
 * The caller builds the aMessage payload (e.g. "QA" + binary data)
 * and this function wraps it in agentMessage header, then encrypts
 * and sends via the shared pipeline.
 *
 * @param a_message     Raw aMessage payload (tag + data)
 * @param a_message_len Length of aMessage
 * @param notify        true = push notification, false = silent
 * @param label         Logging label (e.g. "QADD")
 */
bool send_raw_agent_message(
    smp_tls_t *ssl,
    uint8_t *block,
    const uint8_t *session_id,
    const uint8_t *peer_queue_id,
    int peer_queue_id_len,
    const uint8_t *peer_dh_public,
    const uint8_t *our_dh_private,
    const uint8_t *our_dh_public,
    ratchet_state_t *ratchet,
    const uint8_t *snd_auth_private,
    const uint8_t *a_message,
    int a_message_len,
    bool notify,
    const char *label
) {
    ESP_LOGI(TAG, "");
    ESP_LOGI(TAG, "+----------------------------------------+");
    ESP_LOGI(TAG, "|  [SEND] SENDING %s                     |", label);
    ESP_LOGI(TAG, "+----------------------------------------+");

    handshake_state.ratchet = ratchet;

    // Build full agentMessage: 'M' + header + raw aMessage
    uint8_t msg_plain[1024];
    int msg_plain_len = build_raw_agent_message(a_message, a_message_len,
                                                 msg_plain, sizeof(msg_plain));
    if (msg_plain_len < 0) {
        ESP_LOGE(TAG, "   [FAIL] Failed to build %s agentMessage!", label);
        sodium_memzero(msg_plain, sizeof(msg_plain));
        return false;
    }

    ESP_LOGI(TAG, "   [%s] agentMessage: %d bytes (aMessage: %d bytes)",
             label, msg_plain_len, a_message_len);

    bool ok = encrypt_and_send_agent_msg(
        ssl, block, session_id, peer_queue_id, peer_queue_id_len,
        peer_dh_public, our_dh_private, our_dh_public,
        ratchet, snd_auth_private,
        msg_plain, msg_plain_len,
        notify, label, NULL, 0
    );
    sodium_memzero(msg_plain, sizeof(msg_plain));

    if (ok) {
        ESP_LOGI(TAG, "   [OK] %s accepted by server!", label);
    }

    return ok;
}

/**
 * Send our AgentRatchetKey (ratchet resync). It is encrypted with the queue
 * key only, and like any agent message it takes the next message id and
 * moves the hash chain on (to sha256 of its info).
 */
bool send_ratchet_key_message(
    smp_tls_t *ssl,
    uint8_t *block,
    const uint8_t *session_id,
    const uint8_t *peer_queue_id,
    int peer_queue_id_len,
    const uint8_t *peer_dh_public,
    const uint8_t *our_dh_private,
    const uint8_t *our_dh_public,
    const uint8_t *snd_auth_private,
    const uint8_t *envelope,
    int envelope_len,
    size_t info_off
) {
    if (envelope_len <= 0 || info_off >= (size_t)envelope_len) return false;
    handshake_state.msg_id++;
    bool ok = encrypt_and_send_agent_msg(
        ssl, block, session_id, peer_queue_id, peer_queue_id_len,
        peer_dh_public, our_dh_private, our_dh_public,
        NULL, snd_auth_private,
        envelope + info_off, envelope_len - (int)info_off,
        true, "RATCHET_KEY", envelope, envelope_len
    );
    if (ok) ESP_LOGI(TAG, "   [OK] Ratchet key accepted by server");
    return ok;
}

uint64_t handshake_get_last_msg_id(void) {
    return handshake_state.msg_id;
}

// ============== Retry After Write Failure ==============

/**
 * Retry sending the last failed message after reconnect.
 * Uses the saved encrypted payload - no re-encryption, no ratchet mutation.
 *
 * @param ssl    New SSL context (after reconnect)
 * @param block  SMP block buffer (SMP_BLOCK_SIZE)
 * @return true if retry succeeded
 */
bool handshake_retry_send(smp_tls_t *ssl, uint8_t *block,
                          const uint8_t *new_session_id) {
    if (!s_retry.pending || !s_retry.transmission || s_retry.transmission_len == 0) {
        ESP_LOGD(TAG, "No pending retry");
        return false;
    }

    ESP_LOGI(TAG, "Retrying failed send: %zu bytes", s_retry.transmission_len);

    // Transmission layout:
    //   [0]      sigLen = 64 (0x40)
    //   [1-64]   signature over [0x20][sessionId][send_body]
    //   [65+]    send_body (corrId + entityId + SEND + encrypted msg)
    //
    // After reconnect, the server has a NEW session_id.
    // The old signature covers the OLD session_id - ERR AUTH guaranteed.
    // Fix: re-sign with the new session_id, then send.

    uint8_t *tx = s_retry.transmission;
    size_t tx_len = s_retry.transmission_len;

    if (tx_len < 66 || tx[0] != 64) {
        ESP_LOGE(TAG, "Retry buffer format invalid: sigLen=%d len=%zu", tx[0], tx_len);
        return false;
    }

    // 1. Signed data = [0x20][new sessionId][send_body]
    size_t body_len = tx_len - 65;
    size_t authorized_len = 33 + body_len;
    uint8_t *authorized = heap_caps_malloc(authorized_len, MALLOC_CAP_SPIRAM);
    if (!authorized) {
        ESP_LOGE(TAG, "Retry: alloc failed - keeping buffer");
        return false;
    }
    authorized[0] = 32;
    memcpy(&authorized[1], new_session_id, 32);
    memcpy(&authorized[33], &tx[65], body_len);
    ESP_LOGI(TAG, "   Retry with new session ID prefix: %02x%02x%02x%02x",
             new_session_id[0], new_session_id[1], new_session_id[2], new_session_id[3]);

    // 2. Re-sign and replace the signature at offset 1-64
    uint8_t new_signature[64];
    crypto_sign_detached(new_signature, NULL, authorized, authorized_len, s_retry.snd_auth_private);
    free(authorized);
    memcpy(&tx[1], new_signature, 64);

    ESP_LOGI(TAG, "Retry: re-signed for the new session (%zu bytes authorized)", authorized_len);

    // 4. Send
    int ret = smp_write_command_block(ssl, block, tx, tx_len);
    if (ret != 0) {
        ESP_LOGE(TAG, "Retry write ALSO failed: %d - keeping buffer", ret);
        return false;
    }

    // Wait for OK response
    int content_len = smp_read_block(ssl, block, 10000);
    if (content_len < 0) {
        ESP_LOGE(TAG, "Retry: no server response");
        return false;
    }

    uint8_t *resp = block + 2;
    bool ok = smp_response_is_ok(resp, content_len);

    if (ok) {
        ESP_LOGI(TAG, "Retry SUCCEEDED!");

        // Apply the saved prev_msg_hash and persist
        memcpy(handshake_state.prev_msg_hash, s_retry.prev_msg_hash, 32);
        handshake_save_state();

        // Clean up
        handshake_clear_retry();
        return true;
    }

    ESP_LOGW(TAG, "Retry: server did not respond OK (%d bytes)", content_len);
    return false;
}

bool handshake_has_retry_pending(void) {
    return s_retry.pending;
}

void handshake_clear_retry(void) {
    if (s_retry.transmission) {
        // SEC: encrypted payload + ratchet state = plaintext reconstructable.
        // sodium_memzero is mandatory crypto hygiene, not paranoia.
        sodium_memzero(s_retry.transmission, s_retry.transmission_len);
        free(s_retry.transmission);
        s_retry.transmission = NULL;
    }
    s_retry.transmission_len = 0;
    s_retry.pending = false;
    sodium_memzero(s_retry.prev_msg_hash, 32);
    sodium_memzero(s_retry.snd_auth_private, 64);
    s_retry.contact_slot = 0;
}

// ============== Persistence ==============

// Compact struct for NVS - only the fields needed after reboot
typedef struct {
    uint64_t msg_id;
    uint8_t prev_msg_hash[32];
    uint8_t valid;  // 1 = valid
} handshake_persist_t;

bool handshake_save_state(void) {
    if (!handshake_array) return false;

    handshake_persist_t data;
    data.msg_id = handshake_state.msg_id;
    memcpy(data.prev_msg_hash, handshake_state.prev_msg_hash, 32);
    data.valid = 1;

    char key[16];
    snprintf(key, sizeof(key), "hand_%02x", active_handshake_idx);

    esp_err_t ret = smp_storage_save_blob_sync(key, &data, sizeof(data));
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "handshake_save_state('%s') FAILED: %s", key, esp_err_to_name(ret));
        sodium_memzero(&data, sizeof(data));
        return false;
    }

    ESP_LOGI(TAG, "Handshake [%d] saved: msg_id=%llu",
             active_handshake_idx, (unsigned long long)data.msg_id);
    sodium_memzero(&data, sizeof(data));
    return true;
}

bool handshake_set_confirmation_sent(const uint8_t *conn_info, size_t conn_info_len) {
    if (!handshake_array || !conn_info) return false;
    /* The peer's agent records our confirmation as our message 1 and the
     * SHA-256 of its decrypted body (AgentConnInfoReply) as the start of
     * the hash chain. Our first A_MSG (receipt or chat) is 2. */
    handshake_state.msg_id = 1;
    sg_sha256(conn_info, conn_info_len, handshake_state.prev_msg_hash);
    return handshake_save_state();
}

bool handshake_load_state(void) {
    if (!handshake_array) return false;

    char key[16];
    snprintf(key, sizeof(key), "hand_%02x", active_handshake_idx);

    if (!smp_storage_exists(key)) {
        // Nothing stored: a new contact. Start the message chain from
        // zero (the slot may hold the counter of a deleted contact).
        handshake_state.msg_id = 0;
        sodium_memzero(handshake_state.prev_msg_hash, 32);
        ESP_LOGI(TAG, "handshake_load_state: '%s' not found", key);
        return false;
    }

    handshake_persist_t data;
    size_t loaded_len = 0;
    esp_err_t ret = smp_storage_load_blob(key, &data, sizeof(data), &loaded_len);
    if (ret != ESP_OK || loaded_len != sizeof(data) || !data.valid) {
        ESP_LOGW(TAG, "handshake_load_state: invalid data from '%s'", key);
        sodium_memzero(&data, sizeof(data));
        return false;
    }

    handshake_state.msg_id = data.msg_id;
    memcpy(handshake_state.prev_msg_hash, data.prev_msg_hash, 32);

    ESP_LOGI(TAG, "Handshake [%d] restored: msg_id=%llu",
             active_handshake_idx, (unsigned long long)data.msg_id);
    sodium_memzero(&data, sizeof(data));
    return true;
}