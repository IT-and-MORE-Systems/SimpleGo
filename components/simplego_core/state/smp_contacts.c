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
#include "esp_timer.h"
#include "smp_sub_batch.h"
#include "smp_tasks.h"      // smp_notify_ui_status  // Phone 19b: batched SUB
#include "smp_presets.h"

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
    // ver_: the verified mark of the security code (smp_chat_local.c)
    // inv_: the keys of a one-time invitation we made (smp_invite.c)
    static const char *const hex_prefixes[] = {"peer_", "hand_", "rq_", "hs_", "hsr_", "inv_",
                                               "sndk_", "sws_", "rks_", "ver_"};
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

// ============== Subscribe (Phone 19b: batched) ==============
/*
 * Every queue's SUB goes out in as few transport blocks as it fits, all in
 * flight at once; each answer is matched by its correlation id as it comes
 * (smp_sub_batch.c). Before, one SUB waited for its answer before the next
 * was sent: one round trip per queue (about 1.4 s each over Tor).
 * A queue without an answer is retried on its own later (sub_retry_due),
 * with the pause of the relay connection (smp_retry_next_ms); an ERR
 * answer goes to the App Task as before. Runs on the task that owns the
 * connection (Network Task, or the App Task while it reconnects).
 */
enum { SUBK_CQ = 0, SUBK_RQ = 1 };

typedef struct {
    const uint8_t *session_id;
    smp_tls_t *ssl;
    bool show;              /* progress to the status bar */
    int64_t shown_us;
} sub_ctx_t;

/* queues without an answer: retried on their own */
static uint8_t s_retry_cq[(MAX_CONTACTS + 7) / 8];
static uint8_t s_retry_rq[(MAX_CONTACTS + 7) / 8];
static uint32_t s_retry_pause_ms;
static volatile int64_t s_retry_at_us;      /* 0: nothing to retry */
static size_t s_sub_peak_bytes;             /* largest item table so far */
#if CONFIG_IDF_TARGET_ESP32P4
static volatile bool s_sub_ran;             /* a whole batch has been answered */
#endif

static void retry_clear(void)
{
    memset(s_retry_cq, 0, sizeof(s_retry_cq));
    memset(s_retry_rq, 0, sizeof(s_retry_rq));
    s_retry_pause_ms = 0;
    s_retry_at_us = 0;
}

bool sub_retry_due(void)
{
    int64_t at = s_retry_at_us;
    if (at == 0 || esp_timer_get_time() < at) return false;
    s_retry_at_us = 0;
    return true;
}

static int sub_build(void *vctx, smp_sub_item_t *it, uint8_t *out, size_t cap)
{
    sub_ctx_t *x = vctx;
    const uint8_t *id, *key;
    int id_len;
    if (it->kind == SUBK_CQ) {
        contact_t *c = &contacts_db.contacts[it->idx];
        id = c->recipient_id;
        id_len = c->recipient_id_len;
        key = c->rcv_auth_secret;
    } else {
        reply_queue_t *rq = reply_queue_get(it->idx);
        if (!rq || !rq->valid) return -1;
        id = rq->rcv_id;
        id_len = rq->rcv_id_len;
        key = rq->rcv_auth_private;
    }
    if (id_len < 1 || id_len > SMP_QUEUE_ID_MAX) return -1;
    if (sg_entropy_fill(it->corr, SMP_CORR_ID_LEN) != SG_ENTROPY_OK) return -1;

    /* corrId entityId "SUB", signed with the sessionId before it */
    uint8_t body[1 + SMP_CORR_ID_LEN + 1 + SMP_QUEUE_ID_MAX + 3];
    int p = 0;
    body[p++] = SMP_CORR_ID_LEN;
    memcpy(&body[p], it->corr, SMP_CORR_ID_LEN);
    p += SMP_CORR_ID_LEN;
    body[p++] = (uint8_t)id_len;
    memcpy(&body[p], id, id_len);
    p += id_len;
    memcpy(&body[p], "SUB", 3);
    p += 3;
    uint8_t to_sign[1 + 32 + sizeof(body)];
    int sl = smp_cmd_authorized(to_sign, sizeof(to_sign), x->session_id, body, (size_t)p);
    if (sl < 0) return -1;
    uint8_t sig[crypto_sign_BYTES];
    crypto_sign_detached(sig, NULL, to_sign, (unsigned long long)sl, key);
    return smp_cmd_transmission(out, cap, sig, crypto_sign_BYTES, body, (size_t)p);
}

static int sub_write(void *vctx, uint8_t *block)
{
    return smp_write_built_block(((sub_ctx_t *)vctx)->ssl, block);
}

static int sub_read(void *vctx, uint8_t *block, int timeout_ms)
{
    return smp_read_block(((sub_ctx_t *)vctx)->ssl, block, timeout_ms);
}

/* One transmission of a received block to the App Task as a block of its
 * own (count 1), made in place: the 5 bytes before it are the block's head
 * or the end of a transmission already handled. The App Task reads only
 * the first transmission of a block. */
static bool forward_tx(uint8_t *content, int t_off, int t_len)
{
    uint8_t *frame = content + t_off - 5;
    int flen = 3 + t_len;
    frame[0] = (uint8_t)(flen >> 8);
    frame[1] = (uint8_t)flen;
    frame[2] = 1;
    frame[3] = (uint8_t)(t_len >> 8);
    frame[4] = (uint8_t)t_len;
    BaseType_t ok = pdFALSE;
    if (net_to_app_buf) {
        ok = xRingbufferSend(net_to_app_buf, frame, (size_t)flen + 2, pdMS_TO_TICKS(1000));
    }
    if (ok == pdTRUE) {
        sub_note_frame(frame + 2, flen);     /* only a delivered MSG is pending */
        return true;
    }
    ESP_LOGW("FWD", "Ring buffer %s, frame dropped", net_to_app_buf ? "full" : "not ready");
    sub_note_dropped(frame + 2, flen);       /* a MSG comes again after a new SUB */
    if (!net_to_app_buf) s_msgs_lost = true;
    return false;
}

static void sub_forward(void *vctx, uint8_t *content, int t_off, int t_len)
{
    (void)vctx;
    forward_tx(content, t_off, t_len);
}

int sub_forward_block(uint8_t *block, int content_len)
{
    uint8_t *content = block + 2;
    smp_batch_iter_t it;
    if (smp_batch_iter_init(&it, content, content_len) < 0) return 0;
    int off, len, pongs = 0;
    while (smp_batch_iter_next(&it, &off, &len) == 1) {
        smp_trans_view_t v;
        if (smp_trans_view(content + off, len, &v) == 0 &&
            smp_cmd_resp_kind(v.cmd, v.cmd_len) == SMP_RESP_PONG) {
            pongs++;                         /* the Network Task's own */
            continue;
        }
        forward_tx(content, off, len);
    }
    return pongs;
}

static void sub_progress(void *vctx, int done, int total)
{
    sub_ctx_t *x = vctx;
    if (!x->show || total <= 0 || done >= total) return;
    int64_t now = esp_timer_get_time();
    if (x->shown_us && now - x->shown_us < 1000000) return;   /* once a second */
    x->shown_us = now;
    char msg[48];
    snprintf(msg, sizeof(msg), "Subscribing... %d of %d", done, total);
    smp_notify_ui_status(msg);
}

static uint32_t sub_now_ms(void *vctx)
{
    (void)vctx;
    return (uint32_t)(esp_timer_get_time() / 1000);
}

/* The queues to subscribe: a contact's queue (cq) and its reply queue (rq)
 * for every slot in want (NULL: every active contact). A queue known to be
 * gone is left out; one whose delivered message is not yet ACKed counts as
 * subscribed without a SUB (a SUB would make the relay send it again). */
static int sub_collect(smp_sub_item_t *items, const uint8_t *want_cq,
                       const uint8_t *want_rq, int only)
{
    int n = 0;
    for (int i = 0; i < MAX_CONTACTS; i++) {
        if (only >= 0 && i != only) continue;
        if (!contacts_db.contacts[i].active) continue;
        if (want_cq && !(want_cq[i / 8] & (1u << (i % 8)))) continue;
        contact_t *c = &contacts_db.contacts[i];
        if (contact_hs_flags(i) & CONTACT_HS_CQ_GONE) {
            ESP_LOGW(TAG, "   [%d] address queue deleted on the relay, not subscribed", i);
            continue;
        }
        smp_sub_item_t *it = &items[n++];
        memset(it, 0, sizeof(*it));
        it->idx = (int16_t)i;
        it->kind = SUBK_CQ;
        it->state = sub_pending_find(c->recipient_id, c->recipient_id_len) >= 0
                  ? SMP_SUB_OK : SMP_SUB_WAIT;
    }
    if (rotation_is_active()) {
        /* Session 49: QTEST arrives on the contact queue; no RQ SUBs while
         * a rotation waits for it */
        ESP_LOGW(TAG, "   [RQ] Skipping reply queue SUBs (rotation active)");
        return n;
    }
    for (int i = 0; i < MAX_CONTACTS; i++) {
        if (only >= 0 && i != only) continue;
        if (want_rq && !(want_rq[i / 8] & (1u << (i % 8)))) continue;
        reply_queue_t *rq = reply_queue_get(i);
        if (!rq || !rq->valid) continue;
        if (contact_hs_flags(i) & CONTACT_HS_RQ_GONE) {
            ESP_LOGW(TAG, "   [R%d] reply queue deleted on the relay, not subscribed", i);
            continue;
        }
        smp_sub_item_t *it = &items[n++];
        memset(it, 0, sizeof(*it));
        it->idx = (int16_t)i;
        it->kind = SUBK_RQ;
        it->state = sub_pending_find(rq->rcv_id, (uint8_t)rq->rcv_id_len) >= 0
                  ? SMP_SUB_OK : SMP_SUB_WAIT;
    }
    return n;
}

/* what: 0 every queue (a new connection), 1 the queues waiting for a
 * retry, 2 one contact's queues */
static void sub_queues(smp_tls_t *ssl, uint8_t *block, const uint8_t *session_id,
                       int what, int only, bool show)
{
    int64_t t0 = esp_timer_get_time();
    size_t cap = 2 * MAX_CONTACTS;
    size_t bytes = cap * sizeof(smp_sub_item_t);
    smp_sub_item_t *items = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM);
    if (!items) items = heap_caps_malloc(bytes, MALLOC_CAP_DEFAULT);
    if (!items) {
        ESP_LOGE(TAG, "[SUB] no memory for %u bytes: not subscribed", (unsigned)bytes);
        return;
    }
    if (bytes > s_sub_peak_bytes) s_sub_peak_bytes = bytes;

    uint8_t want_cq[sizeof(s_retry_cq)], want_rq[sizeof(s_retry_rq)];
    if (what == 1) {
        memcpy(want_cq, s_retry_cq, sizeof(want_cq));
        memcpy(want_rq, s_retry_rq, sizeof(want_rq));
    }
    if (what == 0) retry_clear();          /* a new connection: all of them anyway */
    int n = sub_collect(items, what == 1 ? want_cq : NULL, what == 1 ? want_rq : NULL, only);

    sub_ctx_t x = { .session_id = session_id, .ssl = ssl, .show = show };
    smp_sub_ops_t ops = {
        .ctx = &x, .version = smp_tls_smp_version(ssl),
        .build = sub_build, .write = sub_write, .read = sub_read,
        .forward = sub_forward, .progress = sub_progress, .now_ms = sub_now_ms,
    };
    smp_sub_stats_t st;
    smp_sub_run(&ops, items, n, block, &st);

    /* the ones without an answer wait for their retry; an answered one no longer */
    for (int i = 0; i < n; i++) {
        uint8_t *set = items[i].kind == SUBK_CQ ? s_retry_cq : s_retry_rq;
        int k = items[i].idx;
        if (items[i].state == SMP_SUB_MISSING) set[k / 8] |= (uint8_t)(1u << (k % 8));
        else set[k / 8] &= (uint8_t)~(1u << (k % 8));
    }
    unsigned long ms = (unsigned long)((esp_timer_get_time() - t0) / 1000);
    if (what == 0) {
        /* Phone 19b: the start-up measure, the same words on every device */
        ESP_LOGI("SUB", "subscribed %d queues in %lu ms", st.ok, ms);
#if CONFIG_IDF_TARGET_ESP32P4
        s_sub_ran = true;
#endif
    } else {
        ESP_LOGI("SUB", "%s: subscribed %d of %d queues in %lu ms",
                 what == 1 ? "retry" : "contact", st.ok, n, ms);
    }
    ESP_LOGI("SUB", "%d SUB(s) in %d block(s) (at most %d per block), %d frame(s) in, "
             "%d refused, %d without answer, item table %u bytes (peak %u)",
             st.sent, st.blocks_out, st.max_per_block, st.frames_in,
             st.refused, st.missing, (unsigned)bytes, (unsigned)s_sub_peak_bytes);
    if (st.missing > 0 && !st.conn_error) {
        s_retry_pause_ms = smp_retry_next_ms(s_retry_pause_ms, false);
        s_retry_at_us = esp_timer_get_time() + (int64_t)s_retry_pause_ms * 1000;
        ESP_LOGW("SUB", "%d queue(s) without answer: retried alone in %lu s",
                 st.missing, (unsigned long)(s_retry_pause_ms / 1000));
    } else if (st.missing == 0) {
        s_retry_pause_ms = 0;
    }
    heap_caps_free(items);
}

#if CONFIG_IDF_TARGET_ESP32P4
/* Phone 19e (the Relays page): the queues subscribed on the home relay, a
 * queue made since the batch included (NEW subscribes it) */
int smp_sub_live_count(void)
{
    if (!s_sub_ran || !contacts_db.contacts) return -1;
    int n = 0;
    bool rq_too = !rotation_is_active();
    for (int i = 0; i < MAX_CONTACTS; i++) {
        uint8_t bit = (uint8_t)(1u << (i % 8));
        if (contacts_db.contacts[i].active && !(contact_hs_flags(i) & CONTACT_HS_CQ_GONE) &&
            !(s_retry_cq[i / 8] & bit))
            n++;
        reply_queue_t *rq = rq_too ? reply_queue_get(i) : NULL;
        if (rq && rq->valid && !(contact_hs_flags(i) & CONTACT_HS_RQ_GONE) && !(s_retry_rq[i / 8] & bit))
            n++;
    }
    return n;
}
#endif

void subscribe_all_contacts(smp_tls_t *ssl, uint8_t *block,
                            const uint8_t *session_id, bool show_progress)
{
    ESP_LOGI(TAG, "[CONN] Subscribing to all contacts...");
    sub_queues(ssl, block, session_id, 0, -1, show_progress);
}

void subscribe_retry(smp_tls_t *ssl, uint8_t *block, const uint8_t *session_id)
{
    sub_queues(ssl, block, session_id, 1, -1, false);
}

void subscribe_contact(smp_tls_t *ssl, uint8_t *block,
                       const uint8_t *session_id, int idx)
{
    if (idx < 0 || idx >= MAX_CONTACTS || !contacts_db.contacts[idx].active) return;
    sub_queues(ssl, block, session_id, 2, idx, false);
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

    /* the relay's onion host as the apps write it, in "srv=" */
    const char *onion = smp_relay_second_host(host, ca_hash);
    snprintf(smp_uri, sizeof(smp_uri),
             "smp://%s@%s:%d/%s#/?v=1-4&dh=%s&q=c%s%s",
             hash_b64, host, port, snd_b64, dh_with_encoded_padding,
             onion ? "&srv=" : "", onion ? onion : "");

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
