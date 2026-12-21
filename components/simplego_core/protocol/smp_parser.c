/**
 * SimpleGo - smp_parser.c
 * Agent protocol message parser implementation
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "smp_parser.h"
#include "smp_types.h"
#include "smp_utils.h"
#include "smp_crypto.h"
#include "smp_peer.h"
#include "smp_contacts.h"
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include "esp_log.h"
#include "reply_queue.h"   // Session 34 Phase 6: per-contact reply queues
#include "smp_ratchet.h"
#include "smp_tasks.h"    // Session 47: smp_notify_ui_status for connect progress
#include "sodium.h"
#include "smp_contact_hs.h" // handshake state per contact
#include "smp_cmd.h"        // smp_uri_sender_can_secure()

static const char *TAG = "SMP_PARS";

// ============== Helper: Find simplex:/invitation in decrypted data ==============

static char* extract_full_invitation_uri(const uint8_t *data, int data_len, int *out_len) {
    for (int i = 0; i < data_len - 20; i++) {
        if (data[i] == 's' && data[i+1] == 'i' && data[i+2] == 'm' && 
            data[i+3] == 'p' && data[i+4] == 'l' && data[i+5] == 'e' &&
            data[i+6] == 'x' && data[i+7] == ':') {
            
            int start = i;
            int end = i;
            
            while (end < data_len && data[end] >= 32 && data[end] < 127) {
                end++;
            }
            
            int uri_len = end - start;
            if (uri_len > 50 && uri_len < 16384) {
                char *uri = malloc(uri_len + 1);
                if (uri) {
                    memcpy(uri, &data[start], uri_len);
                    uri[uri_len] = 0;
                    *out_len = uri_len;
                    return uri;
                }
            }
        }
    }
    return NULL;
}

// ============== Helper: Parse e2e parameter ==============

static void parse_e2e_params(const char *uri) {
    ESP_LOGI(TAG, "");
    ESP_LOGI(TAG, "      [LOCK] PARSING E2E RATCHET PARAMETERS...");
    
    // Find e2e version (e2e=v=2-3 or after decode)
    const char *e2e_v = strstr(uri, "e2e=v=");
    if (!e2e_v) {
        e2e_v = strstr(uri, "&e2e=v");
    }
    
    if (e2e_v) {
        const char *v_start = strstr(e2e_v, "v=");
        if (v_start) {
            v_start += 2;
            char version[20] = {0};
            int vi = 0;
            while (*v_start && *v_start != '&' && *v_start != ' ' && vi < 19) {
                version[vi++] = *v_start++;
            }
            ESP_LOGI(TAG, "      E2E Version: %s", version);
        }
    }
    
    // Find x3dh= directly in the (decoded) URI
    const char *x3dh = strstr(uri, "x3dh=");
    if (!x3dh) {
        ESP_LOGW(TAG, "      [WARN] No x3dh= parameter found!");
        return;
    }
    
    x3dh += 5;  // skip "x3dh="
    
    ESP_LOGI(TAG, "      [KEY] X3DH Keys found!");
    
    // Find comma separator between two keys
    const char *comma = strchr(x3dh, ',');
    if (!comma) {
        ESP_LOGW(TAG, "      [WARN] No comma found in x3dh - expected two keys!");
        return;
    }
    
    // First key (before comma)
    int key1_len = comma - x3dh;
    char key1_b64[150] = {0};
    if (key1_len > 0 && key1_len < (int)sizeof(key1_b64)) {
        memcpy(key1_b64, x3dh, key1_len);
        ESP_LOGI(TAG, "      Key1 B64 (%d chars): %.60s...", key1_len, key1_b64);
        
        // Clean up the base64 string - remove any trailing whitespace
        int clean_len = strlen(key1_b64);
        while (clean_len > 0 && (key1_b64[clean_len-1] == ' ' || key1_b64[clean_len-1] == '\n')) {
            key1_b64[--clean_len] = '\0';
        }
        
        uint8_t key1_spki[100];
        int key1_decoded = base64url_decode(key1_b64, key1_spki, sizeof(key1_spki));
        ESP_LOGI(TAG, "      Key1 decode result: %d bytes", key1_decoded);
        if (key1_decoded > 0) {
            ESP_LOGI(TAG, "      Key1 decoded: %d bytes", key1_decoded);
            
            // Verify X448 OID (1.3.101.111 = 2b 65 6f)
            if (key1_decoded >= 68 && 
                key1_spki[0] == 0x30 && key1_spki[2] == 0x30 &&
                key1_spki[4] == 0x06 && key1_spki[5] == 0x03 &&
                key1_spki[6] == 0x2b && key1_spki[7] == 0x65 && key1_spki[8] == 0x6f) {
                
                ESP_LOGI(TAG, "      [OK] Key1 is X448 (OID 1.3.101.111)!");
                memcpy(pending_peer.e2e_key1, key1_spki + 12, 56);
                pending_peer.has_e2e = 1;
                
            } else {
                ESP_LOGW(TAG, "      [WARN] Key1 format unexpected (not X448 SPKI?)");
            }
        } else {
            ESP_LOGW(TAG, "      [FAIL] Key1 decode FAILED! Check base64url_decode");
            // Show first and last chars of the base64 for debugging
            ESP_LOGW(TAG, "         First 20 chars: %.20s", key1_b64);
            ESP_LOGW(TAG, "         Last 10 chars: %s", key1_b64 + (key1_len > 10 ? key1_len - 10 : 0));
        }
    }
    
    // Second key (after comma, until & or end)
    const char *key2_start = comma + 1;
    const char *key2_end = key2_start;
    while (*key2_end && *key2_end != '&' && *key2_end != ' ') key2_end++;
    
    int key2_len = key2_end - key2_start;
    char key2_b64[150] = {0};
    if (key2_len > 0 && key2_len < (int)sizeof(key2_b64)) {
        memcpy(key2_b64, key2_start, key2_len);
        ESP_LOGI(TAG, "      Key2 B64 (%d chars): %.60s...", key2_len, key2_b64);
        
        // Clean up
        int clean_len = strlen(key2_b64);
        while (clean_len > 0 && (key2_b64[clean_len-1] == ' ' || key2_b64[clean_len-1] == '\n')) {
            key2_b64[--clean_len] = '\0';
        }
        
        uint8_t key2_spki[100];
        int key2_decoded = base64url_decode(key2_b64, key2_spki, sizeof(key2_spki));
        ESP_LOGI(TAG, "      Key2 decode result: %d bytes", key2_decoded);
        if (key2_decoded > 0) {
            ESP_LOGI(TAG, "      Key2 decoded: %d bytes", key2_decoded);
            
            // Verify X448 OID
            if (key2_decoded >= 68 && 
                key2_spki[0] == 0x30 && key2_spki[2] == 0x30 &&
                key2_spki[4] == 0x06 && key2_spki[5] == 0x03 &&
                key2_spki[6] == 0x2b && key2_spki[7] == 0x65 && key2_spki[8] == 0x6f) {
                
                ESP_LOGI(TAG, "      [OK] Key2 is X448 (OID 1.3.101.111)!");
                memcpy(pending_peer.e2e_key2, key2_spki + 12, 56);
                
            } else {
                ESP_LOGW(TAG, "      [WARN] Key2 format unexpected");
            }
        } else {
            ESP_LOGW(TAG, "      [FAIL] Key2 decode FAILED!");
        }
    }
    
    // Check for kem_key (PQ encryption)
    if (strstr(uri, "kem_key=")) {
        ESP_LOGI(TAG, "      [SEC] KEM key found (Post-Quantum encryption!)");
    }
    
    if (pending_peer.has_e2e) {
        ESP_LOGI(TAG, "");
        ESP_LOGI(TAG, "      [OK] E2E KEYS EXTRACTED SUCCESSFULLY!");
        ESP_LOGI(TAG, "      [WARN]  NOTE: X448 crypto not yet implemented!");
        ESP_LOGI(TAG, "      [WARN]  Need wolfSSL for X448 DH operations.");
    }
}

// ============== Agent Message Parsing ==============

int parse_agent_message(contact_t *contact, const uint8_t *plain, int plain_len) {
    int result = 0;
    ESP_LOGI(TAG, "");
    ESP_LOGI(TAG, "   🔬 AGENT MESSAGE ANALYSIS:");
    
    const uint8_t *content = plain;
    int content_len = plain_len;
    
    if (plain_len >= 2) {
        uint16_t prefix_len = (plain[0] << 8) | plain[1];
        if (prefix_len > 0 && prefix_len < plain_len - 2 && prefix_len < 16100) {
            ESP_LOGI(TAG, "      📏 Length prefix: %d bytes (total: %d)", prefix_len, plain_len);
            content = plain + 2;
            content_len = prefix_len;
        }
    }
    
    // Scan for X25519 SPKI header
    int sender_key_offset = -1;
    uint8_t sender_key_raw[32];
    
    for (int i = 0; i < content_len - 44; i++) {
        if (content[i] == 0x30 && content[i+1] == 0x2a && content[i+2] == 0x30 &&
            content[i+3] == 0x05 && content[i+4] == 0x06 && content[i+5] == 0x03 &&
            content[i+6] == 0x2b && content[i+7] == 0x65 && content[i+8] == 0x6e &&
            content[i+9] == 0x03 && content[i+10] == 0x21 && content[i+11] == 0x00) {
            
            sender_key_offset = i;
            ESP_LOGI(TAG, "");
            ESP_LOGI(TAG, "      [KEY] Found X25519 SPKI at offset %d!", i);
            
            memcpy(sender_key_raw, &content[i + 12], 32);
            break;
        }
    }
    
    if (sender_key_offset < 0) {
        ESP_LOGW(TAG, "      [WARN] No X25519 SPKI found in message!");
        return 0;
    }
    
    int after_key_offset = sender_key_offset + 44;
    int after_key_len = content_len - after_key_offset;
    
    ESP_LOGI(TAG, "");
    ESP_LOGI(TAG, "      [PKG] Data after SPKI key (%d bytes):", after_key_len);
    if (after_key_len > 0) {
    }
    
    // Try DH decryption
    if (after_key_len > 40) {
        ESP_LOGI(TAG, "");
        ESP_LOGI(TAG, "      [LOCK] Attempting DH decryption on post-key data...");
        
        uint8_t *decrypted = smp_big_alloc(after_key_len);
        if (decrypted) {
            int dec_len = decrypt_client_msg(&content[after_key_offset], after_key_len,
                                             sender_key_raw,
                                             contact->rcv_dh_secret,
                                             decrypted);
            
            if (dec_len > 0) {
                ESP_LOGI(TAG, "      [OK] DH Decryption SUCCESS! (%d bytes)", dec_len);
                
                if (dec_len >= 6) {
                    int toff = -1;
                    for (int i = 0; i < 10 && i < dec_len - 3; i++) {
                        if (decrypted[i] == '_') { toff = i; }  // 36b: find LAST '_' (handles __ separator)
                    }
                    if (toff < 0) toff = 2;
                    
                    uint16_t ver = (decrypted[toff + 1] << 8) | decrypted[toff + 2];
                    char type = decrypted[toff + 3];
                    
                    ESP_LOGI(TAG, "");
                    ESP_LOGI(TAG, "      [PKG] Agent Version: %d", ver);
                    ESP_LOGI(TAG, "      [MSG] Message Type: '%c' (0x%02x)", 
                             (type >= 32 && type < 127) ? type : '?', type);
                    
                    if (type == 'C') {
                        ESP_LOGI(TAG, "      [OK] CONFIRMATION received!");
                    }
                    else if (type == 'I') {
                        ESP_LOGI(TAG, "      [OK] INVITATION received!");
                        smp_notify_ui_status("Invitation received!");
                        
                        int uri_len = 0;
                        char *full_uri = extract_full_invitation_uri(decrypted, dec_len, &uri_len);
                        
                        if (full_uri) {
                            ESP_LOGI(TAG, "");
                            ESP_LOGI(TAG, "      [INFO] Invitation URI received (%d chars)", uri_len);
                            
                            for (int pass = 0; pass < 4; pass++) {
                                if (!strchr(full_uri, '%')) break;
                                url_decode_inplace(full_uri);
                            }
                            
                            // Find where URI ends in original decrypted buffer
                            // Search for "simplex:" in decrypted to find start
                            int uri_start_in_dec = -1;
                            for (int i = 0; i < dec_len - 10; i++) {
                                if (decrypted[i] == 's' && decrypted[i+1] == 'i' && 
                                    decrypted[i+2] == 'm' && decrypted[i+3] == 'p' &&
                                    decrypted[i+4] == 'l' && decrypted[i+5] == 'e' &&
                                    decrypted[i+6] == 'x' && decrypted[i+7] == ':') {
                                    uri_start_in_dec = i;
                                    break;
                                }
                            }
                            
                            if (uri_start_in_dec >= 0) {
                                // Find where URI ends (first non-printable char)
                                int uri_end_in_dec = uri_start_in_dec;
                                while (uri_end_in_dec < dec_len && 
                                       decrypted[uri_end_in_dec] >= 32 && 
                                       decrypted[uri_end_in_dec] < 127) {
                                    uri_end_in_dec++;
}
                                
                                // Search for ALL X25519 SPKI in entire message
                                ESP_LOGI(TAG, "      [FIND] Searching ALL X25519 SPKI in decrypted:");
                                int found_count = 0;
                                for (int i = 0; i < dec_len - 44; i++) {
                                    if (decrypted[i] == 0x30 && decrypted[i+1] == 0x2a) {
                                        found_count++;
                                        uint8_t *key = &decrypted[i + 12];
                                        ESP_LOGI(TAG, "         [%d] SPKI at offset %d: %02x%02x%02x%02x...", 
                                                 found_count, i, key[0], key[1], key[2], key[3]);
                                    }
                                }
                                ESP_LOGI(TAG, "      [DATA] Total X25519 keys found: %d", found_count);
                                
                                // Search for X25519 SPKI AFTER the URI (logged only: the
                                // E2E key of the reply queue comes from the PubHeader SPKI)
                                for (int i = uri_end_in_dec; i < dec_len - 44; i++) {
                                    if (decrypted[i] == 0x30 && decrypted[i+1] == 0x2a) {
                                        ESP_LOGI(TAG, "      [KEY] Found X25519 SPKI at offset %d!", i);
                                        uint8_t *key = &decrypted[i + 12];
                                        ESP_LOGI(TAG, "         Key: %02x%02x%02x%02x...", 
                                                 key[0], key[1], key[2], key[3]);
                                        break;
                                    }
                                }
                            }
                            
                            // Agent version of the invitation: the highest common one
                            uint16_t agreed_av = 0;
                            bool av_ok = smp_link_agent_version(full_uri, strlen(full_uri),
                                                                SMP_AGENT_VERSION_MIN,
                                                                SMP_AGENT_VERSION_MAX,
                                                                &agreed_av) == 0;
                            if (av_ok) {
                                pending_peer_agent_version = agreed_av;
                                ESP_LOGI(TAG, "      Agent version: %u (ours %d-%d)",
                                         agreed_av, SMP_AGENT_VERSION_MIN, SMP_AGENT_VERSION_MAX);
                            }

                            // Parse SMP server info
                            char *smp_start = strstr(full_uri, "smp://");
                            pending_peer_snd_secure = smp_start &&
                                smp_uri_sender_can_secure(smp_start, strlen(smp_start));
                            if (smp_start) {
                                ESP_LOGI(TAG, "      Peer queue mode: %s",
                                         pending_peer_snd_secure ? "sender can secure (q=m)"
                                                                 : "no q=m (not supported)");
                                char *at = strchr(smp_start, '@');
                                char *slash = at ? strchr(at, '/') : NULL;
                                char *hash = slash ? strchr(slash, '#') : NULL;
                                
                                // SEC-07: Extract server fingerprint from smp://FINGERPRINT@host
                                if (at) {
                                    const char *fp_start = smp_start + 6;  // skip "smp://"
                                    int fp_b64_len = (int)(at - fp_start);
                                    if (fp_b64_len > 0 && fp_b64_len < 48) {
                                        char fp_b64[48] = {0};
                                        memcpy(fp_b64, fp_start, fp_b64_len);
                                        int fp_dec = base64url_decode(fp_b64,
                                            pending_peer.key_hash, 32);
                                        if (fp_dec == 32) {
                                            ESP_LOGI(TAG, "      [SEC] SEC-07: Peer fingerprint: %02x%02x%02x%02x...",
                                                     pending_peer.key_hash[0], pending_peer.key_hash[1],
                                                     pending_peer.key_hash[2], pending_peer.key_hash[3]);
                                        } else {
                                            ESP_LOGW(TAG, "      [WARN] SEC-07: Peer fingerprint decode failed (%d bytes)",
                                                     fp_dec);
                                        }
                                    }
                                }

                                pending_peer.host[0] = '\0';      /* no host of an earlier peer */
                                pending_peer.onion_host[0] = '\0';
                                if (at && slash) {
                                    /* every host of the authority and of "srv="
                                     * (the apps put the onion host there); one
                                     * choice for all of them (smp_host_choose) */
                                    smp_hosts_t hosts;
                                    int uport = 5223;
                                    if (smp_uri_server(smp_start, strlen(smp_start), &hosts, &uport) != 0)
                                        memset(&hosts, 0, sizeof(hosts));
                                    pending_peer.port = uport;
                                    if (smp_hosts_use(&hosts)) {
                                        peer_queue_set_hosts(&pending_peer, &hosts);
                                        ESP_LOGI(TAG, "");
                                        /* Phone 27c: the host is not logged (no relay addresses) */
                                        ESP_LOGI(TAG, "      Peer server: a host chosen, port %d%s",
                                                 pending_peer.port,
                                                 hosts.onion[0] ? " (also an onion host)" : "");
                                    } else {
                                        ESP_LOGW(TAG, "      Peer server: no host usable in this mode");
                                    }
                                    
                                    char *qend = hash ? hash : (slash + strlen(slash));
                                    char *q_mark = strchr(slash, '?');
                                    if (q_mark && (!qend || q_mark < qend)) qend = q_mark;
                                    
                                    int qlen = qend - slash - 1;
                                    if (qlen > 0 && qlen < 48) {
                                        char qid_b64[48] = {0};
                                        memcpy(qid_b64, slash + 1, qlen);
                                        pending_peer.queue_id_len = base64url_decode(
                                            qid_b64, pending_peer.queue_id, 32);
                                        ESP_LOGI(TAG, "      [MAIL] Queue ID: %s (%d bytes)", 
                                                 qid_b64, pending_peer.queue_id_len);
                                    }
                                }
                                
                                // Find dh= parameter (SMP level) - this is for SERVER-LEVEL encryption only!
                                char *dh = strstr(smp_start, "dh=");
                                if (dh) {
                                    dh += 3;
                                    char *dh_end = dh;
                                    while (*dh_end && *dh_end != '&' && *dh_end != ' ' && *dh_end != '#') dh_end++;
                                    int dh_len = dh_end - dh;
                                    
                                    if (dh_len > 40 && dh_len < 120) {
                                        char dh_b64[100] = {0};
                                        memcpy(dh_b64, dh, dh_len);
                                        
                                        uint8_t spki[48];
                                        int spki_len = base64url_decode(dh_b64, spki, 48);
                                        
                                        if (spki_len >= 44) {
                                            memcpy(pending_peer.dh_public, spki + 12, 32);
                                            pending_peer.has_dh = 1;
                                            
                                            // The dh= parameter is the peer queue's DH key, not
                                            // the E2E key of our reply queue (that comes from the
                                            // PubHeader SPKI).
                                            
                                            ESP_LOGI(TAG, "      [KEY] SMP DH Key: %02x%02x%02x%02x... [OK] (server-level only)",
                                                     pending_peer.dh_public[0], pending_peer.dh_public[1],
                                                     pending_peer.dh_public[2], pending_peer.dh_public[3]);
                                        }
                                    }
                                }
                            }
                            
                            // Parse E2E parameters (the critical part!)
                            parse_e2e_params(full_uri);
                            
                            pending_peer.valid = (strlen(pending_peer.host) > 0 && 
                                                  pending_peer.queue_id_len > 0);
                            
                            int inv_idx = (int)(contact - contacts_db.contacts);
                            contact_hs_state_t inv_st = contact_hs_get(inv_idx);
                            if (inv_st >= CONTACT_HS_CONF_SENT) {
                                /* Redelivered (reset before the ACK) or a second
                                 * join: our confirmation is already out. */
                                ESP_LOGW(TAG, "      Invitation for contact [%d] already answered (%s), not sent again",
                                         inv_idx, contact_hs_name(inv_st));
                            } else if (pending_peer.valid && pending_peer.has_dh && !av_ok) {
                                /* No common agent version: an app older than the
                                 * versions we speak. Not retried. */
                                ESP_LOGE(TAG, "      Invitation for contact [%d]: no common agent version (ours %d-%d)",
                                         inv_idx, SMP_AGENT_VERSION_MIN, SMP_AGENT_VERSION_MAX);
                                smp_notify_ui_status("Peer app too old");
                            } else if (pending_peer.valid && pending_peer.has_dh &&
                                       !pending_peer_snd_secure) {
                                /* Only the fast handshake is spoken; a queue the
                                 * sender cannot secure comes from an old app.
                                 * Not retried: the invitation is dropped. */
                                ESP_LOGE(TAG, "      Invitation for contact [%d]: peer queue without q=m, not supported",
                                         inv_idx);
                                smp_notify_ui_status("Peer app too old");
                            } else if (pending_peer.valid && pending_peer.has_dh) {
                                ESP_LOGI(TAG, "");
                                ESP_LOGI(TAG, "      +----------------------------------------+");
                                if (pending_peer.has_e2e) {
                                    ESP_LOGI(TAG, "      |  🎯 READY! (with E2E Ratchet keys)  |");
                                } else {
                                    ESP_LOGI(TAG, "      |  [WARN]  READY! (NO E2E keys found!)    |");
                                }
                                ESP_LOGI(TAG, "      +----------------------------------------+");
                                
                                ESP_LOGI(TAG, "");
                                ESP_LOGI(TAG, "      Auto-connecting to peer...");
                                smp_notify_ui_status("Connecting to peer...");
                                
                                bool sent = false, fast = false;
                                if (peer_connect(peer_queue_host(&pending_peer), pending_peer.port, pending_peer.key_hash, inv_idx)) {
                                    smp_notify_ui_status("Key exchange...");
                                    // Switch ratchet to this contact's slot
                                    ratchet_set_active(inv_idx);
                                    ESP_LOGI(TAG, "      Ratchet slot -> [%d] for X3DH + encrypt", inv_idx);
                                    sent = send_agent_confirmation(contact, inv_idx, &fast);
                                    peer_disconnect();
                                }
                                if (sent) {
                                    contact_hs_set(inv_idx, CONTACT_HS_CONF_SENT,
                                                   fast ? CONTACT_HS_FAST_SENT : 0);
                                } else if (peer_confirmation_refused()) {
                                    /* The peer's queue is gone or blocked: asking
                                     * the relay again would only repeat this. */
                                    ESP_LOGE(TAG, "      Confirmation for contact [%d] refused by the peer's relay, invitation dropped",
                                             inv_idx);
                                    smp_notify_ui_status("Invitation no longer valid");
                                } else {
                                    ESP_LOGW(TAG, "      Confirmation for contact [%d] not sent, invitation kept", inv_idx);
                                    smp_notify_ui_status("Peer unreachable, retrying...");
                                    result = -1;
                                }
                            }

                            sodium_memzero(full_uri, (size_t)uri_len + 1);
                            free(full_uri);
                        } else {
                            ESP_LOGW(TAG, "      [WARN] Could not extract invitation URI!");
                        }
                    }
                }
            }
            sodium_memzero(decrypted, (size_t)after_key_len);
            free(decrypted);
        }
    }
    
    if (sender_key_offset > 0) {
        ESP_LOGI(TAG, "");
        ESP_LOGI(TAG, "      [INFO] Data BEFORE SPKI key (%d bytes)", sender_key_offset);
        
        for (int i = 0; i < sender_key_offset - 1; i++) {
            if (content[i] >= '1' && content[i] <= '9' && content[i+1] == ',') {
                ESP_LOGI(TAG, "      [PIN] Version '%c' found at offset %d", content[i], i);  // log-ok: one version digit
            }
        }
    }
    
    ESP_LOGI(TAG, "");
    return result;
}
