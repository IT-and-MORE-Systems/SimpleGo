/**
 * SimpleGo - smp_history.c
 * Encrypted Chat History on SD Card
 *
 * Architecture:
 *   - Master key "hist_mk" in NVS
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
#include "smp_entropy.h"       // salts and nonces from a real entropy source
#include "esp_log.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "mbedtls/gcm.h"
#include "mbedtls/hkdf.h"
#include "mbedtls/md.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "tdeck_lvgl.h"        // Session 37b: LVGL recursive mutex = SPI2 bus lock
#include "esp_heap_caps.h"     // Session 40a: PSRAM allocation for raw record buffer
#include "esp_mac.h"           // SEC-05: Device-bound HKDF via chip MAC
#include "sodium.h"            // sodium_memzero
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <sys/stat.h>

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
    return tdeck_lvgl_lock(SPI2_BUS_TIMEOUT_MS);
}

static inline void sd_unlock(void)
{
    tdeck_lvgl_unlock();
}

/* ============================================================
 * Paths and NVS keys
 * ============================================================ */
static void history_build_path(uint8_t slot, char *path, size_t path_len)
{
    snprintf(path, path_len, "/sdcard/simplego/msgs/chat_%02X.bin", slot);
}

/* Stale file of a former contact in this slot, kept once (8.3 name, no LFN). */
static void history_build_old_path(uint8_t slot, char *path, size_t path_len)
{
    snprintf(path, path_len, "/sdcard/simplego/msgs/chat_%02X.old", slot);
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
    int ret = mbedtls_hkdf(
        mbedtls_md_info_from_type(MBEDTLS_MD_SHA256),
        salt, salt_len,
        s_master_key, HISTORY_MASTER_KEY_LEN,
        (const uint8_t *)info, info_len,
        out_key, HISTORY_MASTER_KEY_LEN);
    if (ret != 0) {
        ESP_LOGE(TAG, "HKDF failed: -0x%04X", (unsigned)-ret);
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

    smp_entropy_fill(salt, HISTORY_SALT_LEN);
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
    char path[64], old_path[64];
    history_build_path(slot, path, sizeof(path));
    history_build_old_path(slot, old_path, sizeof(old_path));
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
    smp_entropy_fill(salt, sizeof(salt));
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
 * Init: Load or generate master key from NVS
 * ============================================================ */
esp_err_t smp_history_init(void)
{
    if (s_initialized) return ESP_OK;

    nvs_handle_t nvs;
    esp_err_t err = nvs_open("simplego", NVS_READWRITE, &nvs);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "NVS open failed: %s", esp_err_to_name(err));
        return err;
    }

    size_t key_len = HISTORY_MASTER_KEY_LEN;
    err = nvs_get_blob(nvs, HISTORY_NVS_KEY, s_master_key, &key_len);

    if (err == ESP_ERR_NVS_NOT_FOUND) {
        // First start: generate master key
        ESP_LOGI(TAG, "Generating new master key");
        smp_entropy_fill(s_master_key, HISTORY_MASTER_KEY_LEN);

        err = nvs_set_blob(nvs, HISTORY_NVS_KEY, s_master_key, HISTORY_MASTER_KEY_LEN);
        if (err == ESP_OK) {
            err = nvs_commit(nvs);
        }
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "NVS write master key failed: %s", esp_err_to_name(err));
            sodium_memzero(s_master_key, sizeof(s_master_key));
            nvs_close(nvs);
            return err;
        }
        ESP_LOGI(TAG, "Master key generated and persisted");
    } else if (err != ESP_OK || key_len != HISTORY_MASTER_KEY_LEN) {
        ESP_LOGE(TAG, "NVS read master key failed: %s", esp_err_to_name(err));
        sodium_memzero(s_master_key, sizeof(s_master_key));
        nvs_close(nvs);
        return err != ESP_OK ? err : ESP_ERR_INVALID_SIZE;
    } else {
        ESP_LOGI(TAG, "Master key loaded from NVS");
    }

    nvs_close(nvs);

    // Ensure message directory exists (mutex-protected)
    sd_lock();
    mkdir("/sdcard/simplego", 0755);
    mkdir("/sdcard/simplego/msgs", 0755);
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
esp_err_t smp_history_append(uint8_t slot, const history_message_t *msg)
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

    /* v3 plaintext uses the v2 payload layout:
     * direction(1) + delivery_status(1) + timestamp(8) + text_len(2) + text(N) */
    uint16_t text_len = msg->text_len;
    if (text_len > HISTORY_MAX_TEXT) text_len = HISTORY_MAX_TEXT;
    size_t plaintext_len = V2_PT_HEADER + text_len;

    uint8_t *plaintext = malloc(plaintext_len);
    uint8_t *ciphertext = malloc(plaintext_len);
    if (!plaintext || !ciphertext) {
        free(plaintext);
        free(ciphertext);
        sodium_memzero(contact_key, sizeof(contact_key));
        return ESP_ERR_NO_MEM;
    }

    size_t offset = 0;
    plaintext[offset++] = msg->direction;
    plaintext[offset++] = msg->delivery_status;
    int64_t ts = msg->timestamp;
    for (int i = 7; i >= 0; i--) {
        plaintext[offset++] = (uint8_t)((ts >> (i * 8)) & 0xFF);
    }
    plaintext[offset++] = (uint8_t)((text_len >> 8) & 0xFF);
    plaintext[offset++] = (uint8_t)(text_len & 0xFF);
    memcpy(&plaintext[offset], msg->text, text_len);

    uint16_t msg_index = header.msg_count;
    uint8_t iv[HISTORY_GCM_IV_LEN];
    uint8_t aad[HISTORY_AAD_LEN];
    uint8_t tag[HISTORY_GCM_TAG_LEN];
    smp_entropy_fill(iv, sizeof(iv));
    history_build_aad(msg_index, aad);

    mbedtls_gcm_context gcm;
    mbedtls_gcm_init(&gcm);
    int ret = mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, contact_key, 256);
    if (ret == 0) {
        ret = mbedtls_gcm_crypt_and_tag(&gcm, MBEDTLS_GCM_ENCRYPT, plaintext_len,
                                        iv, HISTORY_GCM_IV_LEN,
                                        aad, HISTORY_AAD_LEN,
                                        plaintext, ciphertext,
                                        HISTORY_GCM_TAG_LEN, tag);
    }
    mbedtls_gcm_free(&gcm);
    sodium_memzero(contact_key, sizeof(contact_key));
    sodium_memzero(plaintext, plaintext_len);
    free(plaintext);

    if (ret != 0) {
        ESP_LOGE(TAG, "GCM encrypt failed: -0x%04X", (unsigned)-ret);
        free(ciphertext);
        return ESP_FAIL;
    }

    /* Record: record_len(2) + format(1) + iv(12) + ciphertext(N) + tag(16) */
    uint16_t record_len = (uint16_t)(V3_REC_OVERHEAD + plaintext_len);
    uint8_t rec_head[3 + HISTORY_GCM_IV_LEN];
    rec_head[0] = (uint8_t)((record_len >> 8) & 0xFF);
    rec_head[1] = (uint8_t)(record_len & 0xFF);
    rec_head[2] = HISTORY_REC_FMT_V3;
    memcpy(&rec_head[3], iv, HISTORY_GCM_IV_LEN);
    /* ---- End CPU Work ---- */

    /* ---- Pass 2: Write record to SD (short mutex) ---- */
    if (!sd_lock()) {
        ESP_LOGE(TAG, "SD mutex timeout (append pass2 slot %u)", slot);
        free(ciphertext);
        return ESP_ERR_TIMEOUT;
    }

    f = fopen(path, new_file ? "wb" : "r+b");
    if (!f) {
        ESP_LOGE(TAG, "Cannot open history of slot %u for writing", slot);
        free(ciphertext);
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
         fwrite(rec_head, 1, sizeof(rec_head), f) == sizeof(rec_head) &&
         fwrite(ciphertext, 1, plaintext_len, f) == plaintext_len &&
         fwrite(tag, 1, HISTORY_GCM_TAG_LEN, f) == HISTORY_GCM_TAG_LEN;
    free(ciphertext);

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

    mbedtls_gcm_context gcm;
    mbedtls_gcm_init(&gcm);
    int ret = mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, key, 256);
    if (ret == 0) {
        ret = mbedtls_gcm_auth_decrypt(&gcm, ct_len, iv, HISTORY_GCM_IV_LEN,
                                       aad_ptr, aad_len,
                                       tag, HISTORY_GCM_TAG_LEN, ct, ct);
    }
    mbedtls_gcm_free(&gcm);
    if (ret != 0) {
        ESP_LOGE(TAG, "GCM decrypt failed for msg %u: -0x%04X", msg_idx, (unsigned)-ret);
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
        size_t pt_header = has_status ? V2_PT_HEADER : V1_PT_HEADER;
        if (pt_len < pt_header) {
            ESP_LOGE(TAG, "Record %u of slot %u too short", msg_idx, slot);
            continue;
        }

        history_message_t *m = &out[*loaded];
        memset(m, 0, sizeof(history_message_t));

        size_t p = 0;
        m->direction = plaintext[p++];
        m->delivery_status = has_status ? plaintext[p++] : 0;

        /* High-water mark: upgrade sent(0) to delivered(1).
         * Never override FAILED(2) or PENDING(3). */
        if (m->direction == HISTORY_DIR_SENT &&
            msg_idx <= header.last_delivered_idx &&
            m->delivery_status < 2) {
            m->delivery_status = 1;
        }

        m->timestamp = 0;
        for (int b = 7; b >= 0; b--) {
            m->timestamp |= ((int64_t)plaintext[p++]) << (b * 8);
        }

        /* Full text kept (up to HISTORY_MAX_TEXT); UI truncates later */
        uint16_t pt_text_len = ((uint16_t)plaintext[p] << 8) | plaintext[p + 1];
        p += 2;
        if (pt_text_len > pt_len - p) pt_text_len = (uint16_t)(pt_len - p);
        if (pt_text_len > HISTORY_MAX_TEXT) pt_text_len = HISTORY_MAX_TEXT;
        memcpy(m->text, &plaintext[p], pt_text_len);
        m->text[pt_text_len] = '\0';
        m->text_len = pt_text_len;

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

static bool header_mark_delivered(history_header_t *h, uint16_t msg_index)
{
    if (msg_index <= h->last_delivered_idx) return false;  // monotonic
    h->last_delivered_idx = msg_index;
    return true;
}

/* Mark Read: Set unread_count to 0 in file header */
esp_err_t smp_history_mark_read(uint8_t slot)
{
    if (!s_initialized) return ESP_ERR_INVALID_STATE;
    if (slot >= HISTORY_MAX_SLOTS) return ESP_ERR_INVALID_ARG;
    return history_update_header(slot, header_mark_read, 0, "mark_read");
}

/* Update Delivered: Set delivery high-water mark in header.
 * Only the unencrypted header is modified, records are never rewritten. */
esp_err_t smp_history_update_delivered(uint8_t slot, uint16_t msg_index)
{
    if (!s_initialized) return ESP_ERR_INVALID_STATE;
    if (slot >= HISTORY_MAX_SLOTS) return ESP_ERR_INVALID_ARG;
    return history_update_header(slot, header_mark_delivered, msg_index, "update_delivered");
}

/* ============================================================
 * Delete: Remove the history file and the contact salt of a slot
 * ============================================================ */
esp_err_t smp_history_delete(uint8_t slot)
{
    if (slot >= HISTORY_MAX_SLOTS) return ESP_ERR_INVALID_ARG;

    char path[64], old_path[64], key[16];
    history_build_path(slot, path, sizeof(path));
    history_build_old_path(slot, old_path, sizeof(old_path));

    sd_lock();
    if (remove(path) == 0) {
        ESP_LOGI(TAG, "Deleted history for slot %u", slot);
    } else {
        ESP_LOGD(TAG, "No history file for slot %u (already clean)", slot);
    }
    remove(old_path);
    sd_unlock();

    history_salt_key(slot, key, sizeof(key));
    smp_storage_delete(key);

    return ESP_OK;
}
