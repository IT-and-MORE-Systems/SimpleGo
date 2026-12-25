/**
 * SimpleGo - sg_profile.c
 * Profiles, the profile master key, the key store and the calculator lock
 * (sg_profile.h, docs/security/profiles-and-keys.md).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "sg_profile.h"
#include "sg_files.h"
#include "sg_profile_keys.h"
#include "sg_pin_wait.h"
#include "nvs.h"
#include "smp_storage.h"
#include "sg_crypto.h"
#include "sg_entropy.h"
#include "core_platform.h"

#include <stddef.h>
#include <string.h>
#include <strings.h>
#include <stdio.h>
#include <dirent.h>
#include <sys/stat.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_partition.h"
#include "esp_heap_caps.h"
#include "sodium.h"
#include "esp_memory_utils.h"
#include "sg_mem.h"
#include <stdlib.h>

static const char *TAG = "SG_PROFILE";

/* ============================================================
 * Format
 * ============================================================ */

#define KS_MAGIC        "SGK1"
#define KS_VERSION      1
#define KS_ENTRIES      4
#define KS_FLAG_CALC    0x01
#define KS_FLAG_PIN     0x02            /* Phone 37: the host's PIN (never with CALC) */
#define KS_FLAGS_LOCK   (KS_FLAG_CALC | KS_FLAG_PIN)

/* Argon2id cost (docs, section 12): one pass over 9 MiB, about 0.51 s on
 * the P4 (the time grows with passes x memory; memory is what makes a
 * guess expensive on other hardware, so one pass and more memory). Fixed in
 * the key store header when it is created: a key store keeps its values */
#define KS_OPSLIMIT     1
#define KS_MEMLIMIT_KIB (SG_PROFILE_ARGON2_BYTES / 1024)

/* Argon2id without memory: the shared block is cleared and it runs again,
 * this many times in all */
#define X_ATTEMPTS      3
#define X_RECLAIM_MS    3000

#define ENT_SALT        16
#define ENT_NONCE       crypto_aead_xchacha20poly1305_ietf_NPUBBYTES   /* 24 */
#define ENT_PT          33                                             /* PMK + flags */
#define ENT_CT          (ENT_PT + crypto_aead_xchacha20poly1305_ietf_ABYTES)

#define EF_ERASE_OTHER  0x01    /* opening it destroys the other slot */
#define EF_SECONDARY    0x02    /* made as an emergency profile (docs 8.4) */

typedef struct __attribute__((packed)) {
    uint8_t salt[ENT_SALT];
    uint8_t nonce[ENT_NONCE];
    uint8_t sealed[ENT_CT];
} ks_entry_t;

typedef struct __attribute__((packed)) {
    char magic[4];
    uint8_t version;
    uint8_t flags;
    uint8_t opslimit;
    uint8_t reserved;
    uint32_t memlimit_kib;
    uint8_t common_salt[16];
    ks_entry_t e[KS_ENTRIES];
} ks_t;

/* in flash: the store, a sequence number, SHA-256 over both */
typedef struct __attribute__((packed)) {
    ks_t ks;
    uint32_t seq;
    uint8_t sha[32];
} ks_frame_t;

_Static_assert(sizeof(ks_entry_t) == 89, "key entry size");
_Static_assert(sizeof(ks_t) == 384, "key store size");

#define KS_PART_LABEL   "sg_keys"
#define KS_SECTOR       4096
#define KS_NVS_KEY      "ks"
#define DEV_SECRET_KEY  "dev_s"
#define PIN_WRONG_KEY   "pin_n"     /* wrong PINs in a row (device key, u8) */
#define EMG_REC         "emg"       /* the profile's emergency calculation */
#define CLEANUP_REC     "cln"       /* an erase whose cleanup has not ended */
#define NEW_REC         "new"       /* a profile made by an emergency calculation, not used yet */

typedef struct __attribute__((packed)) {
    uint8_t version;
    uint8_t entry;          /* the entry the emergency calculation opens */
    uint8_t erase;          /* mode: 1 erase, 0 keep closed */
    uint8_t reserved;
    uint8_t kek[32];        /* its KEK: the mode can change without it */
} emg_rec_t;

/* ============================================================
 * State
 * ============================================================ */

static ks_t s_ks;
static bool s_ks_valid;
static uint32_t s_ks_seq;
static int s_ks_sector = -1;           /* partition sector of the valid copy */
static const esp_partition_t *s_part;

static bool s_open;
static int s_entry = -1;               /* the entry the profile was opened from */
static uint8_t s_entry_flags;
static uint8_t s_pmk[32];
static uint8_t s_kname[32], s_krec[32], s_kfile[32], s_kstore[32];

static uint8_t s_dsec[32];
static bool s_dsec_ok;

static int64_t s_last_check_us;

/* wrong PINs in a row, and since when the next one waits */
static int s_pin_wrong = -1;            /* -1: not read yet */
static int64_t s_pin_wait_from;
static volatile bool s_cleanup_pending;
/* Phone 15b: a lock without a restart stops the cleanup between two
 * files or records; the next unlock starts it again (CLEANUP_REC) */
static volatile bool s_cleanup_stop;
static volatile bool s_cleanup_running;
static bool s_cleanup_started;          /* a cleanup task was created in this run */

/* ============================================================
 * Small helpers
 * ============================================================ */

static int hmac(const uint8_t key[32], const uint8_t *in, size_t len, uint8_t out[32])
{
    return crypto_auth_hmacsha256(out, in, len, key);
}

static int hkdf(const uint8_t ikm[32], const char *info, uint8_t out[32])
{
    return sg_hkdf_sha256(NULL, 0, ikm, 32, (const uint8_t *)info, strlen(info), out, 32);
}

static int rnd(void *buf, size_t len)
{
    return sg_entropy_fill(buf, len) == SG_ENTROPY_OK ? 0 : -1;
}

static void hex(const uint8_t *in, size_t n, char *out)
{
    static const char d[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) {
        out[2 * i] = d[in[i] >> 4];
        out[2 * i + 1] = d[in[i] & 15];
    }
    out[2 * n] = '\0';
}

static int slot_of(int entry) { return entry / 2; }
static int primary_of_slot(int slot) { return slot * 2; }

/* ============================================================
 * Device secret (docs, section 4)
 * ============================================================ */

static int dsec_load(void)
{
    if (s_dsec_ok) return 0;
    size_t len = 0;
    if (smp_storage_load_blob(DEV_SECRET_KEY, s_dsec, sizeof(s_dsec), &len) == ESP_OK &&
        len == sizeof(s_dsec)) {
        s_dsec_ok = true;
        return 0;
    }
    if (rnd(s_dsec, sizeof(s_dsec)) != 0) return -1;
    if (smp_storage_save_blob_sync(DEV_SECRET_KEY, s_dsec, sizeof(s_dsec)) != ESP_OK) {
        sodium_memzero(s_dsec, sizeof(s_dsec));
        return -1;
    }
    ESP_LOGI(TAG, "device secret created");
    s_dsec_ok = true;
    return 0;
}

int sg_device_secret(const uint8_t *in, size_t len, uint8_t out[32])
{
    if (dsec_load() != 0) return -1;
    return hmac(s_dsec, in, len, out);
}

/* ============================================================
 * Key store in flash
 * ============================================================ */

static void frame_sha(const ks_frame_t *f, uint8_t out[32])
{
    sg_sha256((const uint8_t *)f, offsetof(ks_frame_t, sha), out);
}

static bool frame_ok(const ks_frame_t *f)
{
    uint8_t sha[32];
    frame_sha(f, sha);
    return memcmp(f->ks.magic, KS_MAGIC, 4) == 0 && f->ks.version == KS_VERSION &&
           sodium_memcmp(sha, f->sha, 32) == 0;
}

static bool ks_read(void)
{
    ks_frame_t f;
    s_part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, KS_PART_LABEL);
    if (s_part) {
        bool any = false;
        for (int i = 0; i < 2; i++) {
            if (esp_partition_read(s_part, (size_t)i * KS_SECTOR, &f, sizeof(f)) != ESP_OK) continue;
            if (!frame_ok(&f)) continue;
            if (!any || f.seq > s_ks_seq) {
                s_ks = f.ks;
                s_ks_seq = f.seq;
                s_ks_sector = i;
                any = true;
            }
        }
        s_ks_valid = any;
        return any;
    }
    size_t len = 0;
    if (smp_storage_load_blob(KS_NVS_KEY, &f, sizeof(f), &len) == ESP_OK && len == sizeof(f) &&
        frame_ok(&f)) {
        s_ks = f.ks;
        s_ks_seq = f.seq;
        s_ks_valid = true;
        return true;
    }
    s_ks_valid = false;
    return false;
}

/* Write the new store: on the partition into the free sector, then the old
 * sector is erased, so a replaced entry is physically gone and a power cut
 * leaves one valid copy. */
static int ks_write(const ks_t *ks)
{
    ks_frame_t f;
    f.ks = *ks;
    f.seq = s_ks_seq + 1;
    frame_sha(&f, f.sha);
    if (s_part) {
        int target = s_ks_sector == 0 ? 1 : 0;
        if (esp_partition_erase_range(s_part, (size_t)target * KS_SECTOR, KS_SECTOR) != ESP_OK ||
            esp_partition_write(s_part, (size_t)target * KS_SECTOR, &f, sizeof(f)) != ESP_OK) {
            ESP_LOGE(TAG, "key store: write failed");
            return -1;
        }
        ks_frame_t back;
        if (esp_partition_read(s_part, (size_t)target * KS_SECTOR, &back, sizeof(back)) != ESP_OK ||
            memcmp(&back, &f, sizeof(f)) != 0) {
            ESP_LOGE(TAG, "key store: read back differs");
            return -1;
        }
        if (s_ks_sector >= 0) {
            esp_partition_erase_range(s_part, (size_t)s_ks_sector * KS_SECTOR, KS_SECTOR);
        }
        s_ks_sector = target;
    } else if (smp_storage_save_blob_sync(KS_NVS_KEY, &f, sizeof(f)) != ESP_OK) {
        ESP_LOGE(TAG, "key store: NVS write failed");
        return -1;
    }
    s_ks = *ks;
    s_ks_seq = f.seq;
    s_ks_valid = true;
    return 0;
}

sg_lock_kind_t sg_profile_lock_kind(void)
{
    if (!s_ks_valid) {
        /* the partition needs no NVS: this works before nvs_flash_init */
        if (!esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, KS_PART_LABEL)) {
            smp_storage_init();
        }
        ks_read();
    }
    if (!s_ks_valid) return SG_LOCK_KIND_NONE;
    return s_ks.flags & KS_FLAG_CALC ? SG_LOCK_KIND_CALC : s_ks.flags & KS_FLAG_PIN ? SG_LOCK_KIND_PIN : SG_LOCK_KIND_NONE;
}

bool sg_profile_calc_enabled(void)
{
    return sg_profile_lock_kind() == SG_LOCK_KIND_CALC;
}

/* ============================================================
 * Entries
 * ============================================================ */

static void entry_ad(int idx, uint8_t ad[5])
{
    memcpy(ad, KS_MAGIC, 4);
    ad[4] = (uint8_t)idx;
}

static int entry_random(ks_entry_t *e)
{
    return rnd(e, sizeof(*e));
}

/* X = Argon2id(calc, common salt): once per calculation. Its parameters
 * are fixed, so it fails only for want of memory: that is never a wrong
 * calculation. The shared block is cleared (its holder hands it back) and
 * it runs again; SG_PROFILE_NOMEM if it still gets none. */
static int derive_x(const char *calc, uint8_t x[32])
{
    for (int i = 1;; i++) {
        if (crypto_pwhash(x, 32, calc, strlen(calc), s_ks.common_salt,
                          s_ks.opslimit, (size_t)s_ks.memlimit_kib * 1024,
                          crypto_pwhash_ALG_ARGON2ID13) == 0) {
            if (i > 1) ESP_LOGW(TAG, "Argon2id ran at attempt %d", i);
            return 0;
        }
        sodium_memzero(x, 32);
        ESP_LOGE(TAG, "MEMORY FAULT: Argon2id got no %u KB (attempt %d of %d; the calculation was "
                 "not checked, this is not a wrong calculation); PSRAM largest free block %u KB, "
                 "the shared block held by: %s", (unsigned)s_ks.memlimit_kib, i, X_ATTEMPTS,
                 (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) / 1024),
                 sg_mem_arena_user_name(sg_mem_arena_holder()));
        if (i == X_ATTEMPTS) return SG_PROFILE_NOMEM;
        bool clear = sg_mem_arena_reclaim(SG_ARENA_ARGON2, X_RECLAIM_MS);
        ESP_LOGW(TAG, "shared block %s", clear ? "cleared" : "still held");
    }
}

/* The key of an entry from what was typed. The PIN has a name of its own:
 * the same digits give another key there than in the calculator. */
static int kek_typed(sg_lock_kind_t kind, const uint8_t x[32], const uint8_t salt[ENT_SALT], uint8_t kek[32])
{
    static const char calc[] = "simplego-kek-v1", pin[] = "simplego-pin-v1";
    _Static_assert(sizeof(calc) == sizeof(pin), "key names of one length");
    uint8_t in[sizeof(calc) - 1 + 32 + ENT_SALT];
    memcpy(in, kind == SG_LOCK_KIND_PIN ? pin : calc, sizeof(calc) - 1);
    memcpy(in + sizeof(calc) - 1, x, 32);
    memcpy(in + sizeof(calc) - 1 + 32, salt, ENT_SALT);
    int rc = sg_device_secret(in, sizeof(in), kek);
    sodium_memzero(in, sizeof(in));
    return rc;
}

static int kek_nocalc(const uint8_t salt[ENT_SALT], uint8_t kek[32])
{
    static const char label[] = "simplego-nocalc-v1";
    uint8_t in[sizeof(label) - 1 + ENT_SALT];
    memcpy(in, label, sizeof(label) - 1);
    memcpy(in + sizeof(label) - 1, salt, ENT_SALT);
    return sg_device_secret(in, sizeof(in), kek);
}

/* Seal pmk and flags into e (its salt stays) under kek */
static int entry_seal(ks_entry_t *e, int idx, const uint8_t kek[32], const uint8_t pmk[32], uint8_t flags)
{
    uint8_t pt[ENT_PT], ad[5];
    memcpy(pt, pmk, 32);
    pt[32] = flags;
    entry_ad(idx, ad);
    int rc = rnd(e->nonce, sizeof(e->nonce));
    if (rc == 0) {
        rc = crypto_aead_xchacha20poly1305_ietf_encrypt(e->sealed, NULL, pt, sizeof(pt), ad, sizeof(ad),
                                                        NULL, e->nonce, kek);
    }
    sodium_memzero(pt, sizeof(pt));
    return rc;
}

static int entry_open(const ks_entry_t *e, int idx, const uint8_t kek[32], uint8_t pmk[32], uint8_t *flags)
{
    uint8_t pt[ENT_PT], ad[5];
    entry_ad(idx, ad);
    int rc = crypto_aead_xchacha20poly1305_ietf_decrypt(pt, NULL, NULL, e->sealed, sizeof(e->sealed),
                                                        ad, sizeof(ad), e->nonce, kek);
    if (rc == 0) {
        memcpy(pmk, pt, 32);
        *flags = pt[32];
    }
    sodium_memzero(pt, sizeof(pt));
    return rc;
}

/* All four entries under calc (a calculation or a PIN), always all four in the same order. Fills
 * the index, PMK, flags and KEK of the first entry that opens (-1 if
 * none). Returns 0, or the derivation's error (SG_PROFILE_NOMEM: no
 * memory). */
static int try_all(sg_lock_kind_t kind, const char *calc, int *hit, uint8_t pmk[32], uint8_t *flags, uint8_t kek_out[32])
{
    uint8_t x[32], kek[32], p[32], f = 0;
    *hit = -1;
    int64_t t0 = esp_timer_get_time();
    int rc = derive_x(calc, x);
    if (rc != 0) return rc;
    for (int i = 0; i < KS_ENTRIES; i++) {
        int ok = kek_typed(kind, x, s_ks.e[i].salt, kek) == 0 && entry_open(&s_ks.e[i], i, kek, p, &f) == 0;
        if (ok && *hit < 0) {
            *hit = i;
            memcpy(pmk, p, 32);
            *flags = f;
            if (kek_out) memcpy(kek_out, kek, 32);
        }
    }
    s_last_check_us = esp_timer_get_time() - t0;
    sodium_memzero(x, sizeof(x));
    sodium_memzero(kek, sizeof(kek));
    sodium_memzero(p, sizeof(p));
    return 0;
}

/* A new salt for entry idx, its KEK from calc (a calculation or a PIN;
 * kind NONE: device only), sealed */
static int entry_new(ks_t *ks, int idx, sg_lock_kind_t kind, const char *calc, const uint8_t pmk[32], uint8_t flags,
                     uint8_t kek_out[32])
{
    ks_entry_t *e = &ks->e[idx];
    uint8_t kek[32];
    int rc = rnd(e->salt, sizeof(e->salt));
    if (rc == 0) {
        if (kind != SG_LOCK_KIND_NONE) {
            uint8_t x[32];
            rc = derive_x(calc, x);
            if (rc == 0) rc = kek_typed(kind, x, e->salt, kek);
            sodium_memzero(x, sizeof(x));
        } else {
            rc = kek_nocalc(e->salt, kek);
        }
    }
    if (rc == 0) rc = entry_seal(e, idx, kek, pmk, flags);
    if (rc == 0 && kek_out) memcpy(kek_out, kek, 32);
    sodium_memzero(kek, sizeof(kek));
    return rc;
}

/* ============================================================
 * The open profile
 * ============================================================ */

static int profile_open(const uint8_t pmk[32], int entry, uint8_t flags)
{
    memcpy(s_pmk, pmk, 32);
    if (hkdf(s_pmk, "simplego-profile-name-v1", s_kname) != 0 ||
        hkdf(s_pmk, "simplego-profile-record-v1", s_krec) != 0 ||
        hkdf(s_pmk, "simplego-profile-file-v1", s_kfile) != 0 ||
        hkdf(s_pmk, "simplego-profile-store-v1", s_kstore) != 0) {
        sg_profile_wipe();
        return -1;
    }
    s_entry = entry;
    s_entry_flags = flags;
    s_open = true;
    sg_profile_test_keep();
    ESP_LOGI(TAG, "profile open");   // log-ok: no slot, no entry, no key
    return 0;
}

bool sg_profile_is_open(void)
{
    return s_open;
}

void sg_profile_wipe(void)
{
    s_open = false;
    sodium_memzero(s_pmk, sizeof(s_pmk));
    sodium_memzero(s_kname, sizeof(s_kname));
    sodium_memzero(s_krec, sizeof(s_krec));
    sodium_memzero(s_kfile, sizeof(s_kfile));
    sodium_memzero(s_kstore, sizeof(s_kstore));
    sodium_memzero(s_dsec, sizeof(s_dsec));
    s_dsec_ok = false;
    s_entry = -1;
    s_entry_flags = 0;
}

const uint8_t *sg_profile_test_pmk(void)
{
#if CONFIG_SIMPLEGO_TEST_LINK_PASTE
    return s_open ? s_pmk : NULL;
#else
    return NULL;
#endif
}

int64_t sg_profile_last_check_us(void)
{
    return s_last_check_us;
}

/* ---- records and files of the open profile (sg_profile_keys.h) ---- */

bool sg_profile_rec_name(const char *logical, char out[16])
{
    if (!s_open || !logical) return false;
    uint8_t h[32];
    char in[40];
    int n = snprintf(in, sizeof(in), "rec:%s", logical);
    if (n <= 0 || n >= (int)sizeof(in) || hmac(s_kname, (const uint8_t *)in, (size_t)n, h) != 0) return false;
    out[0] = 'r';
    char hx[65];
    hex(h, 7, hx);
    memcpy(out + 1, hx, 14);
    out[15] = '\0';
    return true;
}

static int seal_with(const uint8_t key[32], const char *ad, const void *pt, size_t len, uint8_t *out)
{
    uint8_t *nonce = out, *ct = out + ENT_NONCE;
    if (rnd(nonce, ENT_NONCE) != 0) return -1;
    return crypto_aead_xchacha20poly1305_ietf_encrypt(ct, NULL, pt, len, (const uint8_t *)ad, strlen(ad),
                                                      NULL, nonce, key);
}

static int open_with(const uint8_t key[32], const char *ad, const uint8_t *in, size_t in_len, void *pt)
{
    if (in_len < SG_SEAL_OVERHEAD) return -1;
    return crypto_aead_xchacha20poly1305_ietf_decrypt(pt, NULL, NULL, in + ENT_NONCE, in_len - ENT_NONCE,
                                                      (const uint8_t *)ad, strlen(ad), in, key);
}

int sg_profile_rec_seal(const char *stored, const void *pt, size_t len, uint8_t *out)
{
    return s_open ? seal_with(s_krec, stored, pt, len, out) : -1;
}

int sg_profile_rec_open(const char *stored, const uint8_t *in, size_t in_len, void *pt)
{
    return s_open ? open_with(s_krec, stored, in, in_len, pt) : -1;
}

static bool file_name_with(const uint8_t kname[32], const char *logical, char out[13])
{
    const char *dot = strrchr(logical, '.');
    size_t base = dot ? (size_t)(dot - logical) : strlen(logical);
    const char *ext = dot ? dot + 1 : "bin";
    char in[40];
    if (base + 5 >= sizeof(in) || strlen(ext) > 3) return false;
    memcpy(in, "file:", 5);
    memcpy(in + 5, logical, base);
    uint8_t h[32];
    if (hmac(kname, (const uint8_t *)in, base + 5, h) != 0) return false;
    char hx[9];
    hex(h, 4, hx);
    size_t el = strlen(ext);
    memcpy(out, hx, 8);
    out[8] = '.';
    memcpy(out + 9, ext, el);
    out[9 + el] = '\0';
    return true;
}

bool sg_profile_file_name(const char *logical, char out[13])
{
    return s_open && logical && file_name_with(s_kname, logical, out);
}

int sg_profile_file_seal(const char *name83, const void *pt, size_t len, uint8_t *out)
{
    return s_open ? seal_with(s_kfile, name83, pt, len, out) : -1;
}

int sg_profile_file_open(const char *name83, const uint8_t *in, size_t in_len, void *pt)
{
    return s_open ? open_with(s_kfile, name83, in, in_len, pt) : -1;
}

int sg_profile_store_key(uint64_t id, uint8_t key[32])
{
    if (!s_open || !key) return -1;
    uint8_t in[5 + 8];
    memcpy(in, "blob:", 5);
    for (int i = 0; i < 8; i++) in[5 + i] = (uint8_t)(id >> (8 * i));
    return hmac(s_kstore, in, sizeof(in), key);
}

/* A record of another profile (pmk), written while this one is open: the
 * new emergency profile gets its name this way */
static int rec_write_for(const uint8_t pmk[32], const char *logical, const void *data, size_t len)
{
    uint8_t kname[32], krec[32], h[32];
    char in[40], stored[16], hx[65];
    int rc = -1;
    uint8_t *buf = malloc(len + SG_SEAL_OVERHEAD);
    int n = snprintf(in, sizeof(in), "rec:%s", logical);
    if (buf && hkdf(pmk, "simplego-profile-name-v1", kname) == 0 &&
        hkdf(pmk, "simplego-profile-record-v1", krec) == 0 &&
        hmac(kname, (const uint8_t *)in, (size_t)n, h) == 0) {
        stored[0] = 'r';
        hex(h, 7, hx);
        memcpy(stored + 1, hx, 14);
        stored[15] = '\0';
        if (seal_with(krec, stored, data, len, buf) == 0 &&
            smp_storage_rec_raw_set(stored, buf, len + SG_SEAL_OVERHEAD) == ESP_OK) {
            rc = 0;
        }
    }
    if (buf) {
        sodium_memzero(buf, len + SG_SEAL_OVERHEAD);
        free(buf);
    }
    sodium_memzero(kname, sizeof(kname));
    sodium_memzero(krec, sizeof(krec));
    return rc;
}

/* ============================================================
 * Migration of plaintext state (docs, section 11)
 * ============================================================ */

static void migrate_plain(void)
{
    char (*names)[16] = NULL;
    int n = smp_storage_plain_list(&names);
    int moved = 0, failed = 0;
    for (int i = 0; i < n; i++) {
        uint8_t *buf = NULL;
        size_t len = 0;
        if (smp_storage_plain_get(names[i], &buf, &len) != ESP_OK) {
            failed++;
            continue;
        }
        uint8_t *back = malloc(len ? len : 1);
        size_t got = 0;
        bool ok = back && smp_storage_save_blob(names[i], buf, len) == ESP_OK &&
                  smp_storage_load_blob(names[i], back, len, &got) == ESP_OK && got == len &&
                  memcmp(back, buf, len) == 0;
        if (ok && smp_storage_plain_erase(names[i]) == ESP_OK) {
            moved++;
        } else {
            failed++;
        }
        sodium_memzero(buf, len);
        free(buf);
        if (back) {
            sodium_memzero(back, len);
            free(back);
        }
    }
    free(names);
    if (n > 0) {
        ESP_LOGW(TAG, "migration: %d plaintext record(s) moved into the profile, %d failed", moved, failed);
    }
}

void sg_profile_migrate_history_files(void)
{
    if (!s_open || !smp_storage_sd_available()) return;
    static const char *const ext[] = { "bin", "old", "tmp" };
    int moved = 0;
    mkdir("/sdcard/simplego", 0755);
    mkdir(SG_PROFILE_DATA_DIR, 0755);
    /* one look at the old directory first: each of the 384 names below
     * costs an SD read, about 570 ms on every unlock (Phone 15c) */
    DIR *d = opendir("/sdcard/simplego/msgs");
    if (!d) return;
    bool any = false;
    struct dirent *de;
    while (!any && (de = readdir(d)) != NULL) any = strncasecmp(de->d_name, "chat_", 5) == 0;
    closedir(d);
    if (!any) return;
    for (int slot = 0; slot < 128; slot++) {
        for (int k = 0; k < 3; k++) {
            char from[64], to[64], logical[16], n83[13];
            snprintf(from, sizeof(from), "/sdcard/simplego/msgs/chat_%02X.%s", slot, ext[k]);
            struct stat st;
            if (stat(from, &st) != 0) continue;
            snprintf(logical, sizeof(logical), "chat_%02X.%s", slot, ext[k]);
            if (!sg_profile_file_name(logical, n83)) continue;
            snprintf(to, sizeof(to), "%s/%s", SG_PROFILE_DATA_DIR, n83);
            remove(to);
            if (rename(from, to) == 0) moved++;
        }
    }
    if (moved) ESP_LOGW(TAG, "migration: %d history file(s) moved to keyed names", moved);
}

/* ============================================================
 * Boot
 * ============================================================ */

static int ks_create(void)
{
    ks_t ks;
    memset(&ks, 0, sizeof(ks));
    memcpy(ks.magic, KS_MAGIC, 4);
    ks.version = KS_VERSION;
    ks.opslimit = KS_OPSLIMIT;
    ks.memlimit_kib = KS_MEMLIMIT_KIB;
    uint8_t pmk[32], coin = 0;
    int rc = rnd(ks.common_salt, sizeof(ks.common_salt));
    for (int i = 0; rc == 0 && i < KS_ENTRIES; i++) rc = entry_random(&ks.e[i]);
    if (rc == 0) rc = rnd(pmk, sizeof(pmk));
    if (rc == 0) rc = rnd(&coin, 1);
    /* the first profile goes into either slot: a slot's position says
     * nothing about which profile it holds */
    int entry = primary_of_slot(coin & 1);
    s_ks = ks;      /* derive_x reads the common salt (not used without calc) */
    if (rc == 0) rc = entry_new(&ks, entry, SG_LOCK_KIND_NONE, NULL, pmk, 0, NULL);
    if (rc == 0) rc = ks_write(&ks);
    if (rc == 0) rc = profile_open(pmk, entry, 0);
    sodium_memzero(pmk, sizeof(pmk));
    sodium_memzero(&ks, sizeof(ks));
    if (rc == 0) ESP_LOGW(TAG, "key store created (no lock)");
    return rc;
}

sg_profile_boot_t sg_profile_boot(void)
{
    smp_storage_init();
    if (dsec_load() != 0) {
        ESP_LOGE(TAG, "no device secret");
        return SG_PROFILE_FAILED;
    }
    if (!ks_read()) {
        if (ks_create() != 0) {
            ESP_LOGE(TAG, "key store not created");
            return SG_PROFILE_FAILED;
        }
        migrate_plain();
        return SG_PROFILE_OPEN;
    }
    if (s_ks.flags & KS_FLAGS_LOCK) {
        ESP_LOGI(TAG, "%s on: locked", s_ks.flags & KS_FLAG_CALC ? "calculator" : "PIN");
        return SG_PROFILE_LOCKED;
    }
    /* both primary entries, always both */
    int hit = -1;
    uint8_t pmk[32], p[32], kek[32], f = 0, hf = 0;
    for (int slot = 0; slot < 2; slot++) {
        int i = primary_of_slot(slot);
        if (kek_nocalc(s_ks.e[i].salt, kek) == 0 && entry_open(&s_ks.e[i], i, kek, p, &f) == 0 && hit < 0) {
            hit = i;
            hf = f;
            memcpy(pmk, p, 32);
        }
    }
    sodium_memzero(kek, sizeof(kek));
    sodium_memzero(p, sizeof(p));
    if (hit < 0) {
        ESP_LOGE(TAG, "key store: no entry opens without a lock");
        return SG_PROFILE_FAILED;
    }
    int rc = profile_open(pmk, hit, hf);
    sodium_memzero(pmk, sizeof(pmk));
    if (rc != 0) return SG_PROFILE_FAILED;
    migrate_plain();
    return SG_PROFILE_OPEN;
}

/* ============================================================
 * Calculations
 * ============================================================ */

bool sg_profile_candidate(const char *s)
{
    if (!s) return false;
    size_t n = strlen(s);
    if (n < 3 || n > SG_CALC_MAX) return false;
    size_t i = 0, a = 0, b = 0;
    while (i < n && s[i] >= '0' && s[i] <= '9') { i++; a++; }
    if (!a || i >= n || !strchr("+-*/", s[i])) return false;
    i++;
    while (i < n && s[i] >= '0' && s[i] <= '9') { i++; b++; }
    return b > 0 && i == n;
}

int sg_profile_calc_digits(const char *s)
{
    if (!sg_profile_candidate(s)) return 0;
    size_t a = strcspn(s, "+-*/");
    size_t b = strlen(s) - a - 1;
    return (int)(a < b ? a : b);
}

bool sg_profile_pin_candidate(const char *s)
{
    size_t n = s ? strspn(s, "0123456789") : 0;
    return n >= SG_PIN_MIN && n <= SG_PIN_MAX && s[n] == '\0';
}

/* ---- wrong PINs: counted before the check, so a reset in the middle of
 * one does not give it back; the right one sets the count to 0 ---- */

static int pin_wrong(void)
{
    if (s_pin_wrong < 0) {
        uint8_t n = 0;
        size_t len = 0;
        esp_err_t e = smp_storage_load_blob(PIN_WRONG_KEY, &n, 1, &len);
        s_pin_wait_from = esp_timer_get_time();     /* no clock says how long the device was off */
        if (e == ESP_OK && len == 1) s_pin_wrong = n;
        else if (e == ESP_ERR_NVS_NOT_FOUND) s_pin_wrong = 0;
        else return SG_PIN_FREE;                    /* not readable now: wait, and read it again */
    }
    return s_pin_wrong;
}

static bool pin_wrong_store(int n)
{
    uint8_t v = (uint8_t)(n > 250 ? 250 : n);
    if (smp_storage_save_blob_sync(PIN_WRONG_KEY, &v, 1) != ESP_OK) return false;
    s_pin_wrong = v;
    return true;
}

uint32_t sg_profile_pin_wait_ms(void)
{
    int64_t left = (int64_t)sg_pin_wait_s(pin_wrong()) * 1000 - (esp_timer_get_time() - s_pin_wait_from) / 1000;
    return left > 0 ? (uint32_t)left : 0;
}

/* One check of what was typed against the present lock */
static int check_typed(const char *typed, int *hit, uint8_t pmk[32], uint8_t *f, uint8_t kek[32])
{
    sg_lock_kind_t kind = sg_profile_lock_kind();
    *hit = -1;
    if (kind != SG_LOCK_KIND_PIN) {
        if (!sg_profile_candidate(typed)) return 0;
        int rt = try_all(SG_LOCK_KIND_CALC, typed, hit, pmk, f, kek);
        return rt == 0 || rt == SG_PROFILE_NOMEM ? rt : -1;
    }
    if (!sg_profile_pin_candidate(typed)) return 0;
    if (sg_profile_pin_wait_ms() > 0) return SG_PROFILE_WAIT;
    int before = pin_wrong();
    if (!pin_wrong_store(before + 1)) return -1;        /* not counted: not checked */
    int rt = try_all(kind, typed, hit, pmk, f, kek);
    if (rt != 0) {
        pin_wrong_store(before);                        /* it was not checked */
        return rt == SG_PROFILE_NOMEM ? rt : -1;
    }
    s_pin_wait_from = esp_timer_get_time();
    if (*hit >= 0) pin_wrong_store(0);
    return 0;
}

int sg_profile_unlock(const char *calc)
{
    if (!s_ks_valid || s_open) return -1;
    int hit;
    uint8_t pmk[32], f = 0, kek[32];
    int rt = check_typed(calc, &hit, pmk, &f, kek);
    if (rt != 0) return rt;
    ESP_LOGI(TAG, "unlock check: %lld ms", (long long)(s_last_check_us / 1000));
    if (hit < 0) {
        sodium_memzero(kek, sizeof(kek));
        return 0;
    }
    int rc = 0;
    if (f & EF_ERASE_OTHER) {
        /* the emergency calculation with "erase": the other slot is
         * replaced by random bytes before anything else; the entry loses
         * the flag (and the mark of an emergency profile: it is the only
         * profile now) */
        ks_t ks = s_ks;
        int other = slot_of(hit) ^ 1;
        uint8_t nf = 0;
        rc = entry_random(&ks.e[primary_of_slot(other)]);
        if (rc == 0) rc = entry_random(&ks.e[primary_of_slot(other) + 1]);
        if (rc == 0) rc = entry_seal(&ks.e[hit], hit, kek, pmk, nf);
        if (rc == 0) rc = ks_write(&ks);
        sodium_memzero(&ks, sizeof(ks));
        if (rc != 0) {
            ESP_LOGE(TAG, "erase of the other slot failed");
        } else {
            f = nf;
            s_cleanup_pending = true;
        }
    }
    sodium_memzero(kek, sizeof(kek));
    if (rc == 0) rc = profile_open(pmk, hit, f);
    sodium_memzero(pmk, sizeof(pmk));
    if (rc == 0 && s_cleanup_pending) {
        uint8_t one = 1;
        smp_storage_save_blob_sync(CLEANUP_REC, &one, 1);
    }
    return rc == 0 ? 1 : -1;
}

int sg_profile_check(const char *calc)
{
    if (!s_open) return -1;
    int hit;
    uint8_t pmk[32], f;
    int rt = check_typed(calc, &hit, pmk, &f, NULL);
    if (rt != 0) return rt;
    int mine = hit >= 0 && slot_of(hit) == slot_of(s_entry) && sodium_memcmp(pmk, s_pmk, 32) == 0;
    sodium_memzero(pmk, sizeof(pmk));
    return mine;
}

int sg_profile_calc_taken(const char *calc)
{
    if (!s_ks_valid) return -1;
    if (!sg_profile_candidate(calc)) return 0;
    int hit;
    uint8_t pmk[32], f;
    int rt = try_all(SG_LOCK_KIND_CALC, calc, &hit, pmk, &f, NULL);
    if (rt != 0) return rt == SG_PROFILE_NOMEM ? rt : -1;
    sodium_memzero(pmk, sizeof(pmk));
    return hit >= 0;
}

int sg_profile_calc_classify(const char *calc)
{
    if (!s_ks_valid) return -1;
    if (!sg_profile_candidate(calc)) return 0;
    int hit;
    uint8_t pmk[32], f;
    int rt = try_all(SG_LOCK_KIND_CALC, calc, &hit, pmk, &f, NULL);
    if (rt != 0) return rt == SG_PROFILE_NOMEM ? rt : -1;
    int r = 0;
    if (hit >= 0) {
        r = (s_open && slot_of(hit) == slot_of(s_entry) && sodium_memcmp(pmk, s_pmk, 32) == 0) ? 1 : 2;
    }
    sodium_memzero(pmk, sizeof(pmk));
    return r;
}

static bool emg_load(emg_rec_t *r)
{
    size_t len = 0;
    return smp_storage_load_blob(EMG_REC, r, sizeof(*r), &len) == ESP_OK && len == sizeof(*r) &&
           r->version == 1 && r->entry < KS_ENTRIES;
}

int sg_profile_calc_set(const char *calc)
{
    if (!s_open || !sg_profile_candidate(calc)) return -1;
    ks_t ks = s_ks;
    int prim = primary_of_slot(slot_of(s_entry));
    uint8_t flags = s_entry_flags & EF_SECONDARY;
    int rc = entry_new(&ks, prim, SG_LOCK_KIND_CALC, calc, s_pmk, flags, NULL);
    ks.flags = (uint8_t)((ks.flags & ~KS_FLAGS_LOCK) | KS_FLAG_CALC);       /* a PIN ends here */
    if (rc == 0) rc = ks_write(&ks);
    sodium_memzero(&ks, sizeof(ks));
    if (rc == 0) {
        s_entry = prim;
        s_entry_flags = flags;
        ESP_LOGI(TAG, "calculation set");
    }
    return rc;
}

/* the open profile's primary entry under a new lock; the other entries stay */
static int lock_change(sg_lock_kind_t kind, const char *typed)
{
    ks_t ks = s_ks;
    int prim = primary_of_slot(slot_of(s_entry));
    uint8_t flags = s_entry_flags & EF_SECONDARY;
    int rc = entry_new(&ks, prim, kind, typed, s_pmk, flags, NULL);
    ks.flags = (uint8_t)((ks.flags & ~KS_FLAGS_LOCK) | (kind == SG_LOCK_KIND_PIN ? KS_FLAG_PIN : 0));
    if (rc == 0) rc = ks_write(&ks);
    sodium_memzero(&ks, sizeof(ks));
    if (rc == 0) {
        s_entry = prim;
        s_entry_flags = flags;
        pin_wrong_store(0);
    }
    return rc;
}

int sg_profile_pin_set(const char *pin)
{
    if (!s_open || sg_profile_calc_enabled() || !sg_profile_pin_candidate(pin)) return -1;
    int rc = lock_change(SG_LOCK_KIND_PIN, pin);
    if (rc == 0) ESP_LOGI(TAG, "PIN set");
    return rc;
}

int sg_profile_pin_off(void)
{
    if (!s_open || sg_profile_lock_kind() != SG_LOCK_KIND_PIN) return -1;
    int rc = lock_change(SG_LOCK_KIND_NONE, NULL);
    if (rc == 0) ESP_LOGI(TAG, "PIN off");
    return rc;
}

/* Lines that would tell someone at the serial console that a profile was
 * erased (the emergency calculation was entered): test builds only */
#if CONFIG_SIMPLEGO_TEST_LINK_PASTE
#define TEST_LOGI(...) ESP_LOGI(TAG, __VA_ARGS__)
#else
#define TEST_LOGI(...) do { if (0) ESP_LOGI(TAG, __VA_ARGS__); } while (0)
#endif

/* Records and files that the open profile cannot read are removed in the
 * background (they belong to an erased profile) */
static void cleanup_task(void *arg);

int sg_profile_calc_off(bool erase_emergency)
{
    if (!s_open) return -1;
    ks_t ks = s_ks;
    int prim = primary_of_slot(slot_of(s_entry));
    uint8_t flags = s_entry_flags & EF_SECONDARY;
    emg_rec_t emg;
    bool has_emg = emg_load(&emg);
    bool other_slot = has_emg && slot_of(emg.entry) != slot_of(prim);
    int rc = entry_new(&ks, prim, SG_LOCK_KIND_NONE, NULL, s_pmk, flags, NULL);
    if (rc == 0 && has_emg && erase_emergency) {
        rc = entry_random(&ks.e[emg.entry]);
        if (rc == 0 && other_slot) rc = entry_random(&ks.e[emg.entry + 1]);
    }
    ks.flags &= (uint8_t)~KS_FLAG_CALC;
    if (rc == 0) rc = ks_write(&ks);
    sodium_memzero(&ks, sizeof(ks));
    sodium_memzero(&emg, sizeof(emg));
    if (rc != 0) return -1;
    s_entry = prim;
    s_entry_flags = flags;
    if (has_emg && erase_emergency) {
        smp_storage_delete(EMG_REC);
        if (other_slot) {
            uint8_t one = 1;
            smp_storage_save_blob_sync(CLEANUP_REC, &one, 1);
            s_cleanup_pending = true;
            sg_profile_start_cleanup();
        }
    }
    ESP_LOGI(TAG, "calculator off");
    return 0;
}

bool sg_profile_emergency_is_set(void)
{
    emg_rec_t r;
    bool ok = s_open && emg_load(&r);
    sodium_memzero(&r, sizeof(r));
    return ok;
}

bool sg_profile_emergency_erases(void)
{
    emg_rec_t r;
    bool erase = s_open && emg_load(&r) && r.erase;
    sodium_memzero(&r, sizeof(r));
    return erase;
}

int sg_profile_emergency_set(const char *calc, bool erase)
{
    if (!s_open || !(s_ks.flags & KS_FLAG_CALC) || !sg_profile_candidate(calc)) return -1;
    if (sg_profile_emergency_is_set()) return -1;
    ks_t ks = s_ks;
    emg_rec_t r = { .version = 1, .erase = erase ? 1 : 0 };
    int rc;
    if (s_entry_flags & EF_SECONDARY) {
        /* an emergency profile: a second calculation for itself; the other
         * slot may hold the real profile and is never touched */
        r.entry = (uint8_t)(primary_of_slot(slot_of(s_entry)) + 1);
        rc = entry_new(&ks, r.entry, SG_LOCK_KIND_CALC, calc, s_pmk, EF_SECONDARY, r.kek);
        if (rc == 0) rc = ks_write(&ks);
    } else {
        int other = slot_of(s_entry) ^ 1;
        uint8_t pmk_b[32];
        r.entry = (uint8_t)primary_of_slot(other);
        rc = rnd(pmk_b, sizeof(pmk_b));
        if (rc == 0) rc = entry_new(&ks, r.entry, SG_LOCK_KIND_CALC, calc, pmk_b,
                                    EF_SECONDARY | (erase ? EF_ERASE_OTHER : 0), r.kek);
        if (rc == 0) rc = entry_random(&ks.e[r.entry + 1]);
        if (rc == 0) rc = ks_write(&ks);
        if (rc == 0) {
            /* it looks like this profile: same name, nothing else */
            char name[32];
            storage_get_display_name(name, sizeof(name));
            if (storage_has_display_name()) rec_write_for(pmk_b, "user_name", name, strlen(name));
            uint8_t one = 1;
            rec_write_for(pmk_b, NEW_REC, &one, 1);
            sodium_memzero(name, sizeof(name));
        }
        sodium_memzero(pmk_b, sizeof(pmk_b));
    }
    if (rc == 0 && smp_storage_save_blob_sync(EMG_REC, &r, sizeof(r)) != ESP_OK) rc = -1;
    sodium_memzero(&ks, sizeof(ks));
    sodium_memzero(&r, sizeof(r));
    if (rc == 0) ESP_LOGI(TAG, "emergency calculation set");
    return rc;
}

bool sg_profile_is_new(void)
{
    return s_open && smp_storage_exists(NEW_REC);
}

void sg_profile_new_done(void)
{
    if (sg_profile_is_new()) smp_storage_delete(NEW_REC);
}

int sg_profile_emergency_set_mode(bool erase)
{
    emg_rec_t r;
    if (!s_open || !emg_load(&r)) return -1;
    int rc = 0;
    if (slot_of(r.entry) != slot_of(s_entry)) {
        /* reseal the emergency profile's entry with the new mode */
        ks_t ks = s_ks;
        uint8_t pmk[32], f = 0;
        rc = entry_open(&ks.e[r.entry], r.entry, r.kek, pmk, &f);
        if (rc == 0) {
            f = (uint8_t)((f & ~EF_ERASE_OTHER) | (erase ? EF_ERASE_OTHER : 0));
            rc = entry_seal(&ks.e[r.entry], r.entry, r.kek, pmk, f);
        }
        if (rc == 0) rc = ks_write(&ks);
        sodium_memzero(pmk, sizeof(pmk));
        sodium_memzero(&ks, sizeof(ks));
        if (rc != 0) ESP_LOGW(TAG, "emergency mode not changed (its calculation was changed)");
    }
    if (rc == 0) {
        r.erase = erase ? 1 : 0;
        if (smp_storage_save_blob_sync(EMG_REC, &r, sizeof(r)) != ESP_OK) rc = -1;
    }
    sodium_memzero(&r, sizeof(r));
    return rc;
}

/* ============================================================
 * Cleanup after an erase (docs, section 8.2)
 * ============================================================ */

static bool own_file(const char *name, char (*own)[13], int n_own)
{
    for (int i = 0; i < n_own; i++) {
        if (strcasecmp(own[i], name) == 0) return true;
    }
    return false;
}

static void cleanup_files(void)
{
    if (!smp_storage_sd_available()) return;
    /* the directory first, then the names that are ours: a file made in
     * between is ours and comes after its name exists */
    enum { MAX_FILES = 8192 };
    char (*files)[13] = heap_caps_calloc(MAX_FILES, 13, MALLOC_CAP_SPIRAM);
    if (!files) return;
    int n = 0;
    if (sg_platform_storage_lock(3000)) {
        DIR *d = opendir(SG_PROFILE_DATA_DIR);
        struct dirent *de;
        while (d && (de = readdir(d)) && n < MAX_FILES) {
            size_t nl = strlen(de->d_name);
            if (de->d_name[0] == '.' || nl > 12) continue;   /* not an 8.3 name of ours */
            memcpy(files[n++], de->d_name, nl + 1);
        }
        if (d) closedir(d);
        sg_platform_storage_unlock();
    }
    /* ours: the history files of every contact slot, the vault's notes,
     * the file index and every stored file */
    enum { MAX_OWN = 128 * 3 + 256 + 7 + SG_FILES_BLOBS_MAX };     /* Phone 24d: + the long names' two; 24e: + the ledger's two */
    char (*own)[13] = heap_caps_calloc(MAX_OWN, 13, MALLOC_CAP_SPIRAM);
    int n_own = 0;
    static const char *const ext[] = { "bin", "old", "tmp" };
    for (int slot = 0; own && slot < 128; slot++) {
        for (int k = 0; k < 3; k++) {
            char logical[16];
            snprintf(logical, sizeof(logical), "chat_%02X.%s", slot, ext[k]);
            if (sg_profile_file_name(logical, own[n_own])) n_own++;
        }
    }
    if (own) n_own += sg_vault_own_files(own + n_own, MAX_OWN - n_own);
#if CONFIG_SIMPLEGO_FILES
    if (own) n_own += sg_files_own_files(own + n_own, MAX_OWN - n_own);
#endif
    if (!own) {
        heap_caps_free(files);
        return;
    }
    int removed = 0;
    for (int i = 0; i < n && !s_cleanup_stop; i++) {
        if (own_file(files[i], own, n_own)) continue;
        char path[64];
        snprintf(path, sizeof(path), "%s/%s", SG_PROFILE_DATA_DIR, files[i]);
        if (!sg_platform_storage_lock(3000)) continue;
        struct stat st;
        if (stat(path, &st) == 0 && st.st_size > 0) {
            FILE *f = fopen(path, "r+b");
            if (f) {
                uint8_t junk[512];
                for (off_t o = 0; o < st.st_size; o += sizeof(junk)) {
                    randombytes_buf(junk, sizeof(junk));
                    size_t w = (size_t)(st.st_size - o) < sizeof(junk) ? (size_t)(st.st_size - o) : sizeof(junk);
                    fwrite(junk, 1, w, f);
                }
                fclose(f);
            }
        }
        if (remove(path) == 0) removed++;
        sg_platform_storage_unlock();
        vTaskDelay(1);
    }
    heap_caps_free(own);
    heap_caps_free(files);
    TEST_LOGI("cleanup: %d file(s) of an erased profile removed", removed);
}

static void cleanup_records(void)
{
    char (*names)[16] = NULL;
    int n = smp_storage_rec_list(&names);
    int removed = 0;
    for (int i = 0; i < n && !s_cleanup_stop; i++) {
        uint8_t *buf = NULL;
        size_t len = 0;
        if (smp_storage_rec_raw_get(names[i], &buf, &len) != ESP_OK) continue;
        uint8_t *pt = len > SG_SEAL_OVERHEAD ? malloc(len - SG_SEAL_OVERHEAD) : NULL;
        bool mine = pt && sg_profile_rec_open(names[i], buf, len, pt) == 0;
        if (pt) {
            sodium_memzero(pt, len - SG_SEAL_OVERHEAD);
            free(pt);
        }
        free(buf);
        if (!mine && smp_storage_rec_raw_erase(names[i]) == ESP_OK) removed++;
        if (i % 16 == 15) vTaskDelay(1);
    }
    free(names);
    TEST_LOGI("cleanup: %d record(s) of an erased profile removed", removed);
}

static void cleanup_task(void *arg)
{
    (void)arg;
    /* after the profile has loaded */
    for (int i = 0; i < 30 && !s_cleanup_stop; i++) vTaskDelay(pdMS_TO_TICKS(100));
    if (!s_cleanup_stop) cleanup_records();
    if (!s_cleanup_stop) cleanup_files();
    if (!s_cleanup_stop) {
        smp_storage_delete(CLEANUP_REC);
        s_cleanup_pending = false;
    }
    s_cleanup_running = false;
    vTaskDelete(NULL);
}

bool sg_profile_stop_cleanup(uint32_t timeout_ms)
{
    s_cleanup_stop = true;
    for (uint32_t t = 0; s_cleanup_running; t += 20) {
        if (t >= timeout_ms) return false;
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    /* the task deletes itself right after: its last code is not ours.
     * Phone 19h: only if one ran; this wait was 20 ms of every lock */
    if (s_cleanup_started) vTaskDelay(pdMS_TO_TICKS(20));
    return true;
}

void sg_profile_start_cleanup(void)
{
    static bool started;
    if (!s_open || started) return;
    if (!s_cleanup_pending && !smp_storage_exists(CLEANUP_REC)) return;
    started = true;
    s_cleanup_running = true;
    s_cleanup_started = true;
    /* internal RAM stack: it writes NVS */
    if (xTaskCreatePinnedToCore(cleanup_task, "sg_cleanup", 6144, NULL, 1, NULL, 1) != pdPASS) {
        started = false;
        s_cleanup_running = false;
    }
}

/* ============================================================
 * Test builds: the serial console (sg_profile_keys.h)
 * ============================================================ */

#if CONFIG_SIMPLEGO_TEST_LINK_PASTE
#include "nvs.h"
#include "esp_attr.h"

/* A copy of the last opened master key and of its record key that
 * survives a restart (RTC memory, outside the scanned RAM): after a lock,
 * "ks scan" looks for them in RAM. Test builds only. */
RTC_NOINIT_ATTR static uint8_t s_test_pmk_copy[32];
RTC_NOINIT_ATTR static uint8_t s_test_krec_copy[32];
RTC_NOINIT_ATTR static uint8_t s_test_kstore_copy[32];     /* Phone 18: the file store's key */
RTC_NOINIT_ATTR static uint32_t s_test_pmk_magic;
#define TEST_PMK_MAGIC 0x504d4b31u

void sg_profile_test_keep(void)
{
    if (!s_open) return;
    memcpy(s_test_pmk_copy, s_pmk, 32);
    memcpy(s_test_krec_copy, s_krec, 32);
    memcpy(s_test_kstore_copy, s_kstore, 32);
    s_test_pmk_magic = TEST_PMK_MAGIC;
}

static void test_ls(void)
{
    static const char *const ns_list[] = { "simplego", SG_PROFILE_REC_NS };
    for (int k = 0; k < 2; k++) {
        nvs_iterator_t it = NULL;
        esp_err_t err = nvs_entry_find(NVS_DEFAULT_PART_NAME, ns_list[k], NVS_TYPE_ANY, &it);
        int n = 0;
        size_t total = 0;
        nvs_handle_t h;
        bool open = nvs_open(ns_list[k], NVS_READONLY, &h) == ESP_OK;
        while (err == ESP_OK) {
            nvs_entry_info_t info;
            nvs_entry_info(it, &info);
            size_t len = 0;
            if (open && info.type == NVS_TYPE_BLOB) nvs_get_blob(h, info.key, NULL, &len);
            else if (open && info.type == NVS_TYPE_STR) nvs_get_str(h, info.key, NULL, &len);
            // log-ok: test build; the NVS type byte and the entry's (keyed) name, no value
            ESP_LOGI(TAG, "TEST ls nvs %s/%s type 0x%02x %u bytes", ns_list[k], info.key, info.type,
                     (unsigned)len);
            n++;
            total += len;
            err = nvs_entry_next(&it);
        }
        nvs_release_iterator(it);
        if (open) nvs_close(h);
        ESP_LOGI(TAG, "TEST ls nvs %s: %d entries, %u bytes", ns_list[k], n, (unsigned)total);
    }
    static const char *const dirs[] = { SG_PROFILE_DATA_DIR, "/sdcard/simplego/msgs" };
    for (int k = 0; smp_storage_sd_available() && k < 2; k++) {
        if (!sg_platform_storage_lock(3000)) break;
        DIR *d = opendir(dirs[k]);
        int n = 0;
        struct dirent *de;
        while (d && (de = readdir(d))) {
            char path[300];
            struct stat st;
            snprintf(path, sizeof(path), "%s/%s", dirs[k], de->d_name);
            long size = stat(path, &st) == 0 ? (long)st.st_size : -1;
            // log-ok: test build; a keyed 8.3 file name and its size, no content
            ESP_LOGI(TAG, "TEST ls sd %s/%s %ld bytes", dirs[k], de->d_name, size);
            n++;
        }
        if (d) closedir(d);
        sg_platform_storage_unlock();
        ESP_LOGI(TAG, "TEST ls sd %s: %d files%s", dirs[k], n, d ? "" : " (no directory)");
    }
    ESP_LOGI(TAG, "TEST ls key store: %s, %u bytes, lock %s", s_part ? "partition" : "NVS",
             (unsigned)sizeof(ks_frame_t), (s_ks.flags & KS_FLAG_CALC) ? "calculator" : (s_ks.flags & KS_FLAG_PIN) ? "PIN" : "none");
}

/* "ks sdclear": every file in the profiles' data directory removed (a
 * migration replay from an NVS dump starts without them) */
static void test_sdclear(void)
{
    if (!smp_storage_sd_available() || !sg_platform_storage_lock(3000)) return;
    DIR *d = opendir(SG_PROFILE_DATA_DIR);
    int n = 0;
    struct dirent *de;
    while (d && (de = readdir(d))) {
        char path[300];
        snprintf(path, sizeof(path), "%s/%s", SG_PROFILE_DATA_DIR, de->d_name);
        if (remove(path) == 0) n++;
    }
    if (d) closedir(d);
    sg_platform_storage_unlock();
    ESP_LOGW(TAG, "TEST sdclear: %d file(s) removed", n);
}

static int cmp_i64(const void *a, const void *b)
{
    int64_t x = *(const int64_t *)a, y = *(const int64_t *)b;
    return (x > y) - (x < y);
}

/* "ks time N CALC": the unlock check N times (no profile is opened) */
static void test_time(int runs, const char *calc)
{
    if (runs < 1 || runs > 200 || !s_ks_valid) return;
    int64_t *us = malloc(sizeof(int64_t) * runs);
    if (!us) return;
    int opened = 0;
    for (int i = 0; i < runs; i++) {
        int hit;
        uint8_t pmk[32], f;
        if (try_all(sg_profile_lock_kind(), calc, &hit, pmk, &f, NULL) != 0) break;
        sodium_memzero(pmk, sizeof(pmk));
        us[i] = s_last_check_us;
        if (hit >= 0) opened++;
        vTaskDelay(1);
    }
    qsort(us, runs, sizeof(int64_t), cmp_i64);
    int64_t sum = 0;
    for (int i = 0; i < runs; i++) sum += us[i];
    ESP_LOGW(TAG, "TEST time %d runs (%s): median %lld us, mean %lld us, min %lld us, max %lld us",
             runs, opened ? "an entry opened" : "no entry opened", us[runs / 2], sum / runs, us[0],
             us[runs - 1]);
    free(us);
}

/* "ks bench OPS MEMKIB": Argon2id with these costs, three runs */
static void test_bench(unsigned ops, unsigned mem_kib)
{
    uint8_t x[32];
    for (int i = 0; i < 3; i++) {
        int64_t t0 = esp_timer_get_time();
        int rc = crypto_pwhash(x, 32, "1234+5678", 9, s_ks.common_salt, ops, (size_t)mem_kib * 1024,
                               crypto_pwhash_ALG_ARGON2ID13);
        ESP_LOGW(TAG, "TEST bench Argon2id ops %u mem %u KiB: %s %lld ms, internal free %u KB",
                 ops, mem_kib, rc == 0 ? "ok" : "FAILED", (esp_timer_get_time() - t0) / 1000,
                 (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024));
        vTaskDelay(1);
    }
    sodium_memzero(x, sizeof(x));
}

typedef struct {
    intptr_t start[24], end[24];
    int n;
} heaps_t;

static bool heap_cb(walker_heap_into_t hi, walker_block_info_t bi, void *user)
{
    (void)bi;
    heaps_t *h = user;
    if (h->n > 0 && h->start[h->n - 1] == hi.start) return true;
    if (h->n < 24) {
        h->start[h->n] = hi.start;
        h->end[h->n] = hi.end;
        h->n++;
    }
    return true;
}

static int scan(const uint8_t *a, const uint8_t *b, const uint8_t *pat)
{
    int hits = 0;
    uint8_t first = pat[0];
    for (const uint8_t *p = a; p + 32 <= b; p++) {
        if (*p == first && memcmp(p, pat, 32) == 0) hits++;
    }
    return hits;
}

/* "ks scan": the last opened master key and its record key anywhere in
 * RAM (every heap, used and free, task stacks with them, and the static
 * data) */
static void test_scan(void)
{
    if (s_test_pmk_magic != TEST_PMK_MAGIC) {
        ESP_LOGW(TAG, "TEST scan: no master key kept (open a profile first)");
        return;
    }
    extern int _data_start, _data_end, _bss_start, _bss_end;
    static heaps_t h;
    memset(&h, 0, sizeof(h));
    heap_caps_walk_all(heap_cb, &h);
    int hits_int = 0, hits_ext = 0;
    size_t bytes = 0;
    int64_t t0 = esp_timer_get_time();
    for (int i = 0; i < h.n; i++) {
        int n = scan((const uint8_t *)h.start[i], (const uint8_t *)h.end[i], s_test_pmk_copy);
        if (esp_ptr_external_ram((void *)h.start[i])) hits_ext += n;
        else hits_int += n;
        bytes += h.end[i] - h.start[i];
    }
    int hits_static = scan((const uint8_t *)&_data_start, (const uint8_t *)&_data_end, s_test_pmk_copy) +
                      scan((const uint8_t *)&_bss_start, (const uint8_t *)&_bss_end, s_test_pmk_copy);
    int rec = scan((const uint8_t *)&_data_start, (const uint8_t *)&_data_end, s_test_krec_copy) +
              scan((const uint8_t *)&_bss_start, (const uint8_t *)&_bss_end, s_test_krec_copy);
    for (int i = 0; i < h.n; i++) rec += scan((const uint8_t *)h.start[i], (const uint8_t *)h.end[i], s_test_krec_copy);
    int st = scan((const uint8_t *)&_data_start, (const uint8_t *)&_data_end, s_test_kstore_copy) +
             scan((const uint8_t *)&_bss_start, (const uint8_t *)&_bss_end, s_test_kstore_copy);
    for (int i = 0; i < h.n; i++) st += scan((const uint8_t *)h.start[i], (const uint8_t *)h.end[i], s_test_kstore_copy);
    ESP_LOGW(TAG, "TEST scan: master key found %d times (internal heaps %d, PSRAM %d, static %d), "
             "record key %d times, file store key %d times; %d heaps, %u KB, %lld ms; profile %s",
             hits_int + hits_ext + hits_static, hits_int, hits_ext, hits_static, rec, st, h.n,
             (unsigned)(bytes / 1024), (esp_timer_get_time() - t0) / 1000, s_open ? "open" : "closed");
}

bool sg_profile_test_line(const char *line)
{
    if (strcmp(line, "ks ls") == 0) {
        test_ls();
        return true;
    }
    if (strcmp(line, "ks scan") == 0) {
        test_scan();
        return true;
    }
    if (strcmp(line, "ks sdclear") == 0) {
        test_sdclear();
        return true;
    }
    if (strcmp(line, "ks forget") == 0) {
        sodium_memzero(s_test_pmk_copy, sizeof(s_test_pmk_copy));
        sodium_memzero(s_test_krec_copy, sizeof(s_test_krec_copy));
        sodium_memzero(s_test_kstore_copy, sizeof(s_test_kstore_copy));
        s_test_pmk_magic = 0;
        return true;
    }
    if (strncmp(line, "ks time ", 8) == 0) {
        char *end = NULL;
        long runs = strtol(line + 8, &end, 10);
        if (end && *end == ' ' && sg_profile_candidate(end + 1)) test_time((int)runs, end + 1);
        return true;
    }
    if (strncmp(line, "ks bench ", 9) == 0) {
        unsigned ops = 0, mem = 0;
        if (sscanf(line + 9, "%u %u", &ops, &mem) == 2 && ops >= 1 && mem >= 8) test_bench(ops, mem);
        return true;
    }
    return false;
}
#else
void sg_profile_test_keep(void) {}
bool sg_profile_test_line(const char *line) { (void)line; return false; }
#endif
