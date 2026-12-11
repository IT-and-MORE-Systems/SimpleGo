/**
 * SimpleGo - smp_contacts.c
 * Contact management and NVS persistence
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "smp_contacts.h"
#include "smp_types.h"
#include "smp_utils.h"
#include "smp_network.h"
#include "smp_cmd.h"       // NEW/IDS at the negotiated SMP version
#include <string.h>
#include <stdio.h>
#include "esp_log.h"
#include "sg_entropy.h"    // random bytes from the fail-closed entropy pool
#include "esp_heap_caps.h"
#include "nvs_flash.h"
#include "sodium.h"
#include "reply_queue.h"   // Session 34 Phase 6: per-contact reply queues
#include "smp_storage.h"  // 36a: smp_storage_delete for NVS key cleanup
#include "smp_ratchet.h"  // Bug #26: ratchet_wipe_slot for contact deletion
#include "smp_outbox.h"
#include "smp_history.h"  // Bug #26: smp_history_delete for SD card cleanup
#include "smp_rotation.h" // Session 49: skip RQ SUB during rotation
#include "smp_contact_hs.h" // queues known to be gone are not subscribed
#include "sg_transport_core.h" // slot generation of the isolation tuple
#include "sg_send.h"        // Phone 18s: the choice for files sent to a contact
#include "smp_timed.h"      // Phone 18s: its disappearing messages
extern void smp_clear_42d(int idx);  // 36b: reset 42d bitmap on delete
#include "freertos/ringbuf.h"

// Ring buffer for forwarding batched TX2 frames to App Task
extern RingbufHandle_t net_to_app_buf;

/* A message the Network Task could not hand to the App Task: one that came
 * with a SUB reply before the ring buffer existed, or any while the ring
 * buffer was full. It was not acknowledged, so a new SUB later makes the
 * relay deliver it again. Set by the Network Task, taken by the App Task. */
static volatile bool s_msgs_lost = false;

bool smp_contacts_take_lost_msgs(void)
{
    bool lost = s_msgs_lost;
    s_msgs_lost = false;
    return lost;
}

static const char *TAG = "SMP_CONT";

// ============== Global Definitions ==============

const uint8_t ED25519_SPKI_HEADER[12] = {
    0x30, 0x2a, 0x30, 0x05, 0x06, 0x03, 0x2b, 0x65, 0x70, 0x03, 0x21, 0x00
};
const uint8_t X25519_SPKI_HEADER[12] = {
    0x30, 0x2a, 0x30, 0x05, 0x06, 0x03, 0x2b, 0x65, 0x6e, 0x03, 0x21, 0x00
};
contacts_db_t contacts_db = {0};

// NVS defer flag: when true, add_contact skips NVS write (for PSRAM-stack callers)
volatile bool contacts_nvs_deferred = false;

// ============== Session 33: PSRAM Init ==============

bool contacts_init_psram(void) {
    if (contacts_db.contacts) {
        ESP_LOGW(TAG, "Contacts array already allocated");
        return true;
    }

    contacts_db.contacts = (contact_t *)heap_caps_calloc(
        MAX_CONTACTS, sizeof(contact_t), MALLOC_CAP_SPIRAM);

    if (!contacts_db.contacts) {
        ESP_LOGE(TAG, "Failed to allocate contacts array in PSRAM! (%zu bytes)",
                 MAX_CONTACTS * sizeof(contact_t));
        return false;
    }

    contacts_db.num_contacts = 0;
    ESP_LOGI(TAG, "Contacts array allocated: %d slots, %zu bytes in PSRAM",
             MAX_CONTACTS, MAX_CONTACTS * sizeof(contact_t));
    return true;
}

// ============== NVS Functions ==============

bool load_contacts_from_nvs(void) {
    if (!contacts_db.contacts) {
        ESP_LOGE(TAG, "NVS Load: contacts array not allocated!");
        return false;
    }

    // Reset
    memset(contacts_db.contacts, 0, MAX_CONTACTS * sizeof(contact_t));
    contacts_db.num_contacts = 0;

    // Session 33: per-contact keys ("cnt_00" to "cnt_7f"); Phone 15:
    // records of the open profile (smp_storage.h)
    bool found_any = false;
    for (int i = 0; i < MAX_CONTACTS; i++) {
        char key[16];
        snprintf(key, sizeof(key), "cnt_%02x", i);

        size_t required_size = 0;
        esp_err_t err = smp_storage_load_blob(key, &contacts_db.contacts[i], sizeof(contact_t),
                                              &required_size);
        /* Phone 18s: a record from before strip_override loads as
         * INHERIT (the rest of the struct is zero from the memset) */
        bool size_ok = required_size == sizeof(contact_t) || required_size == CONTACT_V1_SIZE;
        if (err == ESP_OK && required_size == CONTACT_V1_SIZE) contacts_db.contacts[i].strip_override = 0;
        if (contacts_db.contacts[i].strip_override > 2) contacts_db.contacts[i].strip_override = 0;
        if (err == ESP_OK && size_ok &&
            contacts_db.contacts[i].active) {
            contacts_db.num_contacts++;
            found_any = true;
            ESP_LOGI(TAG, "NVS: Loaded [%d] (rcvId prefix: %02x%02x%02x%02x)",
                     i,
                     contacts_db.contacts[i].recipient_id[0],
                     contacts_db.contacts[i].recipient_id[1],
                     contacts_db.contacts[i].recipient_id[2],
                     contacts_db.contacts[i].recipient_id[3]);
        } else {
            memset(&contacts_db.contacts[i], 0, sizeof(contact_t));
        }
    }

    if (found_any) {
        ESP_LOGI(TAG, "NVS: Loaded %d contact(s)!", contacts_db.num_contacts);
        return true;
    }

    ESP_LOGI(TAG, "NVS: No saved contacts found");
    return false;
}

bool save_contacts_to_nvs(void) {
    if (!contacts_db.contacts) {
        ESP_LOGE(TAG, "NVS Save: contacts array not allocated!");
        return false;
    }

    // Session 33: Save each active contact individually
    int saved = 0;
    bool ok = true;
    for (int i = 0; i < MAX_CONTACTS; i++) {
        char key[16];
        snprintf(key, sizeof(key), "cnt_%02x", i);

        if (contacts_db.contacts[i].active) {
            esp_err_t err = smp_storage_save_blob(key, &contacts_db.contacts[i], sizeof(contact_t));
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "NVS: Failed to save '%s': %s", key, esp_err_to_name(err));
                ok = false;
            } else {
                saved++;
            }
        } else if (smp_storage_exists(key)) {
            // Erase key if contact was removed
            smp_storage_delete(key);
        }
    }

    if (ok) {
        ESP_LOGI(TAG, "NVS: %d contacts saved (per-contact keys)", saved);
        return true;
    }

    ESP_LOGE(TAG, "NVS: Commit failed");
    return false;
}

// Session 33: Save a single contact (faster than saving all)
bool save_contact_single(int idx) {
    if (!contacts_db.contacts || idx < 0 || idx >= MAX_CONTACTS) {
        return false;
    }

    char key[16];
    snprintf(key, sizeof(key), "cnt_%02x", idx);

    esp_err_t err = ESP_OK;
    if (contacts_db.contacts[idx].active) {
        err = smp_storage_save_blob(key, &contacts_db.contacts[idx], sizeof(contact_t));
    } else {
        smp_storage_delete(key);
    }

    if (err == ESP_OK) {
        ESP_LOGI(TAG, "NVS: Contact [%d] saved (%zu bytes)", idx, sizeof(contact_t));
        return true;
    }
    return false;
}

// Phone 02a: the one place that removes every local trace of a contact
// slot. NVS key formats must match their writers: the ratchet uses
// "rat_%02u" (decimal, smp_ratchet.c), all other keys use "%02x". The
// delete paths used "rat_%02x", which for slots 10-127 left the ratchet
// secrets in NVS and could erase another contact's ratchet (slot 0x10
// erased "rat_10", the key of slot 10). Needs an internal-RAM stack
// (App Task or LVGL task) for the NVS writes.
void contact_delete_local_state(int idx)
{
    if (idx < 0 || idx >= MAX_CONTACTS) return;
    timed_slot_gone(idx);

    char nkey[16];
    snprintf(nkey, sizeof(nkey), "rat_%02u", (unsigned)idx);
    smp_storage_delete(nkey);

    // sndk_/sws_: the sender keys of a queue switch the peer started (smp_peer.c)
    // rks_: the last ratchet resync key hash (smp_agent.c)
    // inv_: the keys of a one-time invitation we made (smp_invite.c)
    static const char *const hex_prefixes[] = {"peer_", "hand_", "rq_", "hs_", "hsr_", "inv_",
                                               "sndk_", "sws_", "rks_"};
    for (size_t k = 0; k < sizeof(hex_prefixes) / sizeof(hex_prefixes[0]); k++) {
        snprintf(nkey, sizeof(nkey), "%s%02x", hex_prefixes[k], idx);
        smp_storage_delete(nkey);
    }

    // PQ keys as written by pq_nvs_save() (up to 5.2 KB per contact)
    static const char *const pq_suffixes[] = {
        "_act", "_ud", "_st", "_opk", "_osk", "_ppk", "_ct", "_ss"};
    for (size_t k = 0; k < sizeof(pq_suffixes) / sizeof(pq_suffixes[0]); k++) {
        snprintf(nkey, sizeof(nkey), "pq_%02x%s", idx, pq_suffixes[k]);
        smp_storage_delete(nkey);
    }

    ratchet_wipe_slot((uint8_t)idx);
    if (reply_queue_db) {
        sodium_memzero(&reply_queue_db->queues[idx], sizeof(reply_queue_t));
    }
    smp_history_delete((uint8_t)idx);   // SD file and history salt
    outbox_delete(idx);                 // messages that waited for it
    smp_clear_42d(idx);                 // allow 42d re-handshake in this slot
    sg_core_slot_freed(idx);            // new isolation generation, its streams end
    ESP_LOGI(TAG, "Slot [%d]: NVS keys, ratchet, reply queue and history deleted", idx);
}

// ============== Contact Lookup ==============

int find_contact_by_recipient_id(const uint8_t *recipient_id, uint8_t len) {
    for (int i = 0; i < MAX_CONTACTS; i++) {
        if (contacts_db.contacts[i].active && 
            contacts_db.contacts[i].recipient_id_len == len &&
            memcmp(contacts_db.contacts[i].recipient_id, recipient_id, len) == 0) {
            return i;
        }
    }
    return -1;
}

// ============== Contact Display ==============

void list_contacts(void) {
    ESP_LOGI(TAG, "");
    ESP_LOGI(TAG, "[LIST] Contact List (%d active):", contacts_db.num_contacts);
    ESP_LOGI(TAG, "------------------------------------");
    for (int i = 0; i < MAX_CONTACTS; i++) {
        if (contacts_db.contacts[i].active) {
            contact_t *c = &contacts_db.contacts[i];
            ESP_LOGI(TAG, "  [%d]", i);
            ESP_LOGI(TAG, "      rcvId prefix: %02x%02x%02x%02x",
                     c->recipient_id[0], c->recipient_id[1],
                     c->recipient_id[2], c->recipient_id[3]);
            ESP_LOGI(TAG, "      srvDH: %s", c->have_srv_dh ? "[OK]" : "[FAIL]");
        }
    }
    ESP_LOGI(TAG, "------------------------------------");
    ESP_LOGI(TAG, "");
}

void print_invitation_links(const uint8_t *ca_hash, const char *host, int port) {
    char hash_b64[64];
    char snd_b64[64];
    char dh_b64[80];
    char smp_uri[512];
    char smp_uri_encoded[2048];
    
#if !CONFIG_SIMPLEGO_TEST_LOG_INVITE
    /* Links are capabilities: never logged in a normal build. */
    (void)ca_hash; (void)host; (void)port;
    (void)hash_b64; (void)snd_b64; (void)dh_b64; (void)smp_uri; (void)smp_uri_encoded;
    ESP_LOGI(TAG, "[LINK] %d contact link(s), not logged", contacts_db.num_contacts);
    return;
#else
    base64url_encode(ca_hash, 32, hash_b64, sizeof(hash_b64));
    
    ESP_LOGI(TAG, "");
    ESP_LOGI(TAG, "[LINK] SIMPLEX CONTACT LINKS (TEST BUILD)");
    ESP_LOGI(TAG, "------------------------------------");
    ESP_LOGI(TAG, "Server keyHash: %s", hash_b64);
    ESP_LOGI(TAG, "");
    
    for (int i = 0; i < MAX_CONTACTS; i++) {
        if (!contacts_db.contacts[i].active) continue;
        
        contact_t *c = &contacts_db.contacts[i];
        
        base64url_encode(c->sender_id, c->sender_id_len, snd_b64, sizeof(snd_b64));
        
        // Encode dhPublicKey as SPKI + Base64URL with padding
        uint8_t dh_spki[44];
        memcpy(dh_spki, X25519_SPKI_HEADER, 12);
        memcpy(dh_spki + 12, c->rcv_dh_public, 32);
        
        {
            int in_len = 44;
            int j = 0;
            for (int k = 0; k < in_len; ) {
                uint32_t octet_a = k < in_len ? dh_spki[k++] : 0;
                uint32_t octet_b = k < in_len ? dh_spki[k++] : 0;
                uint32_t octet_c = k < in_len ? dh_spki[k++] : 0;
                uint32_t triple = (octet_a << 16) | (octet_b << 8) | octet_c;
                
                dh_b64[j++] = base64url_chars[(triple >> 18) & 0x3F];
                dh_b64[j++] = base64url_chars[(triple >> 12) & 0x3F];
                dh_b64[j++] = base64url_chars[(triple >> 6) & 0x3F];
                dh_b64[j++] = base64url_chars[triple & 0x3F];
            }
            int mod = in_len % 3;
            if (mod == 1) {
                dh_b64[j-2] = '=';
                dh_b64[j-1] = '=';
            } else if (mod == 2) {
                dh_b64[j-1] = '=';
            }
            dh_b64[j] = '\0';
        }
        
        // Pre-encode = as %3D for double-encoding
        char dh_with_encoded_padding[100];
        {
            int j = 0;
            for (int k = 0; dh_b64[k] && j < 95; k++) {
                if (dh_b64[k] == '=') {
                    dh_with_encoded_padding[j++] = '%';
                    dh_with_encoded_padding[j++] = '3';
                    dh_with_encoded_padding[j++] = 'D';
                } else {
                    dh_with_encoded_padding[j++] = dh_b64[k];
                }
            }
            dh_with_encoded_padding[j] = '\0';
        }
        
        snprintf(smp_uri, sizeof(smp_uri), 
                 "smp://%s@%s:%d/%s#/?v=1-4&dh=%s&q=c",
                 hash_b64, host, port, snd_b64, dh_with_encoded_padding);
        
        url_encode(smp_uri, smp_uri_encoded, sizeof(smp_uri_encoded));
        
        ESP_LOGI(TAG, "[DEV] [%d]", i);
        ESP_LOGI(TAG, "------------------------------------");
        
        ESP_LOGI(TAG, "");
        ESP_LOGI(TAG, "   [WEB] SimpleX Contact Link (COPY THIS!):");
        printf("   https://simplex.chat/contact#/?v=%d-%d&smp=%s\n", SMP_AGENT_VERSION_MIN, SMP_AGENT_VERSION_MAX, smp_uri_encoded);  // log-ok: CONFIG_SIMPLEGO_TEST_LOG_INVITE test builds only
        
        ESP_LOGI(TAG, "");
        ESP_LOGI(TAG, "   [APP] Direct App Link:");
        printf("   simplex:/contact#/?v=%d-%d&smp=%s\n", SMP_AGENT_VERSION_MIN, SMP_AGENT_VERSION_MAX, smp_uri_encoded);  // log-ok: CONFIG_SIMPLEGO_TEST_LOG_INVITE test builds only
        
        ESP_LOGI(TAG, "");
    }
    
    ESP_LOGI(TAG, "------------------------------------");
    ESP_LOGI(TAG, "");
#endif
}

// ============== Contact Operations ==============

int add_contact(smp_tls_t *ssl, uint8_t *block,
                const uint8_t *session_id, uint16_t version, const char *name) {
    int slot = -1;
    for (int i = 0; i < MAX_CONTACTS; i++) {
        if (!contacts_db.contacts[i].active) {
            slot = i;
            break;
        }
    }
    
    if (slot < 0) {
        ESP_LOGE(TAG, "[FAIL] No free contact slot! Max %d contacts.", MAX_CONTACTS);
        return -1;
    }
    
    contact_t *c = &contacts_db.contacts[slot];
    memset(c, 0, sizeof(contact_t));
    strncpy(c->name, name, sizeof(c->name) - 1);
    
    ESP_LOGI(TAG, "[NEW] Creating contact in slot %d...", slot);
    
    // Generate Ed25519 keypair
    uint8_t seed[32];
    if (sg_entropy_fill(seed, 32) != SG_ENTROPY_OK) {
        ESP_LOGE(TAG, "      [FAIL] no random bytes: contact not created");
        sodium_memzero(c, sizeof(contact_t));
        return -1;
    }
    crypto_sign_seed_keypair(c->rcv_auth_public, c->rcv_auth_secret, seed);

    // Generate X25519 keypair
    if (sg_entropy_fill(c->rcv_dh_secret, 32) != SG_ENTROPY_OK) {
        ESP_LOGE(TAG, "      [FAIL] no random bytes: contact not created");
        sodium_memzero(seed, sizeof(seed));
        sodium_memzero(c, sizeof(contact_t));
        return -1;
    }
    crypto_scalarmult_base(c->rcv_dh_public, c->rcv_dh_secret);

    ESP_LOGI(TAG, "      Keys generated!");

    // NEW at the negotiated version (smp_cmd.c). This queue is the contact
    // address: it is created without a queue mode (senders write to it
    // without securing it).
    uint8_t corr[SMP_CORR_ID_LEN];
    if (sg_entropy_fill(corr, sizeof(corr)) != SG_ENTROPY_OK) {
        ESP_LOGE(TAG, "      [FAIL] no random bytes: contact not created");
        sodium_memzero(seed, sizeof(seed));
        sodium_memzero(c, sizeof(contact_t));
        return -1;
    }
    uint8_t trans_body[256];
    int trans_body_len = smp_cmd_new_body(trans_body, sizeof(trans_body), corr,
                                          c->rcv_auth_public, c->rcv_dh_public,
                                          version, false);

    // Sign [32][sessionId][body]; transmission [64][sig][body]
    uint8_t to_sign[1 + 32 + 256];
    int sign_len = trans_body_len < 0 ? -1 :
        smp_cmd_authorized(to_sign, sizeof(to_sign), session_id,
                           trans_body, (size_t)trans_body_len);
    if (sign_len < 0) {
        ESP_LOGE(TAG, "      [FAIL] NEW does not fit");
        sodium_memzero(c, sizeof(contact_t));
        return -1;
    }
    uint8_t signature[crypto_sign_BYTES];
    crypto_sign_detached(signature, NULL, to_sign, (unsigned long long)sign_len,
                         c->rcv_auth_secret);

    uint8_t transmission[1 + crypto_sign_BYTES + 256];
    int tpos = smp_cmd_transmission(transmission, sizeof(transmission),
                                    signature, crypto_sign_BYTES,
                                    trans_body, (size_t)trans_body_len);

    ESP_LOGI(TAG, "      Sending NEW command (SMP v%u)...", version);
    int ret = tpos < 0 ? -1 : smp_write_command_block(ssl, block, transmission, tpos);
    if (ret != 0) {
        ESP_LOGE(TAG, "      [FAIL] Failed to send NEW");
        sodium_memzero(c, sizeof(contact_t));
        return -1;
    }
    
    // Wait for IDS response
    int content_len = smp_read_block(ssl, block, 15000);
    if (content_len < 0) {
        ESP_LOGE(TAG, "      [FAIL] No response to NEW");
        sodium_memzero(c, sizeof(contact_t));
        return -1;
    }
    
    const uint8_t *cmd;
    int cmd_len;
    smp_ids_t ids;
    if (smp_response_command(block + 2, content_len, &cmd, &cmd_len) != 0) {
        ESP_LOGE(TAG, "      [FAIL] Malformed response to NEW");
        sodium_memzero(c, sizeof(contact_t));
        return -1;
    }
    if (cmd_len >= 3 && memcmp(cmd, "ERR", 3) == 0) {
        ESP_LOGE(TAG, "      [FAIL] Server error creating contact: %.*s",
                 cmd_len < 30 ? cmd_len : 30, cmd);
        sodium_memzero(c, sizeof(contact_t));
        return -1;
    }
    if (smp_cmd_parse_ids(cmd, cmd_len, version, &ids) != 0) {
        ESP_LOGE(TAG, "      [FAIL] Unexpected response");
        sodium_memzero(c, sizeof(contact_t));
        return -1;
    }

    memcpy(c->recipient_id, ids.rcv_id, ids.rcv_id_len);
    c->recipient_id_len = ids.rcv_id_len;
    memcpy(c->sender_id, ids.snd_id, ids.snd_id_len);
    c->sender_id_len = ids.snd_id_len;
    memcpy(c->srv_dh_public, ids.srv_dh_public, 32);
    c->have_srv_dh = 1;

    c->active = 1;
    contacts_db.num_contacts++;
    // Phone 02a: fresh history salt for the new contact (App Task)
    smp_history_contact_created((uint8_t)slot);
    if (!contacts_nvs_deferred) {
        save_contacts_to_nvs();
    } else {
        ESP_LOGI(TAG, "NVS save deferred (PSRAM task)");
    }

    ESP_LOGI(TAG, "      [OK] Contact [%d] created!", slot);
    return slot;
}

/* The command of the first transmission, at offset cmd_off of a received
 * block's content, is OK or (from SMP 16) SOK. Bounded by that
 * transmission's length, so a second, batched transmission is not read. */
static bool sub_reply_ok(const uint8_t *resp, int content_len, int cmd_off) {
    if (content_len < 3) return false;
    int end = 3 + ((resp[1] << 8) | resp[2]);
    if (end > content_len) end = content_len;
    if (cmd_off < 0 || cmd_off > end) return false;
    return smp_cmd_is_ok(resp + cmd_off, end - cmd_off);
}

bool remove_contact(smp_tls_t *ssl, uint8_t *block,
                    const uint8_t *session_id, int index) {
    if (index < 0 || index >= MAX_CONTACTS || !contacts_db.contacts[index].active) {
        ESP_LOGE(TAG, "[FAIL] Invalid contact index: %d", index);
        return false;
    }
    
    contact_t *c = &contacts_db.contacts[index];
    ESP_LOGI(TAG, "[DEL] Removing contact [%d]...", index);
    
    uint8_t del_body[64];
    int dp = 0;
    
    del_body[dp++] = SMP_CORR_ID_LEN;         // corrId: 24 random bytes
    if (sg_entropy_fill(&del_body[dp], SMP_CORR_ID_LEN) != SG_ENTROPY_OK) {
        ESP_LOGE(TAG, "      [FAIL] no random bytes: DEL aborted");
        return false;
    }
    dp += SMP_CORR_ID_LEN;
    del_body[dp++] = c->recipient_id_len;
    memcpy(&del_body[dp], c->recipient_id, c->recipient_id_len);
    dp += c->recipient_id_len;
    del_body[dp++] = 'D';
    del_body[dp++] = 'E';
    del_body[dp++] = 'L';
    
    uint8_t del_to_sign[128];
    int dsp = 0;
    del_to_sign[dsp++] = 32;
    memcpy(&del_to_sign[dsp], session_id, 32);
    dsp += 32;
    memcpy(&del_to_sign[dsp], del_body, dp);
    dsp += dp;
    
    uint8_t del_sig[crypto_sign_BYTES];
    crypto_sign_detached(del_sig, NULL, del_to_sign, dsp, c->rcv_auth_secret);
    
    uint8_t del_trans[192];
    int dtp = 0;
    
    del_trans[dtp++] = crypto_sign_BYTES;
    memcpy(&del_trans[dtp], del_sig, crypto_sign_BYTES);
    dtp += crypto_sign_BYTES;
    
    // the sessionId is signed but not on the wire
    memcpy(&del_trans[dtp], del_body, dp);
    dtp += dp;
    
    int ret = smp_write_command_block(ssl, block, del_trans, dtp);
    if (ret != 0) {
        ESP_LOGE(TAG, "      [FAIL] Failed to send DEL");
        return false;
    }
    
    int content_len = smp_read_block(ssl, block, 5000);
    if (content_len >= 0) {
        uint8_t *resp = block + 2;
        int rp = 0;
        if (resp[rp] == 1) {
            rp++;
            rp += 2;
            int rauthLen = resp[rp++]; rp += rauthLen;
            // no sessionId in a response
            int rcorrLen = resp[rp++]; rp += rcorrLen;
            int rentLen = resp[rp++]; rp += rentLen;
            
            if (sub_reply_ok(resp, content_len, rp)) {
                c->active = 0;
                sodium_memzero(c, sizeof(contact_t));
                contact_delete_local_state(index);
                contacts_db.num_contacts--;
                save_contacts_to_nvs();
                ESP_LOGI(TAG, "      [OK] Contact removed!");
                return true;
            }
        }
    }
    
    ESP_LOGE(TAG, "      [FAIL] Failed to remove contact");
    return false;
}

// ============== Messages Delivered, Not Yet ACKed ==============
/*
 * A queue whose message reached the App Task on this connection is
 * subscribed. A SUB on it before the message's ACK makes the relay deliver
 * the message again (a duplicate, whose second ACK gets ERR NO_MSG), so
 * subscribe_all skips it. Noted only when the frame was handed to the App
 * Task: a frame lost on the way (ring buffer not ready at boot) needs the
 * SUB, which delivers it again. Network Task; cleared for a new connection.
 */
#define SUB_PENDING_MAX 8
#define SUB_ENTITY_MAX  32
typedef struct {
    uint8_t id[SUB_ENTITY_MAX];
    uint8_t len;
} sub_pending_t;

/* PSRAM, allocated on first use: internal RAM is short. NULL (no memory)
 * only means every queue gets its SUB, as before. */
static sub_pending_t *s_sub_pending;

static sub_pending_t *sub_pending_table(void)
{
    if (!s_sub_pending) {
        s_sub_pending = heap_caps_calloc(SUB_PENDING_MAX, sizeof(sub_pending_t),
                                         MALLOC_CAP_SPIRAM);
    }
    return s_sub_pending;
}

static int sub_pending_find(const uint8_t *id, uint8_t len)
{
    if (!s_sub_pending) return -1;
    for (int i = 0; i < SUB_PENDING_MAX; i++) {
        if (s_sub_pending[i].len == len && len > 0 &&
            memcmp(s_sub_pending[i].id, id, len) == 0) return i;
    }
    return -1;
}

/* The queue (entity id) of a frame whose first command is MSG, or false */
static bool frame_msg_entity(const uint8_t *resp, int content_len,
                             const uint8_t **ent_out, uint8_t *len_out)
{
    /* txCount(1) txLen(2) authLen auth corrLen corr entLen ent command */
    int p = 3;
    if (p >= content_len) return false;
    p += 1 + resp[p];
    if (p >= content_len) return false;
    p += 1 + resp[p];
    if (p >= content_len) return false;
    uint8_t ent_len = resp[p++];
    if (ent_len == 0 || ent_len > SUB_ENTITY_MAX || p + ent_len + 4 > content_len) return false;
    if (memcmp(&resp[p + ent_len], "MSG ", 4) != 0) return false;
    *ent_out = &resp[p];
    *len_out = ent_len;
    return true;
}

void sub_note_frame(const uint8_t *resp, int content_len)
{
    const uint8_t *ent;
    uint8_t ent_len;
    if (!frame_msg_entity(resp, content_len, &ent, &ent_len)) return;
    if (sub_pending_find(ent, ent_len) >= 0) return;
    if (!sub_pending_table()) return;
    for (int i = 0; i < SUB_PENDING_MAX; i++) {
        if (s_sub_pending[i].len == 0) {
            memcpy(s_sub_pending[i].id, ent, ent_len);
            s_sub_pending[i].len = ent_len;
            return;
        }
    }
}

void sub_note_dropped(const uint8_t *resp, int content_len)
{
    const uint8_t *ent;
    uint8_t ent_len;
    if (frame_msg_entity(resp, content_len, &ent, &ent_len)) s_msgs_lost = true;
}

void sub_note_ack(const uint8_t *id, uint8_t len)
{
    int i = sub_pending_find(id, len);
    if (i >= 0) memset(&s_sub_pending[i], 0, sizeof(s_sub_pending[i]));
}

void sub_clear_pending(void)
{
    if (s_sub_pending) memset(s_sub_pending, 0, SUB_PENDING_MAX * sizeof(sub_pending_t));
}

// ============== Subscribe All ==============

/* SUB of contact i's queue (our address queue); true when subscribed. */
static bool sub_contact_queue(smp_tls_t *ssl, uint8_t *block,
                              const uint8_t *session_id, int i)
{
    contact_t *c = &contacts_db.contacts[i];
    if (contact_hs_flags(i) & CONTACT_HS_CQ_GONE) {
        ESP_LOGW(TAG, "   [%d] address queue deleted on the relay, not subscribed", i);
        return false;
    }
    if (sub_pending_find(c->recipient_id, c->recipient_id_len) >= 0) {
        ESP_LOGI(TAG, "   [%d] message not yet ACKed: subscribed, no SUB", i);
        return true;
    }
    ESP_LOGI(TAG, "   [%d]...", i);
    
    uint8_t sub_body[128];
    int pos = 0;
    
    // T6-Fix4: corrId must be 24 random bytes per SMP protocol spec
    sub_body[pos++] = 24;         // corrId length
    uint8_t corr_id[24];
    if (sg_entropy_fill(corr_id, 24) != SG_ENTROPY_OK) {
        ESP_LOGE(TAG, "       [FAIL] no random bytes: SUB aborted");
        return false;
    }
    memcpy(&sub_body[pos], corr_id, 24);
    pos += 24;
    sub_body[pos++] = c->recipient_id_len;
    memcpy(&sub_body[pos], c->recipient_id, c->recipient_id_len);
    pos += c->recipient_id_len;
    sub_body[pos++] = 'S';
    sub_body[pos++] = 'U';
    sub_body[pos++] = 'B';
    
    int sub_body_len = pos;
    
    uint8_t sub_to_sign[1 + 32 + 128];
    int sub_sign_pos = 0;
    sub_to_sign[sub_sign_pos++] = 32;
    memcpy(&sub_to_sign[sub_sign_pos], session_id, 32);
    sub_sign_pos += 32;
    memcpy(&sub_to_sign[sub_sign_pos], sub_body, sub_body_len);
    sub_sign_pos += sub_body_len;
    
    uint8_t sub_sig[crypto_sign_BYTES];
    crypto_sign_detached(sub_sig, NULL, sub_to_sign, sub_sign_pos, c->rcv_auth_secret);
    
    uint8_t sub_trans[256];
    int sub_tpos = 0;
    
    sub_trans[sub_tpos++] = crypto_sign_BYTES;
    memcpy(&sub_trans[sub_tpos], sub_sig, crypto_sign_BYTES);
    sub_tpos += crypto_sign_BYTES;
    
    // the sessionId is signed but not on the wire
    memcpy(&sub_trans[sub_tpos], sub_body, sub_body_len);
    sub_tpos += sub_body_len;
    
    ESP_LOGD(TAG, "SUB transmission (%d bytes)", sub_tpos);
    
    int ret = smp_write_command_block(ssl, block, sub_trans, sub_tpos);
    if (ret != 0) {
            ESP_LOGE(TAG, "       [FAIL] Send failed");
        return false;
    }
    
    // T6-Fix3: Drain responses until we find our SUB OK
    // After 42d handshake, ACK/END responses may arrive before SUB OK
    bool sub_ok = false;
    for (int attempt = 0; attempt < 5; attempt++) {
        int content_len = smp_read_block(ssl, block, 5000);
        if (content_len < 0) {
            ESP_LOGW(TAG, "       read attempt %d: timeout/error (%d)", attempt, content_len);
            break;
        }
        
        uint8_t *resp = block + 2;
        int rp = 0;
        
        // T6-Diag3: Hex dump first 64 bytes of response
        int dump_len = (content_len < 64) ? content_len : 64;
        ESP_LOGW(TAG, "       [attempt %d] resp %d bytes, first %d hex:", attempt, content_len, dump_len);
        
        uint8_t tx_count = resp[rp];
        if (content_len > 10) {
            ESP_LOGI("SUB", "Contact SUB response txCount=%d", tx_count);
            rp++;
            rp += 2;
            int rauthLen = resp[rp++]; rp += rauthLen;
            // no sessionId in a response
            int rcorrLen = resp[rp++];
            // T6-Diag3: Log corrId content
            ESP_LOGW(TAG, "       [attempt %d] corrLen=%d, entLen after corr", attempt, rcorrLen);
            if (rcorrLen > 0 && rcorrLen <= 24) {
            }
            rp += rcorrLen;
            int rentLen = resp[rp++];
            
            // T6-Diag3: Log entity id
            ESP_LOGW(TAG, "       [attempt %d] entLen=%d, our_rcpLen=%d", attempt, rentLen, c->recipient_id_len);
            if (rentLen > 0 && rentLen <= 32) {
            }
            
            // Check if this response is for our contact
            bool is_our_response = (rentLen == c->recipient_id_len &&
                memcmp(&resp[rp], c->recipient_id, rentLen) == 0);
            rp += rentLen;
            
            // T6-Diag3: Log the command bytes
            int cmd_bytes = content_len - rp;
            ESP_LOGW(TAG, "       [attempt %d] ent_match=%d, cmd_offset=%d, cmd_bytes=%d", 
                     attempt, is_our_response, rp, cmd_bytes);
            if (is_our_response && sub_reply_ok(resp, content_len, rp)) {
                ESP_LOGI(TAG, "       [OK] Subscribed! (attempt %d)", attempt);
                sub_ok = true;

                // TX2 Forwarding: If batch block contains a second transmission, forward it
                if (tx_count > 1) {
                    uint16_t tx1_len = (resp[1] << 8) | resp[2];
                    int tx2_start = 1 + 2 + tx1_len;
                    ESP_LOGW("BATCH", "Contact txCount=%d, tx1_len=%d, tx2_start=%d, content_len=%d",
                             tx_count, tx1_len, tx2_start, content_len);

                    if (tx2_start + 2 < content_len) {
                        uint16_t tx2_data_len = (resp[tx2_start] << 8) | resp[tx2_start + 1];
                        uint8_t *tx2_ptr = &resp[tx2_start + 2];
                        int tx2_avail = content_len - tx2_start - 2;
                        ESP_LOGW("BATCH", "TX2: data_len=%d, avail=%d", tx2_data_len, tx2_avail);

                        if (tx2_data_len > 0 && tx2_data_len <= tx2_avail) {
                            uint8_t *fwd = block;
                            int tx2_total = 1 + 2 + tx2_data_len;
                            fwd[0] = (tx2_total >> 8) & 0xFF;
                            fwd[1] = tx2_total & 0xFF;
                            fwd[2] = 0x01;
                            fwd[3] = (tx2_data_len >> 8) & 0xFF;
                            fwd[4] = tx2_data_len & 0xFF;
                            memmove(&fwd[5], tx2_ptr, tx2_data_len);

                            ESP_LOGW("BATCH", "Forwarding TX2 MSG (%d bytes) to App Task", tx2_data_len);
                            if (net_to_app_buf) {
                                BaseType_t sent = xRingbufferSend(net_to_app_buf, fwd,
                                                                   tx2_total + 2,
                                                                   pdMS_TO_TICKS(1000));
                                if (sent != pdTRUE) {
                                    s_msgs_lost = true;
                                    ESP_LOGE("BATCH", "Ring buffer full, TX2 MSG lost!");
                                } else {
                                    sub_note_frame(fwd + 2, tx2_total);
                                }
                            } else {
                                s_msgs_lost = true;
                                ESP_LOGW("BATCH", "TX2 MSG dropped (ring buffer not ready)");
                            }
                        }
                    } else {
                        ESP_LOGW("BATCH", "TX2 offset %d beyond content_len %d!", tx2_start, content_len);
                    }
                }

                break;
            } else {
                // Session 34: FORWARD to App Task instead of discarding!
                ESP_LOGW("FWD", "Non-matching frame FORWARDED (Contact SUB, attempt %d)", attempt);
                if (rentLen >= 4) {
                    // log-ok: 4-byte entity ID prefixes only
                    ESP_LOGW("FWD", "Entity prefix: %02x%02x%02x%02x (expected %02x%02x%02x%02x)",
                             resp[rp - rentLen], resp[rp - rentLen + 1],
                             resp[rp - rentLen + 2], resp[rp - rentLen + 3],
                             c->recipient_id[0], c->recipient_id[1],
                             c->recipient_id[2], c->recipient_id[3]);
                }
                BaseType_t fwd_ok = pdFALSE;
                if (net_to_app_buf) {
                    fwd_ok = xRingbufferSend(net_to_app_buf, block,
                                                 content_len + 2,
                                                 pdMS_TO_TICKS(500));
                }
                if (fwd_ok == pdTRUE) sub_note_frame(resp, content_len);
                if (fwd_ok != pdTRUE) {
                    s_msgs_lost = true;
                    ESP_LOGE("FWD", "Ring buffer %s, frame lost!",
                             net_to_app_buf ? "full" : "not ready");
                }
                /* Our SUB answered with an error (ERR AUTH, BLOCKED):
                 * the App Task handles the forwarded frame. */
                if (is_our_response) break;
            }
        } else {
            // Session 34: Forward unexpected format frames too
            ESP_LOGW("FWD", "Unexpected format frame FORWARDED (Contact SUB, attempt %d)", attempt);
            BaseType_t fwd_ok = pdFALSE;
            if (net_to_app_buf) {
                fwd_ok = xRingbufferSend(net_to_app_buf, block,
                                             content_len + 2,
                                             pdMS_TO_TICKS(500));
            }
            if (fwd_ok == pdTRUE) sub_note_frame(resp, content_len);
            if (fwd_ok != pdTRUE) {
                s_msgs_lost = true;
                ESP_LOGE("FWD", "Ring buffer %s, frame lost!",
                         net_to_app_buf ? "full" : "not ready");
            }
        }
    }
    if (!sub_ok) {
        ESP_LOGE(TAG, "       [FAIL] Subscribe failed after retries");
    }
    return sub_ok;
}

/* SUB of reply queue rqi; true when subscribed. */
static bool sub_reply_queue(smp_tls_t *ssl, uint8_t *block,
                            const uint8_t *session_id, int rqi)
{
    reply_queue_t *rq = reply_queue_get(rqi);
    if (!rq || !rq->valid) return false;
    if (contact_hs_flags(rqi) & CONTACT_HS_RQ_GONE) {
        ESP_LOGW(TAG, "   [R%d] reply queue deleted on the relay, not subscribed", rqi);
        return false;
    }

    if (sub_pending_find(rq->rcv_id, (uint8_t)rq->rcv_id_len) >= 0) {
        ESP_LOGI(TAG, "   [R%d] message not yet ACKed: subscribed, no SUB", rqi);
        return true;
    }
    ESP_LOGI(TAG, "   [R%d] Reply Queue (rcvId: %02x%02x%02x%02x...)...",
             rqi, rq->rcv_id[0], rq->rcv_id[1], rq->rcv_id[2], rq->rcv_id[3]);

    // Build SUB body: corrId + entityId(rcvId) + "SUB"
    uint8_t rq_body[128];
    int rqp = 0;

    rq_body[rqp++] = 24;
    uint8_t rq_corr_id[24];
    if (sg_entropy_fill(rq_corr_id, 24) != SG_ENTROPY_OK) {
        ESP_LOGE(TAG, "       [FAIL] no random bytes: SUB aborted");
        return false;
    }
    memcpy(&rq_body[rqp], rq_corr_id, 24);
    rqp += 24;

    rq_body[rqp++] = (uint8_t)rq->rcv_id_len;
    memcpy(&rq_body[rqp], rq->rcv_id, rq->rcv_id_len);
    rqp += rq->rcv_id_len;

    rq_body[rqp++] = 'S';
    rq_body[rqp++] = 'U';
    rq_body[rqp++] = 'B';

    int rq_body_len = rqp;

    // Sign with per-contact reply queue auth key (1-byte sessId prefix, matches Contact SUB!)
    uint8_t rq_to_sign[1 + 32 + 128];
    int rqs = 0;
    rq_to_sign[rqs++] = 32;
    memcpy(&rq_to_sign[rqs], session_id, 32);
    rqs += 32;
    memcpy(&rq_to_sign[rqs], rq_body, rq_body_len);
    rqs += rq_body_len;

    uint8_t rq_sig[crypto_sign_BYTES];
    crypto_sign_detached(rq_sig, NULL, rq_to_sign, rqs,
                         rq->rcv_auth_private);

    uint8_t rq_trans[256];
    int rqt = 0;
    rq_trans[rqt++] = crypto_sign_BYTES;
    memcpy(&rq_trans[rqt], rq_sig, crypto_sign_BYTES);
    rqt += crypto_sign_BYTES;
    memcpy(&rq_trans[rqt], rq_body, rq_body_len);
    rqt += rq_body_len;

    int ret = smp_write_command_block(ssl, block, rq_trans, rqt);
    if (ret != 0) {
        ESP_LOGE(TAG, "       RQ[%d] SUB send failed!", rqi);
        return false;
    }

    // Drain for OK (3 attempts)
    bool rq_sub_ok = false;
    for (int attempt = 0; attempt < 3; attempt++) {
        int rq_content_len = smp_read_block(ssl, block, 5000);
        if (rq_content_len < 0) break;

        uint8_t *rq_resp = block + 2;
        int rrp = 0;
        if (rq_content_len > 10) {
            uint8_t rq_tx_count = rq_resp[rrp];
            rrp++; // txCount
            rrp += 2; // skip
            int rq_authLen = rq_resp[rrp++]; rrp += rq_authLen;
            int rq_corrLen = rq_resp[rrp++]; rrp += rq_corrLen;
            int rq_entLen  = rq_resp[rrp++];

            bool is_our_rq = (rq_entLen == rq->rcv_id_len &&
                memcmp(&rq_resp[rrp], rq->rcv_id, rq_entLen) == 0);
            rrp += rq_entLen;

            if (is_our_rq && sub_reply_ok(rq_resp, rq_content_len, rrp)) {
                ESP_LOGI(TAG, "       RQ[%d] subscribed!", rqi);
                rq_sub_ok = true;

                // TX2 forwarding (same pattern as contact SUBs)
                if (rq_tx_count > 1) {
                    uint16_t tx1_len = (rq_resp[1] << 8) | rq_resp[2];
                    int tx2_start = 1 + 2 + tx1_len;
                    if (tx2_start + 2 < rq_content_len) {
                        uint16_t tx2_data_len = (rq_resp[tx2_start] << 8) | rq_resp[tx2_start + 1];
                        uint8_t *tx2_ptr = &rq_resp[tx2_start + 2];
                        int tx2_avail = rq_content_len - tx2_start - 2;
                        if (tx2_data_len > 0 && tx2_data_len <= tx2_avail) {
                            uint8_t *fwd = block;
                            int tx2_total = 1 + 2 + tx2_data_len;
                            fwd[0] = (tx2_total >> 8) & 0xFF;
                            fwd[1] = tx2_total & 0xFF;
                            fwd[2] = 0x01;
                            fwd[3] = (tx2_data_len >> 8) & 0xFF;
                            fwd[4] = tx2_data_len & 0xFF;
                            memmove(&fwd[5], tx2_ptr, tx2_data_len);
                            ESP_LOGW("BATCH", "RQ[%d] TX2 MSG (%d bytes) forwarded", rqi, tx2_data_len);
                            if (net_to_app_buf) {
                                if (xRingbufferSend(net_to_app_buf, fwd, tx2_total + 2,
                                                    pdMS_TO_TICKS(1000)) != pdTRUE) {
                                    s_msgs_lost = true;
                                    ESP_LOGE("BATCH", "RQ[%d] ring buffer full, TX2 MSG lost!", rqi);
                                } else {
                                    sub_note_frame(fwd + 2, tx2_total);
                                }
                            } else {
                                s_msgs_lost = true;
                                ESP_LOGW("BATCH", "RQ[%d] TX2 MSG dropped (ring buffer not ready)", rqi);
                            }
                        }
                    }
                }
                break;
            } else {
                // Session 34: Forward instead of discard
                ESP_LOGW("FWD", "RQ[%d] Non-matching frame FORWARDED (attempt %d)", rqi, attempt);
                BaseType_t fwd_ok = pdFALSE;
                if (net_to_app_buf) {
                    fwd_ok = xRingbufferSend(net_to_app_buf, block,
                                                 rq_content_len + 2,
                                                 pdMS_TO_TICKS(500));
                }
                if (fwd_ok == pdTRUE) sub_note_frame(rq_resp, rq_content_len);
                if (fwd_ok != pdTRUE) {
                    s_msgs_lost = true;
                    ESP_LOGE("FWD", "Ring buffer %s, frame lost!",
                             net_to_app_buf ? "full" : "not ready");
                }
                if (is_our_rq) break;   /* our SUB refused: App Task handles it */
            }
        }
    }
    if (!rq_sub_ok) {
        ESP_LOGE(TAG, "       RQ[%d] SUB failed after retries!", rqi);
    }
    return rq_sub_ok;
}

void subscribe_all_contacts(smp_tls_t *ssl, uint8_t *block,
                            const uint8_t *session_id) {
    ESP_LOGI(TAG, "");
    ESP_LOGI(TAG, "[CONN] Subscribing to all contacts...");

    int success_count = 0;
    for (int i = 0; i < MAX_CONTACTS; i++) {
        if (!contacts_db.contacts[i].active) continue;
        if (sub_contact_queue(ssl, block, session_id, i)) success_count++;
    }

    ESP_LOGI(TAG, "");
    ESP_LOGI(TAG, "[NET] Contact subscriptions: %d/%d", success_count, contacts_db.num_contacts);

    // ========== Reply Queue SUBs (Session 34 Phase 6: per-contact) ==========
    // Session 49: Skip RQ SUBs during rotation (awaiting QTEST).
    // QTEST arrives on the CONTACT queue, not reply queue.
    // RQ SUBs consume ~30KB SRAM per attempt and block the App Task
    // from processing the batched QTEST in the ring buffer.
    int rq_success = 0;
    if (rotation_is_active()) {
        ESP_LOGW(TAG, "   [RQ] Skipping reply queue SUBs (rotation active, SRAM conservation)");
    } else {
        for (int rqi = 0; rqi < MAX_CONTACTS; rqi++) {
            if (sub_reply_queue(ssl, block, session_id, rqi)) rq_success++;
        }
    }
    ESP_LOGI(TAG, "Reply queue subscriptions: %d", rq_success);
}

void subscribe_contact(smp_tls_t *ssl, uint8_t *block,
                       const uint8_t *session_id, int idx)
{
    if (idx < 0 || idx >= MAX_CONTACTS || !contacts_db.contacts[idx].active) return;
    bool cq = sub_contact_queue(ssl, block, session_id, idx);
    bool rq = !rotation_is_active() && sub_reply_queue(ssl, block, session_id, idx);
    ESP_LOGI(TAG, "[NET] Contact [%d] subscribed: queue %s, reply queue %s", idx,
             cq ? "yes" : "no", rq ? "yes" : "no");
}



// Generate invite link for first active contact (for QR code)
bool get_invite_link(const uint8_t *ca_hash, const char *host, int port, char *out_link, size_t out_len) {
    // Find first active contact and generate link for it
    for (int i = 0; i < MAX_CONTACTS; i++) {
        if (!contacts_db.contacts[i].active) continue;
        return get_invite_link_for_slot(i, ca_hash, host, port, out_link, out_len);
    }
    return false;
}

// Session 34: Generate invite link for a specific contact slot
bool get_invite_link_for_slot(int slot, const uint8_t *ca_hash,
                               const char *host, int port,
                               char *out_link, size_t out_len) {
    if (slot < 0 || slot >= MAX_CONTACTS || !contacts_db.contacts[slot].active) {
        ESP_LOGE(TAG, "get_invite_link_for_slot: invalid slot %d", slot);
        return false;
    }

    contact_t *c = &contacts_db.contacts[slot];

    char hash_b64[64];
    char snd_b64[64];
    char dh_b64[80];
    char smp_uri[512];
    char smp_uri_encoded[1024];

    base64url_encode(ca_hash, 32, hash_b64, sizeof(hash_b64));
    base64url_encode(c->sender_id, c->sender_id_len, snd_b64, sizeof(snd_b64));

    // Encode dhPublicKey as SPKI + Base64URL with padding
    uint8_t dh_spki[44];
    memcpy(dh_spki, X25519_SPKI_HEADER, 12);
    memcpy(dh_spki + 12, c->rcv_dh_public, 32);

    {
        int in_len = 44;
        int j = 0;
        for (int k = 0; k < in_len; ) {
            uint32_t octet_a = k < in_len ? dh_spki[k++] : 0;
            uint32_t octet_b = k < in_len ? dh_spki[k++] : 0;
            uint32_t octet_c = k < in_len ? dh_spki[k++] : 0;
            uint32_t triple = (octet_a << 16) | (octet_b << 8) | octet_c;
            dh_b64[j++] = base64url_chars[(triple >> 18) & 0x3F];
            dh_b64[j++] = base64url_chars[(triple >> 12) & 0x3F];
            dh_b64[j++] = base64url_chars[(triple >> 6) & 0x3F];
            dh_b64[j++] = base64url_chars[triple & 0x3F];
        }
        int mod = in_len % 3;
        if (mod == 1) {
            dh_b64[j-2] = '=';
            dh_b64[j-1] = '=';
        } else if (mod == 2) {
            dh_b64[j-1] = '=';
        }
        dh_b64[j] = '\0';
    }

    // Pre-encode = as %3D
    char dh_with_encoded_padding[100];
    {
        int j = 0;
        for (int k = 0; dh_b64[k] && j < 95; k++) {
            if (dh_b64[k] == '=') {
                dh_with_encoded_padding[j++] = '%';
                dh_with_encoded_padding[j++] = '3';
                dh_with_encoded_padding[j++] = 'D';
            } else {
                dh_with_encoded_padding[j++] = dh_b64[k];
            }
        }
        dh_with_encoded_padding[j] = '\0';
    }

    snprintf(smp_uri, sizeof(smp_uri),
             "smp://%s@%s:%d/%s#/?v=1-4&dh=%s&q=c",
             hash_b64, host, port, snd_b64, dh_with_encoded_padding);

    url_encode(smp_uri, smp_uri_encoded, sizeof(smp_uri_encoded));
    snprintf(out_link, out_len, "simplex:/contact#/?v=%d-%d&smp=%s",
             SMP_AGENT_VERSION_MIN, SMP_AGENT_VERSION_MAX, smp_uri_encoded);

    ESP_LOGI(TAG, "Invite link for [%d] built", slot);
    return true;
}
/*============================================================================
 * Phone 18s: a contact's choice for files sent to it (sg_send.h)
 *==========================================================================*/

int sg_send_contact_override(int slot)
{
    if (!contacts_db.contacts || slot < 0 || slot >= MAX_CONTACTS || !contacts_db.contacts[slot].active)
        return -1;
    uint8_t v = contacts_db.contacts[slot].strip_override;
    return v <= SG_STRIP_OFF ? v : SG_STRIP_INHERIT;
}

int sg_send_set_contact_override(int slot, uint8_t override)
{
    if (override > SG_STRIP_OFF) return -1;
    if (!contacts_db.contacts || slot < 0 || slot >= MAX_CONTACTS || !contacts_db.contacts[slot].active)
        return -1;
    uint8_t old = contacts_db.contacts[slot].strip_override;
    contacts_db.contacts[slot].strip_override = override;
    if (!save_contact_single(slot)) {
        contacts_db.contacts[slot].strip_override = old;
        return -1;
    }
    return 0;
}

bool sg_send_strip_for(int slot)
{
    int ov = sg_send_contact_override(slot);
    return sg_send_strip_effective(sg_send_strip_global(), ov < 0 ? SG_STRIP_INHERIT : (uint8_t)ov);
}
