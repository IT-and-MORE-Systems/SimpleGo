/**
 * SimpleGo - smp_history.c
 * Encrypted Chat History on SD Card
 *
 * Architecture:
 *   - Master key "hist_mk": a record of the open profile (Phone 15)
 *   - AES-256-GCM per-message encryption, append-only file with 32-byte header
 *   - Delivery status tracked in the unencrypted header (records are never
 *     rewritten)
 *   - SD access serialised through the SPI2 bus lock
 *
 * Record formats (see smp_history.h):
 *   v3 (written since Phone 02a): key per contact from HKDF(hist_mk, contact
 *       salt, device MAC); fresh random 96-bit nonce per record, stored with
 *       the record; record index bound as AAD.
 *   legacy (read only): key per slot from HKDF(hist_mk, "simplego-history",
 *       slot + MAC); nonce derived from slot and record index. Never written
 *       again: a new contact in a reused slot would get the same key and the
 *       same nonces as the previous contact.
 *
 * The contact salt is a random 16-byte value kept in NVS key "hs_XX". It is
 * created when a contact is created, deleted together with the contact,
 * and copied into the file header so a file left over from a former
 * contact in the same slot is detected.
 *
 * All functions except smp_history_contact_created() MUST be called from
 * the App Task (Internal SRAM stack) because NVS writes crash with a PSRAM
 * stack (SPI flash cache conflict). smp_history_get_counts() and
 * smp_history_delete() are also used from the LVGL task.
 *
 * Session 37 - Auftrag von Prinzessin Mausi
 * Session 37b - SD Mutex + DMA hint (Mausi Architektur-Entscheidung)
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "smp_history.h"
#include "smp_storage.h"       // NVS blobs, smp_storage_sd_available()
#include "sg_profile_keys.h"   // Phone 15: keyed file names of the open profile
#include "sg_entropy.h"        // salts and nonces from the fail-closed entropy pool
#include "esp_log.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "sg_crypto.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "core_platform.h"      // storage bus lock (T-Deck: the LVGL mutex, Session 37b)
#include "esp_heap_caps.h"     // Session 40a: PSRAM allocation for raw record buffer
#include "esp_timer.h"
#include "esp_mac.h"           // SEC-05: Device-bound HKDF via chip MAC
#include "sodium.h"            // sodium_memzero
#include <stddef.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <sys/stat.h>
#include "smp_tasks.h"      // Phone 18s: sg_timed_boot_run

static const char *TAG = "HISTORY";

static uint8_t s_master_key[HISTORY_MASTER_KEY_LEN];
static bool s_initialized = false;

/* Slots whose contact was created but whose history salt is not yet
 * written (set from the Network Task, handled on the App Task). */
static volatile uint8_t s_new_contact[HISTORY_MAX_SLOTS];

_Static_assert(sizeof(history_header_t) == HISTORY_HEADER_SIZE,
               "history_header_t must stay 32 bytes");

/* Record sizes */
#define LEGACY_REC_OVERHEAD  (2 + HISTORY_GCM_IV_LEN + HISTORY_GCM_TAG_LEN)
#define V3_REC_OVERHEAD      (2 + 1 + HISTORY_GCM_IV_LEN + HISTORY_GCM_TAG_LEN)
#define V2_PT_HEADER         12   /* direction + status + timestamp(8) + len(2) */
#define V1_PT_HEADER         11   /* direction + timestamp(8) + len(2) */
#define HISTORY_AAD_LEN      5    /* format byte + record index (uint32 BE) */

/*
 * SPI2 Bus Lock - Display and SD card share SPI2_HOST.
 *
 * We use the LVGL recursive mutex as the SPI2 bus serialization mechanism:
 *   - LVGL task holds it during lv_timer_handler() -> flush_cb -> SPI2 display
 *   - App Task takes it before SD file I/O -> blocks LVGL rendering
 *   - LVGL context (on_contact_click -> smp_history_delete): recursive take OK
 *
 * Session 37b: Root cause was spi_tx_color failures from bus contention.
 */

/* Timeout for bus lock - generous for slow SD + display flush overlap */
#define SPI2_BUS_TIMEOUT_MS  3000

static inline bool sd_lock(void)
{
    return sg_platform_storage_lock(SPI2_BUS_TIMEOUT_MS);
}

static inline void sd_unlock(void)
{
    sg_platform_storage_unlock();
}

/* ============================================================
 * Paths and NVS keys
 * ============================================================ */
/* Phone 15: the files of every profile share SG_PROFILE_DATA_DIR under
 * names keyed by the open profile (docs/security/profiles-and-keys.md, 7);
 * the logical names are the old ones. */
static void history_keyed_path(uint8_t slot, const char *ext, char *path, size_t path_len)
{
    char logical[16], n83[13];
    snprintf(logical, sizeof(logical), "chat_%02X.%s", slot, ext);
    if (!sg_profile_file_name(logical, n83)) {
        snprintf(n83, sizeof(n83), "none.%s", ext);   /* no profile: nothing opens */
    }
    snprintf(path, path_len, "%s/%s", SG_PROFILE_DATA_DIR, n83);
}

static void history_build_path(uint8_t slot, char *path, size_t path_len)
{
    history_keyed_path(slot, "bin", path, path_len);
}

/* Stale file of a former contact in this slot, kept once (8.3 name, no LFN). */
static void history_build_old_path(uint8_t slot, char *path, size_t path_len)
{
    history_keyed_path(slot, "old", path, path_len);
}

static void history_build_tmp_path(uint8_t slot, char *path, size_t path_len)
{
    history_keyed_path(slot, "tmp", path, path_len);
}

static void history_salt_key(uint8_t slot, char *key, size_t key_len)
{
    snprintf(key, key_len, "hs_%02x", slot);
}

static bool header_magic_ok(const history_header_t *h)
{
    return h->magic[0] == HISTORY_MAGIC_0 && h->magic[1] == HISTORY_MAGIC_1 &&
           h->magic[2] == HISTORY_MAGIC_2 && h->magic[3] == HISTORY_MAGIC_3;
}

/* ============================================================
 * Key derivation
 *
 * SEC-05: The chip's unique MAC address binds derived keys to this
 * specific device. Same master key on a different ESP32-S3 produces
 * completely different keys.
 * ============================================================ */
static esp_err_t history_hkdf(const uint8_t *salt, size_t salt_len,
                              const char *info, size_t info_len,
                              uint8_t *out_key)
{
    int ret = sg_hkdf_sha256(salt, salt_len,
                             s_master_key, HISTORY_MASTER_KEY_LEN,
                             (const uint8_t *)info, info_len,
                             out_key, HISTORY_MASTER_KEY_LEN);
    if (ret != 0) {
        ESP_LOGE(TAG, "HKDF failed");
        sodium_memzero(out_key, HISTORY_MASTER_KEY_LEN);
        return ESP_FAIL;
    }
    return ESP_OK;
}

/* Legacy key (read only): salt "simplego-history", info slot + MAC. */
static esp_err_t history_derive_legacy_key(uint8_t slot, uint8_t *out_key)
{
    static const uint8_t salt[] = "simplego-history";
    uint8_t mac[6];
    esp_efuse_mac_get_default(mac);

    char info[48];
    int info_len = snprintf(info, sizeof(info),
                            "simplego-slot-%02x-%02x%02x%02x%02x%02x%02x",
                            slot, mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return history_hkdf(salt, sizeof(salt) - 1, info, (size_t)info_len, out_key);
}

/* v3 key: salt = contact salt, info = format label + MAC. */
static esp_err_t history_derive_v3_key(const uint8_t *contact_salt, uint8_t *out_key)
{
    uint8_t mac[6];
    esp_efuse_mac_get_default(mac);

    char info[48];
    int info_len = snprintf(info, sizeof(info),
                            "simplego-hist-v3-%02x%02x%02x%02x%02x%02x",
                            mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return history_hkdf(contact_salt, HISTORY_SALT_LEN, info, (size_t)info_len, out_key);
}

/* Legacy nonce (read only): slot + record index. */
static void history_build_legacy_nonce(uint8_t slot, uint16_t msg_index, uint8_t *iv)
{
    memset(iv, 0, HISTORY_GCM_IV_LEN);
    iv[0] = 0x00;
    iv[1] = slot;
    iv[8]  = (uint8_t)((msg_index >> 24) & 0xFF);
    iv[9]  = (uint8_t)((msg_index >> 16) & 0xFF);
    iv[10] = (uint8_t)((msg_index >> 8) & 0xFF);
    iv[11] = (uint8_t)(msg_index & 0xFF);
}

/* v3 AAD: format byte + record index, so records cannot be reordered. */
static void history_build_aad(uint16_t msg_index, uint8_t *aad)
{
    aad[0] = HISTORY_REC_FMT_V3;
    aad[1] = 0;
    aad[2] = 0;
    aad[3] = (uint8_t)((msg_index >> 8) & 0xFF);
    aad[4] = (uint8_t)(msg_index & 0xFF);
}

/* ============================================================
 * Contact salt
 * ============================================================ */

/* Load the contact salt of a slot. With create=true a missing salt is
 * generated and stored (contacts that existed before format v3). */
static esp_err_t history_get_salt(uint8_t slot, uint8_t *salt, bool create)
{
    char key[16];
    history_salt_key(slot, key, sizeof(key));

    size_t len = 0;
    esp_err_t err = smp_storage_load_blob(key, salt, HISTORY_SALT_LEN, &len);
    if (err == ESP_OK && len == HISTORY_SALT_LEN) {
        return ESP_OK;
    }
    if (err == ESP_OK) {
        ESP_LOGE(TAG, "Salt for slot %u has wrong size %u", slot, (unsigned)len);
        sodium_memzero(salt, HISTORY_SALT_LEN);
        return ESP_ERR_INVALID_SIZE;
    }
    if (err != ESP_ERR_NVS_NOT_FOUND || !create) {
        return err;
    }

    if (sg_entropy_fill(salt, HISTORY_SALT_LEN) != SG_ENTROPY_OK) {
        ESP_LOGE(TAG, "no random bytes: salt for slot %u not created", slot);
        return ESP_FAIL;
    }
    err = smp_storage_save_blob_sync(key, salt, HISTORY_SALT_LEN);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Salt for slot %u not stored: %s", slot, esp_err_to_name(err));
        sodium_memzero(salt, HISTORY_SALT_LEN);
        return err;
    }
    ESP_LOGI(TAG, "History salt created for slot %u", slot);
    return ESP_OK;
}

/* Move a history file that belongs to a former contact out of the way.
 * Caller holds the SD lock. */
static void history_retire_file_locked(uint8_t slot)
{
    char path[64], old_path[64], tmp[64];
    history_build_path(slot, path, sizeof(path));
    history_build_old_path(slot, old_path, sizeof(old_path));
    history_build_tmp_path(slot, tmp, sizeof(tmp));
    remove(tmp);
    remove(old_path);
    if (rename(path, old_path) != 0) {
        remove(path);
    }
}

/* A contact was created in this slot: give it a fresh salt and retire any
 * file a former contact left behind. App Task only. */
static void history_apply_new_contact(uint8_t slot)
{
    if (slot >= HISTORY_MAX_SLOTS || !s_new_contact[slot]) return;
    s_new_contact[slot] = 0;

    char key[16];
    history_salt_key(slot, key, sizeof(key));

    if (smp_storage_sd_available() && sd_lock()) {
        char path[64];
        struct stat st;
        history_build_path(slot, path, sizeof(path));
        if (stat(path, &st) == 0) {
            ESP_LOGW(TAG, "Slot %u: history file of a former contact retired", slot);
            history_retire_file_locked(slot);
        }
        sd_unlock();
    }

    uint8_t salt[HISTORY_SALT_LEN];
    if (sg_entropy_fill(salt, sizeof(salt)) != SG_ENTROPY_OK) {
        /* No salt stored: remove a stale one so it is never reused for
         * the new contact (the first append then tries again). */
        smp_storage_delete(key);
        ESP_LOGE(TAG, "no random bytes: salt for new contact in slot %u not created", slot);
        return;
    }
    esp_err_t err = smp_storage_save_blob_sync(key, salt, sizeof(salt));
    sodium_memzero(salt, sizeof(salt));
    if (err != ESP_OK) {
        /* Without a stored salt the first append creates one. Remove a
         * stale salt so it is never reused for the new contact. */
        smp_storage_delete(key);
        ESP_LOGE(TAG, "Salt for new contact in slot %u not stored: %s",
                 slot, esp_err_to_name(err));
        return;
    }
    ESP_LOGI(TAG, "History salt created for new contact in slot %u", slot);
}

void smp_history_contact_created(uint8_t slot)
{
    if (slot < HISTORY_MAX_SLOTS) {
        s_new_contact[slot] = 1;
    }
}

void smp_history_process_pending(void)
{
    if (!s_initialized) return;
    for (int i = 0; i < HISTORY_MAX_SLOTS; i++) {
        if (s_new_contact[i]) {
            history_apply_new_contact((uint8_t)i);
        }
    }
}

/* ============================================================
 * Record payload: v2 layout plus the optional extension
 * ============================================================ */
#define HISTORY_EXT_TAG 'E'
/* Phone 18s, after the 'E' block: 'T' ttl (u32 BE) delete_at (i64 BE) */
#define HISTORY_TIMED_TAG 'T'
#define HISTORY_TIMED_LEN 13
/* Phone 23b, after the 'E' block and 'T' (each only when set; older
 * firmware stops reading at the first it does not know):
 *   'Q' dir(1) id_len(1) quote_id text_len(1) quote_text   a reply's quote
 *   'R' len(1) own_reactions                               the device's reactions */
#define HISTORY_QUOTE_TAG 'Q'
#define HISTORY_OWN_TAG   'R'

static bool history_has_timed(const history_message_t *m)
{
    return m->ttl > 0;
}

static bool history_has_quote(const history_message_t *m)
{
    return m->quote_id[0] != '\0';
}

static bool history_has_ext(const history_message_t *m)
{
    return m->flags != 0 || m->msg_id[0] != '\0' || m->reactions[0] != '\0' || history_has_timed(m) ||
           history_has_quote(m) || m->own_reactions[0] != '\0';
}

/* Plaintext of one record into a new buffer (caller wipes and frees). */
static uint8_t *history_pack(const history_message_t *m, size_t *out_len)
{
    uint16_t text_len = m->text_len;
    if (text_len > HISTORY_MAX_TEXT) text_len = HISTORY_MAX_TEXT;
    size_t id_len = strnlen(m->msg_id, HISTORY_MSG_ID_MAX - 1);
    size_t re_len = strnlen(m->reactions, HISTORY_REACT_MAX - 1);
    size_t ext_len = history_has_ext(m) ? 4 + id_len + re_len : 0;
    if (history_has_timed(m)) ext_len += HISTORY_TIMED_LEN;
    size_t qid_len = strnlen(m->quote_id, HISTORY_MSG_ID_MAX - 1);
    size_t qt_len = strnlen(m->quote_text, HISTORY_QUOTE_MAX - 1);
    size_t own_len = strnlen(m->own_reactions, HISTORY_REACT_MAX - 1);
    if (history_has_quote(m)) ext_len += 4 + qid_len + qt_len;
    if (own_len) ext_len += 2 + own_len;
    size_t len = V2_PT_HEADER + text_len + ext_len;

    uint8_t *pt = malloc(len);
    if (!pt) return NULL;
    size_t o = 0;
    pt[o++] = m->direction;
    pt[o++] = m->delivery_status;
    for (int i = 7; i >= 0; i--) pt[o++] = (uint8_t)((m->timestamp >> (i * 8)) & 0xFF);
    pt[o++] = (uint8_t)((text_len >> 8) & 0xFF);
    pt[o++] = (uint8_t)(text_len & 0xFF);
    memcpy(&pt[o], m->text, text_len);
    o += text_len;
    if (ext_len) {
        pt[o++] = HISTORY_EXT_TAG;
        pt[o++] = m->flags;
        pt[o++] = (uint8_t)id_len;
        memcpy(&pt[o], m->msg_id, id_len);
        o += id_len;
        pt[o++] = (uint8_t)re_len;
        memcpy(&pt[o], m->reactions, re_len);
        o += re_len;
        if (history_has_timed(m)) {
            pt[o++] = HISTORY_TIMED_TAG;
            for (int i = 3; i >= 0; i--) pt[o++] = (uint8_t)(((uint32_t)m->ttl >> (i * 8)) & 0xFF);
            for (int i = 7; i >= 0; i--) pt[o++] = (uint8_t)(((uint64_t)m->delete_at >> (i * 8)) & 0xFF);
        }
        if (history_has_quote(m)) {
            pt[o++] = HISTORY_QUOTE_TAG;
            pt[o++] = m->quote_dir;
            pt[o++] = (uint8_t)qid_len;
            memcpy(&pt[o], m->quote_id, qid_len);
            o += qid_len;
            pt[o++] = (uint8_t)qt_len;
            memcpy(&pt[o], m->quote_text, qt_len);
            o += qt_len;
        }
        if (own_len) {
            pt[o++] = HISTORY_OWN_TAG;
            pt[o++] = (uint8_t)own_len;
            memcpy(&pt[o], m->own_reactions, own_len);
            o += own_len;
        }
    }
    *out_len = o;
    return pt;
}

/* Parse one record's plaintext. has_status: v3 records and v2 files carry
 * delivery_status, v1 files do not. Returns false if too short. */
static bool history_unpack(const uint8_t *pt, size_t pt_len, bool has_status,
                           history_message_t *m)
{
    size_t hdr = has_status ? V2_PT_HEADER : V1_PT_HEADER;
    if (pt_len < hdr) return false;
    memset(m, 0, offsetof(history_message_t, text));
    m->text[0] = '\0';

    size_t p = 0;
    m->direction = pt[p++];
    m->delivery_status = has_status ? pt[p++] : 0;
    m->timestamp = 0;
    for (int b = 7; b >= 0; b--) m->timestamp |= ((int64_t)pt[p++]) << (b * 8);

    /* Full text kept (up to HISTORY_MAX_TEXT); UI truncates later */
    uint16_t stored = ((uint16_t)pt[p] << 8) | pt[p + 1];
    p += 2;
    if (stored > pt_len - p) stored = (uint16_t)(pt_len - p);
    uint16_t copy = stored > HISTORY_MAX_TEXT - 1 ? HISTORY_MAX_TEXT - 1 : stored;
    memcpy(m->text, &pt[p], copy);
    m->text[copy] = '\0';
    m->text_len = copy;
    p += stored;

    /* Extension (Phone 07): flags, chat message id, reactions */
    if (p + 4 <= pt_len && pt[p] == HISTORY_EXT_TAG) {
        size_t q = p + 1;
        uint8_t flags = pt[q++];
        uint8_t id_len = pt[q++];
        if (id_len < HISTORY_MSG_ID_MAX && q + id_len + 1 <= pt_len) {
            memcpy(m->msg_id, &pt[q], id_len);
            m->msg_id[id_len] = '\0';
            q += id_len;
            uint8_t re_len = pt[q++];
            if (re_len < HISTORY_REACT_MAX && q + re_len <= pt_len) {
                memcpy(m->reactions, &pt[q], re_len);
                m->reactions[re_len] = '\0';
                q += re_len;
                /* Phone 18s: a disappearing message's ttl and time */
                if (q + HISTORY_TIMED_LEN <= pt_len && pt[q] == HISTORY_TIMED_TAG) {
                    uint32_t t = 0;
                    uint64_t d = 0;
                    for (int b = 1; b <= 4; b++) t = (t << 8) | pt[q + b];
                    for (int b = 5; b <= 12; b++) d = (d << 8) | pt[q + b];
                    if (t > 0 && t < 0x80000000u) {
                        m->ttl = (int32_t)t;
                        m->delete_at = (int64_t)d;
                    }
                    q += HISTORY_TIMED_LEN;
                }
                /* Phone 23b: a reply's quote */
                if (q + 4 <= pt_len && pt[q] == HISTORY_QUOTE_TAG) {
                    uint8_t dir = pt[q + 1], il = pt[q + 2];
                    size_t at = q + 3;
                    if (il > 0 && il < HISTORY_MSG_ID_MAX && at + il + 1 <= pt_len) {
                        uint8_t tl = pt[at + il];
                        if (tl < HISTORY_QUOTE_MAX && at + il + 1 + tl <= pt_len) {
                            memcpy(m->quote_id, &pt[at], il);
                            m->quote_id[il] = '\0';
                            m->quote_dir = dir == HISTORY_DIR_SENT ? HISTORY_DIR_SENT : HISTORY_DIR_RECEIVED;
                            memcpy(m->quote_text, &pt[at + il + 1], tl);
                            m->quote_text[tl] = '\0';
                            q = at + il + 1 + tl;
                        }
                    }
                }
                /* Phone 23b: the device's own reactions */
                if (q + 2 <= pt_len && pt[q] == HISTORY_OWN_TAG) {
                    uint8_t ol = pt[q + 1];
                    if (ol < HISTORY_REACT_MAX && q + 2 + ol <= pt_len) {
                        memcpy(m->own_reactions, &pt[q + 2], ol);
                        m->own_reactions[ol] = '\0';
                    }
                }
            }
            m->flags = flags;
        }
    }
    return true;
}

/* Encrypt a plaintext as v3 record number msg_index. Returns the whole
 * record (record_len first) in a new buffer, or NULL. */
static uint8_t *history_seal(const uint8_t *key, uint16_t msg_index,
                             const uint8_t *pt, size_t pt_len, size_t *rec_len_out)
{
    size_t rec_len = V3_REC_OVERHEAD + pt_len;
    if (rec_len > 0xFFFF) return NULL;
    uint8_t *rec = malloc(rec_len);
    if (!rec) return NULL;

    rec[0] = (uint8_t)((rec_len >> 8) & 0xFF);
    rec[1] = (uint8_t)(rec_len & 0xFF);
    rec[2] = HISTORY_REC_FMT_V3;
    uint8_t *iv = &rec[3];
    uint8_t *ct = &rec[3 + HISTORY_GCM_IV_LEN];
    uint8_t *tag = ct + pt_len;
    if (sg_entropy_fill(iv, HISTORY_GCM_IV_LEN) != SG_ENTROPY_OK) {
        ESP_LOGE(TAG, "no random bytes: GCM encrypt aborted");
        free(rec);
        return NULL;
    }

    uint8_t aad[HISTORY_AAD_LEN];
    history_build_aad(msg_index, aad);

    int ret = sg_aes256gcm_encrypt(key, iv, HISTORY_GCM_IV_LEN, aad, HISTORY_AAD_LEN,
                                   pt, pt_len, ct, tag);
    if (ret != 0) {
        ESP_LOGE(TAG, "GCM encrypt failed");
        free(rec);
        return NULL;
    }
    *rec_len_out = rec_len;
    return rec;
}

/* A rewrite of a history file goes through chat_XX.tmp: if the device
 * stopped between removing the old file and renaming the new one, the
 * new one is taken; a .tmp next to an intact file is an unfinished
 * rewrite and is dropped. Caller holds the SD lock. */

static void history_recover_locked(uint8_t slot)
{
    char path[64], tmp[64];
    struct stat st;
    history_build_tmp_path(slot, tmp, sizeof(tmp));
    if (stat(tmp, &st) != 0) return;
    history_build_path(slot, path, sizeof(path));
    if (stat(path, &st) == 0) {
        remove(tmp);
        ESP_LOGW(TAG, "Slot %u: unfinished history rewrite dropped", slot);
    } else if (rename(tmp, path) == 0) {
        ESP_LOGW(TAG, "Slot %u: history rewrite completed", slot);
    }
}

/* ============================================================
 * Init: Load or generate master key from NVS
 * ============================================================ */
esp_err_t smp_history_init(void)
{
    if (s_initialized) return ESP_OK;

    /* Phone 15: the master key is a record of the open profile */
    size_t key_len = 0;
    esp_err_t err = smp_storage_load_blob(HISTORY_NVS_KEY, s_master_key, HISTORY_MASTER_KEY_LEN, &key_len);

    if (err == ESP_ERR_NVS_NOT_FOUND) {
        // First start: generate master key
        ESP_LOGI(TAG, "Generating new master key");
        if (sg_entropy_fill(s_master_key, HISTORY_MASTER_KEY_LEN) != SG_ENTROPY_OK) {
            ESP_LOGE(TAG, "no random bytes: master key not generated");
            sodium_memzero(s_master_key, sizeof(s_master_key));
            return ESP_FAIL;
        }
        err = smp_storage_save_blob_sync(HISTORY_NVS_KEY, s_master_key, HISTORY_MASTER_KEY_LEN);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "NVS write master key failed: %s", esp_err_to_name(err));
            sodium_memzero(s_master_key, sizeof(s_master_key));
            return err;
        }
        ESP_LOGI(TAG, "Master key generated and persisted");
    } else if (err != ESP_OK || key_len != HISTORY_MASTER_KEY_LEN) {
        ESP_LOGE(TAG, "NVS read master key failed: %s", esp_err_to_name(err));
        sodium_memzero(s_master_key, sizeof(s_master_key));
        return err != ESP_OK ? err : ESP_ERR_INVALID_SIZE;
    } else {
        ESP_LOGI(TAG, "Master key loaded from NVS");
    }

    // Ensure message directory exists (mutex-protected)
    sd_lock();
    mkdir("/sdcard/simplego", 0755);
    mkdir(SG_PROFILE_DATA_DIR, 0755);
    /* history files of an older firmware get their keyed names (once) */
    sg_profile_migrate_history_files();
    sd_unlock();

    s_initialized = true;
    ESP_LOGI(TAG, "History engine initialized (AES-256-GCM, record format v3)");
    return ESP_OK;
}

/* ============================================================
 * Append: Encrypt and append one message as a v3 record.
 *
 * Session 40a: Crypto separated from SPI mutex.
 *   Pass 1 (read header) -> CPU crypto -> Pass 2 (write record + header)
 *
 * The nonce is random, so two appends racing for the same msg_count can
 * no longer reuse a nonce. All history calls still run on the App Task.
 * ============================================================ */
static esp_err_t history_append(uint8_t slot, const history_message_t *msg)
{
    if (!s_initialized) return ESP_ERR_INVALID_STATE;
    if (!smp_storage_sd_available()) return ESP_ERR_NOT_FOUND;
    if (slot >= HISTORY_MAX_SLOTS || !msg) return ESP_ERR_INVALID_ARG;

    history_apply_new_contact(slot);

    uint8_t salt[HISTORY_SALT_LEN];
    esp_err_t err = history_get_salt(slot, salt, true);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "No history salt for slot %u, message not stored", slot);
        return err;
    }

    char path[64];
    history_build_path(slot, path, sizeof(path));

    /* ---- Pass 1: Read header from SD (short mutex) ---- */
    history_header_t header;
    bool new_file = false;

    if (!sd_lock()) {
        ESP_LOGE(TAG, "SD mutex timeout (append pass1 slot %u)", slot);
        return ESP_ERR_TIMEOUT;
    }
    history_recover_locked(slot);

    FILE *f = fopen(path, "rb");
    if (f) {
        size_t got = fread(&header, 1, HISTORY_HEADER_SIZE, f);
        fclose(f);
        if (got != HISTORY_HEADER_SIZE || !header_magic_ok(&header)) {
            ESP_LOGE(TAG, "Corrupt header in history of slot %u", slot);
            sd_unlock();
            return ESP_FAIL;
        }

        if (header.rec_format == HISTORY_REC_FMT_V3 &&
            sodium_memcmp(header.salt, salt, HISTORY_SALT_LEN) != 0) {
            /* Written for a former contact of this slot */
            ESP_LOGW(TAG, "Slot %u: history file of a former contact retired", slot);
            history_retire_file_locked(slot);
            new_file = true;
        } else if (header.rec_format != HISTORY_REC_FMT_LEGACY &&
                   header.rec_format != HISTORY_REC_FMT_V3) {
            ESP_LOGE(TAG, "Slot %u: unknown record format 0x%02x, not written",
                     slot, header.rec_format);
            sd_unlock();
            return ESP_ERR_NOT_SUPPORTED;
        } else if (header.rec_format == HISTORY_REC_FMT_LEGACY) {
            /* Legacy file: keep old records, append v3 from now on */
            header.rec_format = HISTORY_REC_FMT_V3;
            memcpy(header.salt, salt, HISTORY_SALT_LEN);
            ESP_LOGI(TAG, "Slot %u: legacy history, new records use format v3", slot);
        }
    } else {
        new_file = true;
    }

    if (new_file) {
        memset(&header, 0, sizeof(header));
        header.magic[0] = HISTORY_MAGIC_0;
        header.magic[1] = HISTORY_MAGIC_1;
        header.magic[2] = HISTORY_MAGIC_2;
        header.magic[3] = HISTORY_MAGIC_3;
        header.version = HISTORY_VERSION;
        header.slot_index = slot;
        header.rec_format = HISTORY_REC_FMT_V3;
        memcpy(header.salt, salt, HISTORY_SALT_LEN);
    }

    sd_unlock();
    /* ---- End Pass 1 ---- */

    if (header.msg_count == UINT16_MAX) {
        ESP_LOGE(TAG, "History of slot %u is full", slot);
        return ESP_ERR_NO_MEM;
    }

    /* ---- CPU Work: Key derivation + encryption (NO mutex) ---- */
    uint8_t contact_key[HISTORY_MASTER_KEY_LEN];
    err = history_derive_v3_key(salt, contact_key);
    sodium_memzero(salt, sizeof(salt));
    if (err != ESP_OK) {
        return err;
    }

    /* v3 plaintext: v2 payload layout plus the optional extension */
    size_t plaintext_len = 0;
    uint8_t *plaintext = history_pack(msg, &plaintext_len);
    if (!plaintext) {
        sodium_memzero(contact_key, sizeof(contact_key));
        return ESP_ERR_NO_MEM;
    }

    uint16_t msg_index = header.msg_count;
    size_t rec_size = 0;
    uint8_t *record = history_seal(contact_key, msg_index, plaintext, plaintext_len, &rec_size);
    sodium_memzero(contact_key, sizeof(contact_key));
    sodium_memzero(plaintext, plaintext_len);
    free(plaintext);
    if (!record) {
        return ESP_FAIL;
    }
    uint16_t record_len = (uint16_t)rec_size;
    /* ---- End CPU Work ---- */

    /* ---- Pass 2: Write record to SD (short mutex) ---- */
    if (!sd_lock()) {
        ESP_LOGE(TAG, "SD mutex timeout (append pass2 slot %u)", slot);
        free(record);
        return ESP_ERR_TIMEOUT;
    }

    f = fopen(path, new_file ? "wb" : "r+b");
    if (!f) {
        ESP_LOGE(TAG, "Cannot open history of slot %u for writing", slot);
        free(record);
        sd_unlock();
        return ESP_FAIL;
    }

    bool ok = true;
    if (new_file) {
        ok = fwrite(&header, 1, HISTORY_HEADER_SIZE, f) == HISTORY_HEADER_SIZE;
    }

    fseek(f, 0, SEEK_END);
    long rec_start = ftell(f);

    ok = ok && rec_start >= HISTORY_HEADER_SIZE &&
         fwrite(record, 1, rec_size, f) == rec_size;
    free(record);

    if (ok) {
        header.msg_count++;
        if (msg->direction == HISTORY_DIR_RECEIVED) {
            header.unread_count++;
        }
        fseek(f, 0, SEEK_SET);
        ok = fwrite(&header, 1, HISTORY_HEADER_SIZE, f) == HISTORY_HEADER_SIZE;
    } else if (rec_start >= HISTORY_HEADER_SIZE) {
        /* Drop a partly written record so later records stay aligned */
        fflush(f);
        ftruncate(fileno(f), rec_start);
    }

    fflush(f);
    fclose(f);
    sd_unlock();
    /* ---- End Pass 2 ---- */

    if (!ok) {
        ESP_LOGE(TAG, "Write failed for history of slot %u", slot);
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "Appended msg #%u to slot %u (%u bytes, v3)",
             msg_index, slot, record_len);
    return ESP_OK;
}

/* ============================================================
 * Decrypt one record in place. Returns the plaintext pointer and length,
 * or NULL. rec points at record_len; rec_len was bounds-checked.
 * ============================================================ */
static uint8_t *history_open_record(uint8_t *rec, uint16_t rec_len, uint16_t msg_idx,
                                    uint8_t slot,
                                    const uint8_t *legacy_key, const uint8_t *v3_key,
                                    bool *is_v3, size_t *pt_len)
{
    const uint8_t *key;
    const uint8_t *iv;
    uint8_t legacy_iv[HISTORY_GCM_IV_LEN];
    uint8_t aad[HISTORY_AAD_LEN];
    const uint8_t *aad_ptr = NULL;
    size_t aad_len = 0;
    uint8_t *ct;
    size_t ct_len;

    if (rec[2] == HISTORY_REC_FMT_V3) {
        if (!v3_key || rec_len < V3_REC_OVERHEAD + V2_PT_HEADER) return NULL;
        *is_v3 = true;
        key = v3_key;
        iv = &rec[3];
        ct = &rec[3 + HISTORY_GCM_IV_LEN];
        ct_len = rec_len - V3_REC_OVERHEAD;
        history_build_aad(msg_idx, aad);
        aad_ptr = aad;
        aad_len = HISTORY_AAD_LEN;
    } else if (rec[2] == 0x00) {
        /* Legacy record: the stored nonce starts with 0x00 (slot as uint16) */
        if (rec_len < LEGACY_REC_OVERHEAD + V1_PT_HEADER) return NULL;
        *is_v3 = false;
        key = legacy_key;
        history_build_legacy_nonce(slot, msg_idx, legacy_iv);
        if (memcmp(legacy_iv, &rec[2], HISTORY_GCM_IV_LEN) != 0) {
            return NULL;
        }
        iv = &rec[2];
        ct = &rec[2 + HISTORY_GCM_IV_LEN];
        ct_len = rec_len - LEGACY_REC_OVERHEAD;
    } else {
        return NULL;
    }

    const uint8_t *tag = ct + ct_len;

    int ret = sg_aes256gcm_decrypt(key, iv, HISTORY_GCM_IV_LEN, aad_ptr, aad_len,
                                   ct, ct_len, tag, ct);
    if (ret != 0) {
        ESP_LOGE(TAG, "GCM decrypt failed for msg %u", msg_idx);
        return NULL;
    }
    *pt_len = ct_len;
    return ct;
}

/* ============================================================
 * Load Recent: Read and decrypt the last N messages from file.
 * Delivery status reconstructed from header.last_delivered_idx.
 *
 * Session 40a: Crypto separated from SPI mutex.
 *   Pass 1: sd_lock -> read header + skip + read raw records -> sd_unlock
 *   CPU:    derive keys, decrypt, parse (no mutex)
 * ============================================================ */
esp_err_t smp_history_load_recent(uint8_t slot, history_message_t *out,
                                   int count, int *loaded)
{
    if (!s_initialized) return ESP_ERR_INVALID_STATE;
    if (!smp_storage_sd_available()) return ESP_ERR_NOT_FOUND;
    if (slot >= HISTORY_MAX_SLOTS || !out || !loaded || count <= 0) return ESP_ERR_INVALID_ARG;
    if (count > HISTORY_MAX_LOAD) count = HISTORY_MAX_LOAD;

    *loaded = 0;
    history_apply_new_contact(slot);

    uint8_t salt[HISTORY_SALT_LEN];
    bool have_salt = history_get_salt(slot, salt, false) == ESP_OK;

    char path[64];
    history_build_path(slot, path, sizeof(path));

    /* ---- Pass 1: Read header + raw records from SD (single mutex) ---- */
    if (!sd_lock()) {
        ESP_LOGE(TAG, "SD mutex timeout (load slot %u)", slot);
        sodium_memzero(salt, sizeof(salt));
        return ESP_ERR_TIMEOUT;
    }
    history_recover_locked(slot);

    FILE *f = fopen(path, "rb");
    if (!f) {
        sd_unlock();
        sodium_memzero(salt, sizeof(salt));
        return ESP_OK;  /* No history yet -- not an error */
    }

    history_header_t header;
    if (fread(&header, 1, HISTORY_HEADER_SIZE, f) != HISTORY_HEADER_SIZE ||
        !header_magic_ok(&header)) {
        fclose(f);
        sd_unlock();
        sodium_memzero(salt, sizeof(salt));
        ESP_LOGE(TAG, "Corrupt header in history of slot %u", slot);
        return ESP_FAIL;
    }

    if (header.rec_format != HISTORY_REC_FMT_LEGACY &&
        header.rec_format != HISTORY_REC_FMT_V3) {
        fclose(f);
        sd_unlock();
        sodium_memzero(salt, sizeof(salt));
        ESP_LOGE(TAG, "Slot %u: unknown record format 0x%02x", slot, header.rec_format);
        return ESP_ERR_NOT_SUPPORTED;
    }

    if (header.rec_format == HISTORY_REC_FMT_V3 &&
        (!have_salt || sodium_memcmp(header.salt, salt, HISTORY_SALT_LEN) != 0)) {
        /* File of a former contact: never show it for this one */
        fclose(f);
        sd_unlock();
        sodium_memzero(salt, sizeof(salt));
        ESP_LOGW(TAG, "Slot %u: history belongs to a former contact, not loaded", slot);
        return ESP_OK;
    }

    if (header.msg_count == 0) {
        fclose(f);
        sd_unlock();
        sodium_memzero(salt, sizeof(salt));
        return ESP_OK;
    }

    int start_idx = 0;
    if (header.msg_count > count) {
        start_idx = header.msg_count - count;
    }
    int to_load = header.msg_count - start_idx;

    /* Worst case per record: v3 overhead + v2 header + HISTORY_MAX_PAYLOAD.
     * Old records (pre-40a) may hold up to HISTORY_MAX_PAYLOAD bytes. */
    const size_t max_rec_len = V3_REC_OVERHEAD + V2_PT_HEADER + HISTORY_MAX_PAYLOAD;
    size_t buf_alloc = (size_t)to_load * max_rec_len;
    uint8_t *raw_buf = heap_caps_malloc(buf_alloc, MALLOC_CAP_SPIRAM);
    if (!raw_buf) {
        ESP_LOGE(TAG, "PSRAM alloc failed for %u bytes (load %d records)",
                 (unsigned)buf_alloc, to_load);
        fclose(f);
        sd_unlock();
        sodium_memzero(salt, sizeof(salt));
        return ESP_ERR_NO_MEM;
    }

    /* Seek forward through records to reach start_idx */
    bool file_ok = fseek(f, HISTORY_HEADER_SIZE, SEEK_SET) == 0;
    for (int i = 0; file_ok && i < start_idx; i++) {
        uint8_t len_bytes[2];
        if (fread(len_bytes, 1, 2, f) != 2) {
            ESP_LOGE(TAG, "Unexpected EOF skipping record %d", i);
            file_ok = false;
            break;
        }
        uint16_t rec_len = ((uint16_t)len_bytes[0] << 8) | len_bytes[1];
        if (rec_len < LEGACY_REC_OVERHEAD || rec_len > max_rec_len ||
            fseek(f, rec_len - 2, SEEK_CUR) != 0) {
            ESP_LOGE(TAG, "Corrupt record length at %d", i);
            file_ok = false;
        }
    }

    /* Read raw records into PSRAM buffer */
    size_t offsets[HISTORY_MAX_LOAD];
    int records_read = 0;
    size_t buf_used = 0;

    for (int i = 0; file_ok && i < to_load; i++) {
        uint8_t len_bytes[2];
        if (fread(len_bytes, 1, 2, f) != 2) {
            ESP_LOGW(TAG, "EOF reading record %d of %d", i, to_load);
            break;
        }
        uint16_t rec_len = ((uint16_t)len_bytes[0] << 8) | len_bytes[1];
        if (rec_len < LEGACY_REC_OVERHEAD || rec_len > max_rec_len ||
            buf_used + rec_len > buf_alloc) {
            ESP_LOGE(TAG, "Corrupt record length at %d", start_idx + i);
            break;
        }
        size_t data_len = rec_len - 2;

        offsets[i] = buf_used;
        raw_buf[buf_used] = len_bytes[0];
        raw_buf[buf_used + 1] = len_bytes[1];
        if (fread(&raw_buf[buf_used + 2], 1, data_len, f) != data_len) {
            ESP_LOGW(TAG, "Partial read on record %d", start_idx + i);
            break;
        }
        buf_used += rec_len;
        records_read++;
    }

    fclose(f);
    sd_unlock();
    /* ---- End Pass 1 ---- */

    /* ---- CPU Work: derive keys and decrypt (NO mutex) ---- */
    uint8_t legacy_key[HISTORY_MASTER_KEY_LEN];
    uint8_t v3_key[HISTORY_MASTER_KEY_LEN];
    bool keys_ok = history_derive_legacy_key(slot, legacy_key) == ESP_OK;
    bool have_v3 = header.rec_format == HISTORY_REC_FMT_V3;
    if (have_v3) {
        keys_ok = keys_ok && history_derive_v3_key(salt, v3_key) == ESP_OK;
    }
    sodium_memzero(salt, sizeof(salt));

    int n_legacy = 0, n_v3 = 0;
    for (int i = 0; keys_ok && i < records_read; i++) {
        uint16_t msg_idx = (uint16_t)(start_idx + i);
        uint8_t *rec = &raw_buf[offsets[i]];
        uint16_t rec_len = ((uint16_t)rec[0] << 8) | rec[1];

        bool is_v3 = false;
        size_t pt_len = 0;
        uint8_t *plaintext = history_open_record(rec, rec_len, msg_idx, slot,
                                                 legacy_key, have_v3 ? v3_key : NULL,
                                                 &is_v3, &pt_len);
        if (!plaintext) {
            ESP_LOGE(TAG, "Record %u of slot %u not readable", msg_idx, slot);
            continue;
        }

        /* v3 records and v2 files carry delivery_status; v1 files do not */
        bool has_status = is_v3 || header.version >= 0x02;
        history_message_t *m = &out[*loaded];
        if (!history_unpack(plaintext, pt_len, has_status, m)) {
            ESP_LOGE(TAG, "Record %u of slot %u too short", msg_idx, slot);
            continue;
        }

        /* removed on this device: never shown again */
        if (m->flags & HISTORY_FLAG_REMOVED) {
            sodium_memzero(m, sizeof(*m));
            continue;
        }

        /* High-water mark: upgrade sent(0) to delivered(1).
         * Never override FAILED(2) or PENDING(3). */
        if (m->direction == HISTORY_DIR_SENT &&
            msg_idx <= header.last_delivered_idx &&
            m->delivery_status < 2) {
            m->delivery_status = 1;
        }

        if (is_v3) n_v3++; else n_legacy++;
        (*loaded)++;
    }

    /* ---- Cleanup: the buffer now holds plaintext ---- */
    sodium_memzero(legacy_key, sizeof(legacy_key));
    sodium_memzero(v3_key, sizeof(v3_key));
    sodium_memzero(raw_buf, buf_used);
    heap_caps_free(raw_buf);

    ESP_LOGI(TAG, "Loaded %d messages from slot %u (%d legacy, %d v3, %d raw records)",
             *loaded, slot, n_legacy, n_v3, records_read);
    return ESP_OK;
}

/* ============================================================
 * Get Counts: Read header without loading messages
 * ============================================================ */
esp_err_t smp_history_get_counts(uint8_t slot, uint16_t *total, uint16_t *unread)
{
    if (!s_initialized) return ESP_ERR_INVALID_STATE;
    if (slot >= HISTORY_MAX_SLOTS) return ESP_ERR_INVALID_ARG;

    if (total) *total = 0;
    if (unread) *unread = 0;

    /* A file in a slot whose contact was just created is not this contact's */
    if (s_new_contact[slot]) return ESP_OK;

    char path[64];
    history_build_path(slot, path, sizeof(path));

    if (!sd_lock()) {
        ESP_LOGE(TAG, "SD mutex timeout (get_counts slot %u)", slot);
        return ESP_ERR_TIMEOUT;
    }

    FILE *f = fopen(path, "rb");
    if (!f) {
        sd_unlock();
        return ESP_OK;
    }

    history_header_t header;
    size_t got = fread(&header, 1, HISTORY_HEADER_SIZE, f);
    fclose(f);
    sd_unlock();
    if (got != HISTORY_HEADER_SIZE || !header_magic_ok(&header)) {
        return ESP_FAIL;
    }

    if (total) *total = header.msg_count;
    if (unread) *unread = header.unread_count;
    return ESP_OK;
}

/* ============================================================
 * Header update helper: read, modify, write back (keeps salt + format)
 * ============================================================ */
typedef bool (*header_update_fn)(history_header_t *h, uint16_t arg);

static esp_err_t history_update_header(uint8_t slot, header_update_fn fn, uint16_t arg,
                                       const char *what)
{
    char path[64];
    history_build_path(slot, path, sizeof(path));

    if (!sd_lock()) {
        ESP_LOGE(TAG, "SD mutex timeout (%s slot %u)", what, slot);
        return ESP_ERR_TIMEOUT;
    }

    FILE *f = fopen(path, "r+b");
    if (!f) {
        sd_unlock();
        return ESP_OK;  // No file, nothing to do
    }

    history_header_t header;
    esp_err_t err = ESP_OK;
    if (fread(&header, 1, HISTORY_HEADER_SIZE, f) != HISTORY_HEADER_SIZE ||
        !header_magic_ok(&header)) {
        err = ESP_FAIL;
    } else if (fn(&header, arg)) {
        fseek(f, 0, SEEK_SET);
        if (fwrite(&header, 1, HISTORY_HEADER_SIZE, f) != HISTORY_HEADER_SIZE) {
            err = ESP_FAIL;
        }
        fflush(f);
    }
    fclose(f);
    sd_unlock();
    return err;
}

static bool header_mark_read(history_header_t *h, uint16_t arg)
{
    (void)arg;
    if (h->unread_count == 0) return false;
    h->unread_count = 0;
    return true;
}

/* Phone 23c: a chat with messages and none unread is marked unread: one */
static bool header_mark_unread(history_header_t *h, uint16_t arg)
{
    (void)arg;
    if (h->unread_count != 0 || h->msg_count == 0) return false;
    h->unread_count = 1;
    return true;
}

static bool header_mark_delivered(history_header_t *h, uint16_t msg_index)
{
    if (msg_index <= h->last_delivered_idx) return false;  // monotonic
    h->last_delivered_idx = msg_index;
    return true;
}

/* Mark Read: Set unread_count to 0 in file header */
static esp_err_t history_mark_read(uint8_t slot)
{
    if (!s_initialized) return ESP_ERR_INVALID_STATE;
    if (slot >= HISTORY_MAX_SLOTS) return ESP_ERR_INVALID_ARG;
    return history_update_header(slot, header_mark_read, 0, "mark_read");
}

/* Update Delivered: Set delivery high-water mark in header.
 * Only the unencrypted header is modified, records are never rewritten. */
static esp_err_t history_update_delivered(uint8_t slot, uint16_t msg_index)
{
    if (!s_initialized) return ESP_ERR_INVALID_STATE;
    if (slot >= HISTORY_MAX_SLOTS) return ESP_ERR_INVALID_ARG;
    return history_update_header(slot, header_mark_delivered, msg_index, "update_delivered");
}

/* ============================================================
 * Update by chat message id (edit, delete, reaction)
 *
 * The record keeps its index (and so its AAD) and gets a fresh nonce.
 * Same length: overwritten in place. Other length: the file is copied
 * to chat_XX.tmp with the new record and renamed (history_recover_locked
 * finishes or drops an interrupted rewrite). The SD lock is taken per
 * step, never across crypto, so the display keeps running.
 * ============================================================ */
#define HISTORY_COPY_CHUNK 4096

static esp_err_t history_rewrite_record(uint8_t slot, long off, uint16_t old_len,
                                        const uint8_t *rec, size_t rec_len)
{
    char path[64], tmp[64];
    history_build_path(slot, path, sizeof(path));
    history_build_tmp_path(slot, tmp, sizeof(tmp));

    if (rec_len == old_len) {
        if (!sd_lock()) return ESP_ERR_TIMEOUT;
        FILE *f = fopen(path, "r+b");
        bool ok = f && fseek(f, off, SEEK_SET) == 0 &&
                  fwrite(rec, 1, rec_len, f) == rec_len;
        if (f) { fflush(f); fclose(f); }
        sd_unlock();
        return ok ? ESP_OK : ESP_FAIL;
    }

    uint8_t *buf = heap_caps_malloc(HISTORY_COPY_CHUNK, MALLOC_CAP_SPIRAM);
    if (!buf) return ESP_ERR_NO_MEM;

    if (!sd_lock()) { heap_caps_free(buf); return ESP_ERR_TIMEOUT; }
    FILE *in = fopen(path, "rb");
    FILE *out = fopen(tmp, "wb");
    long total = -1;
    if (in && fseek(in, 0, SEEK_END) == 0) {
        total = ftell(in);
        fseek(in, 0, SEEK_SET);
    }
    sd_unlock();

    bool ok = in && out && total >= off + old_len;
    /* Copy [0, off), the new record, then [off + old_len, total) */
    long pos = 0;
    int part = 0;
    while (ok && part < 3) {
        long end = part == 0 ? off : total;
        if (part == 1) {
            if (!sd_lock()) { ok = false; break; }
            ok = fwrite(rec, 1, rec_len, out) == rec_len &&
                 fseek(in, off + old_len, SEEK_SET) == 0;
            sd_unlock();
            pos = off + old_len;
            part++;
            continue;
        }
        while (ok && pos < end) {
            size_t n = (size_t)(end - pos) < HISTORY_COPY_CHUNK
                     ? (size_t)(end - pos) : HISTORY_COPY_CHUNK;
            if (!sd_lock()) { ok = false; break; }
            ok = fread(buf, 1, n, in) == n && fwrite(buf, 1, n, out) == n;
            sd_unlock();
            pos += (long)n;
        }
        part++;
    }
    sodium_memzero(buf, HISTORY_COPY_CHUNK);
    heap_caps_free(buf);

    if (!sd_lock()) return ESP_ERR_TIMEOUT;
    if (in) fclose(in);
    if (out) { fflush(out); fclose(out); }
    if (ok) {
        /* From here history_recover_locked() completes the rewrite */
        ok = remove(path) == 0 && rename(tmp, path) == 0;
    } else {
        remove(tmp);
    }
    sd_unlock();
    return ok ? ESP_OK : ESP_FAIL;
}

static esp_err_t history_update_by_id(uint8_t slot, const char *msg_id,
                                   history_update_fn fn, void *ctx)
{
    if (!s_initialized) return ESP_ERR_INVALID_STATE;
    if (!smp_storage_sd_available()) return ESP_ERR_NOT_FOUND;
    if (slot >= HISTORY_MAX_SLOTS || !msg_id || !msg_id[0] || !fn) return ESP_ERR_INVALID_ARG;
    size_t want_len = strnlen(msg_id, HISTORY_MSG_ID_MAX);
    if (want_len >= HISTORY_MSG_ID_MAX) return ESP_ERR_NOT_FOUND;

    history_apply_new_contact(slot);

    uint8_t salt[HISTORY_SALT_LEN];
    if (history_get_salt(slot, salt, false) != ESP_OK) return ESP_ERR_NOT_FOUND;

    char path[64];
    history_build_path(slot, path, sizeof(path));

    /* ---- Pass 1: header and record offsets ---- */
    if (!sd_lock()) {
        sodium_memzero(salt, sizeof(salt));
        return ESP_ERR_TIMEOUT;
    }
    history_recover_locked(slot);
    FILE *f = fopen(path, "rb");
    history_header_t header;
    bool ok = f && fread(&header, 1, HISTORY_HEADER_SIZE, f) == HISTORY_HEADER_SIZE &&
              header_magic_ok(&header) && header.rec_format == HISTORY_REC_FMT_V3 &&
              sodium_memcmp(header.salt, salt, HISTORY_SALT_LEN) == 0 &&
              header.msg_count > 0;
    uint32_t *offs = NULL;
    uint16_t n = 0;
    if (ok) {
        offs = heap_caps_malloc((size_t)header.msg_count * sizeof(uint32_t), MALLOC_CAP_SPIRAM);
        ok = offs != NULL;
    }
    long pos = HISTORY_HEADER_SIZE;
    while (ok && n < header.msg_count) {
        uint8_t lb[2];
        if (fseek(f, pos, SEEK_SET) != 0 || fread(lb, 1, 2, f) != 2) break;
        uint16_t rl = ((uint16_t)lb[0] << 8) | lb[1];
        if (rl < LEGACY_REC_OVERHEAD) break;
        offs[n++] = (uint32_t)pos;
        pos += rl;
    }
    if (f) fclose(f);
    sd_unlock();

    if (!ok) {
        sodium_memzero(salt, sizeof(salt));
        heap_caps_free(offs);
        return ESP_ERR_NOT_FOUND;
    }

    /* ---- Search backwards: newest message with this id ---- */
    uint8_t key[HISTORY_MASTER_KEY_LEN];
    esp_err_t err = history_derive_v3_key(salt, key);
    sodium_memzero(salt, sizeof(salt));
    const size_t max_rec = V3_REC_OVERHEAD + V2_PT_HEADER + HISTORY_MAX_PAYLOAD;
    uint8_t *rec = heap_caps_malloc(max_rec, MALLOC_CAP_SPIRAM);
    history_message_t *m = heap_caps_malloc(sizeof(*m), MALLOC_CAP_SPIRAM);
    if (err != ESP_OK || !rec || !m) {
        sodium_memzero(key, sizeof(key));
        heap_caps_free(offs);
        heap_caps_free(rec);
        heap_caps_free(m);
        return err != ESP_OK ? err : ESP_ERR_NO_MEM;
    }

    err = ESP_ERR_NOT_FOUND;
    FILE *rf = NULL;
    for (int i = (int)n - 1; i >= 0; i--) {
        if (!sd_lock()) { err = ESP_ERR_TIMEOUT; break; }
        if (!rf) rf = fopen(path, "rb");
        bool got = false;
        uint16_t rl = 0;
        if (rf && fseek(rf, (long)offs[i], SEEK_SET) == 0 && fread(rec, 1, 3, rf) == 3) {
            rl = ((uint16_t)rec[0] << 8) | rec[1];
            /* Only v3 records can carry a message id */
            got = rec[2] == HISTORY_REC_FMT_V3 && rl <= max_rec &&
                  rl >= V3_REC_OVERHEAD + V2_PT_HEADER &&
                  fread(&rec[3], 1, rl - 3, rf) == (size_t)(rl - 3);
        }
        sd_unlock();
        if (!got) continue;

        bool is_v3 = false;
        size_t pt_len = 0;
        uint8_t *pt = history_open_record(rec, rl, (uint16_t)i, slot, NULL, key,
                                          &is_v3, &pt_len);
        if (!pt || !history_unpack(pt, pt_len, true, m)) continue;
        sodium_memzero(pt, pt_len);
        if (strcmp(m->msg_id, msg_id) != 0) continue;

        /* Found */
        if (!fn(m, ctx)) {
            err = ESP_OK;
            break;
        }
        size_t new_pt_len = 0, new_rec_len = 0;
        uint8_t *new_pt = history_pack(m, &new_pt_len);
        uint8_t *new_rec = new_pt ? history_seal(key, (uint16_t)i, new_pt, new_pt_len,
                                                 &new_rec_len) : NULL;
        if (new_pt) { sodium_memzero(new_pt, new_pt_len); free(new_pt); }
        if (!new_rec) { err = ESP_ERR_NO_MEM; break; }

        if (rf) {
            if (sd_lock()) { fclose(rf); sd_unlock(); rf = NULL; }
        }
        err = rf ? ESP_ERR_TIMEOUT
                 : history_rewrite_record(slot, (long)offs[i], rl, new_rec, new_rec_len);
        free(new_rec);
        if (err == ESP_OK) {
            ESP_LOGI(TAG, "Updated msg #%d of slot %u (%u to %u bytes)",
                     i, slot, rl, (unsigned)new_rec_len);
        } else {
            ESP_LOGE(TAG, "Update of msg #%d of slot %u failed", i, slot);
        }
        break;
    }
    if (rf && sd_lock()) { fclose(rf); sd_unlock(); }

    sodium_memzero(key, sizeof(key));
    sodium_memzero(rec, max_rec);
    sodium_memzero(m, sizeof(*m));
    heap_caps_free(rec);
    heap_caps_free(m);
    heap_caps_free(offs);
    return err;
}

/* ============================================================
 * Delete: Remove the history file and the contact salt of a slot
 * ============================================================ */
static esp_err_t history_delete(uint8_t slot)
{
    if (slot >= HISTORY_MAX_SLOTS) return ESP_ERR_INVALID_ARG;

    char path[64], old_path[64], tmp[64], key[16];
    history_build_path(slot, path, sizeof(path));
    history_build_old_path(slot, old_path, sizeof(old_path));
    history_build_tmp_path(slot, tmp, sizeof(tmp));

    sd_lock();
    if (remove(path) == 0) {
        ESP_LOGI(TAG, "Deleted history for slot %u", slot);
    } else {
        ESP_LOGD(TAG, "No history file for slot %u (already clean)", slot);
    }
    remove(old_path);
    remove(tmp);
    sd_unlock();

    history_salt_key(slot, key, sizeof(key));
    smp_storage_delete(key);

    return ESP_OK;
}

/* ============================================================
 * Chat summaries (simplego_core.h, CHAT LIST)
 *
 * One record per slot in PSRAM, NULL until sg_chat_summaries_load(). The
 * App Task writes them through the public functions below (store, read,
 * receipt, change, delete); the UI copies them under s_sum_lock.
 * ============================================================ */

static sg_chat_summary_t *s_sum;
static bool s_sum_read;         /* read since the history engine started */
static SemaphoreHandle_t s_sum_lock;
static StaticSemaphore_t s_sum_lock_buf;

static sg_preview_filter_t s_preview_filter;

void sg_history_set_preview_filter(sg_preview_filter_t filter)
{
    s_preview_filter = filter;
}

/* The message on one line, cut at a UTF-8 character */
static void sum_preview(char *dst, const history_message_t *m)
{
    size_t n = 0;
    if (!(m->flags & HISTORY_FLAG_DELETED)) {
        size_t len = strnlen(m->text, sizeof(m->text));
        if (m->text_len < len) len = m->text_len;
        /* the whole text goes to the device's filter: cut first, a
         * secret's markup could be lost and the secret shown */
        if (s_preview_filter && s_preview_filter(m->flags, m->text, len, dst, SG_CHAT_PREVIEW_MAX)) return;
        for (size_t i = 0; i < len && n < SG_CHAT_PREVIEW_MAX - 1; i++) {
            char c = m->text[i];
            dst[n++] = (c == '\n' || c == '\r' || c == '\t') ? ' ' : c;
        }
        /* do not end inside a multi-byte character */
        if (n == SG_CHAT_PREVIEW_MAX - 1 && len > n) {
            while (n > 0 && ((uint8_t)dst[n] & 0xC0) == 0x80) n--;
        }
    }
    dst[n] = '\0';
}

static void sum_set_last(sg_chat_summary_t *s, const history_message_t *m)
{
    s->timestamp = m->timestamp;
    s->flags = m->flags;
    s->delivery_status = m->delivery_status;
    s->outgoing = m->direction == HISTORY_DIR_SENT;
    sum_preview(s->preview, m);
}

/* Read slot's counts and last record from the SD card (App Task, main task) */
static void sum_refresh(uint8_t slot)
{
    if (!s_sum || slot >= HISTORY_MAX_SLOTS) return;
    sg_chat_summary_t n = {0};
    uint16_t total = 0, unread = 0;
    if (smp_history_get_counts(slot, &total, &unread) == ESP_OK && total > 0) {
        /* the last message shown: a few, as the last ones may be removed */
        enum { SUM_LOOK = 4 };
        history_message_t *m = heap_caps_calloc(SUM_LOOK, sizeof(*m), MALLOC_CAP_SPIRAM);
        int loaded = 0;
        if (m && smp_history_load_recent(slot, m, SUM_LOOK, &loaded) == ESP_OK && loaded > 0) {
            sum_set_last(&n, &m[loaded - 1]);
        }
        if (m) {
            sodium_memzero(m, SUM_LOOK * sizeof(*m));
            heap_caps_free(m);
        }
        n.total = total;
        n.unread = unread;
    }
    xSemaphoreTake(s_sum_lock, portMAX_DELAY);
    s_sum[slot] = n;
    xSemaphoreGive(s_sum_lock);
    sodium_memzero(&n, sizeof(n));
}

void sg_chat_summaries_load(void)
{
    if (s_sum) return;
    if (!s_sum_lock) s_sum_lock = xSemaphoreCreateMutexStatic(&s_sum_lock_buf);
    s_sum = heap_caps_calloc(HISTORY_MAX_SLOTS, sizeof(sg_chat_summary_t), MALLOC_CAP_SPIRAM);
    if (!s_sum) {
        ESP_LOGE(TAG, "chat summaries: no memory");
        return;
    }
    /* Phone 15c: the history engine starts here, on the task that later
     * runs the App Task's loop, so the summaries are there before the
     * device builds its chat list; without it (no card, no key) the App
     * Task tries again (smp_tasks.c app_init_run) */
    if (smp_storage_sd_available() && smp_history_init() == ESP_OK) {
        /* Phone 18s: disappearing messages that were due while the device
         * was off or asleep go before the chat list and the vault show */
        sg_timed_boot_run();
        smp_history_summaries_reload();
    }
}

bool smp_history_summaries_read(void)
{
    return s_sum_read;
}

bool smp_history_summaries_reload(void)
{
    if (!s_sum || !s_initialized || !smp_storage_sd_available()) return false;
    int64_t t0 = esp_timer_get_time();
    int n = 0;
    for (int i = 0; i < HISTORY_MAX_SLOTS && i < SG_MAX_CONTACTS; i++) {
        if (!sg_contact_is_active(i)) continue;
        sum_refresh((uint8_t)i);
        n++;
    }
    s_sum_read = true;
    ESP_LOGI(TAG, "chat summaries of %d contact(s) loaded in %lld ms", n,
             (long long)((esp_timer_get_time() - t0) / 1000));
    return true;
}

bool sg_chat_summary(int idx, sg_chat_summary_t *out)
{
    if (!s_sum || !out || idx < 0 || idx >= HISTORY_MAX_SLOTS) return false;
    xSemaphoreTake(s_sum_lock, portMAX_DELAY);
    *out = s_sum[idx];
    xSemaphoreGive(s_sum_lock);
    return out->total > 0;
}

esp_err_t smp_history_append(uint8_t slot, const history_message_t *msg)
{
    esp_err_t err = history_append(slot, msg);
    if (err == ESP_OK && s_sum && slot < HISTORY_MAX_SLOTS) {
        xSemaphoreTake(s_sum_lock, portMAX_DELAY);
        sg_chat_summary_t *s = &s_sum[slot];
        sum_set_last(s, msg);
        s->total++;
        if (msg->direction == HISTORY_DIR_RECEIVED) s->unread++;
        xSemaphoreGive(s_sum_lock);
    }
    return err;
}

esp_err_t smp_history_mark_read(uint8_t slot)
{
    esp_err_t err = history_mark_read(slot);
    if (err == ESP_OK && s_sum && slot < HISTORY_MAX_SLOTS) {
        xSemaphoreTake(s_sum_lock, portMAX_DELAY);
        s_sum[slot].unread = 0;
        xSemaphoreGive(s_sum_lock);
    }
    return err;
}

/* Phone 23c: only the file's header changes, as with mark_read, so the
 * badge comes back after a restart too */
esp_err_t smp_history_mark_unread(uint8_t slot)
{
    if (!s_initialized) return ESP_ERR_INVALID_STATE;
    if (slot >= HISTORY_MAX_SLOTS) return ESP_ERR_INVALID_ARG;
    esp_err_t err = history_update_header(slot, header_mark_unread, 0, "mark_unread");
    if (err == ESP_OK && s_sum) {
        xSemaphoreTake(s_sum_lock, portMAX_DELAY);
        if (s_sum[slot].total > 0 && s_sum[slot].unread == 0) s_sum[slot].unread = 1;
        xSemaphoreGive(s_sum_lock);
    }
    return err;
}

esp_err_t smp_history_update_delivered(uint8_t slot, uint16_t msg_index)
{
    esp_err_t err = history_update_delivered(slot, msg_index);
    if (err == ESP_OK && s_sum && slot < HISTORY_MAX_SLOTS) {
        xSemaphoreTake(s_sum_lock, portMAX_DELAY);
        sg_chat_summary_t *s = &s_sum[slot];
        if (s->outgoing && s->total > 0 && msg_index >= s->total - 1 &&
            s->delivery_status == HISTORY_STATUS_SENT) {
            s->delivery_status = HISTORY_STATUS_DELIVERED;
        }
        xSemaphoreGive(s_sum_lock);
    }
    return err;
}

esp_err_t smp_history_update_by_id(uint8_t slot, const char *msg_id,
                                   history_update_fn fn, void *ctx)
{
    esp_err_t err = history_update_by_id(slot, msg_id, fn, ctx);
    if (err == ESP_OK) sum_refresh(slot);      /* it may have been the last one */
    return err;
}

esp_err_t smp_history_delete(uint8_t slot)
{
    esp_err_t err = history_delete(slot);
    if (s_sum && slot < HISTORY_MAX_SLOTS) {
        xSemaphoreTake(s_sum_lock, portMAX_DELAY);
        memset(&s_sum[slot], 0, sizeof(s_sum[slot]));
        xSemaphoreGive(s_sum_lock);
    }
    return err;
}
