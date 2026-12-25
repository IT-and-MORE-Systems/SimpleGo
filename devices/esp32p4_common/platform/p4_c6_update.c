/**
 * SimpleGo - p4_c6_update.c
 * Keeps the ESP32-C6's esp_hosted firmware at the host's version: the P4
 * holds the co-processor image in the raw partition "c6_fw" and sends it
 * over SDIO with esp_hosted's co-processor OTA (begin, write, end, then
 * activate on firmware newer than 2.5), then restarts so host and C6
 * start again together.
 *
 * The flow follows Espressif's example examples/ota/coprocessor_ota/
 * mcu_host of esp-hosted-mcu v3.1.0 (ota_partition.c and main.c,
 * Apache-2.0, Copyright Espressif Systems (Shanghai) CO LTD): partition
 * method, 2 s wait before the host restart. The example's 1500-byte
 * chunks are over esp_hosted's limit on SDIO (EH_HOST_CP_OTA_CHUNK_MAX,
 * the host refuses them without sending), so the chunks here are that
 * limit. Added here:
 * the image is checked (chip, appended SHA-256) before the C6 is touched,
 * and an NVS counter stops after two failed attempts for the same host
 * version, so a C6 that does not take the image cannot make the board
 * restart forever; it then keeps running its old firmware.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "p4_c6_update.h"
#include "p4_wifi.h"

#include <string.h>
#include <inttypes.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "esp_partition.h"
#include "esp_app_format.h"
#include "esp_app_desc.h"
#include "nvs.h"
#include "sodium.h"
#include "eh_host_core.h"
#include "eh_host_cp_ota.h"
#include "esp_hosted_host_fw_ver.h"

static const char *TAG = "P4_C6";

#define C6_PARTITION    "c6_fw"
#define CHUNK           EH_HOST_CP_OTA_CHUNK_MAX
#define MAX_ATTEMPTS    2
#define NVS_NS          "p4_c6"
#define NVS_KEY_VER     "ver"       /* host version the attempts are for */
#define NVS_KEY_TRIES   "tries"

#define HOST_VER  ((uint32_t)ESP_HOSTED_VERSION_MAJOR_1 << 16 | \
                   (uint32_t)ESP_HOSTED_VERSION_MINOR_1 << 8 | ESP_HOSTED_VERSION_PATCH_1)

/* Size of the ESP image at the start of the partition (header, segments,
 * checksum padded to 16 bytes, SHA-256 if appended), and a check that it
 * is a complete ESP32-C6 application. */
static esp_err_t check_image(const esp_partition_t *p, size_t *size, char *project, size_t project_len)
{
    esp_image_header_t h;
    esp_err_t err = esp_partition_read(p, 0, &h, sizeof(h));
    if (err != ESP_OK) return err;
    if (h.magic != ESP_IMAGE_HEADER_MAGIC) {
        ESP_LOGW(TAG, "no image in partition %s", p->label);
        return ESP_ERR_NOT_FOUND;
    }
    if (h.chip_id != ESP_CHIP_ID_ESP32C6 || h.hash_appended != 1) {
        ESP_LOGE(TAG, "image in %s: chip id 0x%04x, hash %d (expected ESP32-C6 with SHA-256)",
                 p->label, h.chip_id, h.hash_appended);
        return ESP_ERR_INVALID_ARG;
    }
    size_t off = sizeof(h);
    for (int i = 0; i < h.segment_count; i++) {
        esp_image_segment_header_t s;
        err = esp_partition_read(p, off, &s, sizeof(s));
        if (err != ESP_OK) return err;
        if (i == 0) {
            esp_app_desc_t d;
            err = esp_partition_read(p, off + sizeof(s), &d, sizeof(d));
            if (err != ESP_OK) return err;
            if (d.magic_word != ESP_APP_DESC_MAGIC_WORD) {
                ESP_LOGE(TAG, "image in %s has no app description", p->label);
                return ESP_ERR_INVALID_ARG;
            }
            snprintf(project, project_len, "%s", d.project_name);
        }
        off += sizeof(s) + s.data_len;
        if (off > p->size) return ESP_ERR_INVALID_SIZE;
    }
    off = (off | 15) + 1 + 32;          /* checksum block, then the hash */
    if (off > p->size) return ESP_ERR_INVALID_SIZE;

    /* the appended SHA-256 covers everything before it */
    crypto_hash_sha256_state st;
    crypto_hash_sha256_init(&st);
    uint8_t buf[512];
    for (size_t pos = 0; pos < off - 32; pos += sizeof(buf)) {
        size_t n = off - 32 - pos < sizeof(buf) ? off - 32 - pos : sizeof(buf);
        err = esp_partition_read(p, pos, buf, n);
        if (err != ESP_OK) return err;
        crypto_hash_sha256_update(&st, buf, n);
    }
    uint8_t want[32], got[32];
    crypto_hash_sha256_final(&st, got);
    err = esp_partition_read(p, off - 32, want, sizeof(want));
    if (err != ESP_OK) return err;
    if (memcmp(want, got, sizeof(got)) != 0) {
        ESP_LOGE(TAG, "image in %s: SHA-256 does not match", p->label);
        return ESP_ERR_INVALID_CRC;
    }
    *size = off;
    return ESP_OK;
}

static esp_err_t send_image(const esp_partition_t *p, size_t size)
{
    static uint8_t chunk[CHUNK];
    esp_err_t err = eh_host_cp_ota_begin();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "OTA begin: %s", esp_err_to_name(err));
        return err;
    }
    for (size_t off = 0; off < size; off += CHUNK) {
        size_t n = size - off < CHUNK ? size - off : CHUNK;
        err = esp_partition_read(p, off, chunk, n);
        if (err == ESP_OK) err = eh_host_cp_ota_write(chunk, n);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "OTA write at %u of %u: %s", (unsigned)off, (unsigned)size, esp_err_to_name(err));
            eh_host_cp_ota_end();
            return err;
        }
        if (off == 0) ESP_LOGI(TAG, "chunks of %u bytes", (unsigned)CHUNK);
        if ((off / CHUNK) % 200 == 0)
            ESP_LOGI(TAG, "OTA %u of %u KB", (unsigned)(off / 1024), (unsigned)(size / 1024));
    }
    err = eh_host_cp_ota_end();
    if (err != ESP_OK) ESP_LOGE(TAG, "OTA end: %s", esp_err_to_name(err));
    return err;
}

/* Count this attempt; false if MAX_ATTEMPTS for this host version are used up. */
static bool take_attempt(nvs_handle_t nv)
{
    uint32_t ver = 0;
    uint8_t tries = 0;
    nvs_get_u32(nv, NVS_KEY_VER, &ver);
    nvs_get_u8(nv, NVS_KEY_TRIES, &tries);
    if (ver != HOST_VER) tries = 0;
    if (tries >= MAX_ATTEMPTS) return false;
    nvs_set_u32(nv, NVS_KEY_VER, HOST_VER);
    nvs_set_u8(nv, NVS_KEY_TRIES, tries + 1);
    nvs_commit(nv);
    ESP_LOGI(TAG, "attempt %d of %d", tries + 1, MAX_ATTEMPTS);
    return true;
}

void p4_c6_update_check(void)
{
    /* a C6 that reports no version runs firmware older than 2.6 */
    uint32_t ma = 0, mi = 0, pa = 0;
    (void)p4_wifi_cp_version(&ma, &mi, &pa);
    uint32_t cp_ver = ma << 16 | mi << 8 | pa;

    nvs_handle_t nv;
    if (nvs_open(NVS_NS, NVS_READWRITE, &nv) != ESP_OK) {
        ESP_LOGE(TAG, "NVS namespace %s not available: no C6 update", NVS_NS);
        return;
    }
    if (cp_ver == HOST_VER) {
        uint8_t tries = 0;
        if (nvs_get_u8(nv, NVS_KEY_TRIES, &tries) == ESP_OK) {
            ESP_LOGI(TAG, "ESP32-C6 is at the host's version %" PRIu32 ".%" PRIu32 ".%" PRIu32
                     " (after %d update attempt(s))", ma, mi, pa, tries);
            nvs_erase_key(nv, NVS_KEY_TRIES);
            nvs_erase_key(nv, NVS_KEY_VER);
            nvs_commit(nv);
        }
        nvs_close(nv);
        return;
    }

    ESP_LOGW(TAG, "ESP32-C6 runs esp_hosted %" PRIu32 ".%" PRIu32 ".%" PRIu32 ", host %d.%d.%d: update",
             ma, mi, pa, ESP_HOSTED_VERSION_MAJOR_1, ESP_HOSTED_VERSION_MINOR_1, ESP_HOSTED_VERSION_PATCH_1);
    const esp_partition_t *p = esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                                        ESP_PARTITION_SUBTYPE_ANY, C6_PARTITION);
    size_t size = 0;
    char project[32] = "";
    if (!p) {
        ESP_LOGE(TAG, "no partition %s: the C6 keeps its firmware", C6_PARTITION);
    } else if (check_image(p, &size, project, sizeof(project)) != ESP_OK) {
        ESP_LOGE(TAG, "no usable image in %s: the C6 keeps its firmware", C6_PARTITION);
    } else if (!take_attempt(nv)) {
        ESP_LOGE(TAG, "%d update attempts failed for this version: the C6 keeps its firmware",
                 MAX_ATTEMPTS);
    } else {
        nvs_close(nv);
        ESP_LOGI(TAG, "image '%s', %u bytes, SHA-256 OK: sending", project, (unsigned)size);
        int64_t t0 = esp_timer_get_time();
        esp_err_t err = send_image(p, size);
        int64_t ms = (esp_timer_get_time() - t0) / 1000;
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "update failed after %lld ms: the C6 keeps its firmware", ms);
            return;
        }
        ESP_LOGI(TAG, "image sent in %lld ms", ms);
        if (ma > 2 || (ma == 2 && mi > 5)) {
            err = eh_host_cp_ota_activate();
            ESP_LOGI(TAG, "activate: %s", esp_err_to_name(err));
        } else {
            ESP_LOGI(TAG, "firmware %" PRIu32 ".%" PRIu32 " has no activate call: the C6 boots the image on its own",
                     ma, mi);
        }
        ESP_LOGW(TAG, "restarting the P4 to start again with the updated C6");
        eh_host_deinit();
        vTaskDelay(pdMS_TO_TICKS(2000));    /* longer than the C6's activate restart and boot */
        esp_restart();
    }
    nvs_close(nv);
}
