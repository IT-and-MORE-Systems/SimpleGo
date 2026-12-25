/**
 * SimpleGo - smp_storage.c
 * Persistent Storage Module Implementation
 * v0.2.0-beta
 *
 * Two-Step Init Architecture:
 *   Step 1: smp_storage_init()    -> NVS only (before display, no SPI)
 *   Step 2: smp_storage_init_sd() -> SD card on existing SPI bus (after display)
 *
 * On a board whose display shares the SPI bus, the device sets the bus up
 * and gives the SD card its own CS pin. Never spi_bus_initialize() here.
 *
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "smp_storage.h"
#include "smp_ratchet.h"

#include "sg_crypto.h"

#include <string.h>
#include <stdio.h>
#include <sys/stat.h>
#include <errno.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "esp_memory_utils.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sg_entropy.h"    // random bytes from the fail-closed entropy pool
#include "nvs_flash.h"
#include "nvs.h"
#include "core_platform.h"         // SD card of the device
#include "sg_profile.h"
#include "sg_profile_keys.h"      // sealed records of the open profile
#include "sodium.h"

static const char *TAG = "SMP_STOR";

// ============== Internal State ==============

static struct {
    nvs_handle_t nvs_handle;        /* namespace "simplego": device keys, plaintext of old firmware */
    nvs_handle_t rec_handle;        /* namespace "sg_rec": the profiles' sealed records */
    bool nvs_ready;
    bool sd_mounted;
} storage = {0};

/* Phone 15: device settings stay plain in "simplego"; every other key is a
 * record of the open profile (docs/security/profiles-and-keys.md, 7). */
bool smp_storage_is_device_key(const char *key)
{
    static const char *const dev[] = { "tr_mode", "tz_offset", "dev_s", "ks", "pin_n", "test_rt", "test_wbs" };
    for (size_t i = 0; i < sizeof(dev) / sizeof(dev[0]); i++) {
        if (strcmp(key, dev[i]) == 0) return true;
    }
    return false;
}

// ============== Helper: Create directory recursively ==============

static esp_err_t mkdir_p(const char *path) {
    char tmp[128];
    char *p = NULL;
    size_t len;

    snprintf(tmp, sizeof(tmp), "%s", path);
    len = strlen(tmp);
    if (len > 0 && tmp[len - 1] == '/') {
        tmp[len - 1] = 0;
    }

    for (p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = 0;
            mkdir(tmp, 0755);
            *p = '/';
        }
    }
    int ret = mkdir(tmp, 0755);
    if (ret != 0 && errno != EEXIST) {
        return ESP_FAIL;
    }
    return ESP_OK;
}

// ============== NVS Init (call BEFORE display) ==============

esp_err_t smp_storage_init(void) {
    esp_err_t ret;
    if (storage.nvs_ready) return ESP_OK;

    ESP_LOGI(TAG, "");
    ESP_LOGI(TAG, "=== SimpleGo Storage Init (NVS) ===");

    ret = nvs_open(SMP_STORAGE_NVS_NAMESPACE, NVS_READWRITE, &storage.nvs_handle);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "NVS open failed: %s", esp_err_to_name(ret));
        return ret;
    }
    ret = nvs_open(SG_PROFILE_REC_NS, NVS_READWRITE, &storage.rec_handle);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "NVS open (records) failed: %s", esp_err_to_name(ret));
        nvs_close(storage.nvs_handle);
        return ret;
    }
    storage.nvs_ready = true;
    ESP_LOGI(TAG, "NVS namespace '%s' opened - ready for Write-Before-Send", SMP_STORAGE_NVS_NAMESPACE);
    ESP_LOGI(TAG, "");

    return ESP_OK;
}

// ============== SD Card Init (call AFTER display) ==============

esp_err_t smp_storage_init_sd(void) {
    ESP_LOGI(TAG, "");
    ESP_LOGI(TAG, "=== SimpleGo Storage Init (SD Card) ===");

    if (storage.sd_mounted) {
        ESP_LOGW(TAG, "SD already mounted");
        return ESP_OK;
    }

    /* The device mounts the card (sg_platform.h); it may share
     * the display's SPI bus. */
    if (sg_platform_sd_mount() != 0) {
        ESP_LOGW(TAG, "  (This is OK - message history will use NVS fallback)");
        storage.sd_mounted = false;
    } else {
        storage.sd_mounted = true;
        ESP_LOGI(TAG, "SD card mounted at %s", SMP_STORAGE_SD_MOUNT_POINT);
        mkdir_p(SMP_STORAGE_SD_MSG_DIR);
        ESP_LOGI(TAG, "SD directories created");
    }

    ESP_LOGI(TAG, "Storage complete: NVS=%s, SD=%s",
             storage.nvs_ready ? "OK" : "FAIL",
             storage.sd_mounted ? "OK" : "N/A");
    ESP_LOGI(TAG, "");

    return ESP_OK;
}

void smp_storage_deinit(void) {
    if (storage.nvs_ready) {
        nvs_close(storage.nvs_handle);
        nvs_close(storage.rec_handle);
        storage.nvs_ready = false;
        ESP_LOGI(TAG, "NVS closed");
    }

    if (storage.sd_mounted) {
        sg_platform_sd_unmount();
        storage.sd_mounted = false;
        ESP_LOGI(TAG, "SD card unmounted");
    }
}

void smp_storage_release(void) {
    if (storage.nvs_ready) {
        nvs_close(storage.nvs_handle);
        nvs_close(storage.rec_handle);
        storage.nvs_ready = false;
    }
}

bool smp_storage_sd_available(void) {
    return storage.sd_mounted;
}

// ============== NVS Backend ==============
//
// Phone 15: a key that is not a device key is a record of the open
// profile: stored in "sg_rec" under a keyed name, sealed (nonce, XChaCha20-
// Poly1305 with the stored name as associated data). The functions keep
// their behaviour (ESP_ERR_NVS_NOT_FOUND, ESP_ERR_INVALID_SIZE for a
// buffer smaller than the record); without an open profile a record
// operation returns ESP_ERR_INVALID_STATE.

typedef struct {
    nvs_handle_t h;
    char name[16];
    bool sealed;
} rec_ref_t;

/* Phone 19t: an NVS read or write runs the flash with the cache off; a task
 * whose stack is in PSRAM must not do that (ESP-IDF asserts in
 * spi_flash_disable_interrupts_caches_and_other_cpu). The core's network
 * and PQ tasks and the device's file tasks have their stacks in PSRAM: from
 * them, an NVS operation runs on a short-lived task with an internal stack
 * while the caller waits. From any other task it runs as before. */
#define NVS_JOB_STACK 6144

typedef struct {
    esp_err_t (*fn)(void *);
    void *arg;
    esp_err_t rc;
    SemaphoreHandle_t done;
} nvs_job_t;

static void nvs_job_task(void *a)
{
    nvs_job_t *j = a;
    j->rc = j->fn(j->arg);
    xSemaphoreGive(j->done);
    vTaskDelete(NULL);
}

static esp_err_t on_internal_stack(esp_err_t (*fn)(void *), void *arg)
{
    /* where this task's stack is: the address of a local */
    volatile int probe = 0;
    if (!esp_ptr_external_ram((const void *)&probe)) return fn(arg);
    nvs_job_t j = { .fn = fn, .arg = arg, .rc = ESP_FAIL, .done = xSemaphoreCreateBinary() };
    if (!j.done) return ESP_ERR_NO_MEM;
    if (xTaskCreate(nvs_job_task, "sg_nvs", NVS_JOB_STACK, &j, uxTaskPriorityGet(NULL), NULL) != pdPASS) {
        vSemaphoreDelete(j.done);
        ESP_LOGE(TAG, "no task for an NVS operation from a PSRAM stack");
        return ESP_ERR_NO_MEM;
    }
    xSemaphoreTake(j.done, portMAX_DELAY);
    vSemaphoreDelete(j.done);
    return j.rc;
}

static esp_err_t rec_ref(const char *key, rec_ref_t *r)
{
    if (!storage.nvs_ready) {
        ESP_LOGE(TAG, "NVS not initialized");
        return ESP_ERR_INVALID_STATE;
    }
    if (smp_storage_is_device_key(key)) {
        r->h = storage.nvs_handle;
        snprintf(r->name, sizeof(r->name), "%s", key);
        r->sealed = false;
        return ESP_OK;
    }
    if (!sg_profile_rec_name(key, r->name)) return ESP_ERR_INVALID_STATE;
    r->h = storage.rec_handle;
    r->sealed = true;
    return ESP_OK;
}

/* Phone 27: a record of a few KB (a waiting long text) is buffered in
 * PSRAM, not in the internal heap; free() takes either */
static void *buf_alloc(size_t n)
{
    void *p = n > 2048 ? heap_caps_malloc(n, MALLOC_CAP_SPIRAM) : NULL;
    return p ? p : malloc(n);
}

static esp_err_t blob_write(const rec_ref_t *r, const void *data, size_t len, uint8_t **stored, size_t *stored_len)
{
    const void *v = data;
    size_t n = len;
    uint8_t *buf = NULL;
    if (r->sealed) {
        n = len + SG_SEAL_OVERHEAD;
        buf = buf_alloc(n);
        if (!buf) return ESP_ERR_NO_MEM;
        if (sg_profile_rec_seal(r->name, data, len, buf) != 0) {
            free(buf);
            return ESP_ERR_INVALID_STATE;
        }
        v = buf;
    }
    esp_err_t ret = nvs_set_blob(r->h, r->name, v, n);
    if (ret == ESP_OK) ret = nvs_commit(r->h);
    if (stored && ret == ESP_OK) {
        *stored = buf ? buf : buf_alloc(n);
        if (!buf && *stored) memcpy(*stored, data, n);
        *stored_len = n;
        buf = NULL;
    }
    if (buf) {
        sodium_memzero(buf, n);
        free(buf);
    }
    return ret;
}

static esp_err_t save_blob_here(const char *key, const void *data, size_t len) {
    if (!key || !data || len == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (len > SMP_STORAGE_MAX_BLOB_SIZE) {
        ESP_LOGE(TAG, "Blob too large: %zu > %d", len, SMP_STORAGE_MAX_BLOB_SIZE);
        return ESP_ERR_INVALID_SIZE;
    }
    rec_ref_t r;
    esp_err_t ret = rec_ref(key, &r);
    if (ret != ESP_OK) return ret;
    ret = blob_write(&r, data, len, NULL, NULL);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "nvs_set_blob('%s') failed: %s", key, esp_err_to_name(ret));
        return ret;
    }
    ESP_LOGD(TAG, "NVS save: '%s' (%zu bytes)", key, len);
    return ESP_OK;
}

static esp_err_t load_blob_here(const char *key, void *buf, size_t buf_len, size_t *out_len) {
    if (!key || !buf || buf_len == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    rec_ref_t r;
    esp_err_t ret = rec_ref(key, &r);
    if (ret != ESP_OK) return ret;

    size_t required_size = 0;
    ret = nvs_get_blob(r.h, r.name, NULL, &required_size);
    if (ret != ESP_OK) {
        return ret;
    }
    if (!r.sealed) {
        if (required_size > buf_len) {
            ESP_LOGE(TAG, "Buffer too small for '%s': need %zu, have %zu", key, required_size, buf_len);
            return ESP_ERR_INVALID_SIZE;
        }
        ret = nvs_get_blob(r.h, r.name, buf, &required_size);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "nvs_get_blob('%s') failed: %s", key, esp_err_to_name(ret));
            return ret;
        }
        if (out_len) *out_len = required_size;
        return ESP_OK;
    }

    if (required_size < SG_SEAL_OVERHEAD) return ESP_ERR_INVALID_SIZE;
    size_t pt_len = required_size - SG_SEAL_OVERHEAD;
    if (pt_len > buf_len) {
        ESP_LOGE(TAG, "Buffer too small for '%s': need %zu, have %zu", key, pt_len, buf_len);
        return ESP_ERR_INVALID_SIZE;
    }
    uint8_t *raw = buf_alloc(required_size);
    if (!raw) return ESP_ERR_NO_MEM;
    ret = nvs_get_blob(r.h, r.name, raw, &required_size);
    if (ret == ESP_OK && sg_profile_rec_open(r.name, raw, required_size, buf) != 0) {
        ESP_LOGE(TAG, "record '%s' does not open", key);
        ret = ESP_ERR_INVALID_CRC;
    }
    free(raw);
    if (ret != ESP_OK) return ret;
    if (out_len) *out_len = pt_len;
    ESP_LOGD(TAG, "NVS load: '%s' (%zu bytes)", key, pt_len);
    return ESP_OK;
}

static esp_err_t delete_here(const char *key) {
    if (!key) return ESP_ERR_INVALID_ARG;
    rec_ref_t r;
    esp_err_t ret = rec_ref(key, &r);
    if (ret != ESP_OK) return ret;

    ret = nvs_erase_key(r.h, r.name);
    if (ret != ESP_OK && ret != ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGE(TAG, "nvs_erase_key('%s') failed: %s", key, esp_err_to_name(ret));
        return ret;
    }

    nvs_commit(r.h);
    ESP_LOGD(TAG, "NVS delete: '%s' %s", key,
             ret == ESP_ERR_NVS_NOT_FOUND ? "(not found)" : "OK");
    return ret;
}

static bool exists_here(const char *key) {
    if (!key) return false;
    rec_ref_t r;
    if (rec_ref(key, &r) != ESP_OK) return false;
    size_t required_size = 0;
    esp_err_t ret = nvs_get_blob(r.h, r.name, NULL, &required_size);
    return (ret == ESP_OK && required_size > 0);
}

// ============== Write-Before-Send (Evgeny's Pattern) ==============

static esp_err_t save_blob_sync_here(const char *key, const void *data, size_t len) {
    if (!key || !data || len == 0) return ESP_ERR_INVALID_ARG;
    if (len > SMP_STORAGE_MAX_BLOB_SIZE) return ESP_ERR_INVALID_SIZE;
    rec_ref_t r;
    esp_err_t ret = rec_ref(key, &r);
    if (ret != ESP_OK) return ret;

    int64_t t_start = esp_timer_get_time();

    uint8_t *stored = NULL;
    size_t n = 0;
    ret = blob_write(&r, data, len, &stored, &n);
    if (ret != ESP_OK || !stored) {
        ESP_LOGE(TAG, "SYNC write '%s' failed: %s", key, esp_err_to_name(ret));
        free(stored);
        return ret != ESP_OK ? ret : ESP_ERR_NO_MEM;
    }

    /* read back what was written (sealed bytes for a record) */
    uint8_t *verify_buf = buf_alloc(n);
    if (!verify_buf) {
        ESP_LOGE(TAG, "SYNC verify malloc failed (%zu bytes)", n);
        sodium_memzero(stored, n);
        free(stored);
        return ESP_ERR_NO_MEM;
    }
    size_t verify_len = n;
    ret = nvs_get_blob(r.h, r.name, verify_buf, &verify_len);
    bool same = ret == ESP_OK && verify_len == n && memcmp(stored, verify_buf, n) == 0;
    sodium_memzero(stored, n);
    sodium_memzero(verify_buf, n);
    free(stored);
    free(verify_buf);
    if (!same) {
        ESP_LOGE(TAG, "SYNC verify FAILED for '%s'! Data corruption!", key);
        return ESP_ERR_INVALID_RESPONSE;
    }

    int64_t elapsed_us = esp_timer_get_time() - t_start;
    ESP_LOGI(TAG, "SYNC save: '%s' verified in %lld us", key, elapsed_us);
    return ESP_OK;
}

// ============== Raw access for sg_profile.c ==============

static esp_err_t rec_raw_set_here(const char *stored, const void *v, size_t len)
{
    if (!storage.nvs_ready) return ESP_ERR_INVALID_STATE;
    esp_err_t ret = nvs_set_blob(storage.rec_handle, stored, v, len);
    if (ret == ESP_OK) ret = nvs_commit(storage.rec_handle);
    return ret;
}

static esp_err_t raw_get(nvs_handle_t h, const char *name, uint8_t **out, size_t *len)
{
    size_t n = 0;
    *out = NULL;
    esp_err_t ret = nvs_get_blob(h, name, NULL, &n);
    if (ret != ESP_OK) return ret;
    uint8_t *b = malloc(n ? n : 1);
    if (!b) return ESP_ERR_NO_MEM;
    ret = nvs_get_blob(h, name, b, &n);
    if (ret != ESP_OK) {
        free(b);
        return ret;
    }
    *out = b;
    *len = n;
    return ESP_OK;
}

static esp_err_t rec_raw_get_here(const char *stored, uint8_t **out, size_t *len)
{
    if (!storage.nvs_ready) return ESP_ERR_INVALID_STATE;
    return raw_get(storage.rec_handle, stored, out, len);
}

static esp_err_t rec_raw_erase_here(const char *stored)
{
    if (!storage.nvs_ready) return ESP_ERR_INVALID_STATE;
    esp_err_t ret = nvs_erase_key(storage.rec_handle, stored);
    nvs_commit(storage.rec_handle);
    return ret;
}

/* Names of the blobs in a namespace; plain_only: not the device keys */
static int list_ns(const char *ns, bool plain_only, char (**names)[16])
{
    *names = NULL;
    int n = 0, cap = 0;
    nvs_iterator_t it = NULL;
    esp_err_t ret = nvs_entry_find(NVS_DEFAULT_PART_NAME, ns, NVS_TYPE_BLOB, &it);
    while (ret == ESP_OK) {
        nvs_entry_info_t info;
        nvs_entry_info(it, &info);
        if (!plain_only || !smp_storage_is_device_key(info.key)) {
            if (n == cap) {
                cap = cap ? cap * 2 : 64;
                char (*nn)[16] = realloc(*names, (size_t)cap * 16);
                if (!nn) break;
                *names = nn;
            }
            snprintf((*names)[n++], 16, "%s", info.key);
        }
        ret = nvs_entry_next(&it);
    }
    nvs_release_iterator(it);
    return n;
}

int smp_storage_rec_list(char (**names)[16])
{
    return list_ns(SG_PROFILE_REC_NS, false, names);
}

int smp_storage_plain_list(char (**names)[16])
{
    return list_ns(SMP_STORAGE_NVS_NAMESPACE, true, names);
}

static esp_err_t plain_get_here(const char *key, uint8_t **out, size_t *len)
{
    if (!storage.nvs_ready) return ESP_ERR_INVALID_STATE;
    return raw_get(storage.nvs_handle, key, out, len);
}

static esp_err_t plain_erase_here(const char *key)
{
    if (!storage.nvs_ready) return ESP_ERR_INVALID_STATE;
    esp_err_t ret = nvs_erase_key(storage.nvs_handle, key);
    nvs_commit(storage.nvs_handle);
    return ret;
}

/* ---- the public NVS functions: each runs on an internal stack ---- */

typedef struct {
    const char *key;
    const void *data;
    void *buf;
    size_t len;
    size_t *out_len;
    uint8_t **out;
    bool flag;
} nvs_args_t;

static esp_err_t j_save(void *a) { nvs_args_t *x = a; return save_blob_here(x->key, x->data, x->len); }
static esp_err_t j_load(void *a) { nvs_args_t *x = a; return load_blob_here(x->key, x->buf, x->len, x->out_len); }
static esp_err_t j_delete(void *a) { nvs_args_t *x = a; return delete_here(x->key); }
static esp_err_t j_exists(void *a) { nvs_args_t *x = a; x->flag = exists_here(x->key); return ESP_OK; }
static esp_err_t j_sync(void *a) { nvs_args_t *x = a; return save_blob_sync_here(x->key, x->data, x->len); }
static esp_err_t j_raw_set(void *a) { nvs_args_t *x = a; return rec_raw_set_here(x->key, x->data, x->len); }
static esp_err_t j_raw_get(void *a) { nvs_args_t *x = a; return rec_raw_get_here(x->key, x->out, x->out_len); }
static esp_err_t j_raw_erase(void *a) { nvs_args_t *x = a; return rec_raw_erase_here(x->key); }
static esp_err_t j_plain_get(void *a) { nvs_args_t *x = a; return plain_get_here(x->key, x->out, x->out_len); }
static esp_err_t j_plain_erase(void *a) { nvs_args_t *x = a; return plain_erase_here(x->key); }

esp_err_t smp_storage_save_blob(const char *key, const void *data, size_t len)
{
    nvs_args_t a = { .key = key, .data = data, .len = len };
    return on_internal_stack(j_save, &a);
}

esp_err_t smp_storage_load_blob(const char *key, void *buf, size_t buf_len, size_t *out_len)
{
    nvs_args_t a = { .key = key, .buf = buf, .len = buf_len, .out_len = out_len };
    return on_internal_stack(j_load, &a);
}

esp_err_t smp_storage_delete(const char *key)
{
    nvs_args_t a = { .key = key };
    return on_internal_stack(j_delete, &a);
}

bool smp_storage_exists(const char *key)
{
    nvs_args_t a = { .key = key };
    return on_internal_stack(j_exists, &a) == ESP_OK && a.flag;
}

esp_err_t smp_storage_save_blob_sync(const char *key, const void *data, size_t len)
{
    nvs_args_t a = { .key = key, .data = data, .len = len };
    return on_internal_stack(j_sync, &a);
}

esp_err_t smp_storage_rec_raw_set(const char *stored, const void *v, size_t len)
{
    nvs_args_t a = { .key = stored, .data = v, .len = len };
    return on_internal_stack(j_raw_set, &a);
}

esp_err_t smp_storage_rec_raw_get(const char *stored, uint8_t **out, size_t *len)
{
    nvs_args_t a = { .key = stored, .out = out, .out_len = len };
    return on_internal_stack(j_raw_get, &a);
}

esp_err_t smp_storage_rec_raw_erase(const char *stored)
{
    nvs_args_t a = { .key = stored };
    return on_internal_stack(j_raw_erase, &a);
}

esp_err_t smp_storage_plain_get(const char *key, uint8_t **out, size_t *len)
{
    nvs_args_t a = { .key = key, .out = out, .out_len = len };
    return on_internal_stack(j_plain_get, &a);
}

esp_err_t smp_storage_plain_erase(const char *key)
{
    nvs_args_t a = { .key = key };
    return on_internal_stack(j_plain_erase, &a);
}

// ============== SD Card Backend ==============

esp_err_t smp_storage_sd_write(const char *path, const void *data, size_t len) {
    if (!storage.sd_mounted) {
        ESP_LOGW(TAG, "SD write skipped - no SD card");
        return ESP_ERR_NOT_FOUND;
    }
    if (!path || !data || len == 0) return ESP_ERR_INVALID_ARG;

    char dir[128];
    strncpy(dir, path, sizeof(dir) - 1);
    dir[sizeof(dir) - 1] = '\0';
    char *last_slash = strrchr(dir, '/');
    if (last_slash) {
        *last_slash = '\0';
        mkdir_p(dir);
    }

    FILE *f = fopen(path, "wb");
    if (!f) {
        ESP_LOGE(TAG, "SD fopen failed: %s (errno=%d)", path, errno);
        return ESP_FAIL;
    }

    size_t written = fwrite(data, 1, len, f);
    fclose(f);

    if (written != len) {
        ESP_LOGE(TAG, "SD write incomplete: %zu/%zu bytes for %s", written, len, path);
        return ESP_FAIL;
    }

    ESP_LOGD(TAG, "SD write: %s (%zu bytes)", path, len);
    return ESP_OK;
}

esp_err_t smp_storage_sd_read(const char *path, void *buf, size_t buf_len, size_t *out_len) {
    if (!storage.sd_mounted) return ESP_ERR_NOT_FOUND;
    if (!path || !buf || buf_len == 0) return ESP_ERR_INVALID_ARG;

    FILE *f = fopen(path, "rb");
    if (!f) {
        return ESP_ERR_NOT_FOUND;
    }

    size_t bytes_read = fread(buf, 1, buf_len, f);
    fclose(f);

    if (out_len) {
        *out_len = bytes_read;
    }

    ESP_LOGD(TAG, "SD read: %s (%zu bytes)", path, bytes_read);
    return ESP_OK;
}

esp_err_t smp_storage_sd_delete(const char *path) {
    if (!storage.sd_mounted) return ESP_ERR_NOT_FOUND;
    if (!path) return ESP_ERR_INVALID_ARG;

    if (remove(path) != 0) {
        if (errno == ENOENT) return ESP_ERR_NOT_FOUND;
        ESP_LOGE(TAG, "SD delete failed: %s (errno=%d)", path, errno);
        return ESP_FAIL;
    }

    ESP_LOGD(TAG, "SD delete: %s", path);
    return ESP_OK;
}

bool smp_storage_sd_file_exists(const char *path) {
    if (!storage.sd_mounted || !path) return false;

    struct stat st;
    return (stat(path, &st) == 0);
}

// ============== Display Name (Session 43) ==============

#define DISPLAY_NAME_NVS_KEY    "user_name"
#define DISPLAY_NAME_MAX_LEN    31
#define DISPLAY_NAME_DEFAULT    "SimpleGo"

void storage_get_display_name(char *buf, size_t buf_size)
{
    if (!buf || buf_size == 0) return;
    buf[0] = '\0';

    if (!storage.nvs_ready) {
        snprintf(buf, buf_size, "%s", DISPLAY_NAME_DEFAULT);
        return;
    }

    size_t out_len = 0;
    esp_err_t ret = smp_storage_load_blob(DISPLAY_NAME_NVS_KEY, buf, buf_size - 1, &out_len);
    if (ret != ESP_OK || out_len == 0) {
        snprintf(buf, buf_size, "%s", DISPLAY_NAME_DEFAULT);
        return;
    }
    buf[out_len] = '\0';
}

esp_err_t storage_set_display_name(const char *name)
{
    if (!name) return ESP_ERR_INVALID_ARG;

    size_t len = strlen(name);
    if (len == 0 || len > DISPLAY_NAME_MAX_LEN) {
        ESP_LOGW(TAG, "Display name invalid length: %zu (max %d)", len, DISPLAY_NAME_MAX_LEN);
        return ESP_ERR_INVALID_ARG;
    }

    /* JSON safety: reject quotes and backslashes */
    for (size_t i = 0; i < len; i++) {
        if (name[i] == '"' || name[i] == '\\') {
            ESP_LOGW(TAG, "Display name contains forbidden char at pos %zu", i);
            return ESP_ERR_INVALID_ARG;
        }
    }

    return smp_storage_save_blob(DISPLAY_NAME_NVS_KEY, name, len);
}

bool storage_has_display_name(void)
{
    return smp_storage_exists(DISPLAY_NAME_NVS_KEY);
}

// ============== Timezone Offset (Session 48) ==============

#define TZ_OFFSET_NVS_KEY  "tz_offset"

int8_t g_tz_offset_hours = 0;

void storage_load_tz_offset(void)
{
    int8_t val = 0;
    size_t out_len = 0;
    esp_err_t ret = smp_storage_load_blob(TZ_OFFSET_NVS_KEY, &val, sizeof(val), &out_len);
    if (ret == ESP_OK && out_len == sizeof(val) && val >= -12 && val <= 14) {
        g_tz_offset_hours = val;
    } else {
        g_tz_offset_hours = 0;
    }
    ESP_LOGI(TAG, "Timezone offset: UTC%+d", g_tz_offset_hours);
}

void storage_set_tz_offset(int8_t offset)
{
    if (offset < -12) offset = -12;
    if (offset > 14) offset = 14;
    g_tz_offset_hours = offset;
    smp_storage_save_blob(TZ_OFFSET_NVS_KEY, &offset, sizeof(offset));
    ESP_LOGI(TAG, "Timezone offset saved: UTC%+d", offset);
}

// ============== Diagnostics ==============

void smp_storage_print_info(void) {
    ESP_LOGI(TAG, "");
    ESP_LOGI(TAG, "+==========================================+");
    ESP_LOGI(TAG, "|     SimpleGo Storage Diagnostics         |");
    ESP_LOGI(TAG, "+==========================================+");
    ESP_LOGI(TAG, "");

    ESP_LOGI(TAG, "--- NVS ---");
    ESP_LOGI(TAG, "  Namespace: '%s'", SMP_STORAGE_NVS_NAMESPACE);
    ESP_LOGI(TAG, "  Ready: %s", storage.nvs_ready ? "YES" : "NO");

    if (storage.nvs_ready) {
        nvs_stats_t nvs_stats;
        if (nvs_get_stats(NULL, &nvs_stats) == ESP_OK) {
            ESP_LOGI(TAG, "  Entries: used=%zu, free=%zu, total=%zu, ns_count=%zu",
                     nvs_stats.used_entries, nvs_stats.free_entries,
                     nvs_stats.total_entries, nvs_stats.namespace_count);
        }
    }

    ESP_LOGI(TAG, "");
    ESP_LOGI(TAG, "--- SD Card ---");
    ESP_LOGI(TAG, "  Mounted: %s", storage.sd_mounted ? "YES" : "NO");

    ESP_LOGI(TAG, "");
    ESP_LOGI(TAG, "--- Struct Sizes ---");
    ESP_LOGI(TAG, "  ratchet_state_t:   %4zu bytes", sizeof(ratchet_state_t));
    ESP_LOGI(TAG, "  Skipped Key Entry: %4zu bytes (est: 32+4+32 = 68)",
             (size_t)68);

    size_t ratchet_size = sizeof(ratchet_state_t);
    size_t queue_cred_est = 300;
    size_t per_contact = ratchet_size + queue_cred_est + (50 * 68);
    ESP_LOGI(TAG, "");
    ESP_LOGI(TAG, "--- Capacity Estimates ---");
    ESP_LOGI(TAG, "  Per contact: ~%zu bytes", per_contact);
    ESP_LOGI(TAG, "    Ratchet State: %zu", ratchet_size);
    ESP_LOGI(TAG, "    Queue Creds:   ~%zu (est)", queue_cred_est);
    ESP_LOGI(TAG, "    Skipped Keys:  ~%zu (50 avg x 68B)", (size_t)(50 * 68));
    ESP_LOGI(TAG, "  128KB NVS fits:  ~%zu contacts", (128 * 1024) / per_contact);
    ESP_LOGI(TAG, "");
}

// ============== Self-Test ==============

esp_err_t smp_storage_self_test(void) {
    ESP_LOGI(TAG, "");
    ESP_LOGI(TAG, "+==========================================+");
    ESP_LOGI(TAG, "|     SimpleGo Storage Self-Test           |");
    ESP_LOGI(TAG, "+==========================================+");
    ESP_LOGI(TAG, "");

    esp_err_t result = ESP_OK;
    const size_t TEST_SIZE = 256;
    uint8_t test_data[256];
    uint8_t read_buf[256];
    size_t read_len = 0;

    if (sg_entropy_fill(test_data, TEST_SIZE) != SG_ENTROPY_OK) {
        ESP_LOGE(TAG, "  FAIL: no random bytes, self-test aborted");
        return ESP_FAIL;
    }

    // ==========================================
    // Test A: NVS Basic Roundtrip
    // ==========================================
    ESP_LOGI(TAG, "--- Test A: NVS Basic Roundtrip ---");
    {
        const char *test_key = "test_rt";

        esp_err_t ret = smp_storage_save_blob(test_key, test_data, TEST_SIZE);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "  FAIL: save_blob returned %s", esp_err_to_name(ret));
            result = ESP_FAIL;
            goto test_b;
        }

        if (!smp_storage_exists(test_key)) {
            ESP_LOGE(TAG, "  FAIL: exists() returned false after save");
            result = ESP_FAIL;
            goto test_b;
        }

        sg_memzero(read_buf, TEST_SIZE);
        ret = smp_storage_load_blob(test_key, read_buf, TEST_SIZE, &read_len);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "  FAIL: load_blob returned %s", esp_err_to_name(ret));
            result = ESP_FAIL;
            goto test_b;
        }

        if (read_len != TEST_SIZE || memcmp(test_data, read_buf, TEST_SIZE) != 0) {
            ESP_LOGE(TAG, "  FAIL: data mismatch! wrote %zu, read %zu", TEST_SIZE, read_len);
            result = ESP_FAIL;
            goto test_b;
        }

        ret = smp_storage_delete(test_key);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "  FAIL: delete returned %s", esp_err_to_name(ret));
            result = ESP_FAIL;
            goto test_b;
        }

        if (smp_storage_exists(test_key)) {
            ESP_LOGE(TAG, "  FAIL: exists() returned true after delete");
            result = ESP_FAIL;
            goto test_b;
        }

        ESP_LOGI(TAG, "  PASSED: NVS roundtrip OK (%zu bytes)", TEST_SIZE);
    }

test_b:
    // ==========================================
    // Test B: NVS Write-Before-Send + Timing
    // ==========================================
    ESP_LOGI(TAG, "");
    ESP_LOGI(TAG, "--- Test B: Write-Before-Send (Sync) + Timing ---");
    {
        const char *test_key = "test_wbs";

        int64_t t_start = esp_timer_get_time();

        esp_err_t ret = smp_storage_save_blob_sync(test_key, test_data, TEST_SIZE);

        int64_t t_end = esp_timer_get_time();
        int64_t elapsed = t_end - t_start;

        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "  FAIL: save_blob_sync returned %s", esp_err_to_name(ret));
            result = ESP_FAIL;
            goto test_c;
        }

        sg_memzero(read_buf, TEST_SIZE);
        ret = smp_storage_load_blob(test_key, read_buf, TEST_SIZE, &read_len);
        if (ret != ESP_OK || read_len != TEST_SIZE || memcmp(test_data, read_buf, TEST_SIZE) != 0) {
            ESP_LOGE(TAG, "  FAIL: immediate read-back mismatch");
            result = ESP_FAIL;
            goto test_c;
        }

        smp_storage_delete(test_key);

        ESP_LOGI(TAG, "  PASSED: Sync write+verify in %lld us (%.1f ms)",
                 elapsed, elapsed / 1000.0);

        if (elapsed < 5000) {
            ESP_LOGI(TAG, "     Excellent: <5ms");
        } else if (elapsed < 20000) {
            ESP_LOGI(TAG, "     Good: <20ms - acceptable for Write-Before-Send");
        } else {
            ESP_LOGW(TAG, "     Slow: %lldms - may impact real-time feel", elapsed / 1000);
        }
    }

test_c:
    // ==========================================
    // Test C: SD Card (if available)
    // ==========================================
    ESP_LOGI(TAG, "");
    ESP_LOGI(TAG, "--- Test C: SD Card Roundtrip ---");
    {
        if (!storage.sd_mounted) {
            ESP_LOGW(TAG, "  SKIPPED: SD card not available");
            goto test_done;
        }

        const char *test_path = SMP_STORAGE_SD_MSG_DIR "/test_file.bin";

        esp_err_t ret = smp_storage_sd_write(test_path, test_data, TEST_SIZE);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "  FAIL: sd_write returned %s", esp_err_to_name(ret));
            result = ESP_FAIL;
            goto test_done;
        }

        if (!smp_storage_sd_file_exists(test_path)) {
            ESP_LOGE(TAG, "  FAIL: sd_file_exists returned false after write");
            result = ESP_FAIL;
            goto test_done;
        }

        sg_memzero(read_buf, TEST_SIZE);
        ret = smp_storage_sd_read(test_path, read_buf, TEST_SIZE, &read_len);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "  FAIL: sd_read returned %s", esp_err_to_name(ret));
            result = ESP_FAIL;
            goto test_done;
        }

        if (read_len != TEST_SIZE || memcmp(test_data, read_buf, TEST_SIZE) != 0) {
            ESP_LOGE(TAG, "  FAIL: SD data mismatch! wrote %zu, read %zu", TEST_SIZE, read_len);
            result = ESP_FAIL;
            goto test_done;
        }

        ret = smp_storage_sd_delete(test_path);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "  FAIL: sd_delete returned %s", esp_err_to_name(ret));
            result = ESP_FAIL;
            goto test_done;
        }

        if (smp_storage_sd_file_exists(test_path)) {
            ESP_LOGE(TAG, "  FAIL: sd_file_exists returned true after delete");
            result = ESP_FAIL;
            goto test_done;
        }

        ESP_LOGI(TAG, "  PASSED: SD roundtrip OK (%zu bytes)", TEST_SIZE);
    }

test_done:
    ESP_LOGI(TAG, "");
    ESP_LOGI(TAG, "+==========================================+");
    if (result == ESP_OK) {
        ESP_LOGI(TAG, "|  ALL STORAGE TESTS PASSED                |");
    } else {
        ESP_LOGE(TAG, "|  SOME TESTS FAILED                       |");
    }
    ESP_LOGI(TAG, "+==========================================+");
    ESP_LOGI(TAG, "");

    return result;
}
